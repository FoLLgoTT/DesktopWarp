#include "WarpShader.h"

#include <cstring>
#include <iterator>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
    // Bytecode of Warp.hlsl, generated at build time by fxc (see CMakeLists.txt): compiling the shader at runtime
    // takes several seconds because of the unrolled filter variants.
#include "WarpVS.h"
#include "WarpPS.h"
#include "WarpPSLanczos.h"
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
    c.sdrWhite = 1.0f;
    c.antiAliasing = 1.0f;
    SetFilter(c, 0.0, 1.0);  // filter=sharp
    c.antiRinging = 1.0f;
    c.edgeBrightnessX = static_cast<float>(p.edgeBrightnessX);
    c.edgeBrightnessY = static_cast<float>(p.edgeBrightnessY);
    c.gridEnabled = HasGrid(p) ? 1.0f : 0.0f;
    c.gridSelected = -1.0f;
    c.gridSize = static_cast<float>(p.gridSize);
    for (size_t i = 0; i < static_cast<size_t>(p.gridSize * p.gridSize); ++i)
    {
        c.grid[i][0] = static_cast<float>(p.grid[i * 2]);
        c.grid[i][1] = static_cast<float>(p.grid[i * 2 + 1]);
    }
    return c;
}

void SetFilter(WarpConstants& c, double b, double cc, bool lanczos)
{
    c.filterRadius = lanczos ? 3.0f : 2.0f;
    // Mitchell-Netravali: 6 k(d) = (12 - 9B - 6C) d^3 + (-18 + 12B + 6C) d^2 + (6 - 2B)                for d <= 1
    //                            (-B - 6C) d^3 + (6B + 30C) d^2 + (-12B - 48C) d + (8B + 24C)      for 1 < d < 2
    const double inner[4] = { 12 - 9 * b - 6 * cc, -18 + 12 * b + 6 * cc, 0, 6 - 2 * b };
    const double outer[4] = { -b - 6 * cc, 6 * b + 30 * cc, -12 * b - 48 * cc, 8 * b + 24 * cc };
    for (int i = 0; i < 4; ++i)
    {
        c.filterInner[i] = static_cast<float>(inner[i] / 6.0);
        c.filterOuter[i] = static_cast<float>(outer[i] / 6.0);
    }
}

bool CreateLutTexture(ID3D11Device* device, const Lut3D& lut, ComPtr<ID3D11ShaderResourceView>& view, std::wstring& error)
{
    view.Reset();
    const size_t n = static_cast<size_t>(lut.size);
    if (lut.size < Lut3D::kMinSize || lut.rgb.size() != n * n * n * 3)
    {
        error = L"Invalid LUT.";
        return false;
    }
    // RGBA32F: the entries stay exact (FP16 has only 11 bits near 1), 4.4 MB for 65^3
    std::vector<float> texels(n * n * n * 4);
    for (size_t i = 0; i < n * n * n; ++i)
    {
        texels[i * 4 + 0] = lut.rgb[i * 3 + 0];
        texels[i * 4 + 1] = lut.rgb[i * 3 + 1];
        texels[i * 4 + 2] = lut.rgb[i * 3 + 2];
        texels[i * 4 + 3] = 1.0f;
    }
    D3D11_TEXTURE3D_DESC desc{};
    desc.Width = desc.Height = desc.Depth = static_cast<UINT>(n);
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA init{ texels.data(), static_cast<UINT>(n * 16), static_cast<UINT>(n * n * 16) };
    ComPtr<ID3D11Texture3D> texture;
    if (FAILED(device->CreateTexture3D(&desc, &init, &texture)) || FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, &view)))
    {
        error = L"Could not create the LUT texture.";
        view.Reset();
        return false;
    }
    return true;
}

void SetLut(WarpConstants& c, int size)
{
    c.lutEnabled = size >= Lut3D::kMinSize ? 1.0f : 0.0f;
    c.lutSize = size >= Lut3D::kMinSize ? static_cast<float>(size) : 0.0f;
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
    if (FAILED(device->CreateVertexShader(kWarpVS, sizeof(kWarpVS), nullptr, &m_vs)) ||
        FAILED(device->CreatePixelShader(kWarpPS, sizeof(kWarpPS), nullptr, &m_ps)) ||
        FAILED(device->CreatePixelShader(kWarpPSLanczos, sizeof(kWarpPSLanczos), nullptr, &m_psLanczos)))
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
                    const WarpConstants& constants, ID3D11ShaderResourceView* osd, ID3D11ShaderResourceView* lut)
{
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(context->Map(m_constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        std::memcpy(mapped.pData, &constants, sizeof(constants));
        context->Unmap(m_constants.Get(), 0);
    }

    const D3D11_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(targetWidth), static_cast<float>(targetHeight), 0.0f, 1.0f };
    ID3D11ShaderResourceView* views[5] = { source, cursorColor, cursorFactor, osd, lut };

    context->OMSetRenderTargets(1, &target, nullptr);
    context->RSSetViewports(1, &viewport);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(m_vs.Get(), nullptr, 0);
    context->PSSetShader(constants.filterRadius > 2.5f ? m_psLanczos.Get() : m_ps.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, m_constants.GetAddressOf());
    context->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
    context->PSSetShaderResources(0, 5, views);
    context->Draw(3, 0);

    ID3D11ShaderResourceView* none[5] = {};
    context->PSSetShaderResources(0, 5, none);
    ID3D11RenderTargetView* noTarget = nullptr;
    context->OMSetRenderTargets(1, &noTarget, nullptr);
}
