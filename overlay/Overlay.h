#pragma once

#include "WarpShader.h"

#include <Windows.h>
#include <dcomp.h>
#include <dxgi1_2.h>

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

    bool Init(const OutputInfo& output, std::wstring& error);

    // Waits up to waitMs for a new desktop frame, then renders and presents if anything changed.
    Status Tick(const WarpParams& params, bool testPattern, unsigned waitMs, std::wstring& error);

    // Self test: shows a solid color and checks that it does not show up in the captured image.
    bool ProbeCaptureExclusion(bool& excluded, std::wstring& error);

    // Renders the last frame again into a BMP file (the overlay itself is excluded from screenshots).
    bool SaveSnapshot(const std::wstring& path, std::wstring& error);

    bool Visible() const { return m_visible; }
    void SetCanvas(const Canvas& canvas) { m_canvas = canvas; }
    const Canvas& GetCanvas() const { return m_canvas; }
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
    bool CopyFrame(IDXGIResource* resource, std::wstring& error);
    bool UpdateCursor();
    const CursorImage* GetCursorImage(HCURSOR cursor);
    Status RenderAndPresent(const WarpConstants& constants, std::wstring& error);
    void KeepTopmost(bool force);

    OutputInfo m_output;
    unsigned m_width = 0;
    unsigned m_height = 0;
    Canvas m_canvas;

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

    HWND m_hwnd = nullptr;
    bool m_visible = false;
    bool m_rendered = false;
    ULONGLONG m_lastTopmost = 0;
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
};
