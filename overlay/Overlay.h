#pragma once

#include "FrameTiming.h"
#include "Osd.h"
#include "WarpShader.h"

#include <Windows.h>
#include <dcomp.h>
#include <dxgi1_2.h>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

struct OutputInfo
{
    std::wstring deviceName;   // GDI name, e.g. \\.\DISPLAY1
    std::wstring adapterName;
    RECT rect{};               // desktop coordinates in physical pixels
    DXGI_MODE_ROTATION rotation = DXGI_MODE_ROTATION_UNSPECIFIED;
};

// What is shown besides the desktop.
struct OverlayView
{
    int testPattern = 0;     // TestPatternKind
    bool crosshair = false;  // lines through the mouse pointer
    bool gridMarkers = false;
    int gridSelected = -1;
};

std::vector<OutputInfo> EnumerateOutputs();
// spec: empty (only output / primary), 1-based index or GDI name
const OutputInfo* SelectOutput(const std::vector<OutputInfo>& outputs, const std::wstring& spec, std::wstring& error);

// Captures one output with Desktop Duplication and shows the warped image in a click-through,
// capture-excluded, topmost DirectComposition window covering that output. The mouse cursor is
// composited into the source image before warping.
class Overlay
{
public:
    enum class Status
    {
        Ok,
        Lost,    // duplication lost (mode change, secure desktop, ...), recreate later
        Failed,
    };

    Overlay() = default;
    ~Overlay();
    Overlay(const Overlay&) = delete;
    Overlay& operator=(const Overlay&) = delete;

    // allowHdr: capture and output an HDR desktop as linear scRGB (FP16); otherwise Windows delivers it tone mapped to 8 bit.
    bool Init(const OutputInfo& output, bool allowHdr, std::wstring& error);

    // Waits up to waitMs for a new desktop frame, then renders and presents if anything changed.
    Status Tick(const WarpParams& params, const OverlayView& view, unsigned waitMs, std::wstring& error);

    // Self test: shows a solid color and checks that it does not show up in the captured image.
    bool ProbeCaptureExclusion(bool& excluded, std::wstring& error);

    // Renders the last frame again into a BMP file (the overlay itself is excluded from screenshots).
    bool SaveSnapshot(const std::wstring& path, std::wstring& error);

    bool Visible() const { return m_visible; }
    void SetCanvas(const Canvas& canvas) { m_canvas = canvas; }
    const Canvas& GetCanvas() const { return m_canvas; }
    bool Hdr() const { return m_hdr; }
    bool HdrDesktop() const { return m_hdrDesktop; }  // the display is in HDR mode (also when captured in 8 bit)
    void SetSdrWhite(double sdrWhite) { m_sdrWhite = static_cast<float>(sdrWhite); }
    void SetAntiAliasing(bool enabled) { m_antiAliasing = enabled; }
    // SDR: filter in linear light (the desktop texture is read through an _SRGB view).
    void SetLinearLight(bool enabled) { m_linearLight = enabled; }
    // Cubic filter, Mitchell-Netravali B and C (0, 1 = sharp), or Lanczos 3.
    void SetFilter(float b, float c, bool lanczos) { m_filterB = b; m_filterC = c; m_filterLanczos = lanczos; }
    // Clamp the filter result to the nearest source texels (no light/dark seams at hard edges).
    void SetAntiRinging(bool enabled) { m_antiRinging = enabled; }
    // 3D LUTs for SDR and HDR output (null = none), uploaded when they change; the one of the current output mode is
    // applied. active: not switched off or paused.
    void SetLuts(const std::shared_ptr<const Lut3D>& sdr, const std::shared_ptr<const Lut3D>& hdr, bool active);
    // LUT for the output: 0 = SDR, 1 = HDR, -1 = none (HDR display captured tone mapped to 8 bit: the SDR LUT was
    // measured in SDR mode, the HDR LUT needs the PQ signal)
    int LutIndex() const { return m_hdr ? 1 : (m_hdrDesktop ? -1 : 0); }
    bool LutApplied() const { const int i = LutIndex(); return i >= 0 && m_lutViews[i] && m_lutActive; }
    bool LutUploadFailed() const { const int i = LutIndex(); return i >= 0 && m_luts[i] && !m_lutViews[i]; }

    // On-screen display (calibration), drawn into the desktop image before the warp. Empty = hidden.
    // position: 0 = center, 1 = top, 2 = bottom.
    void SetOsd(const std::vector<OsdLine>& lines, int position);
    unsigned Width() const { return m_width; }
    unsigned Height() const { return m_height; }
    bool CursorInside() const { return m_cursorInside; }
    HWND Window() const { return m_hwnd; }
    const OutputInfo& Output() const { return m_output; }
    unsigned FramesCaptured() const { return m_framesCaptured; }
    unsigned FramesRendered() const { return m_framesRendered; }

private:
    struct CursorImage
    {
        int width = 0;
        int height = 0;
        POINT hotspot{};
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> color;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> factor;
    };

    bool CreateWindowAndSwapChain(std::wstring& error);
    Status Capture(unsigned waitMs, bool& changed, std::wstring& error);
    Status CopyFrame(IDXGIResource* resource, std::wstring& error);
    bool UpdateDesktopView(std::wstring& error);  // creates the (sRGB or plain) view of the desktop texture
    bool UpdateCursor();
    const CursorImage* GetCursorImage(HCURSOR cursor);
    Status RenderAndPresent(const WarpConstants& constants, std::wstring& error);
    void KeepTopmost(bool force);

    OutputInfo m_output;
    unsigned m_width = 0;
    unsigned m_height = 0;
    Canvas m_canvas;
    bool m_hdr = false;          // capture and swap chain are FP16 scRGB
    bool m_hdrDesktop = false;
    float m_sdrWhite = 1.0f;
    bool m_antiAliasing = true;
    bool m_linearLight = true;
    float m_filterB = 0.0f;
    float m_filterC = 1.0f;
    bool m_filterLanczos = false;
    bool m_antiRinging = true;
    std::shared_ptr<const Lut3D> m_luts[2];                           // SDR, HDR
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_lutViews[2];
    ID3D11ShaderResourceView* CurrentLutView() const { return LutApplied() ? m_lutViews[LutIndex()].Get() : nullptr; }
    bool m_lutActive = false;
    DXGI_FORMAT m_desktopFormat = DXGI_FORMAT_UNKNOWN;  // captured format (the texture itself is typeless in SDR)
    bool m_desktopViewLinear = false;                  // m_desktopView is _SRGB

    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> m_duplication;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_desktop;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_desktopView;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> m_swapChain;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_target;
    Microsoft::WRL::ComPtr<IDCompositionDevice> m_dcomp;
    Microsoft::WRL::ComPtr<IDCompositionTarget> m_dcompTarget;
    Microsoft::WRL::ComPtr<IDCompositionVisual> m_dcompVisual;
    WarpPass m_pass;

    OsdText m_osd;
    bool m_osdAvailable = false;      // Direct2D/DirectWrite initialized
    std::vector<OsdLine> m_osdLines;
    int m_osdPosition = 0;
    bool m_osdDirty = false;          // lines or position changed: render the texture again
    bool m_osdVisible = false;        // texture valid and shown
    float m_osdScale = 1.0f;          // horizontal scale of the panel (squeezed for the lens with a test pattern)

    HWND m_hwnd = nullptr;
    bool m_visible = false;
    bool m_rendered = false;
    ULONGLONG m_lastTopmost = 0;
    bool m_renderPending = false;        // something changed that is not shown yet
    LONGLONG m_lastPresent = 0;          // QPC
    LONGLONG m_minPresentInterval = 0;   // QPC ticks, 3/4 of a refresh: renders without a desktop change
    WarpConstants m_lastConstants{};

    std::unordered_map<HCURSOR, CursorImage> m_cursorCache;
    ULONGLONG m_cursorCacheTime = 0;
    bool m_cursorShapeChanged = false;  // reported by Desktop Duplication: cached images may be outdated
    const CursorImage* m_cursor = nullptr;
    HCURSOR m_cursorHandle = nullptr;
    POINT m_cursorPos{};
    bool m_cursorInside = false;

    unsigned m_framesCaptured = 0;
    unsigned m_framesRendered = 0;

    FrameTiming m_timing;  // last member: its thread stops before the device is released
};
