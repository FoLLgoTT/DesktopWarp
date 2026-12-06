// Warp shader, compiled at build time with fxc (see CMakeLists.txt) and embedded by WarpShader.cpp.
// The warp is done at the native resolution of the display; the parameters come from a constant buffer.
// Compiled twice: with LANCZOS defined the filter is Lanczos 3, otherwise the cubic one of filterInner/filterOuter.
// Separate shaders keep the registers of the larger Lanczos kernel from slowing down the cubic one.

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
    float dither;           // SDR: 1 = dither the 8-bit output where the brightness compensation creates fine steps
    float hdr;              // 1 = desktop and output are linear scRGB (FP16), 0 = 8-bit sRGB
    float sdrWhite;         // scRGB value of SDR white (1 = 80 nits), 1 in SDR
    float antiAliasing;     // 1 = widen the filter where the warp shrinks the image
    float linearLight;      // SDR: 1 = the desktop view is _SRGB (reads linear values), filter in linear light
    float4 osdRect;         // on-screen display area in source texels (min, max)
    float osdEnabled;
    float edgeBrightnessX;  // brighten the edges relative to the center, 0 = off
    float edgeBrightnessY;
    float gridEnabled;      // free-form grid correction
    float2 crosshair;       // source texel of the crosshair (mouse pointer)
    float crosshairEnabled;
    float gridMarkers;      // 1 = show the grid points (calibration)
    float gridSelected;     // highlighted grid point, -1 = none
    float gridSizeF;        // grid points per row and column (3..9)
    float filterRadius;     // 2 = cubic, 3 = Lanczos 3 (selects the shader variant on the CPU)
    float antiRinging;      // 1 = clamp the result to the nearest source texels (no overshoot at hard edges)
    float lutEnabled;       // 1 = apply the 3D LUT (lutTex): SDR to the sRGB output, HDR in BT.2020 PQ (ApplyHdrLut)
    float lutSize;          // grid points per axis of the LUT
    float2 lutPad;
    // cubic filter weights as polynomials in the distance d (d^3, d^2, d, 1), see SetFilter in WarpShader.cpp
    float4 filterInner;     // 0 <= d <= 1
    float4 filterOuter;     // 1 < d < 2
    float4 grid[81];        // grid point offsets (xy) in canvas units, gridSize x gridSize points row by row
};

#define kGridSize int(gridSizeF)

Texture2D desktopTex : register(t0);
Texture2D cursorColorTex : register(t1);   // cursor drawn over black
Texture2D cursorFactorTex : register(t2);  // (cursor over white) - (cursor over black), signed
Texture2D osdTex : register(t3);           // on-screen display, premultiplied alpha, same size as osdRect
Texture3D lutTex : register(t4);           // 3D LUT, x = red, y = green, z = blue (lutSize^3 texels)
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

// Offset of grid point (c, r); beyond the outer points extrapolated linearly (same as GridNode in WarpMath.cpp).
float2 GridNodeInColumn(int c, int r)
{
    // r = -1 or kGridSize: ghost point 2 * edge - inner neighbour
    int edge = clamp(r, 0, kGridSize - 1);
    int inner = r < 0 ? 1 : kGridSize - 2;
    float2 node = grid[edge * kGridSize + c].xy;
    return (r < 0 || r >= kGridSize) ? 2.0 * node - grid[inner * kGridSize + c].xy : node;
}

float2 GridNode(int c, int r)
{
    int edge = clamp(c, 0, kGridSize - 1);
    int inner = c < 0 ? 1 : kGridSize - 2;
    float2 node = GridNodeInColumn(edge, r);
    return (c < 0 || c >= kGridSize) ? 2.0 * node - GridNodeInColumn(inner, r) : node;
}

float4 CatmullRomWeights(float t)
{
    float t2 = t * t, t3 = t2 * t;
    return 0.5 * float4(-t3 + 2.0 * t2 - t, 3.0 * t3 - 5.0 * t2 + 2.0, -3.0 * t3 + 4.0 * t2 + t, t3 - t2);
}

// Interpolated grid offset at a normalized canvas position (same as GridOffset in WarpMath.cpp).
float2 GridOffset(float2 position)
{
    float2 g = saturate(position) * (kGridSize - 1);
    int2 cell = min(int2(g), kGridSize - 2);
    float4 wx = CatmullRomWeights(g.x - cell.x);
    float4 wy = CatmullRomWeights(g.y - cell.y);
    float2 offset = float2(0.0, 0.0);
    [unroll] for (int j = 0; j < 4; j++)
    {
        float2 row = wx.x * GridNode(cell.x - 1, cell.y - 1 + j) + wx.y * GridNode(cell.x, cell.y - 1 + j) +
                     wx.z * GridNode(cell.x + 1, cell.y - 1 + j) + wx.w * GridNode(cell.x + 2, cell.y - 1 + j);
        offset += wy[j] * row;
    }
    return offset;
}

float3 TestPatternColor(float2 texel)
{
    if (testPattern > 3.5)  // uniformity: 50 % gray (sRGB)
        return float3(0.5, 0.5, 0.5);
    if (testPattern > 2.5)  // uniformity: white
        return float3(1.0, 1.0, 1.0);
    if (testPattern > 1.5)
    {
        // convergence: 1-pixel lines about every 1/32 of the canvas height (square cells, whole pixels), through the
        // pixel at the center
        float cell = max(round(canvasSize.y / 32.0), 2.0);
        float2 d = abs(frac((texel - floor(canvasSize * 0.5) - 0.5) / cell + 0.5) - 0.5) * cell;
        return min(d.x, d.y) < 0.5 ? float3(1.0, 1.0, 1.0) : float3(0.0, 0.0, 0.0);
    }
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

float3 LinearToSrgb(float3 c)
{
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055;
}

// The filter works in linear light (HDR: scRGB; SDR with linearLight: the desktop view converts sRGB -> linear, SDR
// white = 1) or directly on the sRGB values. Everything drawn into the image (test pattern, OSD,
// cursor) is converted to that working space. Fetch is inlined into every filter tap: keep it small.
bool LinearSpace()
{
    return hdr > 0.5 || linearLight > 0.5;
}

// Highlight color (crosshair, grid markers) #FFD900 / #00D9FF, in linear light at SDR white.
float3 Highlight(bool selected)
{
    return LinearSpace() ? sdrWhite * (selected ? float3(1.0, 0.693, 0.0) : float3(0.0, 0.693, 1.0))
                         : (selected ? float3(1.0, 0.85, 0.0) : float3(0.0, 0.85, 1.0));
}

float3 Fetch(float2 coord)
{
    float2 texel = coord * size;
    float3 col;
    [branch] if (testPattern > 0.5)
    {
        col = TestPatternColor((canvasRect.xy + coord * canvasRect.zw) * canvasSize);
        col = LinearSpace() ? SrgbToLinear(col) * sdrWhite : col;  // HDR: shown at SDR white
    }
    else
    {
        col = desktopTex.SampleLevel(pointSampler, coord, 0).rgb;
    }
    // crosshair through the mouse pointer: drawn before the warp, shows how straight desktop lines appear
    [branch] if (crosshairEnabled > 0.5 && any(abs(texel - crosshair) < 1.0))
        col = Highlight(true);
    [branch] if (osdEnabled > 0.5 && all(texel >= osdRect.xy) && all(texel < osdRect.zw))
    {
        // composited before the warp (and below the cursor): appears undistorted on the screen
        float4 o = osdTex.SampleLevel(pointSampler, (texel - osdRect.xy) / (osdRect.zw - osdRect.xy), 0);
        float3 oc = o.rgb;
        [branch] if (LinearSpace())  // SDR image: shown at SDR white
            oc = SrgbToLinear(o.rgb / max(o.a, 1.0 / 255.0)) * o.a * sdrWhite;
        col = col * (1.0 - o.a) + oc;
    }
    [branch] if (cursorEnabled > 0.5 && all(texel >= cursorRect.xy) && all(texel < cursorRect.zw))
    {
        // GDI cursor raster ops (alpha blend, AND/XOR mask, inversion) are linear in the background: out = bg * k + c
        float2 cuv = (texel - cursorOrigin) * cursorInvTex;
        float3 c = cursorColorTex.SampleLevel(pointSampler, cuv, 0).rgb;
        float3 k = cursorFactorTex.SampleLevel(pointSampler, cuv, 0).rgb;
        [branch] if (LinearSpace())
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

// 3D LUT with tetrahedral interpolation (same as ApplyLut3D in CubeLut.cpp). The texels are read with Load: the
// hardware trilinear filter computes its weights with only about 8 bits, which shows as steps in gradients, and
// trilinear bends the gray axis where tetrahedral only uses the gray entries. The cube cell is split into 6
// tetrahedra along its diagonal; the walk from corner 000 to 111 goes along the axes in decreasing fraction.
float3 ApplyLut(float3 c)
{
    float3 p = saturate(c) * (lutSize - 1.0);
    float3 base = min(floor(p), lutSize - 2.0);
    float3 f = p - base;
    int3 b = int3(base);
    int3 o1, o2;  // second and third corner
    float3 w;     // fractions in decreasing order
    if (f.r >= f.g)
    {
        if (f.g >= f.b)      { o1 = int3(1, 0, 0); o2 = int3(1, 1, 0); w = f.rgb; }
        else if (f.r >= f.b) { o1 = int3(1, 0, 0); o2 = int3(1, 0, 1); w = f.rbg; }
        else                 { o1 = int3(0, 0, 1); o2 = int3(1, 0, 1); w = f.brg; }
    }
    else
    {
        if (f.b > f.g)       { o1 = int3(0, 0, 1); o2 = int3(0, 1, 1); w = f.bgr; }
        else if (f.b > f.r)  { o1 = int3(0, 1, 0); o2 = int3(0, 1, 1); w = f.gbr; }
        else                 { o1 = int3(0, 1, 0); o2 = int3(1, 1, 0); w = f.grb; }
    }
    float3 c0 = lutTex.Load(int4(b, 0)).rgb;
    float3 c1 = lutTex.Load(int4(b + o1, 0)).rgb;
    float3 c2 = lutTex.Load(int4(b + o2, 0)).rgb;
    float3 c3 = lutTex.Load(int4(b + 1, 0)).rgb;
    return c0 + w.x * (c1 - c0) + w.y * (c2 - c1) + w.z * (c3 - c2);
}

// HDR LUT: input and output are BT.2020 primaries, SMPTE ST 2084 (PQ) encoded, as the signal sent to an HDR display
// (the convention of dwm_lut, madVR, ColourSpace and Calman). scRGB is linear BT.709 with 1 = 80 nits.
static const float3x3 kBt709ToBt2020 = { 0.627403896, 0.329283039, 0.043313065,
                                         0.069097289, 0.919540395, 0.011362316,
                                         0.016391439, 0.088013308, 0.895595253 };
static const float3x3 kBt2020ToBt709 = { 1.660491002, -0.587641139, -0.072849863,
                                        -0.124550475,  1.132899898, -0.008349423,
                                        -0.018150764, -0.100578898,  1.118729662 };
static const float kPqM1 = 0.1593017578125, kPqM2 = 78.84375;
static const float kPqC1 = 0.8359375, kPqC2 = 18.8515625, kPqC3 = 18.6875;

float3 PqEncode(float3 nits)
{
    float3 y = pow(saturate(nits / 10000.0), kPqM1);
    return pow((kPqC1 + kPqC2 * y) / (1.0 + kPqC3 * y), kPqM2);
}

float3 PqDecode(float3 pq)
{
    float3 p = pow(saturate(pq), 1.0 / kPqM2);
    return 10000.0 * pow(max(p - kPqC1, 0.0) / (kPqC2 - kPqC3 * p), 1.0 / kPqM1);
}

float3 ApplyHdrLut(float3 scRgb)
{
    // Colors outside BT.2020 (negative there) and above 10000 nits cannot be represented in the LUT's input.
    float3 pq = PqEncode(max(mul(kBt709ToBt2020, scRgb), 0.0) * 80.0);
    // Back to scRGB: colors outside BT.709 are negative, which is valid scRGB (wide gamut), not clamped.
    return mul(kBt2020ToBt709, PqDecode(ApplyLut(pq)) / 80.0);
}

// Cubic filter of the Mitchell-Netravali family (B, C), as polynomials computed on the CPU. B = 0, C = 1 is cubic
// convolution with a = -1 ((a + 2) d^3 - (a + 3) d^2 + 1 and a d^3 - 5a d^2 + 8a d - 4a, the sharpest), B = 0, C = 0.5
// is Catmull-Rom (less overshoot at hard edges), B = C = 1/3 is Mitchell (softer, almost no overshoot).
float CubicWeight(float d)
{
    d = abs(d);

    if (2.0 < d)
        return 0.0;

    if (1.0 < d)
        return ((filterOuter.x * d + filterOuter.y) * d + filterOuter.z) * d + filterOuter.w;

    return (filterInner.x * d + filterInner.y) * d * d + filterInner.w;
}

// Lanczos 3: sinc(d) sinc(d / 3), |d| < 3. Sharper than the cubic filters, more ringing (best with antiRinging).
float LanczosWeight(float d)
{
    float x = 3.14159265 * abs(d);
    return x < 1e-4 ? 1.0 : (x < 3.0 * 3.14159265 ? 3.0 * sin(x) * sin(x / 3.0) / (x * x) : 0.0);
}

float Weight(float d, bool lanczos)
{
    return lanczos ? LanczosWeight(d) : CubicWeight(d);
}

// Separable filter at uv. scale = source texels per output pixel (1 = plain interpolation, > 1 where the warp shrinks
// the image: the kernel is stretched so that it covers the whole footprint of the output pixel instead of skipping
// texels). Anti-ringing clamps the result to the texels within one kernel unit (|d| <= scale: the 2x2 nearest ones
// for scale 1), so the negative lobes cannot overshoot at hard edges; inside smooth areas it changes nothing.

// Fixed size, unrolled: nx/ny texels per axis (|d| < nx / 2), only called with constants nx, ny, lanczos, so the
// compiler unrolls the loops completely and drops the unused kernel.
// Cubic: 4 for scale 1 (texels -1..+2 around pos), 6 for scale <= 1.5 (-2..+3, |d| < 3). Lanczos: 6 for scale 1.
// unscaled (scale = 1): the texels for anti-ringing are the middle 2x2, known at compile time. An axis with 4 texels is
// always unscaled; with 6 (cubic, scale <= 1.5) only texels 1..4 can be within |d| <= scale (checked per pixel).
float3 FilterFixed(float2 uv, float2 scale, int nx, int ny, bool lanczos, bool unscaled)
{
    float2 pos = uv * size - 0.5;
    float2 first = floor(pos) - float2(nx / 2 - 1, ny / 2 - 1);
    float wx[6], wy[6];
    bool innerX[6], innerY[6];
    float sumX = 0.0, sumY = 0.0;
    float3 col = float3(0, 0, 0);
    float3 lo = float3(1e30, 1e30, 1e30), hi = -lo;

    [unroll] for (int i = 0; i < nx; i++)
    {
        float d = first.x + i - pos.x;
        wx[i] = Weight(d / scale.x, lanczos);
        innerX[i] = (unscaled || nx == 4) ? (i == nx / 2 - 1 || i == nx / 2) : (i >= 1 && i <= 4 && abs(d) <= scale.x);
        sumX += wx[i];
    }
    [unroll] for (int j = 0; j < ny; j++)
    {
        float d = first.y + j - pos.y;
        wy[j] = Weight(d / scale.y, lanczos);
        innerY[j] = (unscaled || ny == 4) ? (j == ny / 2 - 1 || j == ny / 2) : (j >= 1 && j <= 4 && abs(d) <= scale.y);
        sumY += wy[j];
    }

    [unroll] for (int y = 0; y < ny; y++)
    {
        [unroll] for (int x = 0; x < nx; x++)
        {
            float2 coord = (first + float2(x, y) + 0.5) * invSize;
            // pixels outside the picture are black: skipped in the sum, but part of the anti-ringing range, otherwise
            // it would lift the soft edge of the picture back up to its content (a jagged border)
            float3 c = float3(0, 0, 0);
            if (coord.x >= 0.0 && coord.x <= 1.0 && coord.y >= 0.0 && coord.y <= 1.0)
            {
                c = Fetch(coord);
                col += wx[x] * wy[y] * c;
            }
            if (innerX[x] && innerY[y])
            {
                lo = min(lo, c);
                hi = max(hi, c);
            }
        }
    }

    col /= sumX * sumY;
    return antiRinging > 0.5 ? clamp(col, lo, hi) : col;
}

// Any size (cubic: scale up to 3, at most 12x12 texels; Lanczos: 18x18), dynamic loops. radius = kernel radius.
float3 FilterWide(float2 uv, float2 scale, float radius, bool lanczos)
{
    float2 pos = uv * size - 0.5;
    int2 first = int2(floor(pos - radius * scale)) + 1;  // texels with |d| < radius * scale
    int2 last = int2(ceil(pos + radius * scale)) - 1;
    int2 inner0 = int2(ceil(pos - scale)), inner1 = int2(floor(pos + scale));  // anti-ringing range, |d| <= scale
    float3 col = float3(0, 0, 0);
    float3 lo = float3(1e30, 1e30, 1e30), hi = -lo;
    float sumX = 0.0, sumY = 0.0;

    [loop] for (int i = first.x; i <= last.x; i++)
        sumX += Weight((float(i) - pos.x) / scale.x, lanczos);

    [loop] for (int y = first.y; y <= last.y; y++)
    {
        float wy = Weight((float(y) - pos.y) / scale.y, lanczos);
        sumY += wy;
        // only the middle rows (|d| <= scale) pay for the anti-ringing range
        [branch] if (y >= inner0.y && y <= inner1.y)
        {
            [loop] for (int x = first.x; x <= last.x; x++)
            {
                float2 coord = (float2(x, y) + 0.5) * invSize;
                float3 c = float3(0, 0, 0);  // outside the picture: black, see FilterFixed
                if (coord.x >= 0.0 && coord.x <= 1.0 && coord.y >= 0.0 && coord.y <= 1.0)
                {
                    c = Fetch(coord);
                    col += Weight((float(x) - pos.x) / scale.x, lanczos) * wy * c;
                }
                if (x >= inner0.x && x <= inner1.x)
                {
                    lo = min(lo, c);
                    hi = max(hi, c);
                }
            }
        }
        else
        {
            [loop] for (int x = first.x; x <= last.x; x++)
            {
                float2 coord = (float2(x, y) + 0.5) * invSize;
                if (coord.x >= 0.0 && coord.x <= 1.0 && coord.y >= 0.0 && coord.y <= 1.0) // ignore pixels outside the picture
                    col += Weight((float(x) - pos.x) / scale.x, lanczos) * wy * Fetch(coord);
            }
        }
    }

    col /= sumX * sumY;
    return antiRinging > 0.5 ? clamp(col, lo, hi) : col;
}

float4 PSMain(VSOut input) : SV_Target
{
    if (solidColor > 0.5)
        return float4(1.0, 0.0, 1.0, 1.0);

    // the warp is defined on the whole canvas (projection surface), the desktop may cover only a part of it
    float2 canvasPos = canvasRect.xy + input.uv * canvasRect.zw;
    float2 uv = canvasPos;

    // free-form grid correction, before the formula
    [branch] if (gridEnabled > 0.5)
        uv -= GridOffset(uv);

    float xZoomed = uv.x;
    float yZoomed = uv.y;

    // perform distortion for curved screen (follows a parabola)
    // pow(yZoomed, ...): yZoomed is 0..1 on the canvas (fxc warning X3571 is disabled for it)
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
#ifdef LANCZOS
    // the stretched kernel needs up to 10 texels per axis already at scale 1.5: dynamic loops
    [branch] if (antiAliasing < 0.5 || !any(wide))
        result = FilterFixed(uv, 1.0, 6, 6, true, true);
    else
        result = FilterWide(uv, scale, 3.0, true);
#else
    [branch] if (antiAliasing < 0.5 || !any(wide))
        result = FilterFixed(uv, 1.0, 4, 4, false, true);
    else if (any(scale > 1.5))
        result = FilterWide(uv, scale, 2.0, false);
    else if (all(wide))
        result = FilterFixed(uv, scale, 6, 6, false, false);
    else if (wide.x)
        result = FilterFixed(uv, scale, 6, 4, false, false);
    else
        result = FilterFixed(uv, scale, 4, 6, false, false);
#endif

    // brightness compensation for screens that are darker at the edges: the center is dimmed instead of brightening
    // the edges, so nothing clips (the corners keep their brightness)
    [branch] if (edgeBrightnessX > 0.0 || edgeBrightnessY > 0.0)
    {
        float2 d = canvasPos * 2.0 - 1.0;
        float gain = (1.0 + edgeBrightnessX * d.x * d.x + edgeBrightnessY * d.y * d.y) / (1.0 + edgeBrightnessX + edgeBrightnessY);
        result = (hdr > 0.5 || linearLight > 0.5) ? result * gain : LinearToSrgb(SrgbToLinear(result) * gain);
    }

    // grid points of the calibration, drawn on the screen (not warped) where their image content appears
    [branch] if (gridMarkers > 0.5)
    {
        float2 p = canvasPos * canvasSize;
        float px = canvasRect.w * canvasSize.y / size.y;  // canvas pixels per output pixel
        float radius = canvasSize.y / 60.0;
        float3 selectedColor = Highlight(true);
        float3 otherColor = Highlight(false);
        [loop] for (uint i = 0; i < uint(kGridSize * kGridSize); i++)
        {
            float2 m = (float2(i % uint(kGridSize), i / uint(kGridSize)) / (kGridSize - 1) + grid[i].xy) * canvasSize;
            float d = length(p - m);
            bool selected = abs(float(i) - gridSelected) < 0.5;
            float ring = abs(d - radius);
            if (ring < 3.0 * px || (selected && d < 4.0 * px))
                result = float3(0.0, 0.0, 0.0);
            if (ring < 1.5 * px || (selected && d < 2.5 * px))
                result = selected ? selectedColor : otherColor;
        }
    }

    [branch] if (hdr > 0.5)
    {
        // The filter overshoots at hard edges (without anti-ringing). Negative scRGB values are colors outside of
        // sRGB, not black: they would show as colored fringes.
        result = max(result, 0.0);
        // display calibration, last (see the SDR branch): in the PQ signal domain of the display
        [branch] if (lutEnabled > 0.5)
            result = ApplyHdrLut(result);
    }
    else
    {
        [branch] if (linearLight > 0.5)
            result = LinearToSrgb(saturate(result));
        // display calibration: maps the display-encoded values (what goes to the display) to corrected ones, so it
        // comes last, after the warp, the brightness compensation and everything drawn into the image
        [branch] if (lutEnabled > 0.5)
            result = ApplyLut(result);
        // 8-bit output: where the brightness compensation or the LUT change the values, the rounding would show as
        // steps in dark gradients. Noise below half a step breaks them up; exact values (e.g. black) are never changed.
        [branch] if (dither > 0.5 && (edgeBrightnessX > 0.0 || edgeBrightnessY > 0.0 || lutEnabled > 0.5))
        {
            float noise = frac(52.9829189 * frac(dot(input.pos.xy, float2(0.06711056, 0.00583715))));  // interleaved gradient noise
            result += (noise - 0.5) * (0.98 / 255.0);
        }
    }

    return float4(result, 1.0);
}
