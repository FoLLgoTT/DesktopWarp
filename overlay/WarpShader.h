#pragma once

#include "CubeLut.h"
#include "WarpMath.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <string>

// Layout must match the cbuffer in Warp.hlsl.
struct WarpConstants
{
    float sizeX, sizeY, invSizeX, invSizeY;
    float distortionFactorX, distortionFactorY, distortionCenterX, distortionCenterY;
    float distortionBowY, trapezTop, trapezBottom, linearityCorrectionX;
    float linearityCorrectionY, cursorEnabled, testPattern, solidColor;
    float cursorMinX, cursorMinY, cursorMaxX, cursorMaxY;    // clipped cursor area in source texels
    float cursorOriginX, cursorOriginY, cursorInvTexX, cursorInvTexY;
    float canvasOriginX, canvasOriginY, canvasScaleX, canvasScaleY; // desktop area in normalized canvas coordinates
    float canvasSizeX, canvasSizeY, anamorphicFactor, dither;         // canvas in pixels, lens stretch (1 = none), SDR dithering
    // hdr: source and target are linear scRGB (FP16) instead of 8-bit sRGB. sdrWhite: scRGB value of SDR white
    // (1 = 80 nits), used for the cursor and the test pattern. antiAliasing: widen the filter where the warp shrinks.
    // linearLight: SDR, the desktop view is _SRGB and the filter works in linear light.
    float hdr, sdrWhite, antiAliasing, linearLight;
    float osdMinX, osdMinY, osdMaxX, osdMaxY;    // on-screen display area in source texels
    float osdEnabled, edgeBrightnessX, edgeBrightnessY, gridEnabled;
    float crosshairX, crosshairY, crosshairEnabled, gridMarkers;  // crosshair through this source texel; grid point markers
    float gridSelected, gridSize;                                // highlighted grid point (index, -1 = none), points per row
    float filterRadius;                                          // 2 = cubic (filterInner/Outer), 3 = Lanczos 3; SetFilter
    float antiRinging;                                           // 1 = clamp to the nearest source texels (no overshoot)
    float lutEnabled, lutSize, lutPad[2];                        // apply the 3D LUT (Draw's lut view), its size; HDR: BT.2020 PQ
    float filterInner[4], filterOuter[4];                        // cubic filter polynomials, set with SetFilter
    float grid[WarpParams::kMaxGridSize * WarpParams::kMaxGridSize][4];  // offset x, y in canvas units, unused, unused
};

// Test patterns (testPattern constant).
enum TestPatternKind : int
{
    kPatternOff = 0,
    kPatternGeometry,     // grid, circle, cross, red frame
    kPatternConvergence,  // fine 1-pixel grid
    kPatternWhite,        // uniformity: full white (SDR white in HDR)
    kPatternGray,         // uniformity: 50 % gray
    kPatternCount,
};
static_assert(sizeof(WarpConstants) % 16 == 0);

// Cubic filter of the Mitchell-Netravali family: B = 0, C = 1 sharp (cubic convolution a = -1, the default of
// MakeWarpConstants), 0, 0.5 Catmull-Rom, 1/3, 1/3 Mitchell. lanczos: Lanczos 3 instead (b and c unused).
void SetFilter(WarpConstants& constants, double b, double c, bool lanczos = false);

// Canvas = desktop unless SetCanvas is called.
WarpConstants MakeWarpConstants(const WarpParams& params, unsigned width, unsigned height);
void SetCanvas(WarpConstants& constants, const Canvas& canvas);

// 3D LUT as a texture for Draw (RGBA32F, x = red). Sets constants.lutSize with SetLut.
bool CreateLutTexture(ID3D11Device* device, const Lut3D& lut, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& view, std::wstring& error);
// Enables the LUT in the constants (size = Lut3D::size), 0 = off.
void SetLut(WarpConstants& constants, int size);

// Warp (geometry + bicubic filtering) as a D3D11 full screen pass.
class WarpPass
{
public:
    bool Init(ID3D11Device* device, std::wstring& error);

    // source: desktop image. cursorColor/cursorFactor: cursor image c and background factor k (out = bg * k + c),
    // only sampled when constants.cursorEnabled is set (may be null otherwise). osd: on-screen display (premultiplied
    // BGRA), only sampled when constants.osdEnabled is set. lut: 3D LUT (CreateLutTexture), used when constants.lutEnabled.
    void Draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target, unsigned targetWidth, unsigned targetHeight,
              ID3D11ShaderResourceView* source, ID3D11ShaderResourceView* cursorColor, ID3D11ShaderResourceView* cursorFactor,
              const WarpConstants& constants, ID3D11ShaderResourceView* osd = nullptr, ID3D11ShaderResourceView* lut = nullptr);

private:
    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_ps;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_psLanczos;  // filter=lanczos
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_constants;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
};
