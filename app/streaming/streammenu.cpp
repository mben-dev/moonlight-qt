#include "streammenu.h"
#include "streamutils.h"
#include "video/overlaymanager.h"

#include <QFontMetricsF>
#include <QGuiApplication>
#include <QPainter>
#include <QPainterPath>
#include <QSettings>
#include <QStringList>
#include <QSvgRenderer>
#include <QtMath>

#include <algorithm>

#include <Limelight.h>

#if !SDL_VERSION_ATLEAST(2, 26, 0)
#if SDL_VERSION_ATLEAST(2, 0, 6)
#include <SDL_vulkan.h>
#endif
#if SDL_VERSION_ATLEAST(2, 0, 14)
#include <SDL_metal.h>
#endif
#endif

// Dark translucent chrome with one blue accent for switched-on controls
static const QColor k_PanelColor(0x16, 0x18, 0x1C, 0xF0);
static const QColor k_BorderColor(0xFF, 0xFF, 0xFF, 0x24);
static const QColor k_TileColor(0xFF, 0xFF, 0xFF, 0x14);
static const QColor k_SelectedColor(0xFF, 0xFF, 0xFF, 0x30);
static const QColor k_DangerColor(0xC6, 0x28, 0x28);
static const QColor k_DangerTextColor(0xFF, 0x8A, 0x80);
static const QColor k_AccentFillColor(0x3B, 0x82, 0xF6, 0x48);
static const QColor k_AccentFillSelectedColor(0x3B, 0x82, 0xF6, 0x78);
static const QColor k_AccentBorderColor(0x60, 0xA5, 0xFA, 0xC0);
static const QColor k_AccentTextColor(0xBF, 0xDB, 0xFE);
static const QColor k_TrackColor(0xFF, 0xFF, 0xFF, 0x38);
static const QColor k_TrackFillColor(0x60, 0xA5, 0xFA);
static const QColor k_TextColor(0xFF, 0xFF, 0xFF);
static const QColor k_SecondaryTextColor(0xC4, 0xC9, 0xD1);
static const QColor k_DisabledTextColor(0x7A, 0x80, 0x8A);

#define SER_PILLX "overlaypillx"
#define SER_PILLY "overlaypilly"

// Space kept between the menu or its button and the window edges, before scaling
#define EDGE_MARGIN 12

static QFont menuFont(double pixelSize, bool bold = false);

// Distance from center before a stick movement counts as navigation
#define STICK_NAV_THRESHOLD 16000

// Space kept free around the menu in pixels, and the smallest scale used to fit it
#define MENU_FIT_MARGIN 8
#define MENU_MIN_SCALE 0.3

static StreamingPreferences::VideoCodecConfig normalizeCodec(StreamingPreferences::VideoCodecConfig codec)
{
    return codec == StreamingPreferences::VCC_FORCE_HEVC_HDR_DEPRECATED ?
               StreamingPreferences::VCC_FORCE_HEVC : codec;
}

static void getDrawableSize(SDL_Window* window, int* width, int* height)
{
#if SDL_VERSION_ATLEAST(2, 26, 0)
    SDL_GetWindowSizeInPixels(window, width, height);
#else
    // Window points differ from pixels on HiDPI displays, so ask the
    // graphics API of the renderer for the drawable size
    Uint32 flags = SDL_GetWindowFlags(window);
    if (flags & SDL_WINDOW_OPENGL) {
        SDL_GL_GetDrawableSize(window, width, height);
        return;
    }
#if SDL_VERSION_ATLEAST(2, 0, 6)
    if (flags & SDL_WINDOW_VULKAN) {
        SDL_Vulkan_GetDrawableSize(window, width, height);
        return;
    }
#endif
#if SDL_VERSION_ATLEAST(2, 0, 14)
    if (flags & SDL_WINDOW_METAL) {
        SDL_Metal_GetDrawableSize(window, width, height);
        return;
    }
#endif
    SDL_GetWindowSize(window, width, height);
#endif
}

static unsigned rowMask(int row)
{
    // SettingsRow values map to SettingsRowMask bits
    return 1u << row;
}

static bool isModifierKey(SDL_Keycode key)
{
    switch (key) {
    case SDLK_LCTRL:
    case SDLK_RCTRL:
    case SDLK_LSHIFT:
    case SDLK_RSHIFT:
    case SDLK_LALT:
    case SDLK_RALT:
    case SDLK_LGUI:
    case SDLK_RGUI:
        return true;
    default:
        return false;
    }
}

// Width of text drawn with font on the painter's device. The fractional advance is
// rounded up so a rect of this width really holds the text, since eliding compares
// the unrounded width and would cut text that is a fraction of a pixel wider.
static int textWidth(const QPainter& painter, const QFont& font, const QString& text)
{
    QFontMetricsF metrics(font, painter.device());
#if QT_VERSION >= QT_VERSION_CHECK(5, 11, 0)
    return qCeil(metrics.horizontalAdvance(text));
#else
    return qCeil(metrics.width(text));
#endif
}

// Draws a single line of text inside rect, shrinking it slightly and
// then eliding it if needed so long translations never overflow
static void drawFittedText(QPainter& painter, const QRect& rect, int flags, const QString& text)
{
    const QFont originalFont = painter.font();
    QFont font = originalFont;
    const int minPixelSize = qMax(1, font.pixelSize() * 3 / 4);
    while (font.pixelSize() > minPixelSize && textWidth(painter, font, text) > rect.width()) {
        font.setPixelSize(font.pixelSize() - 1);
    }

    painter.setFont(font);
    if (textWidth(painter, font, text) <= rect.width()) {
        painter.drawText(rect, flags, text);
    }
    else {
        QFontMetricsF metrics(font, painter.device());
        painter.drawText(rect, flags, metrics.elidedText(text, Qt::ElideRight, qMax(0, rect.width())));
    }
    painter.setFont(originalFont);
}

StreamMenu::StreamMenu(Overlay::OverlayManager& overlayManager)
    : m_OverlayManager(overlayManager),
      m_Window(nullptr),
      m_Open(false),
      m_UsingGamepad(false),
      m_SwapFaceButtons(false),
      m_AppliedRows(0),
      m_SelectedItem(ItemFullscreen),
      m_ForceQuitArmed(false),
      m_SettingsOpen(false),
      m_SettingsRow(RowResolution),
      m_SelectedButton(ButtonApply),
      m_SavedSettings(),
      m_JustSaved(false),
      m_DraggingRow(-1),
      m_VolumeOpen(false),
      m_DraggingVolume(false),
      m_VolumeIndex(0),
      m_OptionIndex(),
      m_InitialIndex(),
      m_StickDirection(),
      m_LiveStats(),
      m_Page(PageStream),
      m_Focus(IdNone),
      m_RequestedFpsLimit(0),
      m_ArmedId(IdNone),
      m_PillAnchor(0.5, 0.0),
      m_PillVisible(false),
      m_PillHover(false),
      m_PillPressed(false),
      m_PillDragged(false),
      m_IconCacheScale(0)
{
}

void StreamMenu::open(SDL_Window* window, const StreamSettings& current, const StreamSettings& saved,
                      bool statsOverlayEnabled, bool fromGamepad, bool swapFaceButtons, unsigned appliedRows,
                      int volume)
{
    // The Stats tile reads the live overlay state instead
    Q_UNUSED(statsOverlayEnabled);

    m_Window = window;
    m_AppliedRows = appliedRows;
    m_UsingGamepad = fromGamepad;
    m_SwapFaceButtons = swapFaceButtons;
    m_SelectedItem = ItemFullscreen;
    m_Focus = IdNone;
    m_ArmedId = IdNone;
    m_ForceQuitArmed = false;
    m_SettingsOpen = false;
    m_SettingsRow = RowResolution;
    m_SelectedButton = ButtonApply;
    m_SavedSettings = saved;
    m_SavedSettings.videoCodecConfig = normalizeCodec(saved.videoCodecConfig);
    m_JustSaved = false;
    m_DraggingRow = -1;
    m_VolumeOpen = false;
    m_DraggingVolume = false;
    m_StickDirection[0] = m_StickDirection[1] = 0;

    // Volume, in steps of 10%
    m_VolumeOptions.clear();
    for (int percent = 0; percent <= 100; percent += 10) {
        m_VolumeOptions.append({ tr("%1%").arg(percent), percent, 0 });
    }
    m_VolumeIndex = qBound(0, qRound(volume / 10.0), (int)m_VolumeOptions.size() - 1);

    for (int i = 0; i <= RowVideoCodec; i++) {
        m_Options[i].clear();
    }

    int nativeWidth = 0, nativeHeight = 0, nativeFps = 0;
    SDL_DisplayMode desktopMode;
    SDL_Rect safeArea;
    if (StreamUtils::getNativeDesktopMode(SDL_GetWindowDisplayIndex(window), &desktopMode, &safeArea)) {
        nativeWidth = desktopMode.w;
        nativeHeight = desktopMode.h;
        nativeFps = desktopMode.refresh_rate;
    }

    // Resolution
    QVector<Option>& resolutions = m_Options[RowResolution];
    resolutions = {
        { tr("720p"), 1280, 720 },
        { tr("1080p"), 1920, 1080 },
        { tr("1440p"), 2560, 1440 },
        { tr("4K"), 3840, 2160 },
    };
    auto hasResolution = [&resolutions](int width, int height) {
        return std::any_of(resolutions.cbegin(), resolutions.cend(), [=](const Option& option) {
            return option.a == width && option.b == height;
        });
    };
    if (nativeWidth > 0 && !hasResolution(nativeWidth, nativeHeight)) {
        resolutions.append({ tr("Native"), nativeWidth, nativeHeight });
    }
    if (!hasResolution(current.width, current.height)) {
        resolutions.append({ tr("%1×%2").arg(current.width).arg(current.height), current.width, current.height });
    }
    std::sort(resolutions.begin(), resolutions.end(), [](const Option& left, const Option& right) {
        return (qint64)left.a * left.b < (qint64)right.a * right.b;
    });

    // Frame rate
    QVector<int> frameRates = { 30, 60, 90, 120 };
    if (nativeFps > 0 && !frameRates.contains(nativeFps)) {
        frameRates.append(nativeFps);
    }
    if (!frameRates.contains(current.fps)) {
        frameRates.append(current.fps);
    }
    std::sort(frameRates.begin(), frameRates.end());
    for (int fps : frameRates) {
        m_Options[RowFrameRate].append({ tr("%1 FPS").arg(fps), fps, 0 });
    }

    // Video codec
    m_Options[RowVideoCodec] = {
        { tr("Auto"), StreamingPreferences::VCC_AUTO, 0 },
        { tr("H.264"), StreamingPreferences::VCC_FORCE_H264, 0 },
        { tr("HEVC"), StreamingPreferences::VCC_FORCE_HEVC, 0 },
        { tr("AV1"), StreamingPreferences::VCC_FORCE_AV1, 0 },
    };

    StreamingPreferences::VideoCodecConfig currentCodec = normalizeCodec(current.videoCodecConfig);

    for (int row = 0; row <= RowVideoCodec; row++) {
        m_OptionIndex[row] = 0;
        for (int i = 0; i < m_Options[row].size(); i++) {
            const Option& option = m_Options[row][i];
            if ((row == RowResolution && option.a == current.width && option.b == current.height) ||
                    (row == RowFrameRate && option.a == current.fps) ||
                    (row == RowVideoCodec && option.a == currentCodec)) {
                m_OptionIndex[row] = i;
                break;
            }
        }
        m_InitialIndex[row] = m_OptionIndex[row];
    }

    m_Open = true;
    m_OverlayManager.setOverlayState(Overlay::OverlayStreamMenu, true);
    render();
}

void StreamMenu::close()
{
    m_Open = false;
    m_DraggingRow = -1;
    m_DraggingVolume = false;

    if (m_PillVisible) {
        // Back to the floating button
        m_PillHover = false;
        m_PillPressed = false;
        renderPill();
    }
    else {
        m_OverlayManager.setOverlayState(Overlay::OverlayStreamMenu, false);
    }
}

void StreamMenu::showPill(SDL_Window* window)
{
    QSettings settings;
    m_PillAnchor = QPointF(qBound(0.0, settings.value(SER_PILLX, 0.5).toDouble(), 1.0),
                           qBound(0.0, settings.value(SER_PILLY, 0.0).toDouble(), 1.0));

    m_Window = window;
    m_PillVisible = true;
    if (!m_Open) {
        m_OverlayManager.setOverlayState(Overlay::OverlayStreamMenu, true);
        renderPill();
    }
}

double StreamMenu::pillScale() const
{
    int width, height;
    getDrawableSize(m_Window, &width, &height);
    return qBound(0.8, SDL_min(height / 1000.0, width / 1600.0), 3.0);
}

QRect StreamMenu::pillRect() const
{
    int width, height;
    getDrawableSize(m_Window, &width, &height);

    const double s = pillScale();
    const int size = qRound(40 * s);
    const int margin = qRound(EDGE_MARGIN * s);

    // The anchor is the center, kept fully inside the window
    int x = qRound(m_PillAnchor.x() * width) - size / 2;
    int y = qRound(m_PillAnchor.y() * height) - size / 2;
    x = qBound(margin, x, qMax(margin, width - size - margin));
    y = qBound(margin, y, qMax(margin, height - size - margin));
    return QRect(x, y, size, size);
}

void StreamMenu::movePill(const QPoint& center)
{
    int width, height;
    getDrawableSize(m_Window, &width, &height);
    if (width <= 0 || height <= 0) {
        return;
    }

    m_PillAnchor = QPointF(qBound(0.0, (double)center.x() / width, 1.0),
                           qBound(0.0, (double)center.y() / height, 1.0));
}

void StreamMenu::renderPill()
{
    if (m_Window == nullptr) {
        return;
    }

    const double s = pillScale();
    const QRect rect = pillRect();
    const bool active = m_PillHover || m_PillPressed;

    // A label names the button while the pointer is on it
#ifdef Q_OS_DARWIN
    const QString label = tr("Menu HomeStream  ·  ⌥⌘O");
#else
    const QString label = tr("Menu HomeStream  ·  Ctrl+Alt+Maj+O");
#endif
    const QFont labelFont = menuFont(12.5 * s, true);
    const int labelGap = qRound(8 * s);
    const int labelInset = qRound(12 * s);
    const int labelWidth = active ? qCeil(QFontMetricsF(labelFont).horizontalAdvance(label)) + 2 * labelInset : 0;

    QImage image(QSize(rect.width() + (active ? labelGap + labelWidth : 0), rect.height()), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);

    if (active) {
        const QRectF labelRect(rect.width() + labelGap + 0.5, qRound(6 * s) + 0.5, labelWidth - 1, rect.height() - 2 * qRound(6 * s) - 1);
        painter.setPen(QPen(k_BorderColor, 1));
        painter.setBrush(k_PanelColor);
        painter.drawRoundedRect(labelRect, 8 * s, 8 * s);
        painter.setFont(labelFont);
        painter.setPen(k_TextColor);
        painter.drawText(labelRect, Qt::AlignCenter, label);
    }

    // Barely there until the pointer comes close
    QColor fill = k_PanelColor;
    fill.setAlpha(active ? 0xF0 : 0x70);
    QColor border = k_BorderColor;
    border.setAlpha(active ? 0x60 : 0x24);
    painter.setPen(QPen(border, 1));
    painter.setBrush(fill);
    const double radius = 11 * s;
    painter.drawRoundedRect(QRectF(0.5, 0.5, rect.width() - 1, rect.height() - 1), radius, radius);

    QColor iconColor = k_TextColor;
    iconColor.setAlpha(active ? 0xFF : 0x90);
    const int iconSize = qRound(22 * s);
    drawIcon(painter, ":/res/tune.svg",
             QRect((rect.width() - iconSize) / 2, (rect.height() - iconSize) / 2, iconSize, iconSize), iconColor);
    painter.end();

    publish(image, rect.topLeft());
}

bool StreamMenu::handlePillEvent(const SDL_Event& event, Action& action)
{
    action = Action::None;

    if (m_Open || !m_PillVisible || m_Window == nullptr) {
        return false;
    }

    switch (event.type) {
    case SDL_MOUSEMOTION:
    {
        QPoint pos = windowToDrawable(event.motion.x, event.motion.y);

        if (m_PillPressed) {
            // A press only becomes a drag after some movement, so clicks stay clicks
            if (!m_PillDragged && (pos - m_PillPressPos).manhattanLength() > qRound(6 * pillScale())) {
                m_PillDragged = true;
            }
            if (m_PillDragged) {
                movePill(pos);
                renderPill();
            }
            return true;
        }

        // The pointer is locked to the stream in relative mode and can't reach the button
        bool hover = !SDL_GetRelativeMouseMode() && pillRect().contains(pos);
        if (hover != m_PillHover) {
            m_PillHover = hover;
            renderPill();
        }
        return hover;
    }

    case SDL_MOUSEBUTTONDOWN:
    {
        if (event.button.button != SDL_BUTTON_LEFT || SDL_GetRelativeMouseMode()) {
            return false;
        }

        QPoint pos = windowToDrawable(event.button.x, event.button.y);
        if (!pillRect().contains(pos)) {
            return false;
        }

        m_PillPressed = true;
        m_PillDragged = false;
        m_PillPressPos = pos;
        renderPill();
        return true;
    }

    case SDL_MOUSEBUTTONUP:
        if (!m_PillPressed || event.button.button != SDL_BUTTON_LEFT) {
            return false;
        }

        m_PillPressed = false;
        if (m_PillDragged) {
            m_PillDragged = false;

            QSettings settings;
            settings.setValue(SER_PILLX, m_PillAnchor.x());
            settings.setValue(SER_PILLY, m_PillAnchor.y());
            renderPill();
        }
        else {
            action = Action::Open;
        }
        return true;
    }

    return false;
}

bool StreamMenu::isOpen() const
{
    return m_Open;
}

void StreamMenu::refresh()
{
    if (m_Open) {
        render();
    }
    else if (m_PillVisible) {
        renderPill();
    }
}

void StreamMenu::setLiveStats(const LiveStats& stats)
{
    m_LiveStats = stats;
    render();
}

bool StreamMenu::isMenuShortcut(const SDL_Keysym& keysym)
{
    if (keysym.sym != SDLK_o && keysym.scancode != SDL_SCANCODE_O) {
        return false;
    }

    if ((keysym.mod & KMOD_CTRL) && (keysym.mod & KMOD_ALT) && (keysym.mod & KMOD_SHIFT)) {
        return true;
    }

#ifdef Q_OS_DARWIN
    if ((keysym.mod & KMOD_GUI) && (keysym.mod & KMOD_ALT) && !(keysym.mod & (KMOD_CTRL | KMOD_SHIFT))) {
        return true;
    }
#endif

    return false;
}

void StreamMenu::setSavedSettings(const StreamSettings& saved)
{
    m_SavedSettings = saved;
    m_SavedSettings.videoCodecConfig = normalizeCodec(saved.videoCodecConfig);
    m_JustSaved = true;
    refresh();
}

StreamMenu::StreamSettings StreamMenu::getSelectedSettings() const
{
    StreamSettings settings;
    const Option& resolution = m_Options[RowResolution][m_OptionIndex[RowResolution]];
    settings.width = resolution.a;
    settings.height = resolution.b;
    settings.fps = m_Options[RowFrameRate][m_OptionIndex[RowFrameRate]].a;
    settings.videoCodecConfig = (StreamingPreferences::VideoCodecConfig)m_Options[RowVideoCodec][m_OptionIndex[RowVideoCodec]].a;
    return settings;
}

int StreamMenu::getVolume() const
{
    return m_VolumeOptions.isEmpty() ? 100 : m_VolumeOptions[m_VolumeIndex].a;
}

bool StreamMenu::hasSettingsChanges() const
{
    for (int row = 0; row <= RowVideoCodec; row++) {
        if (m_OptionIndex[row] != m_InitialIndex[row]) {
            return true;
        }
    }
    return false;
}

unsigned StreamMenu::getChangedRows() const
{
    unsigned rows = m_AppliedRows;
    for (int row = 0; row <= RowVideoCodec; row++) {
        if (m_OptionIndex[row] != m_InitialIndex[row]) {
            rows |= rowMask(row);
        }
    }
    return rows;
}

bool StreamMenu::canSaveSettings() const
{
    // Only changed rows are saved, so unchanged rows can't enable Save
    unsigned changedRows = getChangedRows();
    StreamSettings selected = getSelectedSettings();

    if ((changedRows & RowMaskResolution) &&
            (selected.width != m_SavedSettings.width || selected.height != m_SavedSettings.height)) {
        return true;
    }
    if ((changedRows & RowMaskFrameRate) && selected.fps != m_SavedSettings.fps) {
        return true;
    }
    if ((changedRows & RowMaskVideoCodec) && selected.videoCodecConfig != m_SavedSettings.videoCodecConfig) {
        return true;
    }
    return false;
}

StreamMenu::Action StreamMenu::adjustVolume(int delta)
{
    return setVolumeIndex(m_VolumeIndex + delta);
}

StreamMenu::Action StreamMenu::setVolumeIndex(int index)
{
    index = qBound(0, index, (int)m_VolumeOptions.size() - 1);
    if (index == m_VolumeIndex) {
        return Action::None;
    }

    // The volume changes right away, the Session redraws the menu
    m_VolumeIndex = index;
    return Action::SetVolume;
}

QPoint StreamMenu::windowToDrawable(int x, int y) const
{
    int windowWidth, windowHeight, drawableWidth, drawableHeight;
    SDL_GetWindowSize(m_Window, &windowWidth, &windowHeight);
    getDrawableSize(m_Window, &drawableWidth, &drawableHeight);

    // Mouse coordinates are in window points but the overlay is in pixels
    if (windowWidth > 0 && windowHeight > 0) {
        x = x * drawableWidth / windowWidth;
        y = y * drawableHeight / windowHeight;
    }

    return QPoint(x, y);
}

QPoint StreamMenu::windowToSurface(int x, int y) const
{
    return windowToDrawable(x, y) - m_Origin;
}

// Base size of the menu window, before scaling
#define MENU_WIDTH 1180
#define MENU_HEIGHT 780

static const char* const k_ProfileNames[] = { "silent", "balanced", "performance" };

int StreamMenu::getRequestedFpsLimit() const
{
    return m_RequestedFpsLimit;
}

QString StreamMenu::getRequestedProfile() const
{
    return m_RequestedProfile;
}

double StreamMenu::scale() const
{
    int width, height;
    getDrawableSize(m_Window, &width, &height);
    double s = qBound(0.6, SDL_min(height / 900.0, width / 1500.0), 3.0);

    // Shrink the window in small stream windows, so it always fits
    double fit = SDL_min((double)(width - 2 * MENU_FIT_MARGIN) / MENU_WIDTH,
                         (double)(height - 2 * MENU_FIT_MARGIN) / MENU_HEIGHT);
    return qMax(MENU_MIN_SCALE, SDL_min(s, fit));
}

void StreamMenu::addElement(int id, const QRect& rect)
{
    m_Elements.append({ id, rect });
}

int StreamMenu::elementAt(const QPoint& pos) const
{
    for (int i = m_Elements.size() - 1; i >= 0; i--) {
        if (m_Elements[i].rect.contains(pos)) {
            return m_Elements[i].id;
        }
    }
    return IdNone;
}

void StreamMenu::moveFocus(int delta)
{
    if (m_Elements.isEmpty()) {
        return;
    }

    int index = -1;
    for (int i = 0; i < m_Elements.size(); i++) {
        if (m_Elements[i].id == m_Focus) {
            index = i;
            break;
        }
    }

    if (index < 0) {
        index = delta > 0 ? 0 : m_Elements.size() - 1;
    }
    else {
        index = (index + delta + m_Elements.size()) % m_Elements.size();
    }

    m_Focus = m_Elements[index].id;
    m_ArmedId = IdNone;
}

StreamMenu::Action StreamMenu::activate(int id)
{
    // Destructive buttons act on their second press
    if (id == IdForceQuit || id == IdSleepHost || id == IdRepairInput) {
        if (m_ArmedId != id) {
            m_ArmedId = id;
            return Action::None;
        }
        m_ArmedId = IdNone;
    }
    else {
        m_ArmedId = IdNone;
    }

    switch (id) {
    case IdClose:
        return Action::Close;
    case IdFullscreen:
        return Action::ToggleFullscreen;
    case IdReleaseMouse:
    case IdReleaseMouseRow:
        return Action::ReleaseMouse;
    case IdDisconnect:
        return Action::QuitStream;
    case IdApply:
        return hasSettingsChanges() ? Action::ApplySettings : Action::None;
    case IdSave:
        return canSaveSettings() ? Action::SaveSettings : Action::None;
    case IdMouseGame:
        return m_LiveStats.absoluteMouseMode ? Action::ToggleMouseMode : Action::None;
    case IdMouseDesktop:
        return m_LiveStats.absoluteMouseMode ? Action::None : Action::ToggleMouseMode;
    case IdSystemKeys:
        return Action::ToggleSystemKeys;
    case IdForceQuit:
        return Action::ForceQuitApp;
    case IdSleepHost:
        return m_LiveStats.pcAvailable ? Action::SleepHost : Action::None;
    case IdRepairInput:
        return m_LiveStats.pcAvailable ? Action::RepairInput : Action::None;
    case IdFpsLimitOff:
    case IdFpsLimit60:
        if (!m_LiveStats.pcAvailable) {
            return Action::None;
        }
        m_RequestedFpsLimit = id == IdFpsLimit60 ? 60 : 0;
        return Action::SetFpsLimit;
    default:
        break;
    }

    if (id >= IdNav && id < IdNav + PageMax) {
        m_Page = id - IdNav;
        return Action::None;
    }

    if (id >= IdProfile && id < IdProfile + (int)SDL_arraysize(k_ProfileNames)) {
        if (!m_LiveStats.pcAvailable) {
            return Action::None;
        }
        m_RequestedProfile = k_ProfileNames[id - IdProfile];
        return Action::SetGpuProfile;
    }

    if (id >= IdOption) {
        int row = (id - IdOption) / 20;
        int index = (id - IdOption) % 20;
        if (row <= RowVideoCodec && index < m_Options[row].size()) {
            m_OptionIndex[row] = index;
        }
    }

    return Action::None;
}

bool StreamMenu::handleEvent(const SDL_Event& event, Action& action)
{
    action = Action::None;

    if (!m_Open) {
        return false;
    }

    switch (event.type) {
    case SDL_KEYDOWN:
    {
        const SDL_Keysym& keysym = event.key.keysym;
        const bool comboModifiers = (keysym.mod & KMOD_CTRL) && (keysym.mod & KMOD_ALT) && (keysym.mod & KMOD_SHIFT);
        if (isMenuShortcut(keysym)) {
            // The shortcut that opened the menu closes it again, but holding
            // it must not close the menu it just opened
            if (!event.key.repeat) {
                action = Action::Close;
            }
            return true;
        }
        else if (comboModifiers && !isModifierKey(keysym.sym)) {
            // Let the input handler perform its other key combos while the menu is open
            return false;
        }

        switch (keysym.sym) {
        case SDLK_TAB:
            moveFocus((keysym.mod & KMOD_SHIFT) ? -1 : 1);
            break;
        case SDLK_DOWN:
            moveFocus(1);
            break;
        case SDLK_UP:
            moveFocus(-1);
            break;
        case SDLK_RIGHT:
            if (m_Focus == IdVolume) {
                action = adjustVolume(1);
            }
            else {
                moveFocus(1);
            }
            break;
        case SDLK_LEFT:
            if (m_Focus == IdVolume) {
                action = adjustVolume(-1);
            }
            else {
                moveFocus(-1);
            }
            break;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
        case SDLK_SPACE:
            if (!event.key.repeat && m_Focus != IdNone) {
                action = activate(m_Focus);
            }
            break;
        case SDLK_ESCAPE:
            if (!event.key.repeat) {
                action = Action::Close;
            }
            break;
        default:
            break;
        }

        if (action == Action::None) {
            render();
        }
        return true;
    }

    case SDL_KEYUP:
        // The input handler only forwards releases of keys it saw pressed. Keys were
        // raised when the menu opened, so releases of menu keys are dropped there, while
        // keys passed through above (Ctrl+Alt+Shift combos) are released on the host.
        return false;

    case SDL_TEXTINPUT:
    case SDL_TEXTEDITING:
        // Keys were raised on the host when the menu opened
        return true;

    case SDL_MOUSEMOTION:
    {
        QPoint pos = windowToSurface(event.motion.x, event.motion.y);

        if (m_DraggingVolume) {
            action = setVolumeIndex(trackIndexAt(m_Layout.volumeTrack, m_VolumeOptions.size(), pos.x()));
            return true;
        }

        int hovered = elementAt(pos);
        if (hovered != IdNone && hovered != m_Focus) {
            m_Focus = hovered;
            m_ArmedId = IdNone;
            render();
        }
        return true;
    }

    case SDL_MOUSEBUTTONDOWN:
    {
        if (event.button.button != SDL_BUTTON_LEFT) {
            return true;
        }

        QPoint pos = windowToSurface(event.button.x, event.button.y);

        // Clicking outside of the menu closes it
        if (!QRect(QPoint(0, 0), m_Layout.size).contains(pos)) {
            action = Action::Close;
            return true;
        }

        int id = elementAt(pos);
        if (id == IdNone) {
            return true;
        }

        m_Focus = id;
        if (id == IdVolume) {
            m_DraggingVolume = true;
            action = setVolumeIndex(trackIndexAt(m_Layout.volumeTrack, m_VolumeOptions.size(), pos.x()));
        }
        else {
            action = activate(id);
        }

        if (action == Action::None) {
            render();
        }
        return true;
    }

    case SDL_MOUSEBUTTONUP:
        m_DraggingVolume = false;
        return true;

    case SDL_MOUSEWHEEL:
        return true;

    case SDL_CONTROLLERBUTTONDOWN:
        // B, or A with swapped face buttons, closes the menu
        if (event.cbutton.button == (m_SwapFaceButtons ? SDL_CONTROLLER_BUTTON_A : SDL_CONTROLLER_BUTTON_B)) {
            action = Action::Close;
        }
        return true;

    case SDL_CONTROLLERBUTTONUP:
    case SDL_CONTROLLERAXISMOTION:
        // Gamepads don't reach the host while the menu is open
        return true;
    }

    return false;
}

int StreamMenu::trackIndexAt(const QRect& track, int count, int x)
{
    if (count <= 1 || track.width() <= 0) {
        return 0;
    }

    double position = (double)(x - track.left()) / track.width();
    return qBound(0, qRound(position * (count - 1)), count - 1);
}

QString StreamMenu::statusText() const
{
    QString codec;
    if (m_LiveStats.videoFormat & VIDEO_FORMAT_MASK_AV1) {
        codec = tr("AV1");
    }
    else if (m_LiveStats.videoFormat & VIDEO_FORMAT_MASK_H265) {
        codec = tr("HEVC");
    }
    else if (m_LiveStats.videoFormat & VIDEO_FORMAT_MASK_H264) {
        codec = tr("H.264");
    }
    if (!codec.isEmpty() && (m_LiveStats.videoFormat & VIDEO_FORMAT_MASK_10BIT)) {
        codec = tr("%1 10 bits").arg(codec);
    }

    QStringList parts;
    parts.append(tr("Connecté"));
    parts.append(tr("%1×%2").arg(m_LiveStats.width).arg(m_LiveStats.height));
    if (!codec.isEmpty()) {
        parts.append(codec);
    }
    parts.append(tr("%1 Mbit/s max").arg(m_LiveStats.configuredBitrateKbps / 1000.0, 0, 'f', 0));
    return parts.join(QStringLiteral("  ·  "));
}

void StreamMenu::render()
{
    if (!m_Open || m_Window == nullptr) {
        return;
    }

    const double s = scale();
    auto px = [s](double value) { return qRound(value * s); };

    m_Layout = {};
    m_Layout.size = QSize(px(MENU_WIDTH), px(MENU_HEIGHT));
    m_Elements.clear();

    QImage image(m_Layout.size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);

    const int width = m_Layout.size.width();
    const int height = m_Layout.size.height();
    const int headerHeight = px(68);
    const int navWidth = px(200);
    const int statsWidth = px(308);
    const int pad = px(24);
    const double controlRadius = 8 * s;

    // Window
    painter.setPen(QPen(k_BorderColor, 1));
    painter.setBrush(k_PanelColor);
    painter.drawRoundedRect(QRectF(0.5, 0.5, width - 1, height - 1), 16 * s, 16 * s);

    // A button with an optional icon. Returns nothing, registers itself for clicks.
    auto button = [&](int id, const char* icon, const QString& label, const QRect& rect, bool on, bool danger, bool enabled) {
        const bool focused = m_Focus == id && enabled;
        QColor fill = focused ? k_SelectedColor : k_TileColor;
        QColor text = enabled ? (focused ? k_TextColor : k_SecondaryTextColor) : k_DisabledTextColor;
        QPen outline = Qt::NoPen;
        if (danger && m_ArmedId == id) {
            fill = k_DangerColor;
            text = k_TextColor;
        }
        else if (danger) {
            text = k_DangerTextColor;
        }
        else if (on) {
            fill = focused ? k_AccentFillSelectedColor : k_AccentFillColor;
            text = k_AccentTextColor;
            outline = QPen(k_AccentBorderColor, 1);
        }

        painter.setPen(outline);
        painter.setBrush(fill);
        painter.drawRoundedRect(QRectF(rect).adjusted(0.5, 0.5, -0.5, -0.5), controlRadius, controlRadius);

        painter.setFont(menuFont(13 * s, focused));
        painter.setPen(text);
        if (icon != nullptr) {
            const int iconSize = px(18);
            const int inset = px(12);
            QRect iconRect(rect.left() + inset, rect.center().y() - iconSize / 2 + 1, iconSize, iconSize);
            drawIcon(painter, icon, iconRect, text);
            drawFittedText(painter, QRect(iconRect.right() + px(8), rect.top(), rect.right() - inset - iconRect.right() - px(8), rect.height()),
                           Qt::AlignLeft | Qt::AlignVCenter, label);
        }
        else {
            drawFittedText(painter, rect.adjusted(px(8), 0, -px(8), 0), Qt::AlignCenter, label);
        }

        if (enabled) {
            addElement(id, rect);
        }
    };

    auto buttonWidth = [&](const QString& label, bool hasIcon) {
        QFontMetricsF metrics(menuFont(13 * s, true));
        return px(24) + (hasIcon ? px(26) : 0) + qCeil(metrics.horizontalAdvance(label));
    };

    // Header
    painter.setFont(menuFont(18 * s, true));
    painter.setPen(k_TextColor);
    painter.drawText(QRect(pad, 0, px(150), headerHeight), Qt::AlignLeft | Qt::AlignVCenter, tr("HomeStream"));
    painter.setFont(menuFont(12.5 * s));
    painter.setPen(k_SecondaryTextColor);

    {
        const QString fullscreenLabel = m_LiveStats.fullScreen ? tr("Plein écran") : tr("Fenêtré");
        const int buttonHeight = px(36);
        const int top = (headerHeight - buttonHeight) / 2;
        const int gap = px(8);
        const int closeWidth = buttonWidth(tr("Fermer"), false);
        const int disconnectWidth = buttonWidth(tr("Déconnecter"), true);
        const int releaseWidth = buttonWidth(tr("Libérer la souris"), true);
        const int fullscreenWidth = buttonWidth(fullscreenLabel, true);

        int x = width - pad - closeWidth - gap - disconnectWidth - gap - releaseWidth - gap - fullscreenWidth;
        drawFittedText(painter, QRect(pad + px(130), 0, x - pad - px(146), headerHeight),
                       Qt::AlignLeft | Qt::AlignVCenter, statusText());

        button(IdFullscreen, ":/res/fullscreen.svg", fullscreenLabel, QRect(x, top, fullscreenWidth, buttonHeight),
               m_LiveStats.fullScreen, false, true);
        x += fullscreenWidth + gap;
        button(IdReleaseMouse, ":/res/mouse.svg", tr("Libérer la souris"), QRect(x, top, releaseWidth, buttonHeight), false, false, true);
        x += releaseWidth + gap;
        button(IdDisconnect, ":/res/logout.svg", tr("Déconnecter"), QRect(x, top, disconnectWidth, buttonHeight), false, true, true);
        x += disconnectWidth + gap;
        button(IdClose, nullptr, tr("Fermer"), QRect(x, top, closeWidth, buttonHeight), false, false, true);
    }

    painter.setPen(QPen(k_BorderColor, 1));
    painter.drawLine(1, headerHeight, width - 2, headerHeight);
    painter.drawLine(navWidth, headerHeight, navWidth, height - 2);
    painter.drawLine(width - statsWidth, headerHeight, width - statsWidth, height - 2);

    // Navigation
    {
        static const char* const k_NavIcons[PageMax] = {
            ":/res/desktop_windows-48px.svg",
            ":/res/keyboard.svg",
            ":/res/thermostat.svg",
        };
        const QString navLabels[PageMax] = {
            tr("Stream"),
            tr("Contrôles"),
            tr("PC distant"),
        };

        int y = headerHeight + px(18);
        for (int page = 0; page < PageMax; page++) {
            const QRect rect(px(12), y, navWidth - px(24), px(44));
            const bool selected = page == m_Page;
            const bool focused = m_Focus == IdNav + page;

            if (selected || focused) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(selected ? k_AccentFillColor : k_TileColor);
                painter.drawRoundedRect(QRectF(rect), controlRadius, controlRadius);
            }

            const QColor color = selected ? k_TextColor : k_SecondaryTextColor;
            const int iconSize = px(20);
            QRect iconRect(rect.left() + px(12), rect.center().y() - iconSize / 2 + 1, iconSize, iconSize);
            drawIcon(painter, k_NavIcons[page], iconRect, color);
            painter.setFont(menuFont(14 * s, selected));
            painter.setPen(color);
            drawFittedText(painter, QRect(iconRect.right() + px(12), rect.top(), rect.right() - iconRect.right() - px(20), rect.height()),
                           Qt::AlignLeft | Qt::AlignVCenter, navLabels[page]);

            addElement(IdNav + page, rect);
            y += rect.height() + px(4);
        }

        painter.setFont(menuFont(11.5 * s));
        painter.setPen(k_DisabledTextColor);
        painter.drawText(QRect(px(24), height - px(44), navWidth - px(36), px(28)), Qt::AlignLeft | Qt::AlignVCenter,
#ifdef Q_OS_DARWIN
                         tr("⌥⌘O ou Échap pour fermer"));
#else
                         tr("Échap pour fermer"));
#endif
    }

    // Content
    const int contentLeft = navWidth + px(30);
    const int contentWidth = width - statsWidth - navWidth - px(60);
    int y = headerHeight + px(22);

    auto pageTitle = [&](const QString& text) {
        painter.setFont(menuFont(21 * s, true));
        painter.setPen(k_TextColor);
        painter.drawText(QRect(contentLeft, y, contentWidth, px(30)), Qt::AlignLeft | Qt::AlignVCenter, text);
        y += px(46);
    };

    auto sectionTitle = [&](const QString& text) {
        painter.setFont(menuFont(13 * s, true));
        painter.setPen(k_AccentTextColor);
        painter.drawText(QRect(contentLeft, y, contentWidth, px(20)), Qt::AlignLeft | Qt::AlignVCenter, text);
        y += px(28);
    };

    // A setting: its name and explanation on the left, room for a control on the right
    auto row = [&](const QString& label, const QString& description, int controlWidth) {
        const int rowHeight = description.isEmpty() ? px(52) : px(66);
        const int textWidth = contentWidth - controlWidth - px(20);

        painter.setFont(menuFont(14 * s, true));
        painter.setPen(k_TextColor);
        if (description.isEmpty()) {
            painter.drawText(QRect(contentLeft, y, textWidth, rowHeight), Qt::AlignLeft | Qt::AlignVCenter, label);
        }
        else {
            painter.drawText(QRect(contentLeft, y + px(6), textWidth, px(22)), Qt::AlignLeft | Qt::AlignVCenter, label);
            painter.setFont(menuFont(12 * s));
            painter.setPen(k_SecondaryTextColor);
            painter.drawText(QRect(contentLeft, y + px(28), textWidth, px(34)),
                             Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, description);
        }

        const int controlHeight = px(36);
        QRect control(contentLeft + contentWidth - controlWidth, y + (rowHeight - controlHeight) / 2, controlWidth, controlHeight);
        y += rowHeight + px(6);
        return control;
    };

    // One choice among a few, all visible
    auto segmented = [&](const QVector<int>& ids, const QStringList& labels, int selectedIndex, const QRect& rect) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(k_TileColor);
        painter.drawRoundedRect(QRectF(rect), controlRadius, controlRadius);

        const int count = ids.size();
        for (int i = 0; i < count; i++) {
            const int left = rect.left() + rect.width() * i / count;
            const int right = rect.left() + rect.width() * (i + 1) / count;
            const QRect option = QRect(left, rect.top(), right - left, rect.height()).adjusted(px(3), px(3), -px(3), -px(3));
            const bool selected = i == selectedIndex;
            const bool focused = m_Focus == ids[i];

            if (selected || focused) {
                painter.setPen(selected ? QPen(k_AccentBorderColor, 1) : QPen(Qt::NoPen));
                painter.setBrush(selected ? k_AccentFillSelectedColor : k_SelectedColor);
                painter.drawRoundedRect(QRectF(option).adjusted(0.5, 0.5, -0.5, -0.5), controlRadius - 2 * s, controlRadius - 2 * s);
            }

            painter.setFont(menuFont(12.5 * s, selected));
            painter.setPen(selected ? k_TextColor : k_SecondaryTextColor);
            drawFittedText(painter, option.adjusted(px(4), 0, -px(4), 0), Qt::AlignCenter, labels[i]);

            addElement(ids[i], option);
        }
    };

    auto toggle = [&](int id, bool on, const QRect& control) {
        const QRect rect(control.right() + 1 - px(46), control.center().y() - px(13), px(46), px(26));
        painter.setPen(m_Focus == id ? QPen(k_AccentBorderColor, 1) : QPen(Qt::NoPen));
        painter.setBrush(on ? k_TrackFillColor : k_TrackColor);
        painter.drawRoundedRect(QRectF(rect), rect.height() / 2.0, rect.height() / 2.0);

        const int knob = rect.height() - px(6);
        painter.setPen(Qt::NoPen);
        painter.setBrush(k_TextColor);
        painter.drawEllipse(QRect(on ? rect.right() + 1 - px(3) - knob : rect.left() + px(3), rect.top() + px(3), knob, knob));

        addElement(id, rect);
    };

    if (m_Page == PageStream) {
        pageTitle(tr("Stream"));
        sectionTitle(tr("Vidéo"));

        const QString rowNames[RowVideoCodec + 1] = {
            tr("Résolution"),
            tr("Images par seconde"),
            tr("Codec vidéo"),
        };
        for (int r = 0; r <= RowVideoCodec; r++) {
            QVector<int> ids;
            QStringList labels;
            for (int i = 0; i < m_Options[r].size(); i++) {
                ids.append(IdOption + r * 20 + i);
                labels.append(m_Options[r][i].label);
            }
            segmented(ids, labels, m_OptionIndex[r], row(rowNames[r], QString(), px(400)));
        }

        {
            const QRect control = row(tr("Appliquer les changements"),
                                      tr("Le stream se reconnecte avec les nouveaux réglages."), px(260));
            const int half = (control.width() - px(8)) / 2;
            button(IdApply, nullptr, tr("Appliquer"), QRect(control.left(), control.top(), half, control.height()),
                   hasSettingsChanges(), false, hasSettingsChanges());
            button(IdSave, nullptr, (m_JustSaved && !canSaveSettings()) ? tr("Enregistré") : tr("Enregistrer"),
                   QRect(control.right() + 1 - half, control.top(), half, control.height()), false, false, canSaveSettings());
        }

        y += px(10);
        sectionTitle(tr("Audio"));
        {
            const QRect control = row(tr("Volume sur ce Mac"), QString(), px(400));
            const QRect track(control.left() + px(8), control.center().y() - px(2), control.width() - px(72), px(4));
            m_Layout.volumeTrack = track;

            const double position = m_VolumeOptions.size() > 1 ? (double)m_VolumeIndex / (m_VolumeOptions.size() - 1) : 0;
            painter.setPen(Qt::NoPen);
            painter.setBrush(k_TrackColor);
            painter.drawRoundedRect(QRectF(track), track.height() / 2.0, track.height() / 2.0);
            painter.setBrush(k_TrackFillColor);
            painter.drawRoundedRect(QRectF(track.left(), track.top(), track.width() * position, track.height()),
                                    track.height() / 2.0, track.height() / 2.0);

            const int knob = px(m_Focus == IdVolume ? 18 : 14);
            painter.setBrush(k_TextColor);
            painter.drawEllipse(QPointF(track.left() + track.width() * position, track.center().y() + 0.5), knob / 2.0, knob / 2.0);

            painter.setFont(menuFont(13 * s, true));
            painter.setPen(k_TextColor);
            painter.drawText(QRect(track.right() + px(12), control.top(), px(52), control.height()),
                             Qt::AlignRight | Qt::AlignVCenter, tr("%1 %").arg(getVolume()));

            addElement(IdVolume, QRect(track.left() - px(8), control.top(), track.width() + px(16), control.height()));
        }
    }
    else if (m_Page == PageControls) {
        pageTitle(tr("Contrôles"));
        sectionTitle(tr("Souris"));

        segmented({ IdMouseGame, IdMouseDesktop }, { tr("Jeu"), tr("Bureau") }, m_LiveStats.absoluteMouseMode ? 1 : 0,
                  row(tr("Mode souris"),
                      m_LiveStats.absoluteMouseMode ?
                          tr("Bureau : le curseur reste libre et le bouton flottant est toujours cliquable.") :
                          tr("Jeu : le curseur est verrouillé pour la caméra. Ce menu se rouvre au clavier."),
                      px(220)));

        button(IdReleaseMouseRow, nullptr, tr("Libérer"),
               row(tr("Revenir sur le Mac"), tr("Rend la souris à macOS sans couper le stream."), px(130)),
               false, false, true);

        y += px(10);
        sectionTitle(tr("Clavier"));
        toggle(IdSystemKeys, m_LiveStats.systemKeysCaptured,
               row(tr("Raccourcis système vers Windows"),
                   tr("Envoie ⌘Tab et les autres raccourcis système au PC plutôt qu'au Mac."), px(60)));
    }
    else {
        pageTitle(tr("PC distant"));

        if (!m_LiveStats.pcAvailable) {
            painter.setFont(menuFont(13 * s));
            painter.setPen(k_SecondaryTextColor);
            painter.drawText(QRect(contentLeft, y, contentWidth, px(60)), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                             tr("Le PC n'est pas configuré pour être interrogé depuis HomeStream."));
            y += px(70);
        }
        else {
            sectionTitle(tr("Carte graphique"));

            const int gap = px(10);
            const int cardWidth = (contentWidth - 2 * gap) / 3;
            const int cardHeight = px(116);
            drawGraph(painter, s, QRect(contentLeft, y, cardWidth, cardHeight), tr("Température"),
                      m_LiveStats.pcValid ? tr("%1 °C").arg(m_LiveStats.gpuTemperatureC) : tr("—"),
                      m_LiveStats.gpuTemperatureHistory, QColor(0xFB, 0x92, 0x3C), 90);
            drawGraph(painter, s, QRect(contentLeft + cardWidth + gap, y, cardWidth, cardHeight), tr("Consommation"),
                      m_LiveStats.pcValid ? tr("%1 W").arg(qRound(m_LiveStats.gpuPowerW)) : tr("—"),
                      m_LiveStats.gpuPowerHistory, QColor(0xA7, 0x8B, 0xFA), 200);
            drawGraph(painter, s, QRect(contentLeft + 2 * (cardWidth + gap), y, cardWidth, cardHeight), tr("Ventilateurs"),
                      m_LiveStats.pcValid ? tr("%1 %").arg(m_LiveStats.gpuFanPercent) : tr("—"),
                      QVector<float>(), QColor(0x5B, 0xA8, 0xF5), 100);
            y += cardHeight + px(22);

            sectionTitle(tr("Bruit"));
            int selectedProfile = -1;
            for (int i = 0; i < (int)SDL_arraysize(k_ProfileNames); i++) {
                if (m_LiveStats.pcProfile == k_ProfileNames[i]) {
                    selectedProfile = i;
                }
            }
            segmented({ IdProfile, IdProfile + 1, IdProfile + 2 },
                      { tr("Silencieux"), tr("Équilibré"), tr("Performance") }, selectedProfile,
                      row(tr("Profil"), tr("Limite la puissance de la carte graphique pour calmer ses ventilateurs."), px(340)));
            segmented({ IdFpsLimitOff, IdFpsLimit60 }, { tr("Aucune"), tr("60 FPS") },
                      m_LiveStats.pcValid ? (m_LiveStats.hostFpsLimit == 60 ? 1 : (m_LiveStats.hostFpsLimit == 0 ? 0 : -1)) : -1,
                      row(tr("Limite d'images"), tr("Au-delà de 60 images par seconde, la carte chauffe pour rien."), px(220)));
            y += px(6);

            sectionTitle(tr("Dépannage"));
            button(IdRepairInput, nullptr, m_ArmedId == IdRepairInput ? tr("Confirmer") : tr("Réparer"),
                   row(tr("Clavier et souris inactifs"), tr("Relance les services d'entrée du PC. Le stream se coupe un instant."), px(150)),
                   false, true, true);
            y += px(6);
        }

        sectionTitle(tr("Session"));
        if (m_LiveStats.pcAvailable) {
            button(IdSleepHost, nullptr, m_ArmedId == IdSleepHost ? tr("Confirmer") : tr("Mettre en veille"),
                   row(tr("Mettre le PC en veille"), tr("Le stream se termine. Le PC se réveille depuis HomeStream."), px(150)),
                   false, true, true);
        }
        button(IdForceQuit, nullptr, m_ArmedId == IdForceQuit ? tr("Confirmer") : tr("Fermer l'app"),
               row(tr("Fermer l'app sur le PC"), tr("Quitte l'application streamée, puis déconnecte."), px(150)),
               false, true, true);
    }

    // Statistics
    {
        const int left = width - statsWidth + px(18);
        const int innerWidth = statsWidth - px(36);
        painter.setFont(menuFont(15 * s, true));
        painter.setPen(k_TextColor);
        painter.drawText(QRect(left, headerHeight + px(16), innerWidth, px(24)), Qt::AlignLeft | Qt::AlignVCenter, tr("Statistiques"));
        painter.setFont(menuFont(11.5 * s));
        painter.setPen(k_DisabledTextColor);
        painter.drawText(QRect(left, headerHeight + px(16), innerWidth, px(24)), Qt::AlignRight | Qt::AlignVCenter, tr("Dernière minute"));

        const int top = headerHeight + px(52);
        const int gap = px(10);
        const int graphHeight = (height - top - px(18) - 3 * gap) / 4;
        drawGraph(painter, s, QRect(left, top, innerWidth, graphHeight), tr("Images par seconde"),
                  tr("%1 FPS").arg(qRound(m_LiveStats.renderedFps)), m_LiveStats.fpsHistory,
                  QColor(0x4A, 0xDE, 0x80), (float)m_LiveStats.fps);
        drawGraph(painter, s, QRect(left, top + graphHeight + gap, innerWidth, graphHeight), tr("Latence réseau"),
                  tr("%1 ms").arg(m_LiveStats.rttMs), m_LiveStats.rttHistory,
                  QColor(0xF5, 0xC5, 0x42), 20);
        drawGraph(painter, s, QRect(left, top + 2 * (graphHeight + gap), innerWidth, graphHeight), tr("Débit"),
                  tr("%1 Mbit/s").arg(m_LiveStats.videoMbps, 0, 'f', 1), m_LiveStats.mbpsHistory,
                  QColor(0x5B, 0xA8, 0xF5), 10);
        drawGraph(painter, s, QRect(left, top + 3 * (graphHeight + gap), innerWidth, graphHeight), tr("Images perdues"),
                  tr("%1 %").arg(m_LiveStats.lossPercent, 0, 'f', 1), m_LiveStats.lossHistory,
                  QColor(0xF8, 0x71, 0x71), 5);
    }

    painter.end();

    // Centered, like a dialog
    int drawableWidth, drawableHeight;
    getDrawableSize(m_Window, &drawableWidth, &drawableHeight);
    publish(image, QPoint((drawableWidth - width) / 2, (drawableHeight - height) / 2));
}

QString StreamMenu::profileName() const
{
    if (m_LiveStats.pcProfile == "silent") {
        return tr("Silencieux");
    }
    else if (m_LiveStats.pcProfile == "balanced") {
        return tr("Équilibré");
    }
    else if (m_LiveStats.pcProfile == "performance") {
        return tr("Performance");
    }
    return tr("—");
}

void StreamMenu::drawIcon(QPainter& painter, const QString& resource, const QRect& rect, const QColor& color)
{
    // The size is part of the key, but clearing on scale changes keeps the cache small
    if (m_IconCacheScale != scale()) {
        m_IconCache.clear();
        m_IconCacheScale = scale();
    }

    QString key = QString("%1|%2x%3|%4").arg(resource).arg(rect.width()).arg(rect.height()).arg(color.rgba());
    auto it = m_IconCache.constFind(key);
    if (it == m_IconCache.constEnd()) {
        QSvgRenderer renderer(resource);
        QImage icon(rect.size(), QImage::Format_ARGB32_Premultiplied);
        icon.fill(Qt::transparent);

        {
            QPainter iconPainter(&icon);
            iconPainter.setRenderHint(QPainter::Antialiasing);
            renderer.render(&iconPainter);

            // Tint the icon
            iconPainter.setCompositionMode(QPainter::CompositionMode_SourceIn);
            iconPainter.fillRect(icon.rect(), color);
        }

        it = m_IconCache.insert(key, icon);
    }

    painter.drawImage(rect.topLeft(), *it);
}

static QFont menuFont(double pixelSize, bool bold)
{
    QFont font = QGuiApplication::font();
    font.setPixelSize(qMax(1, qRound(pixelSize)));
    font.setBold(bold);
    return font;
}

// Draws a statistic as a card: its name, its current value and the last minute as an area chart.
// The vertical scale goes from zero to the highest sample, and at least to minimumTop.
void StreamMenu::drawGraph(QPainter& painter, double s, const QRect& rect, const QString& title, const QString& value,
                           const QVector<float>& samples, const QColor& color, float minimumTop)
{
    const double radius = 8 * s;
    painter.setPen(Qt::NoPen);
    painter.setBrush(k_TileColor);
    painter.drawRoundedRect(QRectF(rect), radius, radius);

    const int inset = qRound(10 * s);
    const QRect titleRect(rect.left() + inset, rect.top() + qRound(7 * s), rect.width() - 2 * inset, qRound(16 * s));
    painter.setFont(menuFont(11.5 * s));
    painter.setPen(k_SecondaryTextColor);
    drawFittedText(painter, titleRect, Qt::AlignLeft | Qt::AlignVCenter, title);

    const QRect valueRect(titleRect.left(), titleRect.bottom() + 1, titleRect.width(), qRound(22 * s));
    painter.setFont(menuFont(17 * s, true));
    painter.setPen(k_TextColor);
    drawFittedText(painter, valueRect, Qt::AlignLeft | Qt::AlignVCenter, value);

    const QRectF plot(rect.left() + inset, valueRect.bottom() + qRound(6 * s),
                      rect.width() - 2 * inset, rect.bottom() - qRound(8 * s) - (valueRect.bottom() + qRound(6 * s)));
    if (samples.size() < 2 || plot.height() < 4) {
        // A flat baseline until there is something to plot
        painter.setPen(QPen(k_TrackColor, 1));
        painter.drawLine(QPointF(plot.left(), plot.bottom()), QPointF(plot.right(), plot.bottom()));
        return;
    }

    float top = minimumTop;
    for (float sample : samples) {
        top = qMax(top, sample);
    }

    // The newest sample sits at the right edge, a full history spans the whole width
    const int capacity = 60;
    const double step = plot.width() / (capacity - 1);
    const double startX = plot.right() - (samples.size() - 1) * step;

    QPainterPath line;
    for (int i = 0; i < samples.size(); i++) {
        QPointF point(startX + i * step, plot.bottom() - qBound(0.0f, samples[i] / top, 1.0f) * plot.height());
        if (i == 0) {
            line.moveTo(point);
        }
        else {
            line.lineTo(point);
        }
    }

    QPainterPath area = line;
    area.lineTo(plot.right(), plot.bottom());
    area.lineTo(startX, plot.bottom());
    area.closeSubpath();

    QColor fill = color;
    fill.setAlpha(0x38);
    painter.setPen(Qt::NoPen);
    painter.setBrush(fill);
    painter.drawPath(area);

    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(color, qMax(1.0, 1.6 * s), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPath(line);

    // Scale of the chart, in its top right corner
    painter.setFont(menuFont(10 * s));
    painter.setPen(k_DisabledTextColor);
    painter.drawText(QRectF(plot.left(), titleRect.top(), plot.width(), titleRect.height()),
                     Qt::AlignRight | Qt::AlignVCenter, QString::number(qRound(top)));
}

void StreamMenu::publish(const QImage& image, const QPoint& origin)
{
    // Overlays use non-premultiplied ARGB8888 surfaces like SDL_ttf produces
    QImage converted = image.convertToFormat(QImage::Format_ARGB32);
    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, converted.width(), converted.height(),
                                                          32, SDL_PIXELFORMAT_ARGB8888);
    if (surface == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_CreateRGBSurfaceWithFormat() failed: %s",
                     SDL_GetError());
        return;
    }

    for (int y = 0; y < converted.height(); y++) {
        memcpy((Uint8*)surface->pixels + y * surface->pitch,
               converted.constScanLine(y),
               converted.width() * 4);
    }

    m_Origin = origin;
    m_OverlayManager.setOverlayOrigin(Overlay::OverlayStreamMenu, origin.x(), origin.y());
    m_OverlayManager.updateOverlaySurface(Overlay::OverlayStreamMenu, surface);
}

