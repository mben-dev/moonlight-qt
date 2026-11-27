#pragma once

#include <QString>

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

private:
    static int threadProc(void* context);
    bool runHelper(const QString& argument);

    QString m_Target;
    SDL_Thread* m_Thread;
    SDL_mutex* m_Lock;
    SDL_cond* m_Wake;
    bool m_Stop;
    bool m_Polling;
    QString m_PendingProfile;
    Status m_Status;
};
