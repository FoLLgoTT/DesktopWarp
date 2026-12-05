// Warp shader, compiled at build time with fxc (see CMakeLists.txt) and embedded by WarpShader.cpp.
// Pixel shader body is a port of https://github.com/FoLLgoTT/Warping/blob/main/warping.hlsl with zoom = 1
// (warp is done at native resolution) and parameters from a constant buffer. The geometry is 1:1, the bicubic
// filter produces the same result with fewer texture reads.

#pragma warning(disable : 3571)  // pow(f, e) with possibly negative f: see the curved screen formula in PSMain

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
    float padding0;
    float hdr;              // 1 = desktop and output are linear scRGB (FP16), 0 = 8-bit sRGB
    float sdrWhite;         // scRGB value of SDR white (1 = 80 nits), 1 in SDR
    float antiAliasing;     // 1 = widen the filter where the warp shrinks the image
    float padding1;
    float4 osdRect;         // on-screen display area in source texels (min, max)
    float osdEnabled;
    float3 padding2;
};

Texture2D desktopTex : register(t0);
Texture2D cursorColorTex : register(t1);   // cursor drawn over black
Texture2D cursorFactorTex : register(t2);  // (cursor over white) - (cursor over black), signed
Texture2D osdTex : register(t3);           // on-screen display, premultiplied alpha, same size as osdRect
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

float3 SrgbToLinear(float3 c)
{
    return c <= 0.04045 ? c / 12.92 : pow(max((c + 0.055) / 1.055, 0.0), 2.4);
}

float3 Fetch(float2 coord)
{
    float2 texel = coord * size;
    float3 col;
    [branch] if (testPattern > 0.5)
        col = TestPatternColor((canvasRect.xy + coord * canvasRect.zw) * canvasSize) * sdrWhite;  // HDR: SDR white
    else
        col = desktopTex.SampleLevel(pointSampler, coord, 0).rgb;
    [branch] if (osdEnabled > 0.5 && all(texel >= osdRect.xy) && all(texel < osdRect.zw))
    {
        // composited before the warp (and below the cursor): appears undistorted on the screen
        float4 o = osdTex.SampleLevel(pointSampler, (texel - osdRect.xy) / (osdRect.zw - osdRect.xy), 0);
        float3 oc = o.rgb;
        [branch] if (hdr > 0.5)  // SDR image: shown at SDR white
            oc = SrgbToLinear(o.rgb / max(o.a, 1.0 / 255.0)) * o.a * sdrWhite;
        col = col * (1.0 - o.a) + oc;
    }
    [branch] if (cursorEnabled > 0.5 && all(texel >= cursorRect.xy) && all(texel < cursorRect.zw))
    {
        // GDI cursor raster ops (alpha blend, AND/XOR mask, inversion) are linear in the background: out = bg * k + c
        float2 cuv = (texel - cursorOrigin) * cursorInvTex;
        float3 c = cursorColorTex.SampleLevel(pointSampler, cuv, 0).rgb;
        float3 k = cursorFactorTex.SampleLevel(pointSampler, cuv, 0).rgb;
        [branch] if (hdr > 0.5)
        {
            // The cursor is an SDR image: show it at SDR white. Inversion (k < 0) works relative to SDR white;
            // elsewhere the (possibly brighter than SDR white) background is kept unclamped.
            col = col * k + SrgbToLinear(c) * sdrWhite;
            col = k < 0.0 ? clamp(col, 0.0, sdrWhite) : col;
        }
        else
        {
            col = saturate(col * k + c);
        }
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

// Anti-aliasing where the warp shrinks the image (e.g. anamorphic squeeze, barrel correction): the same kernel,
// stretched by scale (source texels per output pixel, > 1) so that it covers the whole footprint of the output pixel
// instead of skipping texels. scale = 1 gives exactly the 4x4 filter above.

// Fixed size, unrolled: nx/ny = 4 for scale 1 (texels -1..+2 around pos), 6 for scale <= 1.5 (-2..+3, |d| < 3).
// Only called with constant nx/ny, so the compiler unrolls the loops completely.
float3 BicubicFixed(float2 uv, float2 scale, int nx, int ny)
{
    float2 pos = uv * size - 0.5;
    float2 first = floor(pos) - float2(nx / 2 - 1, ny / 2 - 1);
    float wx[6], wy[6];
    float sumX = 0.0, sumY = 0.0;
    float3 col = float3(0, 0, 0);

    [unroll] for (int i = 0; i < nx; i++)
    {
        wx[i] = BicubicWeight((first.x + i - pos.x) / scale.x);
        sumX += wx[i];
    }
    [unroll] for (int j = 0; j < ny; j++)
    {
        wy[j] = BicubicWeight((first.y + j - pos.y) / scale.y);
        sumY += wy[j];
    }

    [unroll] for (int y = 0; y < ny; y++)
    {
        [unroll] for (int x = 0; x < nx; x++)
        {
            float2 coord = (first + float2(x, y) + 0.5) * invSize;
            if (coord.x >= 0.0 && coord.x <= 1.0 && coord.y >= 0.0 && coord.y <= 1.0) // ignore pixels outside the picture
                col += wx[x] * wy[y] * Fetch(coord);
        }
    }

    return col / (sumX * sumY);
}

// Any size (scale up to 3, at most 12x12 texels), dynamic loops.
float3 BicubicWide(float2 uv, float2 scale)
{
    float2 pos = uv * size - 0.5;
    int2 first = int2(floor(pos - 2.0 * scale)) + 1;  // texels with |d| < 2 * scale
    int2 last = int2(ceil(pos + 2.0 * scale)) - 1;
    float3 col = float3(0, 0, 0);
    float sumX = 0.0, sumY = 0.0;

    [loop] for (int i = first.x; i <= last.x; i++)
        sumX += BicubicWeight((float(i) - pos.x) / scale.x);

    [loop] for (int y = first.y; y <= last.y; y++)
    {
        float wy = BicubicWeight((float(y) - pos.y) / scale.y);
        sumY += wy;
        [loop] for (int x = first.x; x <= last.x; x++)
        {
            float2 coord = (float2(x, y) + 0.5) * invSize;
            if (coord.x >= 0.0 && coord.x <= 1.0 && coord.y >= 0.0 && coord.y <= 1.0) // ignore pixels outside the picture
                col += BicubicWeight((float(x) - pos.x) / scale.x) * wy * Fetch(coord);
        }
    }

    return col / (sumX * sumY);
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
    // pow(yZoomed, ...) as in the original: yZoomed is 0..1 on the canvas (fxc warning X3571 is disabled for it)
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

    // Source texels covered by one output pixel along each source axis (> 1 where the warp shrinks the image).
    // Computed outside of any branch so that the derivatives are valid.
    float2 texel = uv * size;
    float2 footprint = float2(length(float2(ddx_fine(texel.x), ddy_fine(texel.x))),
                              length(float2(ddx_fine(texel.y), ddy_fine(texel.y))));
    // A slight shrink (up to 10 %, e.g. a curved screen) hardly aliases: keep the 4x4 filter there. Above, the kernel
    // grows continuously (no visible seam) and reaches the full footprint at 1.5.
    float2 scale = footprint <= 1.1 ? 1.0 : (footprint < 1.5 ? 1.0 + (footprint - 1.1) * 1.25 : min(footprint, 3.0));

    float3 result;
    bool2 wide = scale > 1.0;
    [branch] if (antiAliasing < 0.5 || !any(wide))
        result = Bicubic(uv, invSize);
    else if (any(scale > 1.5))
        result = BicubicWide(uv, scale);
    else if (all(wide))
        result = BicubicFixed(uv, scale, 6, 6);
    else if (wide.x)
        result = BicubicFixed(uv, scale, 6, 4);
    else
        result = BicubicFixed(uv, scale, 4, 6);

    return float4(result, 1.0);
}
