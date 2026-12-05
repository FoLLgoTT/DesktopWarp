#include "WarpMath.h"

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
    return true;
}

Vec2 MapOutputToSource(const WarpParams& p, Vec2 uv)
{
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
