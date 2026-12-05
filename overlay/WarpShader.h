#pragma once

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
    float canvasSizeX, canvasSizeY, anamorphicFactor, padding0;       // canvas in pixels, lens stretch (1 = none)
    // hdr: source and target are linear scRGB (FP16) instead of 8-bit sRGB. sdrWhite: scRGB value of SDR white
    // (1 = 80 nits), used for the cursor and the test pattern. antiAliasing: widen the filter where the warp shrinks.
    float hdr, sdrWhite, antiAliasing, padding1;
    float osdMinX, osdMinY, osdMaxX, osdMaxY;    // on-screen display area in source texels
    float osdEnabled, padding2, padding3, padding4;
};
static_assert(sizeof(WarpConstants) % 16 == 0);

// Canvas = desktop unless SetCanvas is called.
WarpConstants MakeWarpConstants(const WarpParams& params, unsigned width, unsigned height);
void SetCanvas(WarpConstants& constants, const Canvas& canvas);

// Port of warping.hlsl (geometry + bicubic filtering) as a D3D11 full screen pass.
class WarpPass
{
public:
    bool Init(ID3D11Device* device, std::wstring& error);

    // source: desktop image. cursorColor/cursorFactor: cursor image c and background factor k (out = bg * k + c),
    // only sampled when constants.cursorEnabled is set (may be null otherwise). osd: on-screen display (premultiplied
    // BGRA), only sampled when constants.osdEnabled is set.
    void Draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target, unsigned targetWidth, unsigned targetHeight,
              ID3D11ShaderResourceView* source, ID3D11ShaderResourceView* cursorColor, ID3D11ShaderResourceView* cursorFactor,
              const WarpConstants& constants, ID3D11ShaderResourceView* osd = nullptr);

private:
    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_ps;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_constants;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
};
