#pragma once

#include <QString>
#include <QStringList>

#include "SDL_compat.h"

// Reads the gaming PC's GPU sensors and switches its noise profile by running the
// HomeStream helper script on the host over SSH (key authentication only). Everything
// happens on a worker thread, so the streaming loop never waits on the network.
// Without a configured SSH user ("pcsshuser" setting) it stays unavailable.
class PcControl
{
public:
    struct Status
    {
        bool valid;
        QString profile;
        int gpuTemperatureC;
        double gpuPowerW;
        int gpuFanPercent;

        // Frame rate limit of the host's graphics driver, 0 when there is none
        int fpsLimit;
    };

    PcControl();
    ~PcControl();

    void start(const QString& host);
    bool isAvailable() const;

    // Sensors are only polled while something displays them
    void setPolling(bool enabled);

    // Last known state, invalid until the first successful poll
    Status getStatus();

    // Switches to the profile after the current one (silent, balanced, performance)
    void cycleProfile();

    // Switches to the given profile (silent, balanced or performance)
    void setProfile(const QString& name);

    // Sets the frame rate limit of the host's graphics driver, 0 removes it
    void setFpsLimit(int fps);

    // Restarts the services that inject keyboard and mouse input on the host.
    // The stream drops while they restart.
    void repairInput();

    // Suspends the host a few seconds later
    void sleepHost();

private:
    static int threadProc(void* context);
    bool runHelper(const QString& script, const QString& argument, bool parseStatus);
    void enqueue(const QString& script, const QString& argument);

    QString m_Target;
    SDL_Thread* m_Thread;
    SDL_mutex* m_Lock;
    SDL_cond* m_Wake;
    bool m_Stop;
    bool m_Polling;
    QString m_PendingProfile;

    // Other requests, as script and argument pairs, run in order
    QStringList m_Queue;
    Status m_Status;
};
