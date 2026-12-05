#include "Calibration.h"

#include "Config.h"
#include "CursorHider.h"
#include "Log.h"
#include "resource.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
    double ClampParam(const ParamInfo& info, double value)
    {
        value = std::round(value * 1e6) / 1e6;
        return std::max(value, info.minimum);
    }

    BOOL WINAPI ConsoleCtrlHandler(DWORD type)
    {
        if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT)
            return TRUE;
        // Closing the console window terminates the process: make sure the cursor comes back.
        CursorHider::EmergencyShow();
        return FALSE;
    }

    void Write(HANDLE out, const std::wstring& text)
    {
        DWORD written = 0;
        WriteConsoleW(out, text.c_str(), static_cast<DWORD>(text.size()), &written, nullptr);
    }
}

Calibration::Calibration(SharedState& state, std::wstring configPath, std::wstring displayName)
    : m_state(state), m_configPath(std::move(configPath)), m_displayName(std::move(displayName))
{
}

Calibration::~Calibration()
{
    Stop();
}

bool Calibration::Start(std::wstring& error)
{
    // Detach from a parent console, if any (its shell reads the same input); the log goes there again afterwards.
    LogSuspendConsole();
    FreeConsole();
    if (!AllocConsole())
    {
        LogResumeConsole();
        error = L"Could not open the console.";
        m_finished = true;
        return false;
    }
    SetConsoleTitleW(L"DesktopWarp Calibration");
    SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);
    if (HWND console = GetConsoleWindow())
    {
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        const UINT dpi = GetDpiForSystem();
        auto icon = [&](int metricX, int metricY) {
            return LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetricsForDpi(metricX, dpi),
                              GetSystemMetricsForDpi(metricY, dpi), LR_SHARED);
        };
        SendMessageW(console, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon(SM_CXSMICON, SM_CYSMICON)));
        SendMessageW(console, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon(SM_CXICON, SM_CYICON)));
        if (HMENU menu = GetSystemMenu(console, FALSE))
            DeleteMenu(menu, SC_CLOSE, MF_BYCOMMAND);
        SetForegroundWindow(console);
    }
    m_thread = std::thread(&Calibration::ThreadMain, this);
    return true;
}

void Calibration::Stop()
{
    m_stop = true;
    if (m_thread.joinable())
        m_thread.join();
}

void Calibration::ThreadMain()
{
    HANDLE in = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    HANDLE out = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    SetConsoleMode(out, ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    SetConsoleMode(in, ENABLE_EXTENDED_FLAGS);

    const auto& table = GetParamTable();
    size_t selected = 0;
    std::wstring message;
    unsigned shownVersion = ~0u;
    bool redraw = true;

    while (!m_stop)
    {
        if (redraw || m_state.version != shownVersion)
        {
            WarpParams params;
            bool enabled, testPattern;
            std::wstring canvasInfo, anamorphicPausedBy;
            {
                std::lock_guard lock(m_state.mutex);
                params = m_state.params;
                enabled = m_state.enabled;
                testPattern = m_state.testPattern;
                canvasInfo = m_state.canvasInfo;
                anamorphicPausedBy = m_state.anamorphicPausedBy;
                shownVersion = m_state.version;
            }
            std::wstring screen = L"\x1b[2J\x1b[H\x1b[?25l";
            screen += L"DesktopWarp Calibration - " + m_displayName + L"\r\n" + m_configPath + L"\r\n" + canvasInfo + L"\r\n\r\n";
            screen += L"  Up/Down       select parameter\r\n";
            screen += L"  Left/Right    change value (Shift = fine, Ctrl = coarse)\r\n";
            screen += L"  R  reset parameter            0  reset all\r\n";
            screen += L"  T  test pattern on/off        W  warp on/off\r\n";
            screen += L"  S  save to INI                Q/Esc  close calibration\r\n\r\n";
            for (size_t i = 0; i < table.size(); ++i)
            {
                wchar_t line[128];
                swprintf_s(line, L"%s %-22s %10.4f\r\n", i == selected ? L" >" : L"  ", table[i].name, params.*table[i].member);
                screen += line;
            }
            screen += L"\r\n  Warp: ";
            screen += enabled ? L"on" : L"OFF";
            screen += L"    Test pattern: ";
            screen += testPattern ? L"on" : L"off";
            if (params.anamorphicFactor != 1.0)
                screen += L"    Anamorphic: " + (anamorphicPausedBy.empty() ? std::wstring(L"on") : L"off while " + anamorphicPausedBy + L" runs");
            screen += L"\r\n\r\n" + message;
            Write(out, screen);
            redraw = false;
        }

        if (WaitForSingleObject(in, 100) != WAIT_OBJECT_0)
            continue;
        INPUT_RECORD records[16];
        DWORD count = 0;
        if (!ReadConsoleInputW(in, records, ARRAYSIZE(records), &count))
            break;

        bool close = false;
        for (DWORD r = 0; r < count; ++r)
        {
            if (records[r].EventType != KEY_EVENT || !records[r].Event.KeyEvent.bKeyDown)
                continue;
            const auto& key = records[r].Event.KeyEvent;
            const bool shift = key.dwControlKeyState & SHIFT_PRESSED;
            const bool ctrl = key.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED);
            const ParamInfo& info = table[selected];
            redraw = true;

            std::lock_guard lock(m_state.mutex);
            const unsigned before = m_state.version;
            switch (key.wVirtualKeyCode)
            {
            case VK_UP:
                selected = (selected + table.size() - 1) % table.size();
                break;
            case VK_DOWN:
                selected = (selected + 1) % table.size();
                break;
            case VK_LEFT:
            case VK_RIGHT:
            {
                double step = info.step * (shift ? 0.1 : 1.0) * (ctrl ? 10.0 : 1.0);
                if (key.wVirtualKeyCode == VK_LEFT)
                    step = -step;
                m_state.params.*info.member = ClampParam(info, m_state.params.*info.member + step);
                ++m_state.version;
                break;
            }
            case 'R':
                m_state.params.*info.member = info.defaultValue;
                ++m_state.version;
                break;
            case '0':
            case VK_NUMPAD0:
                m_state.params = WarpParams{};
                ++m_state.version;
                break;
            case 'T':
                m_state.testPattern = !m_state.testPattern;
                ++m_state.version;
                break;
            case 'W':
                m_state.enabled = !m_state.enabled;
                ++m_state.version;
                break;
            case 'S':
            {
                std::wstring error;
                message = SaveParams(m_configPath, m_state.params, error) ? L"Saved." : error;
                break;
            }
            case 'Q':
            case VK_ESCAPE:
                close = true;
                break;
            default:
                redraw = false;
                break;
            }
            if (m_state.version != before)
                message.clear();
        }
        if (close)
            break;
    }

    {
        std::lock_guard lock(m_state.mutex);
        if (m_state.testPattern)
        {
            m_state.testPattern = false;
            ++m_state.version;
        }
    }
    Write(out, L"\x1b[?25h");
    CloseHandle(in);
    CloseHandle(out);
    SetConsoleCtrlHandler(ConsoleCtrlHandler, FALSE);
    FreeConsole();
    LogResumeConsole();
    m_finished = true;
}
