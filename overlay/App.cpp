#include "App.h"

#include "Autostart.h"
#include "Calibration.h"
#include "Canvas.h"
#include "Config.h"
#include "CubeLut.h"
#include "CursorHider.h"
#include "Log.h"
#include "Overlay.h"
#include "resource.h"

#include <Windows.h>
#include <shellapi.h>
#include <TlHelp32.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

namespace
{
    constexpr UINT WM_TRAYICON = WM_APP + 1;
    constexpr UINT WM_MENUCOMMAND_SELECTED = WM_APP + 2; // wParam = menu command, posted by the menu thread
    constexpr UINT WM_CLOSEMENU = WM_APP + 3;            // sent to the menu owner window: close the open menu
    const wchar_t kControlClass[] = L"DesktopWarpControl";
    const wchar_t kMenuClass[] = L"DesktopWarpMenu";

    enum MenuId : UINT
    {
        IDM_TOGGLE = 100,
        IDM_TESTPATTERN,
        IDM_LUT,
        IDM_CALIBRATE,
        IDM_RELOAD,
        IDM_EDIT,
        IDM_AUTOSTART,
        IDM_QUIT,
    };

    enum HotkeyId : int
    {
        HK_TOGGLE = 1,
        HK_TESTPATTERN,
        HK_CALIBRATE,
        HK_QUIT,
    };

    std::atomic<bool> g_quit{ false };

    LRESULT CALLBACK MenuOwnerProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        if (msg == WM_CLOSEMENU)
        {
            EndMenu();
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    // The limits come from the parameter table, the same ones the INI, the command line and the calibration use.
    bool ValidateParams(const WarpParams& p, std::wstring& error)
    {
        for (const auto& info : GetParamTable())
        {
            if (!(p.*info.member >= info.minimum))
            {
                wchar_t text[128];
                swprintf_s(text, L"%s must be at least %g.", info.name, info.minimum);
                error = text;
                return false;
            }
        }
        return true;
    }

    // Programs that pause the anamorphic correction and the 3D LUT (normalized "name.exe").
    struct ProcessLists
    {
        std::vector<std::wstring> anamorphic;
        std::vector<std::wstring> lut;
        bool operator==(const ProcessLists&) const = default;
    };

    struct RunningProcesses
    {
        std::wstring anamorphic;  // first running program of each list, empty = none
        std::wstring lut;
    };

    // One snapshot of all processes (takes 10 to 30 ms with many processes).
    RunningProcesses FindRunningProcesses(const ProcessLists& lists)
    {
        RunningProcesses found;
        if (lists.anamorphic.empty() && lists.lut.empty())
            return found;
        const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE)
            return found;
        auto match = [](const std::vector<std::wstring>& names, const wchar_t* exe, std::wstring& result) {
            if (!result.empty())
                return;
            for (const auto& name : names)
            {
                if (_wcsicmp(exe, name.c_str()) == 0)
                {
                    result = exe;
                    return;
                }
            }
        };
        PROCESSENTRY32W entry{ sizeof(entry) };
        for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry))
        {
            match(lists.anamorphic, entry.szExeFile, found.anamorphic);
            match(lists.lut, entry.szExeFile, found.lut);
        }
        CloseHandle(snapshot);
        return found;
    }

    // Polls the running processes once per second in its own thread, so that the snapshot does not hold up the
    // render loop.
    class ProcessWatcher
    {
    public:
        ProcessWatcher() : m_thread(&ProcessWatcher::Run, this) {}
        ~ProcessWatcher()
        {
            {
                std::lock_guard lock(m_mutex);
                m_stop = true;
            }
            m_wake.notify_all();
            m_thread.join();
        }
        ProcessWatcher(const ProcessWatcher&) = delete;
        ProcessWatcher& operator=(const ProcessWatcher&) = delete;

        // Sets the lists to look for; returns true and the result if there is one for exactly these lists.
        bool Get(const ProcessLists& lists, RunningProcesses& result)
        {
            std::lock_guard lock(m_mutex);
            if (!(lists == m_lists))
            {
                m_lists = lists;
                ++m_version;
                m_wake.notify_all();  // check at once
                return false;
            }
            if (m_resultVersion != m_version)
                return false;
            result = m_result;
            return true;
        }

        // Result found by the caller itself for these lists (checked without waiting).
        void Set(const ProcessLists& lists, const RunningProcesses& result)
        {
            std::lock_guard lock(m_mutex);
            m_lists = lists;
            ++m_version;  // always: a snapshot the thread started before this one is older and must be discarded
            m_result = result;
            m_resultVersion = m_version;
        }

    private:
        void Run()
        {
            std::unique_lock lock(m_mutex);
            unsigned checked = 0;
            while (!m_stop)
            {
                m_wake.wait_for(lock, std::chrono::seconds(1), [&] { return m_stop || m_version != checked; });
                if (m_stop)
                    break;
                const ProcessLists lists = m_lists;
                const unsigned version = checked = m_version;
                lock.unlock();
                const RunningProcesses result = FindRunningProcesses(lists);
                lock.lock();
                if (version == m_version)
                {
                    m_result = result;
                    m_resultVersion = version;
                }
            }
        }

        std::mutex m_mutex;
        std::condition_variable m_wake;
        bool m_stop = false;
        ProcessLists m_lists;
        unsigned m_version = 0;
        RunningProcesses m_result;
        unsigned m_resultVersion = ~0u;
        std::thread m_thread;  // last: starts after the other members are initialized
    };

    std::filesystem::file_time_type WriteTime(const std::wstring& path)
    {
        std::error_code ec;
        const auto time = std::filesystem::last_write_time(path, ec);
        return ec ? std::filesystem::file_time_type{} : time;
    }

    class App
    {
    public:
        explicit App(const AppOptions& options) : m_options(options) {}
        int Run();

    private:
        static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
        LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

        bool LoadSettings(bool initial, bool fileChanged = false);
        void CheckConfigChanged();
        bool CreateOverlay();
        void DestroyOverlay();
        void UpdateCanvas();
        void UpdateHdrStatus();
        void UpdateProcessPauses(double anamorphicFactor);
        void LogError(const std::wstring& error);
        void Idle(DWORD ms);

        void AddTrayIcon();
        void UpdateTrayTip();
        void ShowMenu();
        void CloseMenu();
        void Execute(UINT command);
        void ToggleEnabled();
        void ToggleTestPattern(bool cycle);  // cycle: through all patterns (hotkey), otherwise off/geometry (menu)
        void StartCalibration();

        int RunSelfTest();

        AppOptions m_options;
        SharedState m_state;
        std::wstring m_displaySpec;
        std::wstring m_canvasSpec;
        std::wstring m_canvasDescription;
        ULONGLONG m_nextCanvasCheck = 0;
        std::filesystem::file_time_type m_configTime{};
        ULONGLONG m_nextConfigCheck = 0;
        ULONGLONG m_reloadAt = 0;          // INI changed: reload at this time (the editor may still be writing), 0 = none
        bool m_shownEnabled = true;        // last "enabled" state shown in the log and the tray tip
        unsigned m_canvasFailures = 0;     // consecutive canvas checks that did not match the desktop
        std::vector<std::wstring> m_anamorphicOffProcesses;
        bool m_allowHdr = true;
        bool m_antiAliasing = true;
        bool m_calibrationBlocksAllKeys = true;
        double m_sdrWhite = 0.0;  // last logged SDR white level, 0 = none yet
        std::wstring m_hdrInfo;   // shown in the tray tip and the calibration display
        std::wstring m_anamorphicPausedBy;
        bool m_processCheckNow = true;   // check the processes at once instead of waiting for the watcher thread
        ProcessWatcher m_processWatcher;
        struct LutLoadResult
        {
            std::wstring path;                        // the file that was read
            std::shared_ptr<const Lut3D> lut;         // null = failed (error)
            std::wstring error;
        };
        struct LutSlot
        {
            const wchar_t* key;                       // INI key: lutSdr, lutHdr
            const wchar_t* mode;                      // SDR, HDR
            std::wstring path;                        // absolute; empty = none
            std::shared_ptr<const Lut3D> lut;         // loaded LUT, null = none or not loadable
            std::wstring loadedPath;                  // file of lut
            std::filesystem::file_time_type time{};   // of the loaded file, to reload it when it changes
            ULONGLONG reloadAt = 0;                   // file changed: reload at this time, 0 = none
            int retries = 0;                          // failed reloads of the applied file, retried a few times
            std::future<LutLoadResult> pending;       // parsed on a worker thread (large LUTs take up to a second)
            std::wstring info;                        // for the calibration display, empty = none configured
        };
        LutSlot m_luts[2] = { { L"lutSdr", L"SDR" }, { L"lutHdr", L"HDR" } };  // applied in SDR / HDR output
        void LoadLut(LutSlot& slot);                  // starts reading slot.path in the background
        void FinishLutLoads(bool wait);               // applies the LUTs read in the background
        void PublishLutState();                       // LUT of the current output mode -> m_state
        int m_lutModeShown = -2;                      // output mode last logged for the LUT (LutIndex), -2 = none yet
        bool m_lutUploadFailed = false;               // the LUT of the current mode could not be uploaded to the GPU
        bool AnyLut() const { return m_luts[0].lut || m_luts[1].lut; }
        // 0 = SDR, 1 = HDR, -1 = none: HDR display captured tone mapped to 8 bit (neither LUT fits that signal)
        int LutIndex() const { return m_overlay ? m_overlay->LutIndex() : 0; }
        LutSlot* CurrentLut() { const int i = LutIndex(); return i >= 0 ? &m_luts[i] : nullptr; }
        std::vector<std::wstring> m_lutOffProcesses;
        std::wstring m_lutPausedBy;
        bool m_shownLutOn = true;                     // last "LUT on" state shown in the log

        HWND m_control = nullptr;
        UINT m_taskbarCreated = 0;
        bool m_trayAdded = false;
        HICON m_trayIcon = nullptr;

        // TrackPopupMenu blocks its thread until the menu closes; it runs on its own thread so rendering continues.
        std::thread m_menuThread;
        std::atomic<bool> m_menuOpen{ false };
        std::atomic<HWND> m_menuOwner{ nullptr };

        std::unique_ptr<Overlay> m_overlay;
        ULONGLONG m_overlayCreated = 0;
        ULONGLONG m_nextRetry = 0;
        bool m_rebuild = false;
        std::wstring m_lastError;
        std::wstring m_status = L"starting";

        CursorHider m_cursorHider;
        std::unique_ptr<Calibration> m_calibration;
    };

    LRESULT CALLBACK App::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        if (msg == WM_NCCREATE)
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams));
        if (auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)))
            return app->HandleMessage(hwnd, msg, wParam, lParam);
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    LRESULT App::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        if (msg == m_taskbarCreated && m_taskbarCreated != 0)
        {
            m_trayAdded = false;
            AddTrayIcon();
            return 0;
        }
        switch (msg)
        {
        case WM_TRAYICON:
            switch (LOWORD(lParam))
            {
            case WM_CONTEXTMENU:
            case WM_RBUTTONUP:
            case NIN_SELECT:
            case NIN_KEYSELECT:
                ShowMenu();
                break;
            default:
                break;
            }
            return 0;
        case WM_MENUCOMMAND_SELECTED:
            Execute(static_cast<UINT>(wParam));
            return 0;
        case WM_HOTKEY:
            switch (wParam)
            {
            case HK_TOGGLE:
                Execute(IDM_TOGGLE);
                break;
            case HK_TESTPATTERN:
                ToggleTestPattern(true);
                break;
            case HK_CALIBRATE:
                Execute(IDM_CALIBRATE);
                break;
            case HK_QUIT:
                Execute(IDM_QUIT);
                break;
            default:
                break;
            }
            return 0;
        case WM_DISPLAYCHANGE:
            Log(L"Display settings changed, rebuilding overlay.");
            m_rebuild = true;
            return 0;
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (wParam)
            {
                m_cursorHider.SetHidden(false);
                g_quit = true;
            }
            return 0;
        case WM_CLOSE:
            g_quit = true;
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
    }

    void App::LogError(const std::wstring& error)
    {
        if (error == m_lastError)
            return;
        m_lastError = error;
        Log(L"Error: " + error);
        m_status = error;
        UpdateTrayTip();
    }

    bool App::LoadSettings(bool initial, bool fileChanged)
    {
        Config config;
        std::wstring error;
        const std::wstring& path = m_options.configPath;
        if (m_options.configExplicit || std::filesystem::exists(path))
        {
            if (!LoadConfig(path, config, error))
            {
                Log(L"Configuration: " + error);
                return false;
            }
        }
        if (initial)
        {
            for (const auto& [info, value] : m_options.paramOverrides)
                config.params.*info->member = value;
        }
        if (!ValidateParams(config.params, error))
        {
            Log(L"Configuration: " + error);
            return false;
        }

        const std::wstring display = m_options.display.empty() ? config.settings.display : m_options.display;
        const std::wstring canvas = m_options.canvas.empty() ? config.settings.canvas : m_options.canvas;
        if (!IsValidCanvasSetting(canvas))
        {
            Log(L"Configuration: Invalid value for canvas: " + canvas + L" (auto, desktop or e.g. 3840x2160)");
            return false;
        }
        if (canvas != m_canvasSpec)
        {
            m_canvasSpec = canvas;
            m_nextCanvasCheck = 0;
            m_canvasDescription.clear();
        }
        if (!initial && display != m_displaySpec)
            m_rebuild = true;
        m_displaySpec = display;
        m_configTime = WriteTime(path);
        m_anamorphicOffProcesses = config.settings.anamorphicOffProcesses;
        m_lutOffProcesses = config.settings.lutOffProcesses;
        for (LutSlot& slot : m_luts)
        {
            const std::wstring& lutPath = &slot == &m_luts[0] ? config.settings.lutSdr : config.settings.lutHdr;
            if (initial || lutPath != slot.path)
            {
                slot.path = lutPath;
                LoadLut(slot);
            }
        }
        if (initial)
            FinishLutLoads(true);  // nothing is shown yet: start with the LUTs applied
        if (!initial && config.settings.hdr != m_allowHdr)
            m_rebuild = true;  // the capture format is chosen when the overlay is created
        m_allowHdr = config.settings.hdr;
        m_antiAliasing = config.settings.antiAliasing;
        m_calibrationBlocksAllKeys = config.settings.calibrationBlocksAllKeys;
        m_processCheckNow = true;

        bool keptCalibration = false;
        {
            std::lock_guard lock(m_state.mutex);
            // An INI changed on disk must not throw away values that are being calibrated and not saved yet
            // (saving from the calibration writes the same values, so that case reloads normally).
            keptCalibration = fileChanged && m_calibration &&
                              (!SameParams(config.params, m_state.params) || config.settings.linearLight != m_state.linearLight ||
                               config.settings.filter != m_state.filter || config.settings.antiRinging != m_state.antiRinging);
            if (!keptCalibration)
            {
                m_state.params = config.params;
                m_state.linearLight = config.settings.linearLight;
                m_state.filter = config.settings.filter;
                m_state.antiRinging = config.settings.antiRinging;
            }
            ++m_state.version;
        }
        if (!initial)
        {
            if (keptCalibration)
                Log(L"Configuration reloaded, but the geometry from the INI was not applied because the calibration is running "
                    L"(save there with S, or use \"Reload configuration\" in the tray menu).");
            else
                Log(L"Configuration reloaded.");
            if (!m_options.paramOverrides.empty() && !keptCalibration)
            {
                Log(L"Note: the parameters from the command line were replaced by the values from the INI.");
                m_options.paramOverrides.clear();
            }
        }
        return true;
    }

    void App::LoadLut(LutSlot& slot)
    {
        if (slot.pending.valid() && slot.pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            // still reading the previous file: replacing the future would wait for it (blocking the render loop)
            slot.reloadAt = GetTickCount64() + 100;
            return;
        }
        slot.reloadAt = 0;
        slot.time = slot.path.empty() ? std::filesystem::file_time_type{} : WriteTime(slot.path);
        if (slot.path.empty())
        {
            slot.pending = {};
            slot.info.clear();
            slot.loadedPath.clear();
            slot.retries = 0;
            if (slot.lut)
                Log(std::wstring(slot.mode) + L" 3D LUT removed.");
            slot.lut = nullptr;
            m_processCheckNow = true;  // lutOffProcesses only count while a LUT is loaded
            PublishLutState();
            return;
        }
        // the applied LUT stays until the new one is read
        slot.pending = std::async(std::launch::async, [path = slot.path] {
            LutLoadResult result{ path };
            auto lut = std::make_shared<Lut3D>();
            if (LoadCubeLut(path, *lut, result.error))
                result.lut = std::move(lut);
            return result;
        });
    }

    void App::FinishLutLoads(bool wait)
    {
        for (LutSlot& slot : m_luts)
        {
            if (!slot.pending.valid() || (!wait && slot.pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready))
                continue;
            LutLoadResult result = slot.pending.get();
            if (result.path != slot.path)
                continue;  // the INI names another file meanwhile (its load is due, see LoadLut)
            const std::wstring name = std::wstring(slot.mode) + L" 3D LUT";
            if (result.lut)
            {
                const std::wstring size = std::to_wstring(result.lut->size);
                slot.info = std::filesystem::path(slot.path).filename().wstring() + L" (" + size + L"x" + size + L"x" + size + L")";
                Log(name + L" loaded: " + slot.path + L" (" + size + L"x" + size + L"x" + size +
                    (result.lut->title.empty() ? std::wstring() : L", \"" + result.lut->title + L"\"") + L")");
                slot.lut = std::move(result.lut);
                slot.loadedPath = slot.path;
                slot.retries = 0;
            }
            else if (slot.lut && slot.loadedPath == slot.path)
            {
                // The file was changed and cannot be read now, e.g. still being written by the calibration software
                // (in several steps): keep the working LUT and try again, also without a further change.
                Log(name + L" could not be reloaded, the previous one stays applied: " + result.error);
                if (slot.retries < 3)
                {
                    ++slot.retries;
                    slot.reloadAt = GetTickCount64() + 1000;
                }
            }
            else
            {
                Log(name + L" not applied: " + result.error);
                slot.info = L"could not be loaded (see log)";
                slot.lut = nullptr;
                slot.loadedPath.clear();
            }
            m_processCheckNow = true;  // lutOffProcesses only count while a LUT is loaded
            PublishLutState();
        }
    }

    void App::PublishLutState()
    {
        const LutSlot* slot = CurrentLut();
        std::lock_guard lock(m_state.mutex);
        if (!slot)
        {
            m_state.lutInfo = AnyLut() ? L"none: HDR display captured tone mapped to 8 bit (lutSdr is for SDR displays, "
                                         L"lutHdr needs the HDR capture, hdr=auto)"
                                       : std::wstring();
            m_state.lutLoaded = false;
        }
        else if (slot->lut && m_lutUploadFailed)
        {
            m_state.lutInfo = slot->info + L", " + slot->mode + L": could not be uploaded to the GPU (see log)";
            m_state.lutLoaded = false;
        }
        else
        {
            // the other mode's LUT is mentioned so that it is clear why nothing is applied
            const LutSlot& other = slot == &m_luts[0] ? m_luts[1] : m_luts[0];
            m_state.lutInfo = !slot->info.empty() ? slot->info + L", " + slot->mode
                              : other.lut       ? L"none for " + std::wstring(slot->mode) + L" (" + other.key + L" is for " + other.mode + L")"
                                                : std::wstring();
            m_state.lutLoaded = slot->lut != nullptr;
        }
        ++m_state.version;
    }

    void App::CheckConfigChanged()
    {
        const ULONGLONG now = GetTickCount64();
        FinishLutLoads(false);
        for (LutSlot& slot : m_luts)
        {
            if (slot.reloadAt != 0 && now >= slot.reloadAt)
                LoadLut(slot);  // written again by the calibration software (read in the background)
        }
        if (m_reloadAt != 0 && now >= m_reloadAt)
        {
            m_reloadAt = 0;
            const auto time = WriteTime(m_options.configPath);
            if (!LoadSettings(false, true))
                m_configTime = time;  // keep the old values until the file changes again
            return;
        }
        if (now < m_nextConfigCheck)
            return;
        m_nextConfigCheck = now + 500;
        const auto time = WriteTime(m_options.configPath);
        if (m_reloadAt == 0 && time != std::filesystem::file_time_type{} && time != m_configTime)
            m_reloadAt = now + 50;  // let the editor finish writing, without blocking the render loop
        for (LutSlot& slot : m_luts)
        {
            if (!slot.path.empty() && slot.reloadAt == 0 && WriteTime(slot.path) != slot.time)
                slot.reloadAt = now + 300;
        }
    }

    bool App::CreateOverlay()
    {
        std::wstring error;
        const auto outputs = EnumerateOutputs();
        const OutputInfo* output = SelectOutput(outputs, m_displaySpec, error);
        if (!output)
        {
            LogError(error);
            return false;
        }
        auto overlay = std::make_unique<Overlay>();
        if (!overlay->Init(*output, m_allowHdr, error))
        {
            LogError(error);
            return false;
        }
        m_overlay = std::move(overlay);
        m_overlayCreated = GetTickCount64();
        m_nextCanvasCheck = 0;
        m_canvasDescription.clear();
        m_lastError.clear();
        const RECT& r = output->rect;
        Log(L"Overlay active: " + output->deviceName + L" " + std::to_wstring(r.right - r.left) + L"x" + std::to_wstring(r.bottom - r.top) +
            L" @ " + std::to_wstring(r.left) + L"," + std::to_wstring(r.top) + L" (" + output->adapterName + L")");
        m_sdrWhite = 0.0;  // HDR: queried, logged and shown by UpdateCanvas right after this (before the first frame)
        m_hdrInfo.clear();
        if (!m_overlay->Hdr())
            UpdateHdrStatus();
        return true;
    }

    void App::UpdateHdrStatus()
    {
        if (!m_overlay)
            return;
        std::wstring info, tip;
        if (m_overlay->Hdr())
        {
            const std::wstring nits = std::to_wstring(std::lround(m_sdrWhite * 80.0));
            info = L"on (SDR white " + nits + L" nits)";
            tip = L"HDR, SDR white " + nits + L" nits";
        }
        else if (m_overlay->HdrDesktop())
        {
            info = m_allowHdr ? L"off - HDR display, but HDR capture is not available: tone mapped to 8 bit"
                              : L"off - HDR display, tone mapped to 8 bit (hdr=off)";
            tip = L"HDR display in 8 bit";
        }
        else
        {
            info = L"off (SDR display)";
            tip = L"SDR";
        }
        if (info == m_hdrInfo)
            return;
        m_hdrInfo = info;
        Log(L"HDR: " + info + (m_overlay->Hdr() ? L", used for the mouse pointer and the test pattern." : L"."));
        if (LutIndex() != m_lutModeShown && AnyLut())  // once per mode, not on every SDR white change
        {
            m_lutModeShown = LutIndex();
            const LutSlot* lut = CurrentLut();
            Log(!lut       ? std::wstring(L"No 3D LUT applied: HDR display captured tone mapped to 8 bit (lutHdr needs hdr=auto).")
                : lut->lut ? L"Applying the " + std::wstring(lut->mode) + L" 3D LUT (" + lut->key + L")."
                           : L"No 3D LUT for " + std::wstring(lut->mode) + L" (" + lut->key + L"): none applied.");
        }
        m_status = L"active on " + m_overlay->Output().deviceName + L", " + tip;
        UpdateTrayTip();
        {
            std::lock_guard lock(m_state.mutex);
            m_state.hdrInfo = info;
            m_state.display = m_overlay->Output().deviceName;
            ++m_state.version;
        }
        PublishLutState();
    }

    void App::UpdateCanvas()
    {
        // Polled because GPU scaling changes do not always cause WM_DISPLAYCHANGE.
        const ULONGLONG now = GetTickCount64();
        if (!m_overlay || now < m_nextCanvasCheck)
            return;
        m_nextCanvasCheck = now + 1000;

        // HDR: the "SDR content brightness" slider can change at any time without a mode change.
        if (m_overlay->Hdr())
        {
            const double sdrWhite = QuerySdrWhiteLevel(m_overlay->Output().deviceName);
            m_overlay->SetSdrWhite(sdrWhite);
            if (sdrWhite != m_sdrWhite)
            {
                m_sdrWhite = sdrWhite;
                UpdateHdrStatus();
            }
        }

        Canvas canvas;
        std::wstring description, error;
        if (DetectCanvas(m_overlay->Output().deviceName, m_overlay->Width(), m_overlay->Height(), m_canvasSpec, canvas, description, error))
        {
            m_canvasFailures = 0;
        }
        else if (++m_canvasFailures < 3)
        {
            Log(error + L" Rebuilding overlay.");
            m_rebuild = true;
            return;
        }
        else
        {
            // The display configuration keeps disagreeing with the captured desktop: do not rebuild (and flicker)
            // forever, use the desktop as canvas until it matches again.
            const double w = m_overlay->Width(), h = m_overlay->Height();
            canvas = { w, h, { 0.0, 0.0, w, h } };
            description = L"Canvas " + std::to_wstring(m_overlay->Width()) + L"x" + std::to_wstring(m_overlay->Height()) +
                          L" = desktop (" + error + L" The display configuration does not match the desktop.)";
        }
        if (description == m_canvasDescription)
            return;
        m_canvasDescription = description;
        m_overlay->SetCanvas(canvas);
        Log(description);
        std::lock_guard lock(m_state.mutex);
        m_state.canvasInfo = description;
        ++m_state.version;
    }

    void App::UpdateProcessPauses(double anamorphicFactor)
    {
        ProcessLists lists;
        if (anamorphicFactor != 1.0)
            lists.anamorphic = m_anamorphicOffProcesses;
        if (AnyLut())
            lists.lut = m_lutOffProcesses;
        RunningProcesses found;
        if (m_processCheckNow)
        {
            // At the start and when the settings change: check at once, so that the correction or the LUT is not
            // shown for a moment while one of the programs runs. Otherwise the watcher thread polls once per second.
            m_processCheckNow = false;
            found = FindRunningProcesses(lists);
            m_processWatcher.Set(lists, found);
        }
        else if (!m_processWatcher.Get(lists, found))
        {
            return;
        }

        const std::wstring& anamorphic = found.anamorphic;
        const std::wstring& lut = found.lut;
        if (anamorphic == m_anamorphicPausedBy && lut == m_lutPausedBy)
            return;
        if (anamorphic != m_anamorphicPausedBy && anamorphicFactor != 1.0)
            Log(anamorphic.empty() ? L"Anamorphic correction on (" + m_anamorphicPausedBy + L" has exited)."
                                   : L"Anamorphic correction off while " + anamorphic + L" is running.");
        if (lut != m_lutPausedBy && AnyLut())
            Log(lut.empty() ? L"3D LUT on (" + m_lutPausedBy + L" has exited)." : L"3D LUT off while " + lut + L" is running.");
        m_anamorphicPausedBy = anamorphic;
        m_lutPausedBy = lut;
        std::lock_guard lock(m_state.mutex);
        m_state.anamorphicPausedBy = anamorphic;
        m_state.lutPausedBy = lut;
        ++m_state.version;
    }

    void App::DestroyOverlay()
    {
        m_cursorHider.SetHidden(false);
        m_overlay.reset();
        if (m_lutUploadFailed)
        {
            m_lutUploadFailed = false;  // the next overlay uploads the LUTs again
            PublishLutState();
        }
        {
            std::lock_guard lock(m_state.mutex);
            m_state.overlayActive = false;
        }
        if (!m_hdrInfo.empty())
        {
            m_hdrInfo.clear();
            std::lock_guard lock(m_state.mutex);
            m_state.hdrInfo.clear();
            ++m_state.version;
        }
    }

    void App::Idle(DWORD ms)
    {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, ms, QS_ALLINPUT);
    }

    void App::AddTrayIcon()
    {
        NOTIFYICONDATAW nid{ sizeof(nid) };
        nid.hWnd = m_control;
        nid.uID = 1;
        nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
        nid.uCallbackMessage = WM_TRAYICON;
        if (!m_trayIcon)
        {
            const UINT dpi = GetDpiForSystem();
            m_trayIcon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                                       GetSystemMetricsForDpi(SM_CXSMICON, dpi),
                                                       GetSystemMetricsForDpi(SM_CYSMICON, dpi), LR_DEFAULTCOLOR));
        }
        nid.hIcon = m_trayIcon ? m_trayIcon : LoadIconW(nullptr, IDI_APPLICATION);
        wcsncpy_s(nid.szTip, L"DesktopWarp", _TRUNCATE);
        if (Shell_NotifyIconW(NIM_ADD, &nid))
        {
            nid.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &nid);
            m_trayAdded = true;
            UpdateTrayTip();
        }
    }

    void App::UpdateTrayTip()
    {
        if (!m_trayAdded)
            return;
        NOTIFYICONDATAW nid{ sizeof(nid) };
        nid.hWnd = m_control;
        nid.uID = 1;
        nid.uFlags = NIF_TIP | NIF_SHOWTIP;
        bool enabled;
        {
            std::lock_guard lock(m_state.mutex);
            enabled = m_state.enabled;
        }
        const std::wstring tip = L"DesktopWarp - " + (enabled ? m_status : std::wstring(L"paused"));
        wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    void App::ShowMenu()
    {
        if (m_menuOpen)
            return;
        if (m_menuThread.joinable())
            m_menuThread.join();

        bool enabled, testPattern, lutOn;
        {
            std::lock_guard lock(m_state.mutex);
            enabled = m_state.enabled;
            testPattern = m_state.testPattern != kPatternOff;
            lutOn = m_state.lutOn;
        }
        const bool calibrating = m_calibration != nullptr;
        const bool autostart = IsAutostartEnabled();
        const LutSlot* currentLut = CurrentLut();
        const bool lutLoaded = currentLut && currentLut->lut && !m_lutUploadFailed;
        std::wstring lutLabel = currentLut ? L"3D LUT " + std::wstring(currentLut->mode) : std::wstring(L"3D LUT");
        if (!currentLut)
            lutLabel += L" (none for an HDR display in 8 bit)";
        else if (!currentLut->lut)
            lutLabel += currentLut->path.empty() ? L" (none configured)" : L" (could not be loaded)";
        else if (m_lutUploadFailed)
            lutLabel += L" (could not be uploaded to the GPU)";
        else if (!m_lutPausedBy.empty())
            lutLabel += L" (paused: " + m_lutPausedBy + L")";
        POINT pt;
        GetCursorPos(&pt);

        m_menuOpen = true;
        m_menuThread = std::thread([this, enabled, testPattern, lutOn, lutLoaded, lutLabel, calibrating, autostart, pt] {
            const HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, kMenuClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                               GetModuleHandleW(nullptr), nullptr);
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING | (enabled ? MF_CHECKED : 0), IDM_TOGGLE, L"Warp enabled\tCtrl+Alt+Shift+W");
            AppendMenuW(menu, MF_STRING | (testPattern ? MF_CHECKED : 0), IDM_TESTPATTERN, L"Test pattern\tCtrl+Alt+Shift+T");
            AppendMenuW(menu, MF_STRING | (lutLoaded && lutOn ? MF_CHECKED : 0) | (lutLoaded ? 0 : MF_GRAYED), IDM_LUT, lutLabel.c_str());
            AppendMenuW(menu, MF_STRING | (calibrating ? MF_GRAYED : 0), IDM_CALIBRATE, L"Calibrate...\tCtrl+Alt+Shift+K");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, IDM_RELOAD, L"Reload configuration");
            AppendMenuW(menu, MF_STRING, IDM_EDIT, L"Edit configuration");
            AppendMenuW(menu, MF_STRING | (autostart ? MF_CHECKED : 0), IDM_AUTOSTART, L"Start with Windows");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, IDM_QUIT, L"Quit\tCtrl+Alt+Shift+Q");

            UINT command = 0;
            if (owner)
            {
                m_menuOwner = owner;
                SetForegroundWindow(owner);
                command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, owner, nullptr);
                PostMessageW(owner, WM_NULL, 0, 0);
                m_menuOwner = nullptr;
                DestroyWindow(owner);
            }
            DestroyMenu(menu);
            if (command)
                PostMessageW(m_control, WM_MENUCOMMAND_SELECTED, command, 0);
            m_menuOpen = false;
        });
    }

    void App::CloseMenu()
    {
        while (m_menuOpen)
        {
            if (const HWND owner = m_menuOwner)
                PostMessageW(owner, WM_CLOSEMENU, 0, 0);
            Sleep(20);
        }
        if (m_menuThread.joinable())
            m_menuThread.join();
    }

    void App::Execute(UINT command)
    {
        switch (command)
        {
        case IDM_TOGGLE:
            ToggleEnabled();
            break;
        case IDM_TESTPATTERN:
            ToggleTestPattern(false);
            break;
        case IDM_LUT:
        {
            // the main loop logs it and applies it to the overlay
            std::lock_guard lock(m_state.mutex);
            m_state.lutOn = !m_state.lutOn;
            ++m_state.version;
            break;
        }
        case IDM_CALIBRATE:
            StartCalibration();
            break;
        case IDM_RELOAD:
            LoadSettings(false);
            break;
        case IDM_EDIT:
            if (!std::filesystem::exists(m_options.configPath))
            {
                std::wstring error;
                WarpParams params;
                {
                    std::lock_guard lock(m_state.mutex);
                    params = m_state.params;
                }
                SaveParams(m_options.configPath, params, error);
            }
            ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + m_options.configPath + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
            break;
        case IDM_AUTOSTART:
        {
            const bool enable = !IsAutostartEnabled();
            std::wstring error;
            if (SetAutostart(enable, m_options.configExplicit ? m_options.configPath : std::wstring(), error))
                Log(enable ? L"Start with Windows: on." : L"Start with Windows: off.");
            else
                Log(L"Error: " + error);
            break;
        }
        case IDM_QUIT:
            g_quit = true;
            break;
        default:
            break;
        }
    }

    void App::ToggleEnabled()
    {
        // Log and tray tip follow in the main loop, which also sees changes made by the calibration.
        std::lock_guard lock(m_state.mutex);
        m_state.enabled = !m_state.enabled;
        ++m_state.version;
    }

    void App::ToggleTestPattern(bool cycle)
    {
        std::lock_guard lock(m_state.mutex);
        if (cycle)
            m_state.testPattern = (m_state.testPattern + 1) % kPatternCount;
        else
            m_state.testPattern = m_state.testPattern != kPatternOff ? kPatternOff : kPatternGeometry;
        ++m_state.version;
    }

    void App::StartCalibration()
    {
        if (m_calibration)
            return;
        const std::wstring display = m_overlay ? m_overlay->Output().deviceName : (m_displaySpec.empty() ? L"(automatic)" : m_displaySpec);
        m_calibration = std::make_unique<Calibration>(m_state, m_options.configPath, display, m_calibrationBlocksAllKeys);
        std::wstring error;
        if (!m_calibration->Start(error))
        {
            Log(error);
            m_calibration.reset();
            return;
        }
        Log(L"Calibration started.");
    }

    int App::RunSelfTest()
    {
        int failures = 0;
        const RECT& r = m_overlay->Output().rect;
        Log(L"Self-test: " + m_overlay->Output().deviceName);

        // 1. clicks must pass through the overlay
        const POINT center{ (r.left + r.right) / 2, (r.top + r.bottom) / 2 };
        const HWND hit = WindowFromPoint(center);
        const bool clickThrough = hit != m_overlay->Window();
        Log(std::wstring(L"  Mouse clicks pass through the overlay: ") + (clickThrough ? L"yes" : L"NO"));
        failures += clickThrough ? 0 : 1;

        // 2. the cursor shape must still be readable while the system cursor is hidden
        CURSORINFO before{ sizeof(before) };
        GetCursorInfo(&before);
        const bool wasHidden = m_cursorHider.Hidden();
        m_cursorHider.SetHidden(true);
        Sleep(50);
        CURSORINFO after{ sizeof(after) };
        GetCursorInfo(&after);
        const bool hiddenNow = m_cursorHider.Hidden();
        m_cursorHider.SetHidden(wasHidden);
        wchar_t text[256];
        swprintf_s(text, L"  Cursor before: flags=%u handle=%p  hidden (%s): flags=%u handle=%p", before.flags, before.hCursor,
                   hiddenNow ? L"ok" : L"ERROR", after.flags, after.hCursor);
        Log(text);
        const bool cursorOk = hiddenNow && (!(before.flags & CURSOR_SHOWING) || ((after.flags & CURSOR_SHOWING) && after.hCursor));
        Log(std::wstring(L"  Mouse pointer can be hidden and drawn by the overlay: ") + (cursorOk ? L"yes" : L"NO"));
        failures += cursorOk ? 0 : 1;

        // 3. the overlay must not appear in its own capture (otherwise feedback loop)
        bool excluded = false;
        std::wstring error;
        if (m_overlay->ProbeCaptureExclusion(excluded, error))
        {
            Log(std::wstring(L"  Overlay excluded from capture: ") + (excluded ? L"yes" : L"NO"));
            failures += excluded ? 0 : 1;
        }
        else
        {
            Log(L"  Capture test failed: " + error);
            ++failures;
        }
        return failures;
    }

    int App::Run()
    {
        SetProcessShutdownParameters(0x3FF, 0);  // get WM_ENDSESSION early
        m_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kControlClass;
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP));
        RegisterClassExW(&wc);
        WNDCLASSEXW menuClass{ sizeof(menuClass) };
        menuClass.lpfnWndProc = MenuOwnerProc;
        menuClass.hInstance = wc.hInstance;
        menuClass.lpszClassName = kMenuClass;
        RegisterClassExW(&menuClass);
        m_control = CreateWindowExW(0, kControlClass, L"DesktopWarp", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, this);
        if (!m_control)
        {
            Log(L"Could not create the control window.");
            return 1;
        }

        if (!LoadSettings(true))
        {
            DestroyWindow(m_control);
            return 2;
        }

        const struct
        {
            int id;
            UINT key;
        } hotkeys[] = { { HK_TOGGLE, 'W' }, { HK_TESTPATTERN, 'T' }, { HK_CALIBRATE, 'K' }, { HK_QUIT, 'Q' } };
        for (const auto& hk : hotkeys)
        {
            if (!RegisterHotKey(m_control, hk.id, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, hk.key))
                Log(std::wstring(L"Hotkey Ctrl+Alt+Shift+") + static_cast<wchar_t>(hk.key) + L" is already in use.");
        }

        AddTrayIcon();
        if (!m_cursorHider.Init())
            Log(L"Warning: Magnification API not available, the normal mouse pointer stays visible as well.");
        if (m_options.calibrate)
            StartCalibration();

        const ULONGLONG start = GetTickCount64();
        int selftestFailures = -1;
        bool snapshotDone = false;
        ULONGLONG measureStart = 0;
        unsigned measureRendered = 0, measureCaptured = 0;

        while (!g_quit)
        {
            {
                SlowSection slow(L"Window messages");
                MSG msg;
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
                {
                    if (msg.message == WM_QUIT)
                        g_quit = true;
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            if (g_quit)
                break;

            const ULONGLONG now = GetTickCount64();
            if (m_options.duration > 0 && now - start >= static_cast<ULONGLONG>(m_options.duration * 1000.0))
                break;
            if (m_calibration && m_calibration->Finished())
            {
                m_calibration.reset();
                Log(L"Calibration finished.");
            }
            {
                SlowSection slow(L"Checking the INI and LUT files");
                CheckConfigChanged();
            }

            WarpParams params;
            bool enabled;
            OverlayView view;
            std::vector<OsdLine> osd;
            int osdPosition;
            bool linearLight;
            int filter;
            bool antiRinging;
            bool lutOn;
            {
                std::lock_guard lock(m_state.mutex);
                lutOn = m_state.lutOn;
                params = m_state.params;
                enabled = m_state.enabled;
                view.testPattern = m_state.testPattern;
                view.crosshair = m_state.crosshair;
                view.gridMarkers = m_state.gridMarkers;
                view.gridSelected = m_state.gridSelected;
                osd = m_state.osd;
                osdPosition = m_state.osdPosition;
                linearLight = m_state.linearLight;
                filter = m_state.filter;
                antiRinging = m_state.antiRinging;
            }
            if (enabled != m_shownEnabled)
            {
                m_shownEnabled = enabled;
                Log(enabled ? L"Warp on." : L"Warp off.");
                UpdateTrayTip();
            }
            if (lutOn != m_shownLutOn)
            {
                m_shownLutOn = lutOn;
                if (AnyLut())
                    Log(lutOn ? L"3D LUT switched on." : L"3D LUT switched off.");
            }
            {
                SlowSection slow(L"Process check (anamorphicOffProcesses, lutOffProcesses)");
                UpdateProcessPauses(params.anamorphicFactor);
            }
            if (!m_anamorphicPausedBy.empty())
                params.anamorphicFactor = 1.0;

            if (!enabled)
            {
                // While calibrating the overlay stays and shows the unwarped image with the OSD for comparison.
                if (m_calibration)
                    params = WarpParams{};
                else
                {
                    if (m_overlay)
                        DestroyOverlay();
                    Idle(100);
                    continue;
                }
            }
            if (m_rebuild)
            {
                m_rebuild = false;
                DestroyOverlay();
                m_nextRetry = now + 300;
            }
            if (!m_overlay)
            {
                if (now < m_nextRetry || !CreateOverlay())
                {
                    if (now >= m_nextRetry)
                        m_nextRetry = now + 1000;
                    Idle(50);
                    continue;
                }
            }

            {
                SlowSection slow(L"Canvas check");
                UpdateCanvas();
            }
            if (m_rebuild)
                continue;

            std::wstring error;
            m_overlay->SetAntiAliasing(m_antiAliasing);
            m_overlay->SetLinearLight(linearLight);
            const FilterInfo& filterInfo = GetFilterTable()[static_cast<size_t>(std::clamp(filter, 0, static_cast<int>(GetFilterTable().size()) - 1))];
            m_overlay->SetFilter(static_cast<float>(filterInfo.b), static_cast<float>(filterInfo.c), filterInfo.lanczos);
            m_overlay->SetAntiRinging(antiRinging);
            m_overlay->SetLuts(m_luts[0].lut, m_luts[1].lut, lutOn && m_lutPausedBy.empty());
            if (m_overlay->LutUploadFailed() != m_lutUploadFailed)
            {
                m_lutUploadFailed = m_overlay->LutUploadFailed();
                PublishLutState();
            }
            m_overlay->SetOsd(osd, osdPosition);
            if (m_calibration)
            {
                // what is rendered, for the mouse in the grid calibration (the test pattern is not squeezed by the lens)
                std::lock_guard lock(m_state.mutex);
                m_state.overlayActive = true;
                m_state.rendered = params;
                if (view.testPattern != kPatternOff)
                    m_state.rendered.anamorphicFactor = 1.0;
                m_state.canvas = m_overlay->GetCanvas();
                m_state.output = m_overlay->Output().rect;
            }
            const Overlay::Status status = m_overlay->Tick(params, view, 8, error);
            if (status != Overlay::Status::Ok)
            {
                LogError(error);
                DestroyOverlay();
                m_nextRetry = now + (status == Overlay::Status::Lost ? 250 : 1000);
                continue;
            }
            m_cursorHider.SetHidden(m_overlay->Visible() && m_overlay->CursorInside());

            if (!m_options.snapshotPath.empty() && !snapshotDone && m_overlay->FramesRendered() > 0 && GetTickCount64() - m_overlayCreated > 1500)
            {
                snapshotDone = true;
                POINT cursorPos{};
                GetCursorPos(&cursorPos);
                if (m_overlay->SaveSnapshot(m_options.snapshotPath, error))
                    Log(L"Snapshot saved: " + m_options.snapshotPath + L" (mouse pointer at " + std::to_wstring(cursorPos.x) + L"," +
                        std::to_wstring(cursorPos.y) + L")");
                else
                    Log(L"Snapshot: " + error);
            }

            if (m_options.selftest && selftestFailures < 0 && m_overlay->FramesRendered() > 0 && GetTickCount64() - m_overlayCreated > 1000)
            {
                selftestFailures = RunSelfTest();
                measureStart = GetTickCount64();
                measureRendered = m_overlay->FramesRendered();
                measureCaptured = m_overlay->FramesCaptured();
            }
        }

        if (m_options.selftest)
        {
            if (selftestFailures < 0)
            {
                Log(L"Self-test: overlay did not become active.");
                selftestFailures = 1;
            }
            else if (m_overlay)
            {
                const double seconds = (GetTickCount64() - measureStart) / 1000.0;
                wchar_t text[160];
                swprintf_s(text, L"  Next %.1f s: %u frames captured, %u rendered (%.1f fps)", seconds,
                           m_overlay->FramesCaptured() - measureCaptured, m_overlay->FramesRendered() - measureRendered,
                           seconds > 0 ? (m_overlay->FramesRendered() - measureRendered) / seconds : 0.0);
                Log(text);
            }
            Log(selftestFailures == 0 ? L"Self-test passed." : L"Self-test FAILED.");
        }

        CloseMenu();
        if (m_calibration)
            m_calibration->Stop();
        m_calibration.reset();
        DestroyOverlay();
        if (m_trayAdded)
        {
            NOTIFYICONDATAW nid{ sizeof(nid) };
            nid.hWnd = m_control;
            nid.uID = 1;
            Shell_NotifyIconW(NIM_DELETE, &nid);
        }
        if (m_trayIcon)
            DestroyIcon(m_trayIcon);
        for (const auto& hk : hotkeys)
            UnregisterHotKey(m_control, hk.id);
        DestroyWindow(m_control);
        Log(L"Exited.");
        return m_options.selftest ? (selftestFailures == 0 ? 0 : 1) : 0;
    }
}

int RunApp(const AppOptions& options)
{
    App app(options);
    return app.Run();
}

void RequestQuit()
{
    g_quit = true;
}
