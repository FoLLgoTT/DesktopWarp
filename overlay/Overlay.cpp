#include "Overlay.h"

#include "Log.h"

#include <dxgi1_6.h>

#include <algorithm>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace
{
    const wchar_t kWindowClass[] = L"DesktopWarpWindow";
    constexpr int kMaxCursorSize = 256;

    LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        switch (msg)
        {
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ERASEBKGND:
            return 1;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
    }

    // Undocumented window bands, see https://blog.adeltax.com/window-z-order-in-windows-10/
    // Start menu, search and the taskbar (while the Start menu is open) live in bands above ZBID_DESKTOP, which
    // ordinary topmost windows cannot cover. ZBID_UIACCESS is above them but needs a UIAccess token.
    constexpr DWORD ZBID_DESKTOP = 1;
    constexpr DWORD ZBID_UIACCESS = 2;
    using CreateWindowInBandFn = HWND(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID, DWORD);
    using GetWindowBandFn = BOOL(WINAPI*)(HWND, DWORD*);

    bool HasUIAccess()
    {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
            return false;
        DWORD uiAccess = 0, size = 0;
        const bool ok = GetTokenInformation(token, TokenUIAccess, &uiAccess, sizeof(uiAccess), &size) != 0;
        CloseHandle(token);
        return ok && uiAccess != 0;
    }

    HWND CreateOverlayWindow(DWORD exStyle, const wchar_t* className, const wchar_t* title, const RECT& rect)
    {
        const HMODULE user32 = GetModuleHandleW(L"user32.dll");
        const int width = rect.right - rect.left, height = rect.bottom - rect.top;
        if (HasUIAccess())
        {
            if (const auto createInBand = reinterpret_cast<CreateWindowInBandFn>(GetProcAddress(user32, "CreateWindowInBand")))
            {
                if (const HWND hwnd = createInBand(exStyle, className, title, WS_POPUP, rect.left, rect.top, width, height, nullptr, nullptr,
                                                   GetModuleHandleW(nullptr), nullptr, ZBID_UIACCESS))
                    return hwnd;
            }
        }
        return CreateWindowExW(exStyle, className, title, WS_POPUP, rect.left, rect.top, width, height, nullptr, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
    }

    void LogWindowBand(HWND hwnd)
    {
        static DWORD logged = 0;
        const auto getBand = reinterpret_cast<GetWindowBandFn>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetWindowBand"));
        DWORD band = 0;
        if (!getBand || !getBand(hwnd, &band) || band == logged)
            return;
        logged = band;
        if (band == ZBID_UIACCESS)
            Log(L"Window band: UIAccess (Start menu, search and taskbar are warped as well).");
        else if (band == ZBID_DESKTOP)
            Log(L"Window band: desktop (no UIAccess, Start menu and search stay unwarped).");
        else
            Log(L"Window band: " + std::to_wstring(band) + L".");
    }

    bool RegisterOverlayClass()
    {
        static bool registered = false;
        if (registered)
            return true;
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = OverlayWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kWindowClass;
        wc.hCursor = nullptr;
        registered = RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
        return registered;
    }

    bool FindOutput(const std::wstring& deviceName, ComPtr<IDXGIAdapter1>& adapter, ComPtr<IDXGIOutput>& output)
    {
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
            return false;
        for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a)
        {
            for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o)
            {
                DXGI_OUTPUT_DESC desc{};
                if (SUCCEEDED(output->GetDesc(&desc)) && desc.AttachedToDesktop && _wcsicmp(desc.DeviceName, deviceName.c_str()) == 0)
                    return true;
                output.Reset();
            }
            adapter.Reset();
        }
        return false;
    }

    float HalfToFloat(uint16_t h)
    {
        const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
        const uint32_t exponent = (h >> 10) & 0x1Fu;
        const uint32_t mantissa = h & 0x3FFu;
        if (exponent == 0)  // zero / subnormal
        {
            const float value = std::ldexp(static_cast<float>(mantissa), -24);
            return sign ? -value : value;
        }
        const uint32_t bits = exponent == 31 ? (sign | 0x7F800000u | (mantissa << 13)) : (sign | ((exponent + 112) << 23) | (mantissa << 13));
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    // Linear scRGB value relative to SDR white -> 8-bit sRGB (highlights above SDR white are clipped).
    uint8_t LinearToSrgb8(float value)
    {
        value = std::clamp(value, 0.0f, 1.0f);
        const float srgb = value <= 0.0031308f ? value * 12.92f : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
        return static_cast<uint8_t>(std::lround(srgb * 255.0f));
    }

    // Renders the cursor with GDI over a black and over a white background into 32 bpp DIBs.
    bool GetCursorGeometry(HCURSOR cursor, int& width, int& height, POINT& hotspot)
    {
        ICONINFO info{};
        if (!GetIconInfo(cursor, &info))
            return false;
        BITMAP bm{};
        width = height = 0;
        if (info.hbmColor && GetObjectW(info.hbmColor, sizeof(bm), &bm))
        {
            width = bm.bmWidth;
            height = bm.bmHeight;
        }
        else if (info.hbmMask && GetObjectW(info.hbmMask, sizeof(bm), &bm))
        {
            width = bm.bmWidth;
            height = bm.bmHeight / 2;  // AND mask on top of XOR mask
        }
        hotspot = { static_cast<LONG>(info.xHotspot), static_cast<LONG>(info.yHotspot) };
        if (info.hbmColor)
            DeleteObject(info.hbmColor);
        if (info.hbmMask)
            DeleteObject(info.hbmMask);
        return true;
    }

    bool RenderCursorBitmaps(HCURSOR cursor, int width, int height, std::vector<uint8_t>& overBlack, std::vector<uint8_t>& overWhite)
    {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = width;
        bi.bmiHeader.biHeight = -height;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;

        HDC screen = GetDC(nullptr);
        HDC dc = CreateCompatibleDC(screen);
        ReleaseDC(nullptr, screen);
        if (!dc)
            return false;
        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib)
        {
            DeleteDC(dc);
            return false;
        }
        HGDIOBJ old = SelectObject(dc, dib);
        const size_t bytes = static_cast<size_t>(width) * height * 4;
        bool ok = true;
        for (int pass = 0; pass < 2 && ok; ++pass)
        {
            std::memset(bits, pass == 0 ? 0x00 : 0xFF, bytes);
            ok = DrawIconEx(dc, 0, 0, cursor, width, height, 0, nullptr, DI_NORMAL) != FALSE;
            GdiFlush();
            auto& target = pass == 0 ? overBlack : overWhite;
            target.assign(static_cast<uint8_t*>(bits), static_cast<uint8_t*>(bits) + bytes);
        }
        SelectObject(dc, old);
        DeleteObject(dib);
        DeleteDC(dc);
        return ok;
    }
}

std::vector<OutputInfo> EnumerateOutputs()
{
    std::vector<OutputInfo> result;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return result;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a)
    {
        DXGI_ADAPTER_DESC1 adapterDesc{};
        adapter->GetDesc1(&adapterDesc);
        ComPtr<IDXGIOutput> output;
        for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o)
        {
            DXGI_OUTPUT_DESC desc{};
            if (SUCCEEDED(output->GetDesc(&desc)) && desc.AttachedToDesktop)
                result.push_back({ desc.DeviceName, adapterDesc.Description, desc.DesktopCoordinates, desc.Rotation });
        }
    }
    std::sort(result.begin(), result.end(), [](const OutputInfo& a, const OutputInfo& b) { return a.deviceName < b.deviceName; });
    return result;
}

const OutputInfo* SelectOutput(const std::vector<OutputInfo>& outputs, const std::wstring& spec, std::wstring& error)
{
    if (outputs.empty())
    {
        error = L"No monitor found.";
        return nullptr;
    }
    if (spec.empty())
    {
        if (outputs.size() == 1)
            return &outputs[0];
        error = L"Several monitors found, please select one with --display or [Settings] display=... (see --list).";
        return nullptr;
    }
    wchar_t* end = nullptr;
    const long index = std::wcstol(spec.c_str(), &end, 10);
    if (end && *end == L'\0')
    {
        if (index >= 1 && static_cast<size_t>(index) <= outputs.size())
            return &outputs[index - 1];
        error = L"Invalid monitor number: " + spec;
        return nullptr;
    }
    for (const auto& o : outputs)
    {
        if (_wcsicmp(o.deviceName.c_str(), spec.c_str()) == 0 ||
            (o.deviceName.size() > 4 && _wcsicmp(o.deviceName.c_str() + 4, spec.c_str()) == 0))
            return &o;
    }
    error = L"Monitor not found: " + spec;
    return nullptr;
}

Overlay::~Overlay()
{
    m_dcompVisual.Reset();
    m_dcompTarget.Reset();
    m_dcomp.Reset();
    if (m_hwnd)
        DestroyWindow(m_hwnd);
}

bool Overlay::Init(const OutputInfo& output, bool allowHdr, std::wstring& error)
{
    m_output = output;
    m_width = static_cast<unsigned>(output.rect.right - output.rect.left);
    m_height = static_cast<unsigned>(output.rect.bottom - output.rect.top);
    m_canvas = { static_cast<double>(m_width), static_cast<double>(m_height), { 0.0, 0.0, static_cast<double>(m_width), static_cast<double>(m_height) } };

    if (output.rotation != DXGI_MODE_ROTATION_IDENTITY && output.rotation != DXGI_MODE_ROTATION_UNSPECIFIED)
    {
        error = L"Rotated monitors (portrait) are not supported.";
        return false;
    }

    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> dxgiOutput;
    if (!FindOutput(output.deviceName, adapter, dxgiOutput))
    {
        error = L"Monitor " + output.deviceName + L" no longer exists.";
        return false;
    }

    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    HRESULT hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                   ARRAYSIZE(levels), D3D11_SDK_VERSION, &m_device, nullptr, &m_context);
    if (FAILED(hr))
    {
        error = L"Could not create the D3D11 device: " + HrText(hr);
        return false;
    }
    if (!m_pass.Init(m_device.Get(), error))
        return false;
    std::wstring osdError;
    m_osdAvailable = m_osd.Init(m_device.Get(), osdError);
    if (!m_osdAvailable)
        Log(L"Warning: no on-screen display for the calibration: " + osdError);

    ComPtr<IDXGIOutput1> output1;
    if (FAILED(dxgiOutput.As(&output1)))
    {
        error = L"IDXGIOutput1 not available.";
        return false;
    }
    // HDR desktop (advanced color): capture it unchanged as linear scRGB. DuplicateOutput would tone map it to 8 bit.
    bool hdrDesktop = false;
    ComPtr<IDXGIOutput6> output6;
    DXGI_OUTPUT_DESC1 desc1{};
    if (SUCCEEDED(dxgiOutput.As(&output6)) && SUCCEEDED(output6->GetDesc1(&desc1)))
        hdrDesktop = desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    ComPtr<IDXGIOutput5> output5;
    if (allowHdr && hdrDesktop && SUCCEEDED(dxgiOutput.As(&output5)))
    {
        const DXGI_FORMAT formats[] = { DXGI_FORMAT_R16G16B16A16_FLOAT };
        hr = output5->DuplicateOutput1(m_device.Get(), 0, ARRAYSIZE(formats), formats, &m_duplication);
    }
    else
    {
        if (hdrDesktop)
            Log(allowHdr ? L"HDR desktop, but HDR capture is not available: captured tone mapped to 8 bit."
                         : L"HDR desktop, HDR is switched off ([Settings] hdr=off): captured tone mapped to 8 bit.");
        hr = output1->DuplicateOutput(m_device.Get(), &m_duplication);
    }
    if (FAILED(hr))
    {
        error = L"Desktop Duplication not possible: " + HrText(hr);
        if (GetSystemMetrics(SM_REMOTESESSION))
            error += L" - Remote Desktop session: there is no Desktop Duplication over RDP. Start it at the PC itself, or "
                     L"move the session to the local screen (as administrator in the RDP session: "
                     L"tscon <session id> /dest:console).";
        else if (hr == E_ACCESSDENIED)
            error += L" - lock screen/UAC active?";
        else if (hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE)
            error += L" - too many capture programs running?";
        else if (hr == DXGI_ERROR_UNSUPPORTED)
            error += L" - hybrid graphics: assign the program to this monitor's GPU in the Windows graphics settings.";
        return false;
    }

    DXGI_OUTDUPL_DESC duplDesc{};
    m_duplication->GetDesc(&duplDesc);
    if (duplDesc.ModeDesc.Width != m_width || duplDesc.ModeDesc.Height != m_height)
    {
        error = L"Unexpected capture size.";
        return false;
    }
    m_hdr = duplDesc.ModeDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    m_hdrDesktop = hdrDesktop;
    if (m_hdr)
        Log(L"HDR: desktop captured and shown as scRGB (FP16).");

    ComPtr<IDXGIDevice1> dxgiDevice;
    if (SUCCEEDED(m_device.As(&dxgiDevice)))
        dxgiDevice->SetMaximumFrameLatency(1);
    m_timing.Init(m_device.Get(), m_context.Get());
    {
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        const DXGI_RATIONAL rate = duplDesc.ModeDesc.RefreshRate;
        const double hz = rate.Numerator != 0 && rate.Denominator != 0 ? static_cast<double>(rate.Numerator) / rate.Denominator : 60.0;
        m_minPresentInterval = static_cast<LONGLONG>(0.75 * static_cast<double>(frequency.QuadPart) / std::clamp(hz, 20.0, 500.0));
    }

    return CreateWindowAndSwapChain(error);
}

bool Overlay::CreateWindowAndSwapChain(std::wstring& error)
{
    if (!RegisterOverlayClass())
    {
        error = L"Could not register the window class.";
        return false;
    }

    const DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    const RECT rect{ m_output.rect.left, m_output.rect.top, m_output.rect.left + static_cast<LONG>(m_width),
                     m_output.rect.top + static_cast<LONG>(m_height) };
    m_hwnd = CreateOverlayWindow(exStyle, kWindowClass, L"DesktopWarp Overlay", rect);
    if (!m_hwnd)
    {
        error = L"Could not create the overlay window: " + HrText(HRESULT_FROM_WIN32(GetLastError()));
        return false;
    }
    LogWindowBand(m_hwnd);
    SetLayeredWindowAttributes(m_hwnd, 0, 255, LWA_ALPHA);

    // Essential: otherwise the overlay would capture itself.
    if (!SetWindowDisplayAffinity(m_hwnd, WDA_EXCLUDEFROMCAPTURE))
    {
        error = L"Could not exclude the overlay from capture (WDA_EXCLUDEFROMCAPTURE, requires Windows 10 2004): " +
                HrText(HRESULT_FROM_WIN32(GetLastError()));
        return false;
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    m_device.As(&dxgiDevice);
    dxgiDevice->GetAdapter(&adapter);
    HRESULT hr = adapter->GetParent(IID_PPV_ARGS(&factory));
    if (FAILED(hr))
    {
        error = L"IDXGIFactory2 not available: " + HrText(hr);
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = m_width;
    desc.Height = m_height;
    desc.Format = m_hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    // Three buffers: one shown by DWM, one possibly still waiting for the next composition, one to draw into at once.
    // With two the GPU often had to wait until the next refresh for a free buffer, every frame was shown one refresh
    // later than necessary, and each time the desktop paused that delay changed (a repeated or skipped frame).
    desc.BufferCount = 3;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    hr = factory->CreateSwapChainForComposition(m_device.Get(), &desc, nullptr, &m_swapChain);
    if (FAILED(hr))
    {
        error = L"Could not create the swap chain: " + HrText(hr);
        return false;
    }
    if (m_hdr)
    {
        // linear scRGB: the composition shows the values exactly as captured
        ComPtr<IDXGISwapChain3> swapChain3;
        hr = m_swapChain.As(&swapChain3);
        if (SUCCEEDED(hr))
            hr = swapChain3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
        if (FAILED(hr))
        {
            error = L"Could not set the scRGB color space of the swap chain: " + HrText(hr);
            return false;
        }
    }

    ComPtr<ID3D11Texture2D> backBuffer;
    m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    hr = m_device->CreateRenderTargetView(backBuffer.Get(), nullptr, &m_target);
    if (FAILED(hr))
    {
        error = L"Could not create the render target: " + HrText(hr);
        return false;
    }

    hr = DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(&m_dcomp));
    if (SUCCEEDED(hr))
        hr = m_dcomp->CreateTargetForHwnd(m_hwnd, TRUE, &m_dcompTarget);
    if (SUCCEEDED(hr))
        hr = m_dcomp->CreateVisual(&m_dcompVisual);
    if (SUCCEEDED(hr))
        hr = m_dcompVisual->SetContent(m_swapChain.Get());
    if (SUCCEEDED(hr))
        hr = m_dcompTarget->SetRoot(m_dcompVisual.Get());
    if (SUCCEEDED(hr))
        hr = m_dcomp->Commit();
    if (FAILED(hr))
    {
        error = L"DirectComposition error: " + HrText(hr);
        return false;
    }
    return true;
}

Overlay::Status Overlay::CopyFrame(IDXGIResource* resource, std::wstring& error)
{
    ComPtr<ID3D11Texture2D> frame;
    if (FAILED(resource->QueryInterface(IID_PPV_ARGS(&frame))))
    {
        error = L"Captured image is not a texture.";
        return Status::Failed;
    }
    D3D11_TEXTURE2D_DESC desc{};
    frame->GetDesc(&desc);

    // The swap chain and the shader are set up for one format (FP16 scRGB or BGRA8 sRGB). If the capture format
    // changes without losing the duplication (e.g. HDR switched on or off), the overlay has to be rebuilt.
    const DXGI_FORMAT expected = m_hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
    if (desc.Format != expected)
    {
        error = L"Capture format changed to " + std::to_wstring(desc.Format) + L" (HDR switched on or off?).";
        return Status::Lost;
    }

    // SDR: the texture is typeless so that it can be read through an _SRGB view (hardware sRGB -> linear, free).
    const bool sdr = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM;
    D3D11_TEXTURE2D_DESC current{};
    if (m_desktop)
        m_desktop->GetDesc(&current);
    if (!m_desktop || current.Width != desc.Width || current.Height != desc.Height || m_desktopFormat != desc.Format)
    {
        m_desktop.Reset();
        m_desktopView.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = desc.Width;
        td.Height = desc.Height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = sdr ? DXGI_FORMAT_B8G8R8A8_TYPELESS : desc.Format;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const HRESULT hr = m_device->CreateTexture2D(&td, nullptr, &m_desktop);
        if (FAILED(hr))
        {
            error = L"Could not create the desktop texture: " + HrText(hr);
            m_desktop.Reset();
            return Status::Failed;
        }
        m_desktopFormat = desc.Format;
    }
    if (!UpdateDesktopView(error))
        return Status::Failed;
    m_context->CopyResource(m_desktop.Get(), frame.Get());
    ++m_framesCaptured;
    return Status::Ok;
}

bool Overlay::UpdateDesktopView(std::wstring& error)
{
    // SDR with linear light: _SRGB view, the GPU converts to linear when reading. Switched without a new frame.
    if (!m_desktop)
        return true;
    const bool sdr = m_desktopFormat == DXGI_FORMAT_B8G8R8A8_UNORM;
    const bool linear = sdr && m_linearLight;
    if (m_desktopView && linear == m_desktopViewLinear)
        return true;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
    vd.Format = sdr ? (linear ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM) : m_desktopFormat;
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    vd.Texture2D.MipLevels = 1;
    m_desktopView.Reset();
    const HRESULT hr = m_device->CreateShaderResourceView(m_desktop.Get(), &vd, &m_desktopView);
    if (FAILED(hr))
    {
        error = L"Could not create the view of the desktop texture: " + HrText(hr);
        return false;
    }
    m_desktopViewLinear = linear;
    return true;
}

Overlay::Status Overlay::Capture(unsigned waitMs, bool& changed, std::wstring& error)
{
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> resource;
    const HRESULT hr = m_duplication->AcquireNextFrame(waitMs, &info, &resource);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT)
        return Status::Ok;
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL)
    {
        error = L"Desktop Duplication interrupted (mode change, UAC, lock screen, fullscreen game?): " + HrText(hr);
        return Status::Lost;
    }
    if (FAILED(hr))
    {
        error = L"AcquireNextFrame failed: " + HrText(hr);
        return Status::Failed;
    }
    const LONGLONG acquired = FrameTiming::Now();

    if (info.PointerShapeBufferSize > 0)
        m_cursorShapeChanged = true;

    Status status = Status::Ok;
    // TotalMetadataBufferSize > 0 means dirty/move rects, i.e. real desktop changes
    // (our own presents are excluded from capture and produce frames without changes).
    if (!m_desktop || (info.LastPresentTime.QuadPart != 0 && info.TotalMetadataBufferSize > 0))
    {
        status = CopyFrame(resource.Get(), error);
        changed = status == Status::Ok;
    }
    m_timing.OnCapture(info, acquired, changed);
    resource.Reset();
    m_duplication->ReleaseFrame();
    return status;
}

const Overlay::CursorImage* Overlay::GetCursorImage(HCURSOR cursor)
{
    if (auto it = m_cursorCache.find(cursor); it != m_cursorCache.end())
        return it->second.color ? &it->second : nullptr;

    CursorImage& image = m_cursorCache[cursor];  // failed shapes are cached as empty entries
    if (!GetCursorGeometry(cursor, image.width, image.height, image.hotspot))
        return nullptr;

    // Cursors keep the size of the scaling at sign-in (system DPI) until the next sign-in, Windows itself draws them
    // for the current scaling of the monitor (e.g. after switching between Remote Desktop and the local screen).
    // Copy them in that size: cursors from resources (the system cursors) are reloaded in the nearest size of the
    // resource, others are stretched. The hotspot is scaled with them.
    HCURSOR scaled = nullptr;
    const UINT systemDpi = GetDpiForSystem();
    const UINT dpi = m_hwnd ? GetDpiForWindow(m_hwnd) : 0;
    if (dpi != 0 && systemDpi != 0 && dpi != systemDpi)
    {
        const int w = MulDiv(image.width, static_cast<int>(dpi), static_cast<int>(systemDpi));
        const int h = MulDiv(image.height, static_cast<int>(dpi), static_cast<int>(systemDpi));
        scaled = static_cast<HCURSOR>(CopyImage(cursor, IMAGE_CURSOR, w, h, LR_COPYFROMRESOURCE));
        if (scaled && !GetCursorGeometry(scaled, image.width, image.height, image.hotspot))
        {
            DestroyCursor(scaled);
            return nullptr;
        }
    }
    const HCURSOR source = scaled ? scaled : cursor;

    image.width = std::clamp(image.width, 0, kMaxCursorSize);
    image.height = std::clamp(image.height, 0, kMaxCursorSize);
    std::vector<uint8_t> black, white;
    const bool rendered = image.width > 0 && image.height > 0 && RenderCursorBitmaps(source, image.width, image.height, black, white);
    if (scaled)
        DestroyCursor(scaled);
    if (!rendered)
        return nullptr;

    // c = cursor over black (BGRA), k = (over white - over black) / 255 as signed RGBA
    const size_t count = static_cast<size_t>(image.width) * image.height;
    std::vector<uint8_t> color(count * 4);
    std::vector<int8_t> factor(count * 4);
    for (size_t i = 0; i < count; ++i)
    {
        for (int ch = 0; ch < 3; ++ch)
        {
            color[i * 4 + ch] = black[i * 4 + ch];
            const int diff = static_cast<int>(white[i * 4 + ch]) - static_cast<int>(black[i * 4 + ch]);
            factor[i * 4 + (2 - ch)] = static_cast<int8_t>(std::lround(diff * 127.0 / 255.0));  // BGR -> RGB
        }
        color[i * 4 + 3] = 255;
        factor[i * 4 + 3] = 127;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(image.width);
    td.Height = static_cast<UINT>(image.height);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    ComPtr<ID3D11Texture2D> colorTex, factorTex;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    D3D11_SUBRESOURCE_DATA data{ color.data(), td.Width * 4, 0 };
    HRESULT hr = m_device->CreateTexture2D(&td, &data, &colorTex);
    td.Format = DXGI_FORMAT_R8G8B8A8_SNORM;
    data.pSysMem = factor.data();
    if (SUCCEEDED(hr))
        hr = m_device->CreateTexture2D(&td, &data, &factorTex);
    if (SUCCEEDED(hr))
        hr = m_device->CreateShaderResourceView(colorTex.Get(), nullptr, &image.color);
    if (SUCCEEDED(hr))
        hr = m_device->CreateShaderResourceView(factorTex.Get(), nullptr, &image.factor);
    if (FAILED(hr))
    {
        image.color.Reset();
        image.factor.Reset();
        return nullptr;
    }
    return &image;
}

bool Overlay::UpdateCursor()
{
    // Cursor handles can be destroyed and reused by applications with a different image. Desktop Duplication reports
    // shape changes; as it may not do so while the system cursor is hidden, the cache is also rebuilt now and then.
    const ULONGLONG now = GetTickCount64();
    bool flushed = false;
    if (m_cursorShapeChanged || now - m_cursorCacheTime > 10000 || m_cursorCache.size() > 64)
    {
        m_cursorCache.clear();
        m_cursor = nullptr;
        m_cursorCacheTime = now;
        m_cursorShapeChanged = false;
        flushed = true;
    }

    CURSORINFO ci{ sizeof(ci) };
    const bool gotInfo = GetCursorInfo(&ci) != FALSE;
    const bool inside = gotInfo && PtInRect(&m_output.rect, ci.ptScreenPos);
    const bool showing = inside && (ci.flags & CURSOR_SHOWING) && ci.hCursor;
    const HCURSOR handle = showing ? ci.hCursor : nullptr;

    if (!m_cursor || handle != m_cursorHandle)
        m_cursor = handle ? GetCursorImage(handle) : nullptr;

    // A rebuilt image may differ although handle and position are the same.
    const bool changed = (flushed && handle) || handle != m_cursorHandle || inside != m_cursorInside ||
                         (handle && (ci.ptScreenPos.x != m_cursorPos.x || ci.ptScreenPos.y != m_cursorPos.y));
    m_cursorHandle = handle;
    m_cursorInside = inside;
    if (gotInfo)
        m_cursorPos = ci.ptScreenPos;
    return changed;
}

void Overlay::SetOsd(const std::vector<OsdLine>& lines, int position)
{
    if (lines == m_osdLines && position == m_osdPosition)
        return;
    m_osdLines = lines;
    m_osdPosition = position;
    m_osdDirty = true;
}

void Overlay::KeepTopmost(bool force)
{
    const ULONGLONG now = GetTickCount64();
    if (!force && now - m_lastTopmost < 250)
        return;
    m_lastTopmost = now;
    SlowSection slow(L"Keeping the overlay topmost (SetWindowPos)");
    SetWindowPos(m_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

void Overlay::SetLuts(const std::shared_ptr<const Lut3D>& sdr, const std::shared_ptr<const Lut3D>& hdr, bool active)
{
    m_lutActive = active;
    if (!m_device)
        return;
    const std::shared_ptr<const Lut3D>* luts[2] = { &sdr, &hdr };
    for (int i = 0; i < 2; ++i)
    {
        if (*luts[i] == m_luts[i])
            continue;
        m_luts[i] = *luts[i];
        m_lutViews[i].Reset();
        std::wstring error;
        if (m_luts[i] && !CreateLutTexture(m_device.Get(), *m_luts[i], m_lutViews[i], error))
            Log(std::wstring(i == 0 ? L"SDR" : L"HDR") + L" 3D LUT: " + error);
    }
}

Overlay::Status Overlay::RenderAndPresent(const WarpConstants& constants, std::wstring& error)
{
    const bool cursor = constants.cursorEnabled > 0.5f && m_cursor;
    const LONGLONG renderStart = FrameTiming::Now();
    m_timing.OnDrawStart();
    m_pass.Draw(m_context.Get(), m_target.Get(), m_width, m_height, m_desktopView.Get(), cursor ? m_cursor->color.Get() : nullptr,
                cursor ? m_cursor->factor.Get() : nullptr, constants, constants.osdEnabled > 0.5f ? m_osd.View() : nullptr,
                CurrentLutView());
    m_timing.OnDrawn();
    const LONGLONG presentStart = FrameTiming::Now();
    // Sync interval 0: DWM shows the newest frame at its next composition and drops an older one that is still waiting.
    // With 1 every queued frame is shown in turn, so one late frame delays the following ones as well. No tearing: the
    // window is composed by DWM.
    const HRESULT hr = m_swapChain->Present(0, 0);
    if (FAILED(hr))
    {
        error = L"Present failed: " + HrText(hr);
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
            error += L", reason: " + HrText(m_device->GetDeviceRemovedReason());
        return Status::Failed;
    }
    m_timing.OnPresent(renderStart, presentStart, FrameTiming::Now());
    m_lastConstants = constants;
    m_rendered = true;
    ++m_framesRendered;
    if (!m_visible)
    {
        ShowWindow(m_hwnd, SW_SHOWNOACTIVATE);
        m_visible = true;
        KeepTopmost(true);
    }
    return Status::Ok;
}

Overlay::Status Overlay::Tick(const WarpParams& params, const OverlayView& view, unsigned waitMs, std::wstring& error)
{
    bool changed = false;
    const Status status = Capture(waitMs, changed, error);
    if (status != Status::Ok)
        return status;
    if (!m_desktop)
        return Status::Ok;

    bool cursorChanged;
    {
        SlowSection slow(L"Mouse pointer update");
        cursorChanged = UpdateCursor();
    }

    // The shader squeezes the desktop (and the OSD in it) for an anamorphic lens, but not the test patterns. With a test
    // pattern the panel is squeezed when it is drawn, so that it does not appear stretched through the lens.
    const float osdScale = view.testPattern != kPatternOff && params.anamorphicFactor > 0.0
                               ? static_cast<float>(1.0 / params.anamorphicFactor)
                               : 1.0f;
    if (osdScale != m_osdScale)
    {
        m_osdScale = osdScale;
        m_osdDirty = true;
    }
    const bool osdChanged = m_osdDirty;
    if (m_osdDirty)
    {
        m_osdDirty = false;
        m_osdVisible = false;
        if (m_osdAvailable && !m_osdLines.empty())
        {
            std::wstring osdError;
            const float fontSize = std::max(12.0f, std::round(m_height / 80.0f));
            m_osdVisible = m_osd.Render(m_osdLines, fontSize, m_osdScale, osdError);
            if (!m_osdVisible)
                Log(L"On-screen display: " + osdError);
        }
    }

    if (!UpdateDesktopView(error))  // linear light may have been switched in the calibration
        return Status::Failed;
    WarpConstants c = MakeWarpConstants(params, m_width, m_height);
    ::SetCanvas(c, m_canvas);
    c.testPattern = static_cast<float>(view.testPattern);
    c.gridMarkers = view.gridMarkers ? 1.0f : 0.0f;
    c.gridSelected = static_cast<float>(view.gridSelected);
    if (view.crosshair)
    {
        c.crosshairEnabled = 1.0f;
        c.crosshairX = static_cast<float>(m_cursorPos.x - m_output.rect.left) + 0.5f;
        c.crosshairY = static_cast<float>(m_cursorPos.y - m_output.rect.top) + 0.5f;
    }
    c.hdr = m_hdr ? 1.0f : 0.0f;
    c.sdrWhite = m_hdr ? m_sdrWhite : 1.0f;
    c.antiAliasing = m_antiAliasing ? 1.0f : 0.0f;
    c.linearLight = (!m_hdr && m_desktopViewLinear) ? 1.0f : 0.0f;  // must match the view of the desktop texture
    c.dither = m_hdr ? 0.0f : 1.0f;
    ::SetFilter(c, m_filterB, m_filterC, m_filterLanczos);
    // Only for interpolating kernels (B = 0): a blurring one (Mitchell) lies outside the nearest texels by design.
    c.antiRinging = (m_antiRinging && m_filterB == 0.0f) ? 1.0f : 0.0f;
    ::SetLut(c, LutApplied() ? m_luts[LutIndex()]->size : 0);  // SDR or HDR LUT, see Warp.hlsl
    if (m_osdVisible)
    {
        // centered horizontally; vertically centered, near the top or near the bottom of the desktop
        const float w = static_cast<float>(m_osd.Width()), h = static_cast<float>(m_osd.Height());
        const float margin = std::round(m_height / 12.0f);
        auto top = [&](int position) {
            return std::max(position == 1 ? margin : position == 2 ? m_height - h - margin : std::round((m_height - h) / 2.0f), 0.0f);
        };
        const float x = std::round((m_width - w) / 2.0f);
        float y = top(m_osdPosition);
        if (view.gridMarkers && view.gridSelected >= 0 && view.gridSelected < params.gridSize * params.gridSize && m_canvas.width > 1.0)
        {
            // Grid calibration: the panel must not cover the selected point. Keep the chosen position if possible,
            // otherwise take the first free one of top, bottom, center. (The panel is drawn before the warp and the
            // marker after it; the clearance covers the difference.)
            const int n = params.gridSize;
            const Vec2 node = GridPoint(n, view.gridSelected % n, view.gridSelected / n);
            const double mx = ((node.x + params.grid[view.gridSelected * 2]) * m_canvas.width - m_canvas.desktop.x) / m_canvas.desktop.width * m_width;
            const double my = ((node.y + params.grid[view.gridSelected * 2 + 1]) * m_canvas.height - m_canvas.desktop.y) / m_canvas.desktop.height * m_height;
            const double clearance = m_height / 20.0;
            auto covers = [&](float panelTop) {
                return mx > x - clearance && mx < x + w + clearance && my > panelTop - clearance && my < panelTop + h + clearance;
            };
            for (int position : { m_osdPosition, 1, 2, 0 })
            {
                if (!covers(top(position)))
                {
                    y = top(position);
                    break;
                }
            }
        }
        c.osdEnabled = 1.0f;
        c.osdMinX = x;
        c.osdMinY = y;
        c.osdMaxX = c.osdMinX + w;
        c.osdMaxY = c.osdMinY + h;
    }
    if (m_cursorHandle && m_cursor)
    {
        const float ox = static_cast<float>(m_cursorPos.x - m_output.rect.left - m_cursor->hotspot.x);
        const float oy = static_cast<float>(m_cursorPos.y - m_output.rect.top - m_cursor->hotspot.y);
        c.cursorEnabled = 1.0f;
        c.cursorMinX = std::max(ox, 0.0f);
        c.cursorMinY = std::max(oy, 0.0f);
        c.cursorMaxX = std::min(ox + m_cursor->width, static_cast<float>(m_width));
        c.cursorMaxY = std::min(oy + m_cursor->height, static_cast<float>(m_height));
        c.cursorOriginX = ox;
        c.cursorOriginY = oy;
        c.cursorInvTexX = 1.0f / m_cursor->width;
        c.cursorInvTexY = 1.0f / m_cursor->height;
    }

    if (changed || cursorChanged || osdChanged || !m_rendered || std::memcmp(&c, &m_lastConstants, sizeof(c)) != 0)
        m_renderPending = true;
    // Present does not wait for the refresh (see RenderAndPresent): without a desktop change (mouse pointer, settings)
    // render at most once per refresh, the next frame would replace it anyway.
    const LONGLONG now = FrameTiming::Now();
    if (m_renderPending && (changed || !m_rendered || now - m_lastPresent >= m_minPresentInterval))
    {
        const Status s = RenderAndPresent(c, error);
        if (s != Status::Ok)
            return s;
        m_renderPending = false;
        m_lastPresent = now;
    }
    KeepTopmost(false);
    return Status::Ok;
}

bool Overlay::ProbeCaptureExclusion(bool& excluded, std::wstring& error)
{
    if (!m_desktop)
    {
        error = L"No desktop image captured yet.";
        return false;
    }
    D3D11_TEXTURE2D_DESC desc{};
    m_desktop->GetDesc(&desc);  // SDR: typeless, the captured format is m_desktopFormat
    if (m_desktopFormat != DXGI_FORMAT_B8G8R8A8_UNORM && m_desktopFormat != DXGI_FORMAT_R16G16B16A16_FLOAT)
    {
        error = L"Capture format is neither BGRA8 nor FP16, test not possible.";
        return false;
    }

    WarpConstants solid = MakeWarpConstants(WarpParams{}, m_width, m_height);
    solid.solidColor = 1.0f;
    for (int i = 0; i < 3; ++i)
    {
        if (RenderAndPresent(solid, error) != Status::Ok)
            return false;
    }

    // Collect frames for a while: if the overlay were captured, magenta would arrive here.
    const ULONGLONG end = GetTickCount64() + 700;
    while (GetTickCount64() < end)
    {
        bool changed = false;
        if (Capture(50, changed, error) != Status::Ok)
            return false;
    }

    D3D11_TEXTURE2D_DESC sd = desc;
    sd.Width = 1;
    sd.Height = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(m_device->CreateTexture2D(&sd, nullptr, &staging)))
    {
        error = L"Could not create the staging texture.";
        return false;
    }
    const D3D11_BOX box{ m_width / 2, m_height / 2, 0, m_width / 2 + 1, m_height / 2 + 1, 1 };
    m_context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, m_desktop.Get(), 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
    {
        error = L"Could not read the pixel.";
        return false;
    }
    bool magenta = false;
    if (m_desktopFormat == DXGI_FORMAT_R16G16B16A16_FLOAT)
    {
        const uint16_t* px = static_cast<const uint16_t*>(mapped.pData);  // RGBA, linear scRGB
        const float r = HalfToFloat(px[0]), g = HalfToFloat(px[1]), b = HalfToFloat(px[2]);
        magenta = r > 0.5f && b > 0.5f && g < 0.25f * std::min(r, b);
    }
    else
    {
        const uint8_t* px = static_cast<const uint8_t*>(mapped.pData);  // BGRA
        magenta = px[0] > 200 && px[1] < 60 && px[2] > 200;
    }
    m_context->Unmap(staging.Get(), 0);

    excluded = !magenta;
    std::memset(&m_lastConstants, 0, sizeof(m_lastConstants));  // force a normal frame on the next tick
    return true;
}

bool Overlay::SaveSnapshot(const std::wstring& path, std::wstring& error)
{
    if (!m_rendered)
    {
        error = L"Nothing rendered yet.";
        return false;
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = m_width;
    td.Height = m_height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = m_hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target, staging;
    ComPtr<ID3D11RenderTargetView> rtv;
    HRESULT hr = m_device->CreateTexture2D(&td, nullptr, &target);
    if (SUCCEEDED(hr))
        hr = m_device->CreateRenderTargetView(target.Get(), nullptr, &rtv);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (SUCCEEDED(hr))
        hr = m_device->CreateTexture2D(&td, nullptr, &staging);
    if (FAILED(hr))
    {
        error = L"Snapshot texture: " + HrText(hr);
        return false;
    }

    const bool cursor = m_lastConstants.cursorEnabled > 0.5f && m_cursor;
    m_pass.Draw(m_context.Get(), rtv.Get(), m_width, m_height, m_desktopView.Get(), cursor ? m_cursor->color.Get() : nullptr,
                cursor ? m_cursor->factor.Get() : nullptr, m_lastConstants, m_lastConstants.osdEnabled > 0.5f ? m_osd.View() : nullptr,
                CurrentLutView());
    m_context->CopyResource(staging.Get(), target.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
    {
        error = L"Could not read the snapshot.";
        return false;
    }

    BITMAPINFOHEADER bih{ sizeof(bih) };
    bih.biWidth = static_cast<LONG>(m_width);
    bih.biHeight = -static_cast<LONG>(m_height);
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    const DWORD imageSize = m_width * m_height * 4;
    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(bfh) + sizeof(bih);
    bfh.bfSize = bfh.bfOffBits + imageSize;

    // HDR: the BMP is SDR, so the linear scRGB image is shown relative to SDR white (brighter parts are clipped).
    std::vector<uint8_t> row(static_cast<size_t>(m_width) * 4);
    const float invWhite = 1.0f / (m_lastConstants.sdrWhite > 0.0f ? m_lastConstants.sdrWhite : 1.0f);
    bool ok = false;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE)
    {
        DWORD written = 0;
        ok = WriteFile(file, &bfh, sizeof(bfh), &written, nullptr) && WriteFile(file, &bih, sizeof(bih), &written, nullptr);
        for (unsigned y = 0; y < m_height && ok; ++y)
        {
            const uint8_t* line = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
            if (m_hdr)
            {
                const uint16_t* half = reinterpret_cast<const uint16_t*>(line);  // RGBA
                for (unsigned x = 0; x < m_width; ++x)
                {
                    row[x * 4 + 0] = LinearToSrgb8(HalfToFloat(half[x * 4 + 2]) * invWhite);
                    row[x * 4 + 1] = LinearToSrgb8(HalfToFloat(half[x * 4 + 1]) * invWhite);
                    row[x * 4 + 2] = LinearToSrgb8(HalfToFloat(half[x * 4 + 0]) * invWhite);
                    row[x * 4 + 3] = 255;
                }
                line = row.data();
            }
            ok = WriteFile(file, line, m_width * 4, &written, nullptr) != FALSE;
        }
        CloseHandle(file);
    }
    m_context->Unmap(staging.Get(), 0);
    if (!ok)
        error = L"Could not write the snapshot: " + path;
    return ok;
}
