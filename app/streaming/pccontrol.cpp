#include "pccontrol.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSettings>
#include <QStringList>

#define SER_PCSSHUSER "pcsshuser"
#define POLL_INTERVAL_MS 5000
#define HELPER_TIMEOUT_MS 15000

static const char* const k_Profiles[] = { "silent", "balanced", "performance" };

PcControl::PcControl()
    : m_Thread(nullptr),
      m_Lock(SDL_CreateMutex()),
      m_Wake(SDL_CreateCond()),
      m_Stop(false),
      m_Polling(false),
      m_Status()
{
}

PcControl::~PcControl()
{
    if (m_Thread != nullptr) {
        SDL_LockMutex(m_Lock);
        m_Stop = true;
        SDL_CondSignal(m_Wake);
        SDL_UnlockMutex(m_Lock);
        SDL_WaitThread(m_Thread, nullptr);
    }

    SDL_DestroyCond(m_Wake);
    SDL_DestroyMutex(m_Lock);
}

void PcControl::start(const QString& host)
{
    QString user = QSettings().value(SER_PCSSHUSER).toString();
    if (user.isEmpty() || host.isEmpty() || m_Thread != nullptr) {
        return;
    }

    m_Target = user + "@" + host;
    m_Thread = SDL_CreateThread(threadProc, "PcControl", this);
}

bool PcControl::isAvailable() const
{
    return m_Thread != nullptr;
}

void PcControl::setPolling(bool enabled)
{
    SDL_LockMutex(m_Lock);
    m_Polling = enabled;
    SDL_CondSignal(m_Wake);
    SDL_UnlockMutex(m_Lock);
}

PcControl::Status PcControl::getStatus()
{
    SDL_LockMutex(m_Lock);
    Status status = m_Status;
    SDL_UnlockMutex(m_Lock);
    return status;
}

void PcControl::cycleProfile()
{
    SDL_LockMutex(m_Lock);

    // Start from the profile we're already switching to, if any
    QString current = m_PendingProfile.isEmpty() ? m_Status.profile : m_PendingProfile;
    int next = 0;
    for (int i = 0; i < (int)SDL_arraysize(k_Profiles); i++) {
        if (current == k_Profiles[i]) {
            next = (i + 1) % SDL_arraysize(k_Profiles);
        }
    }
    m_PendingProfile = k_Profiles[next];

    // Show the new profile right away, the next poll confirms it
    m_Status.profile = m_PendingProfile;

    SDL_CondSignal(m_Wake);
    SDL_UnlockMutex(m_Lock);
}

void PcControl::setProfile(const QString& name)
{
    bool known = false;
    for (const char* profile : k_Profiles) {
        known = known || name == profile;
    }
    if (!known) {
        return;
    }

    SDL_LockMutex(m_Lock);
    m_PendingProfile = name;

    // Show the new profile right away, the next poll confirms it
    m_Status.profile = name;

    SDL_CondSignal(m_Wake);
    SDL_UnlockMutex(m_Lock);
}

void PcControl::enqueue(const QString& script, const QString& argument)
{
    SDL_LockMutex(m_Lock);
    m_Queue.append(script);
    m_Queue.append(argument);
    SDL_CondSignal(m_Wake);
    SDL_UnlockMutex(m_Lock);
}

void PcControl::setFpsLimit(int fps)
{
    SDL_LockMutex(m_Lock);
    m_Status.fpsLimit = fps;
    SDL_UnlockMutex(m_Lock);

    enqueue("fps-limit.ps1", fps > 0 ? QString("set %1").arg(fps) : QString("off"));
}

void PcControl::repairInput()
{
    enqueue("pc-action.ps1", "repair-input");
}

void PcControl::sleepHost()
{
    enqueue("pc-action.ps1", "sleep");
}

// Runs one of the fixed helper scripts installed on the host. Only script names and
// arguments chosen by this class ever reach the command line.
bool PcControl::runHelper(const QString& script, const QString& argument, bool parseStatus)
{
    QStringList arguments = {
        "-o", "BatchMode=yes",
        "-o", "ConnectTimeout=5",
        "-o", "LogLevel=ERROR",
        m_Target,
        "powershell -NoProfile -ExecutionPolicy Bypass -File C:\\ProgramData\\HomeStream\\" + script + " " + argument,
    };

    QProcess ssh;
    ssh.start("/usr/bin/ssh", arguments, QIODevice::ReadOnly);
    if (!ssh.waitForFinished(HELPER_TIMEOUT_MS)) {
        ssh.kill();
        ssh.waitForFinished(1000);
        return false;
    }
    if (ssh.exitStatus() != QProcess::NormalExit || ssh.exitCode() != 0) {
        return false;
    }

    if (!parseStatus) {
        return true;
    }

    // The helper prints one JSON object as its last line
    QByteArray json = ssh.readAllStandardOutput().trimmed();
    json = json.mid(json.lastIndexOf('\n') + 1);
    QJsonObject root = QJsonDocument::fromJson(json).object();
    QJsonObject gpu = root["gpu"].toObject();
    if (gpu.isEmpty()) {
        return false;
    }

    SDL_LockMutex(m_Lock);
    m_Status.valid = true;
    if (m_PendingProfile.isEmpty()) {
        m_Status.profile = root["profile"].toString();
    }
    m_Status.gpuTemperatureC = gpu["temperature_c"].toInt();
    m_Status.gpuPowerW = gpu["power_w"].toDouble();
    m_Status.gpuFanPercent = gpu["fan_pct"].toInt();
    if (m_Queue.isEmpty()) {
        m_Status.fpsLimit = root["fps_limit"].toInt();
    }
    SDL_UnlockMutex(m_Lock);
    return true;
}

int PcControl::threadProc(void* context)
{
    PcControl* me = (PcControl*)context;

    SDL_LockMutex(me->m_Lock);
    while (!me->m_Stop) {
        if (!me->m_PendingProfile.isEmpty()) {
            QString profile = me->m_PendingProfile;
            SDL_UnlockMutex(me->m_Lock);

            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Switching the PC to the %s profile",
                        qPrintable(profile));
            bool ok = me->runHelper("gpu-profile.ps1", profile, true);

            SDL_LockMutex(me->m_Lock);
            if (!ok) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Failed to switch the PC profile");
                me->m_Status.valid = false;
            }

            // A newer request may have arrived while this one was running
            if (me->m_PendingProfile == profile) {
                me->m_PendingProfile.clear();
            }
        }
        else if (!me->m_Queue.isEmpty()) {
            QString script = me->m_Queue.takeFirst();
            QString argument = me->m_Queue.takeFirst();
            SDL_UnlockMutex(me->m_Lock);

            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Running %s %s on the PC",
                        qPrintable(script), qPrintable(argument));
            bool ok = me->runHelper(script, argument, false);

            SDL_LockMutex(me->m_Lock);
            if (!ok) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "%s %s failed on the PC",
                            qPrintable(script), qPrintable(argument));
            }
        }
        else if (me->m_Polling) {
            SDL_UnlockMutex(me->m_Lock);
            bool ok = me->runHelper("gpu-profile.ps1", "status", true);
            SDL_LockMutex(me->m_Lock);
            if (!ok) {
                me->m_Status.valid = false;
            }
            if (!me->m_Stop && me->m_PendingProfile.isEmpty() && me->m_Queue.isEmpty()) {
                SDL_CondWaitTimeout(me->m_Wake, me->m_Lock, POLL_INTERVAL_MS);
            }
        }
        else {
            SDL_CondWait(me->m_Wake, me->m_Lock);
        }
    }
    SDL_UnlockMutex(me->m_Lock);

    return 0;
}
