// Renders the warp shader with the D3D11 software rasterizer (WARP) over a texture that encodes its own
// coordinates and compares the result with the CPU port of the formula (MapOutputToSource).

#include "../overlay/WarpShader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
    constexpr unsigned kWidth = 160;
    constexpr unsigned kHeight = 90;

    struct Gpu
    {
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        WarpPass pass;
        ComPtr<ID3D11ShaderResourceView> source;
        ComPtr<ID3D11Texture2D> target;
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11Texture2D> staging;
    };

    bool Setup(Gpu& gpu)
    {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                     &gpu.device, nullptr, &gpu.context)))
        {
            std::printf("WARP device not available\n");
            return false;
        }
        std::wstring error;
        if (!gpu.pass.Init(gpu.device.Get(), error))
        {
            std::printf("%ls\n", error.c_str());
            return false;
        }

        std::vector<float> texels(kWidth * kHeight * 4);
        for (unsigned y = 0; y < kHeight; ++y)
        {
            for (unsigned x = 0; x < kWidth; ++x)
            {
                float* t = &texels[(y * kWidth + x) * 4];
                t[0] = (x + 0.5f) / kWidth;
                t[1] = (y + 0.5f) / kHeight;
                t[2] = 1.0f;
                t[3] = 1.0f;
            }
        }

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = kWidth;
        desc.Height = kHeight;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA init{ texels.data(), kWidth * 16, 0 };
        ComPtr<ID3D11Texture2D> sourceTex;
        if (FAILED(gpu.device->CreateTexture2D(&desc, &init, &sourceTex)) ||
            FAILED(gpu.device->CreateShaderResourceView(sourceTex.Get(), nullptr, &gpu.source)))
            return false;

        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(gpu.device->CreateTexture2D(&desc, nullptr, &gpu.target)) ||
            FAILED(gpu.device->CreateRenderTargetView(gpu.target.Get(), nullptr, &gpu.rtv)))
            return false;

        desc.BindFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        return SUCCEEDED(gpu.device->CreateTexture2D(&desc, nullptr, &gpu.staging));
    }

    std::vector<float> Render(Gpu& gpu, const WarpConstants& constants)
    {
        gpu.pass.Draw(gpu.context.Get(), gpu.rtv.Get(), kWidth, kHeight, gpu.source.Get(), nullptr, nullptr, constants);
        gpu.context->CopyResource(gpu.staging.Get(), gpu.target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        std::vector<float> result(kWidth * kHeight * 4);
        if (SUCCEEDED(gpu.context->Map(gpu.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        {
            for (unsigned y = 0; y < kHeight; ++y)
                std::memcpy(&result[y * kWidth * 4], static_cast<const char*>(mapped.pData) + y * mapped.RowPitch, kWidth * 16);
            gpu.context->Unmap(gpu.staging.Get(), 0);
        }
        return result;
    }

    // Returns the number of mismatching pixels.
    int Compare(Gpu& gpu, const char* name, const WarpParams& params, const Canvas* canvas = nullptr, float filterB = 0.0f, float filterC = 1.0f,
                bool lanczos = false, float antiRinging = 1.0f, double margin = 3.0)
    {
        const Canvas full{ kWidth, kHeight, { 0, 0, kWidth, kHeight } };
        if (!canvas)
            canvas = &full;
        WarpConstants constants = MakeWarpConstants(params, kWidth, kHeight);
        SetCanvas(constants, *canvas);
        SetFilter(constants, filterB, filterC, lanczos);
        constants.antiRinging = antiRinging;
        const auto image = Render(gpu, constants);
        int mismatches = 0;
        int checkedInside = 0;
        int checkedOutside = 0;
        double maxError = 0.0;
        // texels near the edge of the picture: the kernel reaches outside (black), compared only beyond the margin

        for (unsigned y = 0; y < kHeight; ++y)
        {
            for (unsigned x = 0; x < kWidth; ++x)
            {
                const Vec2 src = MapDesktopToSource(params, *canvas, { (x + 0.5) / kWidth, (y + 0.5) / kHeight });
                const double sx = src.x * kWidth;
                const double sy = src.y * kHeight;
                const float* px = &image[(y * kWidth + x) * 4];

                if (sx > margin && sx < kWidth - margin && sy > margin && sy < kHeight - margin)
                {
                    ++checkedInside;
                    const double ex = std::abs(px[0] * kWidth - sx);
                    const double ey = std::abs(px[1] * kHeight - sy);
                    maxError = std::max({ maxError, ex, ey });
                    if (ex > 0.25 || ey > 0.25 || std::abs(px[2] - 1.0f) > 1e-3f)
                        ++mismatches;
                }
                else if (sx < -margin || sx > kWidth + margin || sy < -margin || sy > kHeight + margin)
                {
                    ++checkedOutside;
                    if (px[0] != 0.0f || px[1] != 0.0f || px[2] != 0.0f)
                        ++mismatches;
                }
            }
        }

        std::printf("%-14s inside %5d outside %5d  max error %.3f texel  -> %s\n", name, checkedInside, checkedOutside,
                    maxError, mismatches == 0 ? "ok" : "FAILED");
        return mismatches;
    }
    float SrgbToLinear(float c)
    {
        return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }
    float LinearToSrgb(float c)
    {
        return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    }

    // Anti-aliasing: one-pixel vertical stripes (0, 1, 0, 1, ...) squeezed by the anamorphic factor. Without the
    // widened filter the 4x4 kernel skips stripes and the output alternates (aliasing/moire); with it the stripes
    // average out to 0.5. Returns the largest deviation from 0.5 in the interior.
    float StripeDeviation(Gpu& gpu, double anamorphicFactor, float antiAliasing, bool lanczos)
    {
        std::vector<float> texels(kWidth * kHeight * 4, 0.0f);
        for (unsigned y = 0; y < kHeight; ++y)
        {
            for (unsigned x = 0; x < kWidth; ++x)
            {
                texels[(y * kWidth + x) * 4 + 0] = static_cast<float>(x % 2);
                texels[(y * kWidth + x) * 4 + 3] = 1.0f;
            }
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = kWidth;
        desc.Height = kHeight;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA init{ texels.data(), kWidth * 16, 0 };
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(gpu.device->CreateTexture2D(&desc, &init, &tex)) || FAILED(gpu.device->CreateShaderResourceView(tex.Get(), nullptr, &view)))
            return 1.0f;

        WarpParams lens;
        lens.anamorphicFactor = anamorphicFactor;
        WarpConstants c = MakeWarpConstants(lens, kWidth, kHeight);
        c.antiAliasing = antiAliasing;
        SetFilter(c, 0.0, 1.0, lanczos);
        gpu.pass.Draw(gpu.context.Get(), gpu.rtv.Get(), kWidth, kHeight, view.Get(), nullptr, nullptr, c);
        gpu.context->CopyResource(gpu.staging.Get(), gpu.target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(gpu.context->Map(gpu.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
            return 1.0f;
        float deviation = 0.0f;
        // the squeezed desktop covers the middle 1/factor of the output; stay away from its edges
        const unsigned margin = static_cast<unsigned>(kWidth * (1.0 - 1.0 / anamorphicFactor) / 2.0) + 10;
        for (unsigned y = 10; y < kHeight - 10; ++y)
        {
            const float* row = reinterpret_cast<const float*>(static_cast<const char*>(mapped.pData) + y * mapped.RowPitch);
            for (unsigned x = margin; x < kWidth - margin; ++x)
                deviation = std::max(deviation, std::abs(row[x * 4] - 0.5f));
        }
        gpu.context->Unmap(gpu.staging.Get(), 0);
        return deviation;
    }

    // 1.33: unrolled 6x4 filter, 1.8: filter with dynamic size
    int AntiAliasingTest(Gpu& gpu, double anamorphicFactor, bool lanczos = false)
    {
        const float plain = StripeDeviation(gpu, anamorphicFactor, 0.0f, lanczos);
        const float smooth = StripeDeviation(gpu, anamorphicFactor, 1.0f, lanczos);
        const bool ok = smooth < 0.1f && plain > 0.3f;
        std::printf("anti-alias %.2f%s stripe deviation off %.3f, on %.3f  -> %s\n", anamorphicFactor, lanczos ? " lanczos" : "", plain,
                    smooth, ok ? "ok" : "FAILED");
        return ok ? 0 : 1;
    }

    // Cursor 4x4 at texel (10,20): left half opaque color c (k = 0), right half inverts the background (k = -1, c = 1).
    // HDR: the cursor colors are linearized and scaled to SDR white, the inversion works relative to SDR white.
    // linear (SDR linear light): as HDR with SDR white 1, the output is encoded to sRGB at the end.
    int CursorTest(Gpu& gpu, bool hdr, bool linear = false)
    {
        const float white = hdr ? 2.5f : 1.0f;
        auto expected = [&](float srgb) { return hdr ? SrgbToLinear(srgb) * white : srgb; };
        uint8_t color[4 * 4 * 4];
        int8_t factor[4 * 4 * 4];
        for (int y = 0; y < 4; ++y)
        {
            for (int x = 0; x < 4; ++x)
            {
                uint8_t* c = &color[(y * 4 + x) * 4];  // BGRA
                int8_t* k = &factor[(y * 4 + x) * 4];   // RGBA
                const bool invert = x >= 2;
                c[0] = invert ? 255 : 192;
                c[1] = invert ? 255 : 128;
                c[2] = invert ? 255 : 64;
                c[3] = 255;
                k[0] = k[1] = k[2] = invert ? -127 : 0;
                k[3] = 127;
            }
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = 4;
        desc.MipLevels = desc.ArraySize = 1;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> colorTex, factorTex;
        ComPtr<ID3D11ShaderResourceView> colorView, factorView;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        D3D11_SUBRESOURCE_DATA data{ color, 16, 0 };
        gpu.device->CreateTexture2D(&desc, &data, &colorTex);
        desc.Format = DXGI_FORMAT_R8G8B8A8_SNORM;
        data.pSysMem = factor;
        gpu.device->CreateTexture2D(&desc, &data, &factorTex);
        gpu.device->CreateShaderResourceView(colorTex.Get(), nullptr, &colorView);
        gpu.device->CreateShaderResourceView(factorTex.Get(), nullptr, &factorView);

        WarpConstants c = MakeWarpConstants(WarpParams{}, kWidth, kHeight);
        c.cursorEnabled = 1.0f;
        c.cursorOriginX = c.cursorMinX = 10.0f;
        c.cursorOriginY = c.cursorMinY = 20.0f;
        c.cursorMaxX = 14.0f;
        c.cursorMaxY = 24.0f;
        c.cursorInvTexX = c.cursorInvTexY = 0.25f;
        c.hdr = hdr ? 1.0f : 0.0f;
        c.sdrWhite = white;
        c.linearLight = linear ? 1.0f : 0.0f;
        gpu.pass.Draw(gpu.context.Get(), gpu.rtv.Get(), kWidth, kHeight, gpu.source.Get(), colorView.Get(), factorView.Get(), c);
        gpu.context->CopyResource(gpu.staging.Get(), gpu.target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(gpu.context->Map(gpu.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
            return 1;
        auto pixel = [&](unsigned x, unsigned y) {
            return reinterpret_cast<const float*>(static_cast<const char*>(mapped.pData) + y * mapped.RowPitch) + x * 4;
        };
        int failures = 0;
        const float* opaque = pixel(11, 21);
        if (std::abs(opaque[0] - expected(64 / 255.0f)) > 0.01f || std::abs(opaque[1] - expected(128 / 255.0f)) > 0.01f ||
            std::abs(opaque[2] - expected(192 / 255.0f)) > 0.01f)
            ++failures;
        const float* inverted = pixel(12, 22);
        const float bgX = 12.5f / kWidth, bgY = 22.5f / kHeight;
        // background blue = 1.0: inverted to 0 in SDR, to white - 1 in HDR
        auto bg = [&](float v) { return linear ? LinearToSrgb(v) : v; };  // output value of the background
        if (std::abs(inverted[0] - bg(white - bgX)) > 0.01f || std::abs(inverted[1] - bg(white - bgY)) > 0.01f ||
            std::abs(inverted[2] - (white - 1.0f)) > 0.01f)
            ++failures;
        const float* outside = pixel(14, 22);
        if (std::abs(outside[0] - bg(14.5f / kWidth)) > 1e-3f || std::abs(outside[1] - bg(bgY)) > 1e-3f)
            ++failures;
        gpu.context->Unmap(gpu.staging.Get(), 0);
        std::printf("%s -> %s\n", hdr ? "cursor HDR    " : linear ? "cursor linear " : "cursor        ", failures == 0 ? "ok" : "FAILED");
        return failures;
    }

    // On-screen display 4x2 at texel (30,40): premultiplied BGRA, half transparent (alpha 128), unpremultiplied color
    // red 1.0, green 0.5, blue 0. Blended over the source as bg * (1 - a) + c; in HDR linearized and scaled to SDR white.
    int OsdTest(Gpu& gpu, bool hdr, bool linear = false)
    {
        const float white = hdr ? 2.5f : 1.0f;
        const float a = 128 / 255.0f;
        uint8_t texels[4 * 2 * 4];
        for (int i = 0; i < 8; ++i)
        {
            texels[i * 4 + 0] = 0;    // B
            texels[i * 4 + 1] = 64;   // G (0.5 * alpha)
            texels[i * 4 + 2] = 128;  // R (1.0 * alpha)
            texels[i * 4 + 3] = 128;  // A
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 4;
        desc.Height = 2;
        desc.MipLevels = desc.ArraySize = 1;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        const D3D11_SUBRESOURCE_DATA data{ texels, 16, 0 };
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(gpu.device->CreateTexture2D(&desc, &data, &tex)) || FAILED(gpu.device->CreateShaderResourceView(tex.Get(), nullptr, &view)))
            return 1;

        WarpConstants c = MakeWarpConstants(WarpParams{}, kWidth, kHeight);
        c.osdEnabled = 1.0f;
        c.osdMinX = 30.0f;
        c.osdMinY = 40.0f;
        c.osdMaxX = 34.0f;
        c.osdMaxY = 42.0f;
        c.hdr = hdr ? 1.0f : 0.0f;
        c.sdrWhite = white;
        c.linearLight = linear ? 1.0f : 0.0f;
        gpu.pass.Draw(gpu.context.Get(), gpu.rtv.Get(), kWidth, kHeight, gpu.source.Get(), nullptr, nullptr, c, view.Get());
        gpu.context->CopyResource(gpu.staging.Get(), gpu.target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(gpu.context->Map(gpu.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
            return 1;
        auto pixel = [&](unsigned x, unsigned y) {
            return reinterpret_cast<const float*>(static_cast<const char*>(mapped.pData) + y * mapped.RowPitch) + x * 4;
        };
        auto osd = [&](float unpremultiplied) { return (hdr ? SrgbToLinear(unpremultiplied) * white : unpremultiplied) * a; };
        int failures = 0;
        const float* inside = pixel(32, 41);
        // linear light: blended in linear light (panel linearized as in HDR), encoded to sRGB at the end
        auto bg = [&](float v) { return linear ? LinearToSrgb(v) : v; };
        auto blend = [&](float background, float unpremultiplied) {
            return linear ? LinearToSrgb(background * (1 - a) + SrgbToLinear(unpremultiplied) * a) : background * (1 - a) + osd(unpremultiplied);
        };
        const float bgX = 32.5f / kWidth, bgY = 41.5f / kHeight;
        if (std::abs(inside[0] - blend(bgX, 1.0f)) > 0.01f || std::abs(inside[1] - blend(bgY, 0.5f)) > 0.01f ||
            std::abs(inside[2] - bg(1.0f - a)) > 0.01f)
            ++failures;
        const float* outside = pixel(34, 41);
        if (std::abs(outside[0] - bg(34.5f / kWidth)) > 1e-3f || std::abs(outside[1] - bg(bgY)) > 1e-3f || std::abs(outside[2] - 1.0f) > 1e-3f)
            ++failures;
        gpu.context->Unmap(gpu.staging.Get(), 0);
        std::printf("%s -> %s\n", hdr ? "OSD HDR       " : linear ? "OSD linear    " : "OSD           ", failures == 0 ? "ok" : "FAILED");
        return failures;
    }

    // Uniformity patterns (white, 50 % gray), the convergence grid and the edge brightness compensation, which dims
    // the center so that the corners keep full brightness. HDR: linear, scaled to SDR white.
    int PatternAndBrightnessTest(Gpu& gpu, bool hdr)
    {
        const float white = hdr ? 2.5f : 1.0f;
        auto at = [](const std::vector<float>& image, unsigned x, unsigned y) { return &image[(y * kWidth + x) * 4]; };
        int failures = 0;

        WarpConstants c = MakeWarpConstants(WarpParams{}, kWidth, kHeight);
        c.hdr = hdr ? 1.0f : 0.0f;
        c.sdrWhite = white;
        c.testPattern = static_cast<float>(kPatternGray);
        const float gray = at(Render(gpu, c), 50, 50)[1];
        if (std::abs(gray - (hdr ? SrgbToLinear(0.5f) * white : 0.5f)) > 0.01f)
            ++failures;

        c.testPattern = static_cast<float>(kPatternConvergence);
        const auto conv = Render(gpu, c);
        // lines every 90 / 32 texels through the center: the center pixel row is lit, a dark pixel exists nearby
        if (at(conv, kWidth / 2, kHeight / 2)[0] < 0.9f * white)
            ++failures;

        WarpParams p;
        p.edgeBrightnessX = 0.3;
        p.edgeBrightnessY = 0.1;
        c = MakeWarpConstants(p, kWidth, kHeight);
        c.hdr = hdr ? 1.0f : 0.0f;
        c.sdrWhite = white;
        c.testPattern = static_cast<float>(kPatternWhite);
        const auto image = Render(gpu, c);
        const float centerGain = 1.0f / 1.4f;  // (1 + 0 + 0) / (1 + 0.3 + 0.1)
        const float expectedCenter = hdr ? centerGain * white : LinearToSrgb(centerGain);
        const float* center = at(image, kWidth / 2, kHeight / 2);
        const float* corner = at(image, 0, 0);
        // pixel centers are half a pixel away from the exact center and corner
        if (std::abs(center[0] - expectedCenter) > 0.01f || std::abs(corner[0] - white) > 0.03f * white)
            ++failures;
        std::printf("%s -> %s\n", hdr ? "pattern/bright HDR" : "pattern/bright", failures == 0 ? "ok" : "FAILED");
        return failures;
    }

    // Crosshair through a source texel (before the warp) and grid point markers (on the screen, after the warp).
    int CrosshairAndMarkerTest(Gpu& gpu)
    {
        auto at = [](const std::vector<float>& image, unsigned x, unsigned y) { return &image[(y * kWidth + x) * 4]; };
        int failures = 0;
        WarpConstants c = MakeWarpConstants(WarpParams{}, kWidth, kHeight);
        c.crosshairEnabled = 1.0f;
        c.crosshairX = 40.5f;
        c.crosshairY = 30.5f;
        auto image = Render(gpu, c);
        const float* onLine = at(image, 40, 10);
        const float* offLine = at(image, 42, 10);
        if (std::abs(onLine[0] - 1.0f) > 0.01f || std::abs(onLine[1] - 0.85f) > 0.01f || std::abs(offLine[0] - 42.5f / kWidth) > 1e-3f)
            ++failures;

        // center point moved right by 0.1 canvas widths (16 px) and selected: marker dot at (96, 45)
        WarpParams p;
        p.grid[12 * 2] = 0.1;
        c = MakeWarpConstants(p, kWidth, kHeight);
        c.gridMarkers = 1.0f;
        c.gridSelected = 12.0f;
        image = Render(gpu, c);
        const float* dot = at(image, 96, 45);
        const float* corner = at(image, 0, 0);  // unselected marker ring around (0, 0) with radius 1.5 px
        if (std::abs(dot[0] - 1.0f) > 0.01f || std::abs(dot[1] - 0.85f) > 0.01f || dot[2] > 0.01f ||
            std::abs(corner[1] - 0.85f) > 0.01f || std::abs(corner[2] - 1.0f) > 0.01f)
            ++failures;
        std::printf("crosshair/markers -> %s\n", failures == 0 ? "ok" : "FAILED");
        return failures;
    }

    // 8-bit source (BGRA, read through an _SRGB view when srgbView) and 8-bit output as the overlay uses them.
    ComPtr<ID3D11ShaderResourceView> MakeSource8(Gpu& gpu, const std::vector<uint8_t>& bgra, bool srgbView)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = kWidth;
        desc.Height = kHeight;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA init{ bgra.data(), kWidth * 4, 0 };
        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
        vd.Format = srgbView ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        vd.Texture2D.MipLevels = 1;
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(gpu.device->CreateTexture2D(&desc, &init, &tex)) || FAILED(gpu.device->CreateShaderResourceView(tex.Get(), &vd, &view)))
            return nullptr;
        return view;
    }

    std::vector<uint8_t> Render8(Gpu& gpu, ID3D11ShaderResourceView* source, const WarpConstants& constants,
                                 ID3D11ShaderResourceView* lut = nullptr)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = kWidth;
        desc.Height = kHeight;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> target, staging;
        ComPtr<ID3D11RenderTargetView> rtv;
        std::vector<uint8_t> result(kWidth * kHeight * 4);
        if (FAILED(gpu.device->CreateTexture2D(&desc, nullptr, &target)) || FAILED(gpu.device->CreateRenderTargetView(target.Get(), nullptr, &rtv)))
            return result;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(gpu.device->CreateTexture2D(&desc, nullptr, &staging)))
            return result;
        gpu.pass.Draw(gpu.context.Get(), rtv.Get(), kWidth, kHeight, source, nullptr, nullptr, constants, nullptr, lut);
        gpu.context->CopyResource(staging.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(gpu.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        {
            for (unsigned y = 0; y < kHeight; ++y)
                std::memcpy(&result[y * kWidth * 4], static_cast<const char*>(mapped.pData) + y * mapped.RowPitch, kWidth * 4);
            gpu.context->Unmap(staging.Get(), 0);
        }
        return result;
    }

    // The whole image moved by half a pixel (all grid points by the same offset): every output pixel lies between two
    // source pixels.
    WarpParams HalfPixelShift()
    {
        WarpParams p;
        for (int i = 0; i < p.gridSize * p.gridSize; ++i)
            p.grid[i * 2] = 0.5 / kWidth;
        return p;
    }

    // SDR linear light: (1) without a warp the 8-bit image comes out unchanged (sRGB view -> linear -> sRGB, no
    // drift). (2) A one-pixel white line shifted by half a pixel keeps its light in linear light (sum about 1, plus
    // the overshoot of the filter); on the sRGB values it loses almost half of it.
    int LinearLightTest(Gpu& gpu)
    {
        int failures = 0;
        std::vector<uint8_t> pattern(kWidth * kHeight * 4);
        for (unsigned i = 0; i < kWidth * kHeight; ++i)
        {
            pattern[i * 4 + 0] = static_cast<uint8_t>(i * 7);
            pattern[i * 4 + 1] = static_cast<uint8_t>(i * 13 + 5);
            pattern[i * 4 + 2] = static_cast<uint8_t>(i / kWidth * 3 + i % kWidth);
            pattern[i * 4 + 3] = 255;
        }
        WarpConstants c = MakeWarpConstants(WarpParams{}, kWidth, kHeight);
        c.linearLight = 1.0f;
        const auto roundTrip = Render8(gpu, MakeSource8(gpu, pattern, true).Get(), c);
        int changed = 0;
        for (size_t i = 0; i < pattern.size(); i += 4)
            changed += (roundTrip[i] != pattern[i] || roundTrip[i + 1] != pattern[i + 1] || roundTrip[i + 2] != pattern[i + 2]) ? 1 : 0;
        if (changed > 0)
            ++failures;

        std::vector<uint8_t> line(kWidth * kHeight * 4, 0);
        for (unsigned y = 0; y < kHeight; ++y)
        {
            for (unsigned x = 0; x < kWidth; ++x)
                line[(y * kWidth + x) * 4 + 3] = 255;
            std::memset(&line[(y * kWidth + 80) * 4], 255, 4);
        }
        auto light = [&](bool linear) {
            WarpConstants k = MakeWarpConstants(HalfPixelShift(), kWidth, kHeight);
            SetFilter(k, 0.0, 0.5);  // Catmull-Rom
            k.linearLight = linear ? 1.0f : 0.0f;
            const auto image = Render8(gpu, MakeSource8(gpu, line, linear).Get(), k);
            float sum = 0.0f;
            for (unsigned x = 70; x < 90; ++x)
                sum += SrgbToLinear(image[((kHeight / 2) * kWidth + x) * 4 + 1] / 255.0f);
            return sum;
        };
        const float linearSum = light(true), srgbSum = light(false);
        if (linearSum < 0.9f || linearSum > 1.3f || srgbSum > 0.75f)
            ++failures;
        std::printf("linear light   round trip changed %d px, line light linear %.2f, sRGB %.2f  -> %s\n", changed, linearSum, srgbSum,
                    failures == 0 ? "ok" : "FAILED");
        return failures;
    }

    // HDR: the overshoot of the filter next to a hard edge must not produce negative scRGB values.
    int HdrClampTest(Gpu& gpu)
    {
        std::vector<float> texels(kWidth * kHeight * 4, 0.0f);
        for (unsigned i = 0; i < kWidth * kHeight; ++i)
        {
            const float v = (i % kWidth) >= 80 ? 4.0f : 0.0f;
            texels[i * 4 + 0] = texels[i * 4 + 1] = texels[i * 4 + 2] = v;
            texels[i * 4 + 3] = 1.0f;
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = kWidth;
        desc.Height = kHeight;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA init{ texels.data(), kWidth * 16, 0 };
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(gpu.device->CreateTexture2D(&desc, &init, &tex)) || FAILED(gpu.device->CreateShaderResourceView(tex.Get(), nullptr, &view)))
            return 1;
        WarpConstants c = MakeWarpConstants(HalfPixelShift(), kWidth, kHeight);
        c.hdr = 1.0f;
        c.sdrWhite = 2.5f;
        c.antiRinging = 0.0f;  // the filter must overshoot here
        gpu.pass.Draw(gpu.context.Get(), gpu.rtv.Get(), kWidth, kHeight, view.Get(), nullptr, nullptr, c);
        gpu.context->CopyResource(gpu.staging.Get(), gpu.target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(gpu.context->Map(gpu.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
            return 1;
        const float* row = reinterpret_cast<const float*>(static_cast<const char*>(mapped.pData) + (kHeight / 2) * mapped.RowPitch);
        float lowest = 0.0f, highest = 0.0f;
        for (unsigned x = 70; x < 90; ++x)
        {
            lowest = std::min({ lowest, row[x * 4], row[x * 4 + 1], row[x * 4 + 2] });
            highest = std::max(highest, row[x * 4]);
        }
        gpu.context->Unmap(gpu.staging.Get(), 0);
        const bool ok = lowest >= 0.0f && highest > 4.0f;  // the overshoot above the bright side stays
        std::printf("HDR clamp      lowest %.3f, highest %.3f  -> %s\n", lowest, highest, ok ? "ok" : "FAILED");
        return ok ? 0 : 1;
    }

    // Hard edge 0 | 1 between two source pixels, horizontal and squeezed: without anti-ringing the sharp filters
    // overshoot below 0 and above 1 next to it, with it the result stays inside 0..1 and the edge is still as steep
    // (the pixel on the edge is about 0.5). Returns the failures for one filter.
    int AntiRingingTest(Gpu& gpu, const char* name, double b, double c, bool lanczos)
    {
        std::vector<float> texels(kWidth * kHeight * 4, 0.0f);
        for (unsigned i = 0; i < kWidth * kHeight; ++i)
        {
            const float v = (i % kWidth) >= 80 ? 1.0f : 0.0f;
            texels[i * 4 + 0] = texels[i * 4 + 1] = texels[i * 4 + 2] = v;
            texels[i * 4 + 3] = 1.0f;
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = kWidth;
        desc.Height = kHeight;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA init{ texels.data(), kWidth * 16, 0 };
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(gpu.device->CreateTexture2D(&desc, &init, &tex)) || FAILED(gpu.device->CreateShaderResourceView(tex.Get(), nullptr, &view)))
            return 1;
        WarpParams squeezed = HalfPixelShift();
        squeezed.anamorphicFactor = 1.25;
        auto range = [&](const WarpParams& p, float antiRinging, float& lowest, float& highest, float& edge) {
            WarpConstants k = MakeWarpConstants(p, kWidth, kHeight);
            SetFilter(k, b, c, lanczos);
            k.antiRinging = antiRinging;
            gpu.pass.Draw(gpu.context.Get(), gpu.rtv.Get(), kWidth, kHeight, view.Get(), nullptr, nullptr, k);
            gpu.context->CopyResource(gpu.staging.Get(), gpu.target.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            lowest = 1.0f;
            highest = 0.0f;
            edge = 0.0f;
            if (FAILED(gpu.context->Map(gpu.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
                return;
            const float* row = reinterpret_cast<const float*>(static_cast<const char*>(mapped.pData) + (kHeight / 2) * mapped.RowPitch);
            for (unsigned x = 60; x < 100; ++x)
            {
                lowest = std::min(lowest, row[x * 4]);
                highest = std::max(highest, row[x * 4]);
            }
            edge = row[80 * 4];  // shifted by half a pixel: exactly between the 0 and the 1 pixel
            gpu.context->Unmap(gpu.staging.Get(), 0);
        };
        int failures = 0;
        float lo, hi, edge, loAr, hiAr, edgeAr, loSq, hiSq, unused;
        range(HalfPixelShift(), 0.0f, lo, hi, edge);
        range(HalfPixelShift(), 1.0f, loAr, hiAr, edgeAr);
        range(squeezed, 1.0f, loSq, hiSq, unused);
        if (lo > -0.02f || hi < 1.02f)  // the filter itself rings
            ++failures;
        if (loAr < 0.0f || hiAr > 1.0f || loSq < 0.0f || hiSq > 1.0f || std::abs(edge - edgeAr) > 1e-4f || std::abs(edgeAr - 0.5f) > 0.01f)
            ++failures;
        std::printf("anti-ringing %-11s off %.3f..%.3f, on %.3f..%.3f, squeezed %.3f..%.3f  -> %s\n", name, lo, hi, loAr, hiAr, loSq,
                    hiSq, failures == 0 ? "ok" : "FAILED");
        return failures;
    }

    // Edge of the picture: outside it is black, so a white desktop shifted by half a pixel (and squeezed by a lens) fades
    // to black over a pixel or two. Anti-ringing must keep that soft edge unchanged (counting only the pixels inside the
    // picture would lift the edge to white).
    int BorderTest(Gpu& gpu, const char* name, bool lanczos)
    {
        std::vector<float> texels(kWidth * kHeight * 4, 1.0f);
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = kWidth;
        desc.Height = kHeight;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA init{ texels.data(), kWidth * 16, 0 };
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(gpu.device->CreateTexture2D(&desc, &init, &tex)) || FAILED(gpu.device->CreateShaderResourceView(tex.Get(), nullptr, &view)))
            return 1;
        auto row = [&](const WarpParams& p, float antiRinging) {
            WarpConstants k = MakeWarpConstants(p, kWidth, kHeight);
            SetFilter(k, 0.0, 1.0, lanczos);
            k.antiRinging = antiRinging;
            gpu.pass.Draw(gpu.context.Get(), gpu.rtv.Get(), kWidth, kHeight, view.Get(), nullptr, nullptr, k);
            gpu.context->CopyResource(gpu.staging.Get(), gpu.target.Get());
            std::vector<float> values(kWidth, -1.0f);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(gpu.context->Map(gpu.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
            {
                const float* r = reinterpret_cast<const float*>(static_cast<const char*>(mapped.pData) + (kHeight / 2) * mapped.RowPitch);
                for (unsigned x = 0; x < kWidth; ++x)
                    values[x] = r[x * 4];
                gpu.context->Unmap(gpu.staging.Get(), 0);
            }
            return values;
        };
        WarpParams squeezed = HalfPixelShift();
        squeezed.anamorphicFactor = 1.25;
        int failures = 0;
        float worst = 0.0f;
        for (const WarpParams& p : { HalfPixelShift(), squeezed })
        {
            const auto off = row(p, 0.0f), on = row(p, 1.0f);
            int soft = 0;  // pixels of the fading edge
            for (unsigned x = 0; x < kWidth; ++x)
            {
                // only the fading edge itself: next to it Lanczos dips slightly below white (ringing, removed)
                if (off[x] > 0.1f && off[x] < 0.9f)
                {
                    worst = std::max(worst, std::abs(on[x] - off[x]));
                    ++soft;
                }
            }
            if (soft == 0)
                ++failures;
        }
        if (worst > 1e-4f)
            ++failures;
        std::printf("border %-17s largest change by anti-ringing %.4f  -> %s\n", name, worst, failures == 0 ? "ok" : "FAILED");
        return failures;
    }

    // Dithering of the 8-bit output with the brightness compensation: a flat dark gray scaled by an almost constant
    // gain falls between two steps in the center. Without dithering the center shows one value, with it both
    // neighbouring values mix. Black stays exactly black.
    int DitherTest(Gpu& gpu)
    {
        auto centerValues = [&](uint8_t gray, bool dither, int& lowest, int& highest) {
            std::vector<uint8_t> flat(kWidth * kHeight * 4, gray);
            for (size_t i = 3; i < flat.size(); i += 4)
                flat[i] = 255;
            WarpParams p;
            p.edgeBrightnessX = 0.3;
            WarpConstants c = MakeWarpConstants(p, kWidth, kHeight);
            c.dither = dither ? 1.0f : 0.0f;
            const auto image = Render8(gpu, MakeSource8(gpu, flat, false).Get(), c);
            lowest = 255;
            highest = 0;
            for (unsigned y = kHeight / 2 - 8; y < kHeight / 2 + 8; ++y)
            {
                for (unsigned x = kWidth / 2 - 8; x < kWidth / 2 + 8; ++x)
                {
                    const int v = image[(y * kWidth + x) * 4 + 1];
                    lowest = std::min(lowest, v);
                    highest = std::max(highest, v);
                }
            }
        };
        int plainLow, plainHigh, ditherLow, ditherHigh, blackLow, blackHigh;
        centerValues(64, false, plainLow, plainHigh);
        centerValues(64, true, ditherLow, ditherHigh);
        centerValues(0, true, blackLow, blackHigh);
        const bool ok = plainLow == plainHigh && ditherHigh == ditherLow + 1 && blackHigh == 0;
        std::printf("dither         plain %d..%d, dithered %d..%d, black %d..%d  -> %s\n", plainLow, plainHigh, ditherLow, ditherHigh,
                    blackLow, blackHigh, ok ? "ok" : "FAILED");
        return ok ? 0 : 1;
    }

    Lut3D MakeLut(int size, std::array<float, 3> (*function)(float r, float g, float b))
    {
        Lut3D lut;
        lut.size = size;
        for (int b = 0; b < size; ++b)
            for (int g = 0; g < size; ++g)
                for (int r = 0; r < size; ++r)
                {
                    const auto v = function(r / (size - 1.0f), g / (size - 1.0f), b / (size - 1.0f));
                    lut.rgb.insert(lut.rgb.end(), v.begin(), v.end());
                }
        return lut;
    }

    // 3D LUT: (1) a nonlinear, channel mixing LUT gives the same result as the CPU reference (tetrahedral) for colors
    // spread over the whole cube, also between the grid points. (2) An identity LUT leaves the 8-bit image unchanged,
    // with linear light and dithering (which is active with a LUT). (3) Off: the LUT texture is ignored.
    int LutTest(Gpu& gpu)
    {
        int failures = 0;
        const Lut3D lut = MakeLut(5, [](float r, float g, float b) {
            return std::array<float, 3>{ g * g, 0.5f * b + 0.3f * r, std::sqrt(r) * 0.9f + 0.05f };
        });
        ComPtr<ID3D11ShaderResourceView> lutView;
        std::wstring error;
        if (!CreateLutTexture(gpu.device.Get(), lut, lutView, error))
        {
            std::printf("LUT texture: %ls\n", error.c_str());
            return 1;
        }

        std::vector<float> texels(kWidth * kHeight * 4);
        for (unsigned y = 0; y < kHeight; ++y)
        {
            for (unsigned x = 0; x < kWidth; ++x)
            {
                float* t = &texels[(y * kWidth + x) * 4];
                t[0] = (x + 0.5f) / kWidth;
                t[1] = (y + 0.5f) / kHeight;
                t[2] = static_cast<float>((x * 7 + y * 3) % 31) / 30.0f;
                t[3] = 1.0f;
            }
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = kWidth;
        desc.Height = kHeight;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA init{ texels.data(), kWidth * 16, 0 };
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(gpu.device->CreateTexture2D(&desc, &init, &tex)) || FAILED(gpu.device->CreateShaderResourceView(tex.Get(), nullptr, &view)))
            return 1;

        auto render = [&](const WarpConstants& c) {
            gpu.pass.Draw(gpu.context.Get(), gpu.rtv.Get(), kWidth, kHeight, view.Get(), nullptr, nullptr, c, nullptr, lutView.Get());
            gpu.context->CopyResource(gpu.staging.Get(), gpu.target.Get());
            std::vector<float> result(kWidth * kHeight * 4);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(gpu.context->Map(gpu.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
            {
                for (unsigned y = 0; y < kHeight; ++y)
                    std::memcpy(&result[y * kWidth * 4], static_cast<const char*>(mapped.pData) + y * mapped.RowPitch, kWidth * 16);
                gpu.context->Unmap(gpu.staging.Get(), 0);
            }
            return result;
        };

        WarpConstants c = MakeWarpConstants(WarpParams{}, kWidth, kHeight);
        SetLut(c, lut.size);
        const auto image = render(c);
        float maxError = 0.0f;
        for (unsigned i = 0; i < kWidth * kHeight; ++i)
        {
            const auto expected = ApplyLut3D(lut, texels[i * 4], texels[i * 4 + 1], texels[i * 4 + 2]);
            for (int k = 0; k < 3; ++k)
                maxError = std::max(maxError, std::abs(image[i * 4 + k] - expected[k]));
        }
        if (maxError > 1e-4f)
            ++failures;

        SetLut(c, 0);
        const auto off = render(c);
        if (std::abs(off[0] - texels[0]) > 1e-5f || std::abs(off[2] - texels[2]) > 1e-5f)
            ++failures;

        const Lut3D identity = MakeLut(17, [](float r, float g, float b) { return std::array<float, 3>{ r, g, b }; });
        ComPtr<ID3D11ShaderResourceView> identityView;
        if (!CreateLutTexture(gpu.device.Get(), identity, identityView, error))
            return failures + 1;
        std::vector<uint8_t> pattern(kWidth * kHeight * 4);
        for (unsigned i = 0; i < kWidth * kHeight; ++i)
        {
            pattern[i * 4 + 0] = static_cast<uint8_t>(i * 7);
            pattern[i * 4 + 1] = static_cast<uint8_t>(i * 13 + 5);
            pattern[i * 4 + 2] = static_cast<uint8_t>(i / kWidth * 3 + i % kWidth);
            pattern[i * 4 + 3] = 255;
        }
        WarpConstants k = MakeWarpConstants(WarpParams{}, kWidth, kHeight);
        k.linearLight = 1.0f;
        k.dither = 1.0f;
        SetLut(k, identity.size);
        const auto roundTrip = Render8(gpu, MakeSource8(gpu, pattern, true).Get(), k, identityView.Get());
        int changed = 0;
        for (size_t i = 0; i < pattern.size(); i += 4)
            changed += (roundTrip[i] != pattern[i] || roundTrip[i + 1] != pattern[i + 1] || roundTrip[i + 2] != pattern[i + 2]) ? 1 : 0;
        if (changed != 0)
            ++failures;
        std::printf("3D LUT         max error %.6f, identity 8-bit changed %d px  -> %s\n", maxError, changed, failures == 0 ? "ok" : "FAILED");
        return failures;
    }

    // CPU reference of the HDR LUT path: scRGB (BT.709, 1 = 80 nits) -> BT.2020 -> PQ -> LUT -> nits -> scRGB.
    std::array<double, 3> ApplyHdrLutReference(const Lut3D& lut, const float* scRgb)
    {
        const double to2020[9] = { 0.627403896, 0.329283039, 0.043313065, 0.069097289, 0.919540395,
                                   0.011362316, 0.016391439, 0.088013308, 0.895595253 };
        const double to709[9] = { 1.660491002, -0.587641139, -0.072849863, -0.124550475, 1.132899898,
                                  -0.008349423, -0.018150764, -0.100578898, 1.118729662 };
        const double m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
        float pq[3];
        for (int i = 0; i < 3; ++i)
        {
            const double linear = std::max(to2020[i * 3] * scRgb[0] + to2020[i * 3 + 1] * scRgb[1] + to2020[i * 3 + 2] * scRgb[2], 0.0);
            const double y = std::pow(std::min(linear * 80.0 / 10000.0, 1.0), m1);
            pq[i] = static_cast<float>(std::pow((c1 + c2 * y) / (1.0 + c3 * y), m2));
        }
        const auto mapped = ApplyLut3D(lut, pq[0], pq[1], pq[2]);
        double nits[3];
        for (int i = 0; i < 3; ++i)
        {
            const double p = std::pow(std::clamp(static_cast<double>(mapped[i]), 0.0, 1.0), 1.0 / m2);
            nits[i] = 10000.0 * std::pow(std::max(p - c1, 0.0) / (c2 - c3 * p), 1.0 / m1);
        }
        std::array<double, 3> out{};
        for (int i = 0; i < 3; ++i)
            out[i] = (to709[i * 3] * nits[0] + to709[i * 3 + 1] * nits[1] + to709[i * 3 + 2] * nits[2]) / 80.0;
        return out;
    }

    // scRGB -> BT.2020 PQ signal (0..1), what the display receives.
    std::array<double, 3> ScRgbToPq(const double* scRgb)
    {
        const double to2020[9] = { 0.627403896, 0.329283039, 0.043313065, 0.069097289, 0.919540395,
                                   0.011362316, 0.016391439, 0.088013308, 0.895595253 };
        std::array<double, 3> pq{};
        for (int i = 0; i < 3; ++i)
        {
            const double linear = std::max(to2020[i * 3] * scRgb[0] + to2020[i * 3 + 1] * scRgb[1] + to2020[i * 3 + 2] * scRgb[2], 0.0);
            const double y = std::pow(std::min(linear * 80.0 / 10000.0, 1.0), 0.1593017578125);
            pq[i] = std::pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), 78.84375);
        }
        return pq;
    }

    // Largest channel difference of a pixel in 10-bit PQ code values (the signal the display gets in HDR).
    double PixelError(const float* actual, const double* expected)
    {
        const double a[3] = { actual[0], actual[1], actual[2] };
        const auto pa = ScRgbToPq(a), pe = ScRgbToPq(expected);
        double error = 0.0;
        for (int k = 0; k < 3; ++k)
            error = std::max(error, std::abs(pa[k] - pe[k]) * 1023.0);
        return error;
    }

    // HDR LUT (BT.2020 PQ): (1) an identity LUT keeps the scRGB values (PQ round trip), from black to 1600 nits;
    // (2) a LUT that changes the colors matches the CPU reference; (3) a LUT that maps to a color outside BT.709 gives
    // negative scRGB (wide gamut kept, not clamped).
    int HdrLutTest(Gpu& gpu)
    {
        std::vector<float> texels(kWidth * kHeight * 4);
        for (unsigned y = 0; y < kHeight; ++y)
        {
            for (unsigned x = 0; x < kWidth; ++x)
            {
                float* t = &texels[(y * kWidth + x) * 4];
                t[0] = 20.0f * x / (kWidth - 1) * x / (kWidth - 1);  // 0..20 = 0..1600 nits, denser near black
                t[1] = 8.0f * y / (kHeight - 1);
                t[2] = static_cast<float>((x * 7 + y * 3) % 31) / 30.0f * 3.0f;
                t[3] = 1.0f;
            }
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = kWidth;
        desc.Height = kHeight;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA init{ texels.data(), kWidth * 16, 0 };
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(gpu.device->CreateTexture2D(&desc, &init, &tex)) || FAILED(gpu.device->CreateShaderResourceView(tex.Get(), nullptr, &view)))
            return 1;

        auto render = [&](const Lut3D* lut) {
            ComPtr<ID3D11ShaderResourceView> lutView;
            std::wstring error;
            if (lut && !CreateLutTexture(gpu.device.Get(), *lut, lutView, error))
                return std::vector<float>();
            WarpConstants c = MakeWarpConstants(WarpParams{}, kWidth, kHeight);
            c.hdr = 1.0f;
            c.sdrWhite = 2.5f;
            SetLut(c, lut ? lut->size : 0);
            gpu.pass.Draw(gpu.context.Get(), gpu.rtv.Get(), kWidth, kHeight, view.Get(), nullptr, nullptr, c, nullptr, lutView.Get());
            gpu.context->CopyResource(gpu.staging.Get(), gpu.target.Get());
            std::vector<float> image(kWidth * kHeight * 4);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(gpu.context->Map(gpu.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
                return std::vector<float>();
            for (unsigned y = 0; y < kHeight; ++y)
                std::memcpy(&image[y * kWidth * 4], static_cast<const char*>(mapped.pData) + y * mapped.RowPitch, kWidth * 16);
            gpu.context->Unmap(gpu.staging.Get(), 0);
            return image;
        };
        // The input of the LUT is the image without it: the warp filter itself leaves tiny values (~1e-6) next to
        // bright texels, which matter near black in PQ.
        const auto plain = render(nullptr);
        auto lutError = [&](const Lut3D& lut, bool againstInput) {
            const auto image = render(&lut);
            if (image.empty() || plain.empty())
                return 1e9;
            double maxError = 0.0;
            for (unsigned i = 0; i < kWidth * kHeight; ++i)
            {
                const double input[3] = { plain[i * 4], plain[i * 4 + 1], plain[i * 4 + 2] };
                const auto expected = againstInput ? std::array<double, 3>{ input[0], input[1], input[2] } : ApplyHdrLutReference(lut, &plain[i * 4]);
                maxError = std::max(maxError, PixelError(&image[i * 4], expected.data()));
            }
            return maxError;
        };

        int failures = 0;
        const Lut3D identity = MakeLut(33, [](float r, float g, float b) { return std::array<float, 3>{ r, g, b }; });
        const double roundTrip = lutError(identity, true);
        const double identityError = lutError(identity, false);
        const double mappedError = lutError(MakeLut(17, [](float r, float g, float b) {
                                                return std::array<float, 3>{ 0.97f * r, std::min(g * 1.02f, 1.0f), 0.9f * b + 0.05f * r };
                                            }), false);
        // a tenth of a 10-bit step
        if (roundTrip > 0.1 || identityError > 0.1 || mappedError > 0.1)
            ++failures;

        // pure BT.2020 green (PQ ~ 0.5) is outside BT.709: red and blue become negative in scRGB
        const Lut3D green = MakeLut(2, [](float, float, float) { return std::array<float, 3>{ 0.0f, 0.5f, 0.0f }; });
        const auto wide = render(&green);
        if (wide.empty() || !(wide[0] < -0.01f && wide[1] > 1.0f && wide[2] < 0.0f))
            ++failures;
        std::printf("3D LUT HDR     round trip %.5f, identity %.5f, mapped %.5f (10-bit PQ steps), wide gamut %.3f %.3f %.3f  -> %s\n", roundTrip,
                    identityError, mappedError, wide.empty() ? 0.0f : wide[0], wide.empty() ? 0.0f : wide[1], wide.empty() ? 0.0f : wide[2],
                    failures == 0 ? "ok" : "FAILED");
        return failures;
    }
}

int main()
{
    Gpu gpu;
    if (!Setup(gpu))
        return 1;

    int failures = 0;

    WarpParams identity;
    failures += Compare(gpu, "identity", identity);

    WarpParams curved;
    curved.distortionFactorX = 0.1;
    curved.distortionFactorY = 0.05;
    curved.distortionBowY = 1.3;
    failures += Compare(gpu, "curved", curved);

    WarpParams barrel;
    barrel.distortionFactorX = -0.08;
    barrel.distortionFactorY = -0.04;
    barrel.distortionCenterX = 0.7;
    failures += Compare(gpu, "barrel", barrel);

    WarpParams trapezoid;
    trapezoid.trapezTop = 0.85;
    trapezoid.trapezBottom = 0.95;
    failures += Compare(gpu, "trapezoid", trapezoid);

    WarpParams linearity;
    linearity.linearityCorrectionX = 0.7;
    linearity.linearityCorrectionY = 0.8;
    failures += Compare(gpu, "linearity", linearity);

    WarpParams combined;
    combined.distortionFactorX = 0.06;
    combined.distortionCenterY = 1.4;
    combined.distortionFactorY = 0.03;
    combined.trapezTop = 0.9;
    combined.linearityCorrectionX = 0.85;
    failures += Compare(gpu, "combined", combined);

    // desktop smaller than the canvas without scaling (black bars), warp defined on the canvas
    const Canvas letterbox{ kWidth, 120, { 0, 15, kWidth, kHeight } };
    failures += Compare(gpu, "letterbox", curved, &letterbox);
    failures += Compare(gpu, "letterbox-mix", combined, &letterbox);
    const Canvas pillarbox{ 200, kHeight, { 20, 0, kWidth, kHeight } };
    failures += Compare(gpu, "pillarbox", trapezoid, &pillarbox);
    failures += Compare(gpu, "pillar-ident", identity, &pillarbox);

    // anamorphic lens: desktop squeezed around the center of the native canvas, after the warp
    WarpParams anamorphic = curved;
    anamorphic.anamorphicFactor = 4.0 / 3.0;
    failures += Compare(gpu, "anamorphic", anamorphic);
    failures += Compare(gpu, "anamorph-box", anamorphic, &letterbox);
    failures += Compare(gpu, "anamorph-pill", anamorphic, &pillarbox);

    // free-form grid (same interpolation as WarpMath), alone, with the formula and with a letterbox canvas
    WarpParams grid;
    grid.grid[(2 * 5 + 2) * 2] = 0.03;       // center point right
    grid.grid[(1 * 5 + 3) * 2 + 1] = -0.02;  // upper right inner point up
    grid.grid[(0 * 5 + 0) * 2] = 0.015;      // top left corner
    grid.grid[(4 * 5 + 1) * 2 + 1] = 0.01;
    failures += Compare(gpu, "grid", grid);
    WarpParams gridCurved = grid;
    gridCurved.distortionFactorX = 0.1;
    gridCurved.trapezTop = 0.9;
    failures += Compare(gpu, "grid-curved", gridCurved);
    failures += Compare(gpu, "grid-letterbox", gridCurved, &letterbox);
    WarpParams grid3 = gridCurved, grid9 = gridCurved;
    ResizeGrid(grid3, 3);
    ResizeGrid(grid9, 9);
    grid9.grid[(7 * 9 + 6) * 2] = -0.012;
    failures += Compare(gpu, "grid 3x3", grid3);
    failures += Compare(gpu, "grid 9x9", grid9);

    // the other cubic filters (filter=catmullrom, mitchell), also with the widened anti-aliasing filter
    failures += Compare(gpu, "catmull-rom", combined, nullptr, 0.0f, 0.5f);
    failures += Compare(gpu, "mitchell", combined, nullptr, 1.0f / 3.0f, 1.0f / 3.0f);
    failures += Compare(gpu, "mitchell-anam", anamorphic, nullptr, 1.0f / 3.0f, 1.0f / 3.0f);
    failures += Compare(gpu, "lanczos", combined, nullptr, 0.0f, 0.0f, true);
    // stretched Lanczos kernel: radius 3 * 1.29 texels
    failures += Compare(gpu, "lanczos-anam", anamorphic, nullptr, 0.0f, 0.0f, true, 1.0f, 4.0);
    failures += Compare(gpu, "lanczos-box", combined, &letterbox, 0.0f, 0.0f, true);
    failures += Compare(gpu, "no-antiring", combined, nullptr, 0.0f, 1.0f, false, 0.0f);

    // the test pattern is not squeezed: its red frame stays at the edge of the canvas
    {
        WarpParams lens;
        lens.anamorphicFactor = 4.0 / 3.0;
        WarpConstants c = MakeWarpConstants(lens, kWidth, kHeight);
        c.testPattern = 1.0f;
        const auto image = Render(gpu, c);
        const float* edge = &image[((kHeight / 2) * kWidth + 2) * 4];
        const bool ok = edge[0] > 0.99f && edge[1] < 0.01f && edge[2] < 0.01f;
        std::printf("pattern frame  -> %s\n", ok ? "ok" : "FAILED");
        failures += ok ? 0 : 1;
    }

    // HDR: the test pattern is drawn at SDR white
    {
        WarpConstants c = MakeWarpConstants(identity, kWidth, kHeight);
        c.testPattern = 1.0f;
        c.hdr = 1.0f;
        c.sdrWhite = 2.5f;
        const auto image = Render(gpu, c);
        const float* edge = &image[((kHeight / 2) * kWidth + 2) * 4];
        const bool ok = std::abs(edge[0] - 2.5f) < 0.01f && std::abs(edge[1]) < 0.01f && std::abs(edge[2]) < 0.01f;
        std::printf("pattern HDR    -> %s\n", ok ? "ok" : "FAILED");
        failures += ok ? 0 : 1;
    }

    failures += AntiAliasingTest(gpu, 4.0 / 3.0);
    failures += AntiAliasingTest(gpu, 1.8);
    failures += AntiAliasingTest(gpu, 4.0 / 3.0, true);
    failures += AntiAliasingTest(gpu, 1.8, true);
    failures += CursorTest(gpu, false);
    failures += CursorTest(gpu, true);
    failures += OsdTest(gpu, false);
    failures += OsdTest(gpu, true);
    failures += PatternAndBrightnessTest(gpu, false);
    failures += PatternAndBrightnessTest(gpu, true);
    failures += CrosshairAndMarkerTest(gpu);
    failures += CursorTest(gpu, false, true);
    failures += OsdTest(gpu, false, true);
    failures += LinearLightTest(gpu);
    failures += HdrClampTest(gpu);
    failures += DitherTest(gpu);
    failures += LutTest(gpu);
    failures += HdrLutTest(gpu);
    failures += AntiRingingTest(gpu, "sharp", 0.0, 1.0, false);
    failures += AntiRingingTest(gpu, "Catmull-Rom", 0.0, 0.5, false);
    failures += AntiRingingTest(gpu, "Lanczos 3", 0.0, 0.0, true);
    failures += BorderTest(gpu, "sharp", false);
    failures += BorderTest(gpu, "Lanczos 3", true);

    // solid color mode used by the self test
    WarpConstants solid = MakeWarpConstants(identity, kWidth, kHeight);
    solid.solidColor = 1.0f;
    const auto magenta = Render(gpu, solid);
    if (magenta[0] != 1.0f || magenta[1] != 0.0f || magenta[2] != 1.0f)
    {
        std::printf("solid color    -> FAILED\n");
        ++failures;
    }

    std::printf(failures == 0 ? "All shader tests passed.\n" : "Shader tests FAILED.\n");
    return failures == 0 ? 0 : 1;
}
