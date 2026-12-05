#include "WarpMath.h"

#include <algorithm>
#include <cmath>

namespace
{
    double Lerp(double a, double b, double t)
    {
        return a + t * (b - a);
    }
}

const std::vector<ParamInfo>& GetParamTable()
{
    constexpr double none = -HUGE_VAL;
    static const std::vector<ParamInfo> table = {
        { L"distortionFactorX",    &WarpParams::distortionFactorX,    0.0, 0.01,  none, L"Distortion factor X",    -0.3, 0.3 },
        { L"distortionFactorY",    &WarpParams::distortionFactorY,    0.0, 0.01,  none, L"Distortion factor Y",    -0.3, 0.3 },
        { L"distortionCenterX",    &WarpParams::distortionCenterX,    1.0, 0.05,  none, L"Distortion center X",    0.0,  2.0 },
        { L"distortionCenterY",    &WarpParams::distortionCenterY,    1.0, 0.05,  none, L"Distortion center Y",    0.0,  2.0 },
        { L"distortionBowY",       &WarpParams::distortionBowY,       1.0, 0.05,  0.05, L"Distortion bow Y",       0.0,  2.0 },
        { L"trapezTop",            &WarpParams::trapezTop,            1.0, 0.005, 0.05, L"Trapezoid top",          0.8,  1.2 },
        { L"trapezBottom",         &WarpParams::trapezBottom,         1.0, 0.005, 0.05, L"Trapezoid bottom",       0.8,  1.2 },
        { L"linearityCorrectionX", &WarpParams::linearityCorrectionX, 1.0, 0.01,  none, L"Linearity correction X", 0.5,  1.5 },
        { L"linearityCorrectionY", &WarpParams::linearityCorrectionY, 1.0, 0.01,  none, L"Linearity correction Y", 0.5,  1.5 },
        { L"anamorphicFactor",     &WarpParams::anamorphicFactor,     1.0, 0.01,  0.25, L"Anamorphic factor",      1.0,  2.0 },
        { L"edgeBrightnessX",      &WarpParams::edgeBrightnessX,      0.0, 0.01,  0.0,  L"Edge brightness X",      0.0,  0.5 },
        { L"edgeBrightnessY",      &WarpParams::edgeBrightnessY,      0.0, 0.01,  0.0,  L"Edge brightness Y",      0.0,  0.5 },
    };
    return table;
}

const ParamInfo* FindParam(const std::wstring& name)
{
    for (const auto& info : GetParamTable())
    {
        if (_wcsicmp(info.name, name.c_str()) == 0)
            return &info;
    }
    return nullptr;
}

bool IsIdentity(const WarpParams& params)
{
    for (const auto& info : GetParamTable())
    {
        if (params.*info.member != info.defaultValue)
            return false;
    }
    return !HasGrid(params);
}

bool SameParams(const WarpParams& a, const WarpParams& b)
{
    for (const auto& info : GetParamTable())
    {
        if (a.*info.member != b.*info.member)
            return false;
    }
    return a.gridSize == b.gridSize && a.grid == b.grid;
}

bool HasGrid(const WarpParams& params)
{
    for (double v : params.grid)
    {
        if (v != 0.0)
            return true;
    }
    return false;
}

Vec2 GridPoint(int gridSize, int column, int row)
{
    const double last = gridSize - 1;
    return { column / last, row / last };
}

namespace
{
    // Offset of grid point (column, row); beyond the outer points extrapolated linearly (ghost points for Catmull-Rom).
    Vec2 GridNode(const WarpParams& p, int column, int row)
    {
        const int n = p.gridSize;
        auto node = [&](int c, int r) -> Vec2 {
            const size_t i = static_cast<size_t>(r * n + c) * 2;
            return { p.grid[i], p.grid[i + 1] };
        };
        auto inColumn = [&](int c, int r) -> Vec2 {
            if (r < 0)
            {
                const Vec2 a = node(c, 0), b = node(c, 1);
                return { 2.0 * a.x - b.x, 2.0 * a.y - b.y };
            }
            if (r >= n)
            {
                const Vec2 a = node(c, n - 1), b = node(c, n - 2);
                return { 2.0 * a.x - b.x, 2.0 * a.y - b.y };
            }
            return node(c, r);
        };
        if (column < 0)
        {
            const Vec2 a = inColumn(0, row), b = inColumn(1, row);
            return { 2.0 * a.x - b.x, 2.0 * a.y - b.y };
        }
        if (column >= n)
        {
            const Vec2 a = inColumn(n - 1, row), b = inColumn(n - 2, row);
            return { 2.0 * a.x - b.x, 2.0 * a.y - b.y };
        }
        return inColumn(column, row);
    }

    void CatmullRomWeights(double t, double w[4])
    {
        const double t2 = t * t, t3 = t2 * t;
        w[0] = 0.5 * (-t3 + 2.0 * t2 - t);
        w[1] = 0.5 * (3.0 * t3 - 5.0 * t2 + 2.0);
        w[2] = 0.5 * (-3.0 * t3 + 4.0 * t2 + t);
        w[3] = 0.5 * (t3 - t2);
    }
}

Vec2 GridOffset(const WarpParams& p, Vec2 position)
{
    const double cells = p.gridSize - 1;
    const double gx = std::clamp(position.x, 0.0, 1.0) * cells;
    const double gy = std::clamp(position.y, 0.0, 1.0) * cells;
    const int cx = std::min(static_cast<int>(gx), p.gridSize - 2);
    const int cy = std::min(static_cast<int>(gy), p.gridSize - 2);
    double wx[4], wy[4];
    CatmullRomWeights(gx - cx, wx);
    CatmullRomWeights(gy - cy, wy);
    Vec2 offset{ 0.0, 0.0 };
    for (int j = 0; j < 4; ++j)
    {
        for (int i = 0; i < 4; ++i)
        {
            const Vec2 node = GridNode(p, cx - 1 + i, cy - 1 + j);
            offset.x += wx[i] * wy[j] * node.x;
            offset.y += wx[i] * wy[j] * node.y;
        }
    }
    return offset;
}

void ResizeGrid(WarpParams& p, int gridSize)
{
    gridSize = std::clamp(gridSize, WarpParams::kMinGridSize, WarpParams::kMaxGridSize);
    if (gridSize == p.gridSize)
        return;
    WarpParams resized = p;
    resized.gridSize = gridSize;
    resized.grid.fill(0.0);
    if (HasGrid(p))
    {
        for (int row = 0; row < gridSize; ++row)
        {
            for (int column = 0; column < gridSize; ++column)
            {
                const Vec2 offset = GridOffset(p, GridPoint(gridSize, column, row));
                const size_t i = static_cast<size_t>(row * gridSize + column) * 2;
                resized.grid[i] = std::round(offset.x * 1e6) / 1e6;
                resized.grid[i + 1] = std::round(offset.y * 1e6) / 1e6;
            }
        }
    }
    p.gridSize = resized.gridSize;
    p.grid = resized.grid;
}

Vec2 MapOutputToSource(const WarpParams& p, Vec2 uv)
{
    // free-form grid correction (DesktopWarp addition)
    if (HasGrid(p))
    {
        const Vec2 offset = GridOffset(p, uv);
        uv = { uv.x - offset.x, uv.y - offset.y };
    }

    const double zoom = 1.0;
    const double xZoomed = (uv.x - 0.5) * zoom + 0.5;
    const double yZoomed = (uv.y - 0.5) * zoom + 0.5;

    // curved screen (parabola)
    uv.x += p.distortionFactorX * (-2.0 * xZoomed + p.distortionCenterX) * yZoomed * (yZoomed - 1.0);
    uv.y += p.distortionFactorY * (-2.0 * std::pow(yZoomed, p.distortionBowY) + p.distortionCenterY) * xZoomed * (xZoomed - 1.0);

    // barrel distortion: correct size to avoid cutting the edges
    if (p.distortionFactorX < 0)
    {
        const double xZenithZoomed = 0.5 * zoom + 0.5;
        const double correction = 1.0 - 0.5 * p.distortionFactorX * (-2.0 * xZenithZoomed + p.distortionCenterX);
        uv.x = (uv.x - 0.5) / correction + 0.5;
    }
    if (p.distortionFactorY < 0)
    {
        const double yZenithZoomed = 0.5 * zoom + 0.5;
        const double correction = 1.0 - 0.5 * p.distortionFactorY * (-2.0 * std::pow(yZenithZoomed, p.distortionBowY) + p.distortionCenterY);
        uv.y = (uv.y - 0.5) / correction + 0.5;
    }

    if (p.trapezTop != 1.0 || p.trapezBottom != 1.0)
    {
        const double size = Lerp(p.trapezTop, p.trapezBottom, yZoomed);
        const double reciprocal = 1.0 / size;
        uv.x = uv.x * reciprocal + (1.0 - reciprocal) / 2.0;
    }

    if (p.linearityCorrectionX != 1.0)
    {
        const double x = xZoomed - 0.5;
        uv.x = Lerp(x * std::abs(x) * 2.000001, uv.x - 0.5, p.linearityCorrectionX) + 0.5;
    }
    if (p.linearityCorrectionY != 1.0)
    {
        const double y = yZoomed - 0.5;
        uv.y = Lerp(y * std::abs(y) * 2.00001, uv.y - 0.5, p.linearityCorrectionY) + 0.5;
    }

    return uv;
}

Vec2 ApplyAnamorphic(double anamorphicFactor, Vec2 position)
{
    return { (position.x - 0.5) * anamorphicFactor + 0.5, position.y };
}

Vec2 MapDesktopToSource(const WarpParams& params, const Canvas& canvas, Vec2 out)
{
    const Vec2 canvasOut{ (canvas.desktop.x + out.x * canvas.desktop.width) / canvas.width,
                          (canvas.desktop.y + out.y * canvas.desktop.height) / canvas.height };
    const Vec2 src = ApplyAnamorphic(params.anamorphicFactor, MapOutputToSource(params, canvasOut));
    return { (src.x * canvas.width - canvas.desktop.x) / canvas.desktop.width,
             (src.y * canvas.height - canvas.desktop.y) / canvas.desktop.height };
}
