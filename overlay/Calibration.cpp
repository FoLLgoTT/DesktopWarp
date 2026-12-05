#include "Calibration.h"

#include "Config.h"
#include "Log.h"

#include <algorithm>
#include <cmath>
#include <future>

namespace
{
    // The hook procedure has no context parameter; only one calibration runs at a time.
    std::atomic<Calibration*> g_active{ nullptr };

    double ClampParam(const ParamInfo& info, double value)
    {
        value = std::round(value * 1e6) / 1e6;
        return std::max(value, info.minimum);
    }

    bool KeyDown(int vk)
    {
        return (GetAsyncKeyState(vk) & 0x8000) != 0;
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
    Calibration* expected = nullptr;
    if (!g_active.compare_exchange_strong(expected, this))
    {
        error = L"The calibration is already running.";
        m_finished = true;
        return false;
    }
    std::promise<bool> started;
    auto result = started.get_future();
    m_thread = std::thread([this, &started] {
        m_threadId = GetCurrentThreadId();
        m_hook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardProc, GetModuleHandleW(nullptr), 0);
        started.set_value(m_hook != nullptr);
        if (m_hook)
            ThreadMain();
    });
    if (!result.get())
    {
        m_thread.join();
        g_active = nullptr;
        error = L"Could not install the keyboard hook for the calibration: " + HrText(HRESULT_FROM_WIN32(GetLastError()));
        m_finished = true;
        return false;
    }
    return true;
}

void Calibration::Stop()
{
    if (!m_thread.joinable())
        return;
    if (!m_finished)
        PostThreadMessageW(m_threadId, WM_QUIT, 0, 0);
    m_thread.join();
}

bool Calibration::IsCalibrationKey(DWORD vk)
{
    switch (vk)
    {
    case VK_UP:
    case VK_DOWN:
    case VK_LEFT:
    case VK_RIGHT:
    case 'R':
    case '0':
    case VK_NUMPAD0:
    case 'T':
    case 'W':
    case 'S':
    case 'P':
    case 'Q':
    case VK_ESCAPE:
        return true;
    default:
        return false;
    }
}

LRESULT CALLBACK Calibration::KeyboardProc(int code, WPARAM wParam, LPARAM lParam)
{
    Calibration* self = g_active;
    if (code == HC_ACTION && self)
    {
        const auto* key = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        // Combinations with Alt or the Windows key pass through (global hotkeys such as Ctrl+Alt+Shift+K, Alt+Tab).
        const bool passThrough = (key->flags & LLKHF_ALTDOWN) || KeyDown(VK_LWIN) || KeyDown(VK_RWIN);
        if (!passThrough && IsCalibrationKey(key->vkCode))
        {
            if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN)
                self->HandleKey(key->vkCode);
            return 1;  // swallow key down and up: the key belongs to the calibration while it is open
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

void Calibration::HandleKey(DWORD vk)
{
    const auto& table = GetParamTable();
    const ParamInfo& info = table[m_selected];
    const bool shift = KeyDown(VK_SHIFT);
    const bool ctrl = KeyDown(VK_CONTROL);
    {
        std::lock_guard lock(m_state.mutex);
        const unsigned before = m_state.version;
        switch (vk)
        {
        case VK_UP:
            m_selected = (m_selected + table.size() - 1) % table.size();
            break;
        case VK_DOWN:
            m_selected = (m_selected + 1) % table.size();
            break;
        case VK_LEFT:
        case VK_RIGHT:
        {
            double step = info.step * (shift ? 0.1 : 1.0) * (ctrl ? 10.0 : 1.0);
            if (vk == VK_LEFT)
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
            m_message = SaveParams(m_configPath, m_state.params, error) ? L"Saved to " + m_configPath : error;
            break;
        }
        case 'P':
            m_position = (m_position + 1) % 3;
            break;
        case 'Q':
        case VK_ESCAPE:
            m_close = true;
            break;
        default:
            break;
        }
        if (m_state.version != before)
            m_message.clear();
    }
    UpdateOsd();
}

void Calibration::UpdateOsd()
{
    using Kind = OsdLine::Kind;
    std::lock_guard lock(m_state.mutex);
    const auto& table = GetParamTable();
    std::vector<OsdLine> lines;
    auto add = [&](Kind kind, std::wstring text = {}) {
        OsdLine line;
        line.kind = kind;
        line.text = std::move(text);
        lines.push_back(std::move(line));
    };

    std::wstring display = m_state.display.empty() ? m_displayName : m_state.display;
    if (display.rfind(L"\\\\.\\", 0) == 0)
        display.erase(0, 4);
    add(Kind::Title, L"DesktopWarp calibration \x2013 " + display);
    if (!m_state.canvasInfo.empty())
        add(Kind::Hint, m_state.canvasInfo);
    add(Kind::Hint, L"HDR: " + (m_state.hdrInfo.empty() ? std::wstring(L"-") : m_state.hdrInfo));
    add(Kind::Gap);
    for (size_t i = 0; i < table.size(); ++i)
    {
        const ParamInfo& info = table[i];
        const double v = m_state.params.*info.member;
        const double range = info.barMaximum - info.barMinimum;
        // value with 2 to 4 decimals
        wchar_t text[32];
        swprintf_s(text, L"%.4f", v);
        std::wstring value = text;
        while (value.size() > 4 && value.back() == L'0' && value[value.size() - 3] != L'.')
            value.pop_back();
        OsdLine line;
        line.kind = Kind::Param;
        line.text = info.label;
        line.value = value;
        line.bar = static_cast<float>(std::clamp((v - info.barMinimum) / range, 0.0, 1.0));
        line.origin = static_cast<float>(std::clamp((info.defaultValue - info.barMinimum) / range, 0.0, 1.0));
        line.selected = i == m_selected;
        lines.push_back(std::move(line));
    }
    add(Kind::Gap);
    std::wstring status = L"Warp: ";
    status += m_state.enabled ? L"on" : L"OFF (unwarped for comparison)";
    status += L"     Test pattern: ";
    status += m_state.testPattern ? L"on" : L"off";
    if (m_state.params.anamorphicFactor != 1.0)
        status += L"     Anamorphic: " + (m_state.anamorphicPausedBy.empty() ? std::wstring(L"on") : L"off while " + m_state.anamorphicPausedBy + L" runs");
    add(Kind::Text, status);
    if (!m_message.empty())
        add(Kind::Text, m_message);
    add(Kind::Gap);
    add(Kind::Hint, L"\x2191\x2193 select     \x2190\x2192 change (Shift fine, Ctrl coarse)     R reset     0 reset all");
    add(Kind::Hint, L"T test pattern     W warp on/off     S save     P move panel     Esc close");
    m_state.osd = std::move(lines);
    m_state.osdPosition = m_position;
}

void Calibration::ThreadMain()
{
    unsigned shownVersion = m_state.version;
    UpdateOsd();

    bool quit = false;
    while (!quit && !m_close)
    {
        // the hook procedure is called while this thread waits for and processes messages
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT);
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT)
                quit = true;
            DispatchMessageW(&msg);
        }
        // changes from elsewhere: tray menu, hotkeys, configuration file, canvas, HDR
        if (m_state.version != shownVersion)
        {
            shownVersion = m_state.version;
            UpdateOsd();
        }
    }

    UnhookWindowsHookEx(m_hook);
    m_hook = nullptr;
    g_active = nullptr;
    {
        // leave the normal view: OSD and test pattern off, warp on again (W only compares while calibrating)
        std::lock_guard lock(m_state.mutex);
        m_state.osd.clear();
        if (m_state.testPattern || !m_state.enabled)
        {
            m_state.testPattern = false;
            m_state.enabled = true;
            ++m_state.version;
        }
    }
    m_finished = true;
}
