#pragma once

#include "Osd.h"
#include "WarpMath.h"

#include <Windows.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// State shared between the render loop, the tray menu and the calibration.
struct SharedState
{
    std::mutex mutex;
    WarpParams params;
    bool enabled = true;
    bool testPattern = false;
    std::wstring canvasInfo;
    std::wstring display;                // GDI name of the warped output, empty = no overlay yet
    std::wstring hdrInfo;               // e.g. "on (SDR white 240 nits)", empty = no overlay
    std::wstring anamorphicPausedBy;     // running program that switches anamorphicFactor off, empty = active
    std::atomic<unsigned> version{ 0 };  // incremented on every change (not for the OSD below)
    std::vector<OsdLine> osd;            // on-screen display of the calibration, empty = hidden
    int osdPosition = 0;                 // 0 = center, 1 = top, 2 = bottom
};

// Interactive parameter adjustment with an on-screen display in the overlay. The overlay never gets the keyboard
// focus, so the keys are read with a low-level keyboard hook on an own thread while the calibration is open.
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
    static LRESULT CALLBACK KeyboardProc(int code, WPARAM wParam, LPARAM lParam);
    static bool IsCalibrationKey(DWORD vk);
    void HandleKey(DWORD vk);
    void UpdateOsd();
    void ThreadMain();

    SharedState& m_state;
    std::wstring m_configPath;
    std::wstring m_displayName;
    std::thread m_thread;
    std::atomic<DWORD> m_threadId{ 0 };
    std::atomic<bool> m_finished{ false };

    // only used on the calibration thread (the hook runs there as well)
    HHOOK m_hook = nullptr;
    size_t m_selected = 0;
    int m_position = 0;
    std::wstring m_message;
    bool m_close = false;
};
