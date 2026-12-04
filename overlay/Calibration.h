#pragma once

#include "WarpMath.h"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

// State shared between the render loop, the tray menu and the calibration console.
struct SharedState
{
    std::mutex mutex;
    WarpParams params;
    bool enabled = true;
    bool testPattern = false;
    std::wstring canvasInfo;
    std::wstring anamorphicPausedBy;     // running program that switches anamorphicFactor off, empty = active
    std::atomic<unsigned> version{ 0 };  // incremented on every change
};

// Interactive parameter adjustment in a separate console window (own thread).
class Calibration
{
public:
    Calibration(SharedState& state, std::wstring configPath, std::wstring displayName);
    ~Calibration();
    Calibration(const Calibration&) = delete;
    Calibration& operator=(const Calibration&) = delete;

    bool Start(std::wstring& error);
    void Stop();
    bool Finished() const { return m_finished; }

private:
    void ThreadMain();

    SharedState& m_state;
    std::wstring m_configPath;
    std::wstring m_displayName;
    std::thread m_thread;
    std::atomic<bool> m_stop{ false };
    std::atomic<bool> m_finished{ false };
};
