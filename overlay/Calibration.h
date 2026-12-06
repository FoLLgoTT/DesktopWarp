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
    int testPattern = 0;                 // TestPatternKind
    bool crosshair = false;              // lines through the mouse pointer
    bool linearLight = true;             // [Settings] linearLight, changeable in the calibration
    int filter = 0;                      // [Settings] filter, index in GetFilterTable()
    bool antiRinging = true;             // [Settings] antiRinging
    std::wstring canvasInfo;
    std::wstring display;                // GDI name of the warped output, empty = no overlay yet
    std::wstring hdrInfo;                // e.g. "on (SDR white 240 nits)", empty = no overlay
    std::wstring anamorphicPausedBy;     // running program that switches anamorphicFactor off, empty = active
    bool lutOn = true;                   // 3D LUT switched on (tray menu, L in the calibration; not saved)
    // 3D LUT of the current output mode (SDR/HDR), e.g. "display.cube (65x65x65), SDR", empty = none configured
    std::wstring lutInfo;
    bool lutLoaded = false;              // false: none for this mode or the file could not be loaded (lutInfo says why)
    std::wstring lutPausedBy;            // running program that switches the LUT off, empty = active
    std::atomic<unsigned> version{ 0 };  // incremented on every change (not for the fields below)

    // written by the calibration, read by the render loop every frame
    std::vector<OsdLine> osd;            // on-screen display of the calibration, empty = hidden
    int osdPosition = 0;                 // 0 = center, 1 = top, 2 = bottom
    bool gridMarkers = false;            // show the grid points
    int gridSelected = -1;

    // written by the render loop every frame: what is shown, for the mouse in the calibration
    bool overlayActive = false;
    WarpParams rendered;                 // geometry as rendered (identity while the warp is off, lens as applied)
    Canvas canvas;
    RECT output{};                       // desktop rectangle of the warped output
};

// Interactive parameter adjustment with an on-screen display in the overlay. The overlay never gets the keyboard
// focus, so the keys (and in the grid mode the mouse) are read with low-level hooks on an own thread while the
// calibration is open.
class Calibration
{
public:
    // blockAllKeys: keys without Alt/Windows key never reach other programs while the calibration is open (otherwise
    // only its own keys, Enter and Space are held back).
    Calibration(SharedState& state, std::wstring configPath, std::wstring displayName, bool blockAllKeys);
    ~Calibration();
    Calibration(const Calibration&) = delete;
    Calibration& operator=(const Calibration&) = delete;

    bool Start(std::wstring& error);
    void Stop();
    bool Finished() const { return m_finished; }

private:
    static LRESULT CALLBACK KeyboardProc(int code, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK MouseProc(int code, WPARAM wParam, LPARAM lParam);
    bool IsCalibrationKey(DWORD vk, bool ctrl) const;
    static bool AlwaysPassesThrough(DWORD vk);  // modifiers, lock keys, volume/media keys, Print
    void HandleKey(DWORD vk, bool shift, bool ctrl);
    bool HandleMouse(WPARAM message, POINT pt);  // true = swallow
    void SetGridMode(bool on);
    void PushUndo(int target);                    // call with the mutex held, before a change
    size_t RowCount() const;                      // geometry parameters + linear light + filter + anti-ringing
    void MoveGridPoint(int index, double dx, double dy);  // canvas units, mutex held
    void UpdateOsd();
    void ThreadMain();

    SharedState& m_state;
    std::wstring m_configPath;
    std::wstring m_displayName;
    bool m_blockAllKeys;
    std::thread m_thread;
    std::atomic<DWORD> m_threadId{ 0 };
    std::atomic<bool> m_finished{ false };

    // only used on the calibration thread (the hooks run there as well)
    HHOOK m_hook = nullptr;
    HHOOK m_mouseHook = nullptr;
    size_t m_selected = 0;       // parameter
    bool m_gridMode = false;
    int m_gridPoint = 12;        // center of the default 5 x 5 grid
    int m_position = 0;
    std::wstring m_message;
    bool m_close = false;
    bool m_osdPending = false;   // the OSD is updated after the hook procedure returns
    // view before the calibration, restored when it closes
    bool m_savedEnabled = true;
    int m_savedTestPattern = 0;
    bool m_savedCrosshair = false;
    struct UndoEntry
    {
        WarpParams params;
        bool linearLight;
        int filter;
        bool antiRinging;
    };
    std::vector<UndoEntry> m_undo;
    int m_undoTarget = -1000;    // what the last undo entry was for: repeated changes of the same thing are merged
    ULONGLONG m_undoTime = 0;
    bool m_dragging = false;
    POINT m_dragAnchor{};
};
