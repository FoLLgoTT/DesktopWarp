#include "Calibration.h"

#include "Config.h"
#include "Log.h"
#include "WarpShader.h"

#include <algorithm>
#include <cmath>
#include <future>
#include <memory>

namespace
{
    // Posted by the keyboard hook to the calibration thread: wParam = virtual key, lParam = modifier flags.
    // The hook procedure itself must return quickly, otherwise Windows removes it without notice.
    constexpr UINT kKeyMessage = WM_APP + 1;
    constexpr LPARAM kShiftFlag = 1;
    constexpr LPARAM kCtrlFlag = 2;

    // The hook procedures have no context parameter; only one calibration runs at a time.
    std::atomic<Calibration*> g_active{ nullptr };

    int GridPoints(const WarpParams& p)
    {
        return p.gridSize * p.gridSize;
    }
    constexpr size_t kMaxUndo = 200;

    const wchar_t* const kPatternNames[] = { L"off", L"geometry", L"convergence", L"white", L"gray" };
    static_assert(std::size(kPatternNames) == kPatternCount);

    double ClampParam(const ParamInfo& info, double value)
    {
        value = std::round(value * 1e6) / 1e6;
        return std::max(value, info.minimum);
    }

    bool KeyDown(int vk)
    {
        return (GetAsyncKeyState(vk) & 0x8000) != 0;
    }

    // value with 2 to 4 decimals
    std::wstring FormatValue(double v)
    {
        wchar_t text[32];
        swprintf_s(text, L"%.4f", v);
        std::wstring value = text;
        while (value.size() > 4 && value.back() == L'0' && value[value.size() - 3] != L'.')
            value.pop_back();
        return value;
    }

    // canvas size in pixels; 1x1 until the overlay has detected it
    void CanvasPixels(const Canvas& canvas, double& width, double& height)
    {
        width = canvas.width > 1.0 ? canvas.width : 1920.0;
        height = canvas.height > 1.0 ? canvas.height : 1080.0;
    }
}

Calibration::Calibration(SharedState& state, std::wstring configPath, std::wstring displayName, bool blockAllKeys)
    : m_state(state), m_configPath(std::move(configPath)), m_displayName(std::move(displayName)), m_blockAllKeys(blockAllKeys)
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
    {
        std::lock_guard lock(m_state.mutex);
        m_savedEnabled = m_state.enabled;
        m_savedTestPattern = m_state.testPattern;
        m_savedCrosshair = m_state.crosshair;
    }
    // shared: the thread may still be inside set_value when this function has returned
    auto started = std::make_shared<std::promise<DWORD>>();  // 0 = hook installed, otherwise the error code
    auto result = started->get_future();
    m_thread = std::thread([this, started] {
        m_threadId = GetCurrentThreadId();
        m_hook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardProc, GetModuleHandleW(nullptr), 0);
        const DWORD hookError = m_hook ? 0 : GetLastError();  // thread-local, read it here
        started->set_value(m_hook ? 0 : (hookError != 0 ? hookError : ERROR_GEN_FAILURE));
        if (m_hook)
            ThreadMain();
    });
    if (const DWORD hookError = result.get(); hookError != 0)
    {
        m_thread.join();
        g_active = nullptr;
        error = L"Could not install the keyboard hook for the calibration: " + HrText(HRESULT_FROM_WIN32(hookError));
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

bool Calibration::IsCalibrationKey(DWORD vk, bool ctrl) const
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
    case 'G':
    case 'X':
    case 'L':
    case 'Q':
    case VK_ESCAPE:
        return true;
    case VK_RETURN:
    case VK_SPACE:
        return true;  // no function, but would trigger the focused button or dialog in the background
    case 'Z':
        return ctrl;  // Ctrl+Z: undo
    case VK_TAB:
    case VK_ADD:
    case VK_SUBTRACT:
    case VK_OEM_PLUS:
    case VK_OEM_MINUS:
        return m_gridMode;  // next grid point, grid size
    default:
        return false;
    }
}

bool Calibration::AlwaysPassesThrough(DWORD vk)
{
    switch (vk)
    {
    // modifiers: blocking them would also hide them from GetAsyncKeyState (Shift = fine, Ctrl = coarse)
    case VK_SHIFT:
    case VK_LSHIFT:
    case VK_RSHIFT:
    case VK_CONTROL:
    case VK_LCONTROL:
    case VK_RCONTROL:
    case VK_MENU:
    case VK_LMENU:
    case VK_RMENU:
    case VK_LWIN:
    case VK_RWIN:
    case VK_CAPITAL:
    case VK_NUMLOCK:
    case VK_SCROLL:
    case VK_SNAPSHOT:
        return true;
    default:
        return vk >= VK_VOLUME_MUTE && vk <= VK_MEDIA_PLAY_PAUSE;  // volume and media keys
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
        const bool ctrl = KeyDown(VK_CONTROL);
        if (!passThrough && self->IsCalibrationKey(key->vkCode, ctrl))
        {
            // handled on the calibration thread after the hook returns (saving the INI can take a while)
            if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN)
                PostThreadMessageW(self->m_threadId, kKeyMessage, key->vkCode,
                                   (KeyDown(VK_SHIFT) ? kShiftFlag : 0) | (ctrl ? kCtrlFlag : 0));
            return 1;  // swallow key down and up: the key belongs to the calibration while it is open
        }
        if (!passThrough && self->m_blockAllKeys && !AlwaysPassesThrough(key->vkCode))
            return 1;  // calibrationKeys=all: nothing reaches the programs in the background
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

LRESULT CALLBACK Calibration::MouseProc(int code, WPARAM wParam, LPARAM lParam)
{
    Calibration* self = g_active;
    if (code == HC_ACTION && self)
    {
        const auto* mouse = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        if (self->HandleMouse(wParam, mouse->pt))
            return 1;
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

void Calibration::PushUndo(int target)
{
    // Repeated changes of the same thing (a held arrow key) become one undo step.
    const ULONGLONG now = GetTickCount64();
    if (target != m_undoTarget || now - m_undoTime > 1500 || m_undo.empty())
    {
        if (m_undo.size() >= kMaxUndo)
            m_undo.erase(m_undo.begin());
        m_undo.push_back({ m_state.params, m_state.linearLight, m_state.filter, m_state.antiRinging });
    }
    m_undoTarget = target;
    m_undoTime = now;
}

size_t Calibration::RowCount() const
{
    return GetParamTable().size() + 3;
}

void Calibration::MoveGridPoint(int index, double dx, double dy)
{
    m_state.params.grid[index * 2] = std::round((m_state.params.grid[index * 2] + dx) * 1e6) / 1e6;
    m_state.params.grid[index * 2 + 1] = std::round((m_state.params.grid[index * 2 + 1] + dy) * 1e6) / 1e6;
    ++m_state.version;
}

void Calibration::SetGridMode(bool on)
{
    if (on == m_gridMode)
        return;
    m_gridMode = on;
    m_dragging = false;
    if (on)
    {
        // the mouse drags grid points; clicks elsewhere pass through
        m_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(nullptr), 0);
        if (!m_mouseHook)
            m_message = L"Mouse not available (hook failed), use the keys.";
        std::lock_guard lock(m_state.mutex);
        if (m_gridPoint >= GridPoints(m_state.params))
            m_gridPoint = GridPoints(m_state.params) / 2;
        if (m_state.testPattern == kPatternOff)
        {
            m_state.testPattern = kPatternGeometry;
            ++m_state.version;
        }
    }
    else if (m_mouseHook)
    {
        UnhookWindowsHookEx(m_mouseHook);
        m_mouseHook = nullptr;
    }
}

void Calibration::HandleKey(DWORD vk, bool shift, bool ctrl)
{
    const auto& table = GetParamTable();
    if (vk == 'G')
    {
        SetGridMode(!m_gridMode);
        UpdateOsd();
        return;
    }
    {
        std::lock_guard lock(m_state.mutex);
        const unsigned before = m_state.version;
        double canvasWidth, canvasHeight;
        CanvasPixels(m_state.canvas, canvasWidth, canvasHeight);
        switch (vk)
        {
        case VK_UP:
        case VK_DOWN:
        case VK_LEFT:
        case VK_RIGHT:
            if (m_gridMode)
            {
                // move the point by 2 canvas pixels (Shift 0.5, Ctrl 20)
                const double px = 2.0 * (shift ? 0.25 : 1.0) * (ctrl ? 10.0 : 1.0);
                const double dx = vk == VK_LEFT ? -px : vk == VK_RIGHT ? px : 0.0;
                const double dy = vk == VK_UP ? -px : vk == VK_DOWN ? px : 0.0;
                PushUndo(100 + m_gridPoint);
                MoveGridPoint(m_gridPoint, dx / canvasWidth, dy / canvasHeight);
            }
            else if (vk == VK_UP)
            {
                m_selected = (m_selected + RowCount() - 1) % RowCount();
            }
            else if (vk == VK_DOWN)
            {
                m_selected = (m_selected + 1) % RowCount();
            }
            else if (m_selected == table.size())
            {
                PushUndo(static_cast<int>(m_selected));
                m_state.linearLight = !m_state.linearLight;
                ++m_state.version;
            }
            else if (m_selected == table.size() + 1)
            {
                const int count = static_cast<int>(GetFilterTable().size());
                PushUndo(static_cast<int>(m_selected));
                m_state.filter = (m_state.filter + (vk == VK_LEFT ? count - 1 : 1)) % count;
                ++m_state.version;
            }
            else if (m_selected == table.size() + 2)
            {
                PushUndo(static_cast<int>(m_selected));
                m_state.antiRinging = !m_state.antiRinging;
                ++m_state.version;
            }
            else
            {
                const ParamInfo& info = table[m_selected];
                double step = info.step * (shift ? 0.1 : 1.0) * (ctrl ? 10.0 : 1.0);
                if (vk == VK_LEFT)
                    step = -step;
                PushUndo(static_cast<int>(m_selected));
                m_state.params.*info.member = ClampParam(info, m_state.params.*info.member + step);
                ++m_state.version;
            }
            break;
        case VK_TAB:
            m_gridPoint = (m_gridPoint + (shift ? GridPoints(m_state.params) - 1 : 1)) % GridPoints(m_state.params);
            break;
        case VK_ADD:
        case VK_SUBTRACT:
        case VK_OEM_PLUS:
        case VK_OEM_MINUS:
        {
            // more or fewer points; the shape of the correction is kept, the selection stays at about the same place
            const int oldSize = m_state.params.gridSize;
            const int newSize = std::clamp(oldSize + ((vk == VK_ADD || vk == VK_OEM_PLUS) ? 1 : -1), WarpParams::kMinGridSize,
                                           WarpParams::kMaxGridSize);
            if (newSize != oldSize)
            {
                PushUndo(-1);
                m_undoTarget = -1000;
                const Vec2 selected = GridPoint(oldSize, m_gridPoint % oldSize, m_gridPoint / oldSize);
                ResizeGrid(m_state.params, newSize);
                const int column = static_cast<int>(std::lround(selected.x * (newSize - 1)));
                const int row = static_cast<int>(std::lround(selected.y * (newSize - 1)));
                m_gridPoint = row * newSize + column;
                ++m_state.version;
            }
            break;
        }
        case 'R':
            PushUndo(-1);
            m_undoTarget = -1000;  // a reset is always its own undo step
            if (m_gridMode)
            {
                m_state.params.grid[m_gridPoint * 2] = 0.0;
                m_state.params.grid[m_gridPoint * 2 + 1] = 0.0;
            }
            else if (m_selected == table.size())
            {
                m_state.linearLight = Settings{}.linearLight;
            }
            else if (m_selected == table.size() + 1)
            {
                m_state.filter = Settings{}.filter;
            }
            else if (m_selected == table.size() + 2)
            {
                m_state.antiRinging = Settings{}.antiRinging;
            }
            else
            {
                m_state.params.*table[m_selected].member = table[m_selected].defaultValue;
            }
            ++m_state.version;
            break;
        case '0':
        case VK_NUMPAD0:
            PushUndo(-1);
            m_undoTarget = -1000;
            m_state.params = WarpParams{};
            m_state.linearLight = Settings{}.linearLight;
            m_state.filter = Settings{}.filter;
            m_state.antiRinging = Settings{}.antiRinging;
            ++m_state.version;
            break;
        case 'Z':
            if (m_undo.empty())
            {
                m_message = L"Nothing to undo.";
            }
            else
            {
                m_state.params = m_undo.back().params;
                m_state.linearLight = m_undo.back().linearLight;
                m_state.filter = m_undo.back().filter;
                m_state.antiRinging = m_undo.back().antiRinging;
                m_undo.pop_back();
                m_undoTarget = -1000;
                ++m_state.version;
            }
            break;
        case 'T':
            m_state.testPattern = (m_state.testPattern + 1) % kPatternCount;
            ++m_state.version;
            break;
        case 'X':
            m_state.crosshair = !m_state.crosshair;
            ++m_state.version;
            break;
        case 'W':
            m_state.enabled = !m_state.enabled;
            ++m_state.version;
            break;
        case 'L':
            if (m_state.lutLoaded)
            {
                m_state.lutOn = !m_state.lutOn;
                ++m_state.version;
            }
            else
            {
                m_message = m_state.lutInfo.empty() ? L"No 3D LUT configured (lutSdr, lutHdr in [Settings])." : L"3D LUT: " + m_state.lutInfo;
            }
            break;
        case 'S':
        {
            std::wstring error;
            const bool saved = SaveParams(m_configPath, m_state.params, error) &&
                               SaveImageSettings(m_configPath, m_state.linearLight, m_state.filter, m_state.antiRinging, error);
            m_message = saved ? L"Saved to " + m_configPath : error;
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
        if (m_state.version != before && vk != 'Z')
            m_message.clear();
        else if (vk == 'Z' && m_state.version != before)
            m_message = L"Undone (" + std::to_wstring(m_undo.size()) + L" more).";
    }
    UpdateOsd();
}

bool Calibration::HandleMouse(WPARAM message, POINT pt)
{
    if (!m_gridMode)
        return false;
    if (m_dragging)
    {
        // The button-up can get lost (e.g. UAC prompt or Ctrl+Alt+Del during the drag): end the drag when the button
        // is no longer held, otherwise every mouse movement would be swallowed. GetAsyncKeyState sees the physical
        // buttons, the hook the logical ones.
        if (message == WM_MOUSEMOVE && !KeyDown(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON))
        {
            m_dragging = false;
            return false;
        }
        if (message == WM_MOUSEMOVE)
        {
            // The pointer is held in place while dragging: it is part of the image and moves on the screen together
            // with the grid point. The attempted movement moves the point instead (Shift = finer).
            const double scale = KeyDown(VK_SHIFT) ? 0.25 : 1.0;
            {
                std::lock_guard lock(m_state.mutex);
                const double w = m_state.output.right - m_state.output.left, h = m_state.output.bottom - m_state.output.top;
                const Canvas& canvas = m_state.canvas;
                if (w > 0 && h > 0 && canvas.width > 1.0)
                {
                    // desktop pixels -> canvas units (the desktop may be scaled on the canvas)
                    const double dx = (pt.x - m_dragAnchor.x) * scale / w * canvas.desktop.width / canvas.width;
                    const double dy = (pt.y - m_dragAnchor.y) * scale / h * canvas.desktop.height / canvas.height;
                    MoveGridPoint(m_gridPoint, dx, dy);
                }
            }
            m_osdPending = true;  // after the hook returns
            return true;
        }
        if (message == WM_LBUTTONUP)
        {
            m_dragging = false;
            return true;
        }
        return message == WM_LBUTTONDOWN;
    }
    if (message != WM_LBUTTONDOWN)
        return false;

    // Hit test in desktop coordinates: where does the image content at each marker come from? The mouse pointer is
    // drawn into the desktop image as well, so it covers a marker on the screen exactly when it is at that position.
    int hit = -1;
    {
        std::lock_guard lock(m_state.mutex);
        const RECT& out = m_state.output;
        const double w = out.right - out.left, h = out.bottom - out.top;
        const Canvas& canvas = m_state.canvas;
        if (!m_state.overlayActive || !m_state.enabled || w <= 0 || h <= 0 || canvas.width <= 1.0)
            return false;
        const double radius = std::max(12.0, h / 40.0);
        double best = radius * radius;
        const int n = m_state.params.gridSize;
        for (int i = 0; i < n * n; ++i)
        {
            const Vec2 node = GridPoint(n, i % n, i / n);
            const Vec2 marker{ node.x + m_state.params.grid[i * 2], node.y + m_state.params.grid[i * 2 + 1] };
            const Vec2 desktopOut{ (marker.x * canvas.width - canvas.desktop.x) / canvas.desktop.width,
                                   (marker.y * canvas.height - canvas.desktop.y) / canvas.desktop.height };
            const Vec2 src = MapDesktopToSource(m_state.rendered, canvas, desktopOut);
            const double dx = out.left + src.x * w - pt.x, dy = out.top + src.y * h - pt.y;
            if (dx * dx + dy * dy < best)
            {
                best = dx * dx + dy * dy;
                hit = i;
            }
        }
        if (hit < 0)
            return false;
        PushUndo(-1);
        m_undoTarget = -1000;
        m_gridPoint = hit;
        m_dragging = true;
        m_dragAnchor = pt;
        m_message.clear();
    }
    m_osdPending = true;
    return true;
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
    auto addParam = [&](std::wstring label, std::wstring value, double v, double minimum, double maximum, double origin, bool selected) {
        OsdLine line;
        line.kind = Kind::Param;
        line.text = std::move(label);
        line.value = std::move(value);
        line.bar = static_cast<float>(std::clamp((v - minimum) / (maximum - minimum), 0.0, 1.0));
        line.origin = static_cast<float>(std::clamp((origin - minimum) / (maximum - minimum), 0.0, 1.0));
        line.selected = selected;
        lines.push_back(std::move(line));
    };

    std::wstring display = m_state.display.empty() ? m_displayName : m_state.display;
    if (display.rfind(L"\\\\.\\", 0) == 0)
        display.erase(0, 4);
    add(Kind::Title, (m_gridMode ? L"DesktopWarp grid \x2013 " : L"DesktopWarp calibration \x2013 ") + display);
    if (!m_state.canvasInfo.empty())
        add(Kind::Hint, m_state.canvasInfo);
    add(Kind::Hint, L"HDR: " + (m_state.hdrInfo.empty() ? std::wstring(L"-") : m_state.hdrInfo));
    add(Kind::Gap);

    if (m_gridMode)
    {
        double canvasWidth, canvasHeight;
        CanvasPixels(m_state.canvas, canvasWidth, canvasHeight);
        const int n = m_state.params.gridSize;
        m_gridPoint = std::clamp(m_gridPoint, 0, n * n - 1);  // the grid size may have changed (undo, INI)
        const int column = m_gridPoint % n, row = m_gridPoint / n;
        int used = 0;
        for (int i = 0; i < n * n; ++i)
            used += (m_state.params.grid[i * 2] != 0.0 || m_state.params.grid[i * 2 + 1] != 0.0) ? 1 : 0;
        add(Kind::Text, L"Point column " + std::to_wstring(column + 1) + L", row " + std::to_wstring(row + 1) + L"   (grid " +
                            std::to_wstring(n) + L" x " + std::to_wstring(n) + L", " + std::to_wstring(used) + L" points moved)");
        // offsets in canvas pixels, bar range +-5 % of the canvas height
        const double range = canvasHeight * 0.05;
        const double ox = m_state.params.grid[m_gridPoint * 2] * canvasWidth, oy = m_state.params.grid[m_gridPoint * 2 + 1] * canvasHeight;
        wchar_t text[32];
        swprintf_s(text, L"%+.1f px", ox);
        addParam(L"Offset X", text, ox, -range, range, 0.0, true);
        swprintf_s(text, L"%+.1f px", oy);
        addParam(L"Offset Y", text, oy, -range, range, 0.0, true);
    }
    else
    {
        for (size_t i = 0; i < table.size(); ++i)
        {
            const ParamInfo& info = table[i];
            const double v = m_state.params.*info.member;
            addParam(info.label, FormatValue(v), v, info.barMinimum, info.barMaximum, info.defaultValue, i == m_selected);
        }
        // image quality ([Settings], saved with S as well); the bar shows the choice, filled from the default
        const bool hdr = m_state.hdrInfo.rfind(L"on", 0) == 0;
        addParam(L"Linear light", m_state.linearLight ? (hdr ? L"on (HDR: always)" : L"on") : (hdr ? L"off (HDR: always on)" : L"off"),
                 m_state.linearLight ? 1.0 : 0.0, 0.0, 1.0, Settings{}.linearLight ? 1.0 : 0.0, m_selected == table.size());
        const auto& filters = GetFilterTable();
        const int filter = std::clamp(m_state.filter, 0, static_cast<int>(filters.size()) - 1);
        addParam(L"Filter", filters[static_cast<size_t>(filter)].label, filter, 0.0, static_cast<double>(filters.size() - 1), Settings{}.filter,
                 m_selected == table.size() + 1);
        const bool blurring = filters[static_cast<size_t>(filter)].b != 0.0;  // Mitchell: never overshoots, no effect
        addParam(L"Anti-ringing", m_state.antiRinging ? (blurring ? L"on (no effect with Mitchell)" : L"on") : L"off",
                 m_state.antiRinging ? 1.0 : 0.0, 0.0, 1.0, Settings{}.antiRinging ? 1.0 : 0.0, m_selected == table.size() + 2);
    }
    add(Kind::Gap);

    std::wstring status = L"Warp: ";
    status += m_state.enabled ? L"on" : L"OFF (unwarped for comparison)";
    status += L"     Test pattern: ";
    status += kPatternNames[std::clamp(m_state.testPattern, 0, kPatternCount - 1)];
    if (m_state.crosshair)
        status += L"     Crosshair";
    if (m_state.params.anamorphicFactor != 1.0)
        status += L"     Anamorphic: " + (m_state.anamorphicPausedBy.empty() ? std::wstring(L"on") : L"off while " + m_state.anamorphicPausedBy + L" runs");
    if (!m_state.lutInfo.empty())
    {
        status += L"     3D LUT: ";
        if (!m_state.lutLoaded)
            status += m_state.lutInfo;
        else if (!m_state.lutOn)
            status += L"OFF";
        else if (!m_state.lutPausedBy.empty())
            status += L"off while " + m_state.lutPausedBy + L" runs";
        else
            status += L"on (" + m_state.lutInfo + L")";
    }
    add(Kind::Text, status);
    if (!m_message.empty())
        add(Kind::Text, m_message);
    add(Kind::Gap);
    if (m_gridMode)
    {
        add(Kind::Hint, L"Mouse: drag a point (Shift fine)     Tab next point     \x2190\x2192\x2191\x2193 move (Shift fine, Ctrl coarse)");
        add(Kind::Hint, L"+/- more/fewer points     R reset point     0 reset all     Ctrl+Z undo     G back to the parameters");
    }
    else
    {
        add(Kind::Hint, L"\x2191\x2193 select     \x2190\x2192 change (Shift fine, Ctrl coarse)     R reset     0 reset all     Ctrl+Z undo");
        add(Kind::Hint, L"G grid (free-form correction with the mouse)");
    }
    add(Kind::Hint, L"T test pattern     X crosshair     W warp on/off     L 3D LUT on/off     S save     P move panel     Esc close");
    m_state.osd = std::move(lines);
    m_state.osdPosition = m_position;
    m_state.gridMarkers = m_gridMode;
    m_state.gridSelected = m_gridMode ? m_gridPoint : -1;
}

void Calibration::ThreadMain()
{
    unsigned shownVersion = m_state.version;
    UpdateOsd();

    bool quit = false;
    while (!quit && !m_close)
    {
        // the hook procedures are called while this thread waits for and processes messages
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT);
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT)
                quit = true;
            else if (msg.message == kKeyMessage && msg.hwnd == nullptr)
                HandleKey(static_cast<DWORD>(msg.wParam), (msg.lParam & kShiftFlag) != 0, (msg.lParam & kCtrlFlag) != 0);
            else
                DispatchMessageW(&msg);
        }
        // changes from elsewhere: tray menu, hotkeys, configuration file, canvas, HDR; mouse drags
        if (m_state.version != shownVersion || m_osdPending)
        {
            shownVersion = m_state.version;
            m_osdPending = false;
            UpdateOsd();
        }
    }

    SetGridMode(false);
    UnhookWindowsHookEx(m_hook);
    m_hook = nullptr;
    g_active = nullptr;
    {
        // back to the view from before the calibration: OSD off; warp, test pattern and crosshair as they were
        // (W, T and X only change them while calibrating)
        std::lock_guard lock(m_state.mutex);
        m_state.osd.clear();
        m_state.gridMarkers = false;
        m_state.gridSelected = -1;
        if (m_state.testPattern != m_savedTestPattern || m_state.crosshair != m_savedCrosshair || m_state.enabled != m_savedEnabled)
        {
            m_state.testPattern = m_savedTestPattern;
            m_state.crosshair = m_savedCrosshair;
            m_state.enabled = m_savedEnabled;
            ++m_state.version;
        }
    }
    m_finished = true;
}
