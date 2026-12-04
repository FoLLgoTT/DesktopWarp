#include "WarpShader.h"

#include <d3dcompiler.h>

#include <cstring>

using Microsoft::WRL::ComPtr;

namespace
{
    // Pixel shader body is a port of https://github.com/FoLLgoTT/Warping/blob/main/warping.hlsl with zoom = 1
    // (warp is done at native resolution) and parameters from a constant buffer. The geometry is 1:1, the bicubic
    // filter produces the same result with fewer texture reads.
    const char kShaderSource[] = R"hlsl(
cbuffer WarpConstants : register(b0)
{
    float2 size;
    float2 invSize;
    float distortionFactorX;
    float distortionFactorY;
    float distortionCenterX;
    float distortionCenterY;
    float distortionBowY;
    float trapezTop;
    float trapezBottom;
    float linearityCorrectionX;
    float linearityCorrectionY;
    float cursorEnabled;
    float testPattern;
    float solidColor;
    float4 cursorRect;
    float2 cursorOrigin;
    float2 cursorInvTex;
    float4 canvasRect;     // desktop area in normalized canvas coordinates (origin, size)
    float2 canvasSize;     // canvas in pixels
    float anamorphicFactor; // horizontal stretch of the anamorphic lens, 1 = none
    float padding;
};

Texture2D desktopTex : register(t0);
Texture2D cursorColorTex : register(t1);   // cursor drawn over black
Texture2D cursorFactorTex : register(t2);  // (cursor over white) - (cursor over black), signed
SamplerState pointSampler : register(s0);

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv = uv;
    return o;
}

float3 TestPatternColor(float2 texel)
{
    float2 cell = canvasSize / float2(16.0, 9.0);
    float2 dist = abs(frac(texel / cell + 0.5) - 0.5) * cell;
    float3 col = (min(dist.x, dist.y) < 1.5) ? float3(1.0, 1.0, 1.0) : float3(0.0, 0.0, 0.0);
    float2 c = texel - canvasSize * 0.5;
    // the circle is squeezed like the desktop: it looks round through the lens when anamorphicFactor is right
    if (abs(length(float2(c.x * anamorphicFactor, c.y)) - canvasSize.y * 4.0 / 9.0) < 2.0)
        col = float3(0.0, 1.0, 0.0);
    if (abs(c.x) < 2.5 || abs(c.y) < 2.5)
        col = float3(1.0, 1.0, 1.0);
    if (texel.x < 4.0 || texel.y < 4.0 || texel.x > canvasSize.x - 4.0 || texel.y > canvasSize.y - 4.0)
        col = float3(1.0, 0.0, 0.0);
    return col;
}

float3 Fetch(float2 coord)
{
    float2 texel = coord * size;
    float3 col;
    [branch] if (testPattern > 0.5)
        col = TestPatternColor((canvasRect.xy + coord * canvasRect.zw) * canvasSize);
    else
        col = desktopTex.SampleLevel(pointSampler, coord, 0).rgb;
    [branch] if (cursorEnabled > 0.5 && all(texel >= cursorRect.xy) && all(texel < cursorRect.zw))
    {
        // GDI cursor raster ops (alpha blend, AND/XOR mask, inversion) are linear in the background: out = bg * k + c
        float2 cuv = (texel - cursorOrigin) * cursorInvTex;
        float3 c = cursorColorTex.SampleLevel(pointSampler, cuv, 0).rgb;
        float3 k = cursorFactorTex.SampleLevel(pointSampler, cuv, 0).rgb;
        col = saturate(col * k + c);
    }
    return col;
}

float BicubicWeight(float d)
{
    d = abs(d);

    if (2.0 < d)
        return 0.0;

    const float a = -1.0;
    float d2 = d * d;
    float d3 = d * d * d;

    if (1.0 < d)
        return a * d3 - 5.0 * a * d2 + 8.0 * a * d - 4.0 * a;

    return (a + 2.0) * d3 - (a + 3.0) * d2 + 1.0;
}

// Same filter as the original, but only the 4x4 texels with non-zero weight are read (the original 5x5 loop always
// contains a zero-weight row and column) and the weights are computed per axis. floor() instead of fmod() also picks
// the right texels for negative coordinates.
float3 Bicubic(float2 uv, float2 InvResolution)
{
    float2 pos = uv / InvResolution - 0.5;
    float2 first = floor(pos) - 1.0; // top left texel of the 4x4 block
    float2 f = pos - floor(pos);     // position between the two inner texels, 0..1
    float wx[4], wy[4];
    float3 col = float3(0, 0, 0);

    [unroll] for (int i = 0; i < 4; i++)
    {
        wx[i] = BicubicWeight(float(i - 1) - f.x);
        wy[i] = BicubicWeight(float(i - 1) - f.y);
    }

    [unroll] for (int y = 0; y < 4; y++)
    {
        [unroll] for (int x = 0; x < 4; x++)
        {
            float2 coord = (first + float2(x, y) + 0.5) * InvResolution;

            if (coord.x >= 0.0 && coord.x <= 1.0 && coord.y >= 0.0 && coord.y <= 1.0) // ignore pixels outside the picture
                col += wx[x] * wy[y] * Fetch(coord);
        }
    }

    return col / ((wx[0] + wx[1] + wx[2] + wx[3]) * (wy[0] + wy[1] + wy[2] + wy[3]));
}

float4 PSMain(VSOut input) : SV_Target
{
    if (solidColor > 0.5)
        return float4(1.0, 0.0, 1.0, 1.0);

    // the warp is defined on the whole canvas (projection surface), the desktop may cover only a part of it
    float2 uv = canvasRect.xy + input.uv * canvasRect.zw;
    float xZoomed = uv.x;
    float yZoomed = uv.y;

    // perform distortion for curved screen (follows a parabola)
    uv.x += distortionFactorX * (-2.0 * xZoomed + distortionCenterX) * yZoomed * (yZoomed - 1.0);
    uv.y += distortionFactorY * (-2.0 * pow(yZoomed, distortionBowY) + distortionCenterY) * xZoomed * (xZoomed - 1.0);

    // correct size if barrel distortion is requested to avoid cutting the edges
    if (distortionFactorX < 0)
    {
        float xZenithZoomed = 1.0;
        float correction = 1.0 - 0.5 * distortionFactorX * (-2.0 * xZenithZoomed + distortionCenterX); // zenith of parabola
        uv.x = (uv.x - 0.5) / correction + 0.5;
    }
    if (distortionFactorY < 0)
    {
        float yZenithZoomed = 1.0;
        float correction = 1.0 - 0.5 * distortionFactorY * (-2.0 * pow(yZenithZoomed, distortionBowY) + distortionCenterY); // zenith of parabola
        uv.y = (uv.y - 0.5) / correction + 0.5;
    }

    // trapezoid
    if (trapezTop != 1.0 || trapezBottom != 1.0)
    {
        float s = lerp(trapezTop, trapezBottom, yZoomed);
        float reciprocal = 1.0 / s;
        uv.x = uv.x * reciprocal + (1.0 - reciprocal) / 2.0;
    }

    // linearity
    if (linearityCorrectionX != 1.0)
    {
        float x = xZoomed - 0.5;
        uv.x = lerp(x * abs(x) * 2.000001, uv.x - 0.5, linearityCorrectionX) + 0.5;
    }
    if (linearityCorrectionY != 1.0)
    {
        float y = yZoomed - 0.5;
        uv.y = lerp(y * abs(y) * 2.00001, uv.y - 0.5, linearityCorrectionY) + 0.5;
    }

    // anamorphic lens: squeeze the desktop around the canvas center, the lens stretches it back.
    // The test pattern is not squeezed so that it still covers the whole canvas for the geometry calibration.
    if (testPattern < 0.5)
        uv.x = (uv.x - 0.5) * anamorphicFactor + 0.5;

    uv = (uv - canvasRect.xy) / canvasRect.zw;
    float3 result = Bicubic(uv, invSize);

    return float4(result, 1.0);
}
)hlsl";

    bool Compile(const char* entry, const char* target, ComPtr<ID3DBlob>& blob, std::wstring& error)
    {
        ComPtr<ID3DBlob> errors;
        const HRESULT hr = D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "warping.hlsl", nullptr, nullptr, entry, target,
                                      D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &errors);
        if (FAILED(hr))
        {
            error = L"Shader compilation failed";
            if (errors)
            {
                const char* text = static_cast<const char*>(errors->GetBufferPointer());
                error += L": ";
                error.append(text, text + errors->GetBufferSize());
            }
            return false;
        }
        return true;
    }
}

WarpConstants MakeWarpConstants(const WarpParams& p, unsigned width, unsigned height)
{
    WarpConstants c{};
    c.sizeX = static_cast<float>(width);
    c.sizeY = static_cast<float>(height);
    c.invSizeX = 1.0f / c.sizeX;
    c.invSizeY = 1.0f / c.sizeY;
    c.distortionFactorX = static_cast<float>(p.distortionFactorX);
    c.distortionFactorY = static_cast<float>(p.distortionFactorY);
    c.distortionCenterX = static_cast<float>(p.distortionCenterX);
    c.distortionCenterY = static_cast<float>(p.distortionCenterY);
    c.distortionBowY = static_cast<float>(p.distortionBowY);
    c.trapezTop = static_cast<float>(p.trapezTop);
    c.trapezBottom = static_cast<float>(p.trapezBottom);
    c.linearityCorrectionX = static_cast<float>(p.linearityCorrectionX);
    c.linearityCorrectionY = static_cast<float>(p.linearityCorrectionY);
    c.anamorphicFactor = static_cast<float>(p.anamorphicFactor);
    c.canvasScaleX = 1.0f;
    c.canvasScaleY = 1.0f;
    c.canvasSizeX = c.sizeX;
    c.canvasSizeY = c.sizeY;
    return c;
}

void SetCanvas(WarpConstants& c, const Canvas& canvas)
{
    c.canvasOriginX = static_cast<float>(canvas.desktop.x / canvas.width);
    c.canvasOriginY = static_cast<float>(canvas.desktop.y / canvas.height);
    c.canvasScaleX = static_cast<float>(canvas.desktop.width / canvas.width);
    c.canvasScaleY = static_cast<float>(canvas.desktop.height / canvas.height);
    c.canvasSizeX = static_cast<float>(canvas.width);
    c.canvasSizeY = static_cast<float>(canvas.height);
}

bool WarpPass::Init(ID3D11Device* device, std::wstring& error)
{
    ComPtr<ID3DBlob> vsBlob;
    ComPtr<ID3DBlob> psBlob;
    if (!Compile("VSMain", "vs_5_0", vsBlob, error) || !Compile("PSMain", "ps_5_0", psBlob, error))
        return false;

    if (FAILED(device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs)) ||
        FAILED(device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps)))
    {
        error = L"Could not create the shaders.";
        return false;
    }

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(WarpConstants);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&cb, nullptr, &m_constants)))
    {
        error = L"Could not create the constant buffer.";
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&sd, &m_sampler)))
    {
        error = L"Could not create the sampler.";
        return false;
    }
    return true;
}

void WarpPass::Draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target, unsigned targetWidth, unsigned targetHeight,
                    ID3D11ShaderResourceView* source, ID3D11ShaderResourceView* cursorColor, ID3D11ShaderResourceView* cursorFactor,
                    const WarpConstants& constants)
{
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(context->Map(m_constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        std::memcpy(mapped.pData, &constants, sizeof(constants));
        context->Unmap(m_constants.Get(), 0);
    }

    const D3D11_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(targetWidth), static_cast<float>(targetHeight), 0.0f, 1.0f };
    ID3D11ShaderResourceView* views[3] = { source, cursorColor, cursorFactor };

    context->OMSetRenderTargets(1, &target, nullptr);
    context->RSSetViewports(1, &viewport);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(m_vs.Get(), nullptr, 0);
    context->PSSetShader(m_ps.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, m_constants.GetAddressOf());
    context->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
    context->PSSetShaderResources(0, 3, views);
    context->Draw(3, 0);

    ID3D11ShaderResourceView* none[3] = {};
    context->PSSetShaderResources(0, 3, none);
    ID3D11RenderTargetView* noTarget = nullptr;
    context->OMSetRenderTargets(1, &noTarget, nullptr);
}
