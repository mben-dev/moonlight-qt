#pragma once

#include <QCoreApplication>
#include <QHash>
#include <QImage>
#include <QRect>
#include <QString>
#include <QVector>

#include "SDL_compat.h"
#include "settings/streamingpreferences.h"

class QPainter;

namespace Overlay {
class OverlayManager;
}

// In-stream quick menu (Ctrl+Alt+Shift+O or Select+L1+R1+Y) drawn as a
// pre-rendered overlay. It only manages its own state and drawing; the
// Session performs the selected action.
class StreamMenu
{
    Q_DECLARE_TR_FUNCTIONS(StreamMenu)

public:
    enum class Action
    {
        None,
        Close,
        QuitStream,
        ForceQuitApp,
        ApplySettings,
        SaveSettings,
        ToggleStatsOverlay,
        SetVolume,
        ToggleFullscreen,
        ReleaseMouse,
        ToggleSystemKeys,
        CycleGpuProfile,
        ToggleMouseMode,
        SetGpuProfile,
        SetFpsLimit,
        RepairInput,
        SleepHost,
        Open,
    };

    // Stream state shown in the header of the menu
    struct LiveStats
    {
        int width;
        int height;
        int fps;
        int videoFormat;
        int configuredBitrateKbps;
        double renderedFps;
        double videoMbps;
        int rttMs;
        double lossPercent;

        // One sample per second, oldest first
        QVector<float> fpsHistory;
        QVector<float> rttHistory;
        QVector<float> mbpsHistory;
        QVector<float> lossHistory;
        QVector<float> gpuTemperatureHistory;
        QVector<float> gpuPowerHistory;
        bool fullScreen;
        bool systemKeysCaptured;
        bool absoluteMouseMode;

        // State of the host PC, when it can be queried
        bool pcAvailable;
        bool pcValid;
        QString pcProfile;
        int gpuTemperatureC;
        double gpuPowerW;
        int gpuFanPercent;
        int hostFpsLimit;
    };

    struct StreamSettings
    {
        int width;
        int height;
        int fps;
        StreamingPreferences::VideoCodecConfig videoCodecConfig;

        bool operator==(const StreamSettings& other) const
        {
            return width == other.width && height == other.height &&
                   fps == other.fps && videoCodecConfig == other.videoCodecConfig;
        }
    };

    enum Page
    {
        PageStream,
        PageControls,
        PagePc,
        PageMax
    };

    // What a click or the keyboard focus can land on
    enum ElementId
    {
        IdNone = -1,
        IdFullscreen,
        IdReleaseMouse,
        IdDisconnect,
        IdClose,
        IdNav,                  // + Page
        IdApply = 20,
        IdSave,
        IdVolume,
        IdMouseGame,
        IdMouseDesktop,
        IdReleaseMouseRow,
        IdSystemKeys,
        IdForceQuit,
        IdFpsLimitOff,
        IdFpsLimit60,
        IdRepairInput,
        IdSleepHost,
        IdProfile = 40,         // + index of the profile
        IdOption = 100,         // + settings row * 20 + index of the option
    };

    struct Element
    {
        int id;
        QRect rect;
    };

    enum Graph
    {
        GraphFps,
        GraphPing,
        GraphBitrate,
        GraphLoss,
        GraphGpuTemperature,
        GraphGpuPower,
        GraphMax
    };

    enum SettingsRowMask : unsigned
    {
        RowMaskResolution = 1,
        RowMaskFrameRate = 2,
        RowMaskVideoCodec = 4,
    };

    explicit StreamMenu(Overlay::OverlayManager& overlayManager);

    // appliedRows are the rows already changed by an earlier Apply in this stream.
    // The Stats tile reads the live stats overlay state, so statsOverlayEnabled is unused.
    // volume is the current client playback volume in percent.
    void open(SDL_Window* window, const StreamSettings& current, const StreamSettings& saved,
              bool statsOverlayEnabled, bool fromGamepad, bool swapFaceButtons, unsigned appliedRows,
              int volume);
    void close();
    bool isOpen() const;

    // Shows the small floating button that opens the menu with a click.
    // It stays on screen while the menu is closed and can be dragged anywhere.
    void showPill(SDL_Window* window);

    // Handles hovering, dragging and clicking the floating button while the menu
    // is closed. Returns true if the event was consumed; a click sets Action::Open.
    bool handlePillEvent(const SDL_Event& event, Action& action);

    // Redraws the menu, for example after the window was resized
    void refresh();

    // Updates the header and redraws the menu if it is open
    void setLiveStats(const LiveStats& stats);

    // Returns true for the shortcut that toggles the menu: Ctrl+Alt+Shift+O,
    // or Option+Command+O on macOS
    static bool isMenuShortcut(const SDL_Keysym& keysym);

    // Called after the selected settings were saved without reconnecting
    void setSavedSettings(const StreamSettings& saved);

    // Returns true if the event was consumed by the menu. Any action the
    // user selected is returned in action.
    bool handleEvent(const SDL_Event& event, Action& action);

    StreamSettings getSelectedSettings() const;

    // Noise profile chosen in the menu (Action::SetGpuProfile)
    QString getRequestedProfile() const;

    // Host frame rate limit chosen in the menu, 0 for none (Action::SetFpsLimit)
    int getRequestedFpsLimit() const;

    // Volume in percent selected with the Volume tile (Action::SetVolume)
    int getVolume() const;

    // Returns true if the selected settings differ from the current stream
    bool hasSettingsChanges() const;

    // Rows whose selection differs from the current stream, combined with
    // the rows changed by an earlier Apply (SettingsRowMask values)
    unsigned getChangedRows() const;

private:
    enum MenuItem
    {
        ItemFullscreen,
        ItemSystemKeys,
        ItemMouseMode,
        ItemReleaseMouse,
        ItemGpuProfile,
        ItemStreamSettings,
        ItemVolume,
        ItemQuitStream,
        ItemForceQuitApp,
        ItemMax
    };

    enum SettingsRow
    {
        RowResolution,
        RowFrameRate,
        RowVideoCodec,
        RowApply,
        RowMax
    };

    enum Button
    {
        ButtonApply,
        ButtonSave,
        ButtonMax
    };

    enum Nav
    {
        NavLeft,
        NavRight,
        NavUp,
        NavDown,
        NavNext,
        NavPrev,
        NavAccept,
        NavBack,
    };

    struct Option
    {
        QString label;
        int a;
        int b;
    };

    struct Layout
    {
        QSize size;
        QRect header;
        QRect tiles[ItemMax];
        QRect graphs[GraphMax];
        QRect settingsPanel;
        QRect rows[RowMax];
        QRect tracks[RowVideoCodec + 1];
        QRect buttons[ButtonMax];
        QRect volumePanel;
        QRect volumeRow;
        QRect volumeTrack;
        QRect footer;
    };




    Action adjustVolume(int delta);
    Action setVolumeIndex(int index);
    bool canSaveSettings() const;



    QPoint windowToDrawable(int x, int y) const;
    QPoint windowToSurface(int x, int y) const;
    static int trackIndexAt(const QRect& track, int count, int x);

    double scale() const;

    void render();
    Action activate(int id);
    int elementAt(const QPoint& pos) const;
    void moveFocus(int delta);
    void addElement(int id, const QRect& rect);
    void renderPill();
    void publish(const QImage& image, const QPoint& origin);
    double pillScale() const;
    QRect pillRect() const;
    void movePill(const QPoint& center);



    void drawGraph(QPainter& painter, double s, const QRect& rect, const QString& title, const QString& value,
                   const QVector<float>& samples, const QColor& color, float minimumTop);
    void drawIcon(QPainter& painter, const QString& resource, const QRect& rect, const QColor& color);



    QString statusText() const;

    QString profileName() const;

    Overlay::OverlayManager& m_OverlayManager;
    SDL_Window* m_Window;
    bool m_Open;
    bool m_UsingGamepad;
    bool m_SwapFaceButtons;
    unsigned m_AppliedRows;

    int m_SelectedItem;
    bool m_ForceQuitArmed;
    bool m_SettingsOpen;
    int m_SettingsRow;
    int m_SelectedButton;
    StreamSettings m_SavedSettings;
    bool m_JustSaved;
    int m_DraggingRow;
    bool m_VolumeOpen;
    bool m_DraggingVolume;
    QVector<Option> m_VolumeOptions;
    int m_VolumeIndex;

    QVector<Option> m_Options[RowVideoCodec + 1];
    int m_OptionIndex[RowVideoCodec + 1];
    int m_InitialIndex[RowVideoCodec + 1];

    // Left stick direction last used for navigation, per axis
    int m_StickDirection[2];

    Layout m_Layout;

    int m_Page;
    int m_Focus;
    QVector<Element> m_Elements;
    QString m_RequestedProfile;
    int m_RequestedFpsLimit;

    // Button waiting for a second press to confirm, IdNone when there is none
    int m_ArmedId;

    // Top-left corner of the published surface in drawable pixels
    QPoint m_Origin;

    // Center of the floating button, as a fraction of the drawable size
    QPointF m_PillAnchor;
    bool m_PillVisible;
    bool m_PillHover;
    bool m_PillPressed;
    bool m_PillDragged;
    QPoint m_PillPressPos;
    LiveStats m_LiveStats;

    QHash<QString, QImage> m_IconCache;
    double m_IconCacheScale;
};
