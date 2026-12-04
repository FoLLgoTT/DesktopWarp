#include "../src/WarpMath.h"
#include "../src/Config.h"

#include <Windows.h>

#include <cmath>
#include <cstdio>

namespace
{
    int g_failures = 0;

    void Check(bool condition, const char* what, int line)
    {
        if (!condition)
        {
            std::printf("FAILED (line %d): %s\n", line, what);
            ++g_failures;
        }
    }

    bool Near(double a, double b, double eps = 1e-6)
    {
        return std::abs(a - b) <= eps;
    }

#define CHECK(cond) Check((cond), #cond, __LINE__)

    void IdentityMapsToItself()
    {
        WarpParams p;
        CHECK(IsIdentity(p));
        for (double y : { 0.0, 0.3, 0.5, 1.0 })
        {
            for (double x : { 0.0, 0.25, 0.5, 1.0 })
            {
                const Vec2 s = MapOutputToSource(p, { x, y });
                CHECK(Near(s.x, x) && Near(s.y, y));
            }
        }
    }

    void CurvatureFollowsParabola()
    {
        WarpParams p;
        p.distortionFactorX = 0.1;
        CHECK(!IsIdentity(p));
        // no shift at top and bottom edge
        CHECK(Near(MapOutputToSource(p, { 0.0, 0.0 }).x, 0.0));
        CHECK(Near(MapOutputToSource(p, { 0.0, 1.0 }).x, 0.0));
        // 0.1 * (0 + 1) * 0.5 * (0.5 - 1) = -0.025 at the left edge, center row
        CHECK(Near(MapOutputToSource(p, { 0.0, 0.5 }).x, -0.025));
        CHECK(Near(MapOutputToSource(p, { 1.0, 0.5 }).x, 1.025));
        CHECK(Near(MapOutputToSource(p, { 0.5, 0.5 }).x, 0.5));
    }

    void BarrelCorrectionKeepsEdges()
    {
        WarpParams p;
        p.distortionFactorX = -0.1;
        // size correction of the shader maps the bulged edge of the center row exactly to the picture edge
        CHECK(Near(MapOutputToSource(p, { 0.0, 0.5 }).x, 0.0));
        CHECK(Near(MapOutputToSource(p, { 1.0, 0.5 }).x, 1.0));
    }

    void TrapezoidScalesRows()
    {
        WarpParams p;
        p.trapezTop = 0.8;
        CHECK(Near(MapOutputToSource(p, { 0.5, 0.0 }).x, 0.5));
        CHECK(Near(MapOutputToSource(p, { 0.0, 0.0 }).x, -0.125));
        CHECK(Near(MapOutputToSource(p, { 0.0, 1.0 }).x, 0.0));
    }

    void LinearityBlends()
    {
        WarpParams p;
        p.linearityCorrectionX = 0.5;
        CHECK(Near(MapOutputToSource(p, { 0.25, 0.5 }).x, 0.3125, 1e-5));
        CHECK(Near(MapOutputToSource(p, { 0.5, 0.5 }).x, 0.5));
        CHECK(Near(MapOutputToSource(p, { 0.0, 0.5 }).x, 0.0, 1e-5));
    }

    void CanvasMapping()
    {
        WarpParams p;
        p.distortionFactorY = 0.1;
        p.trapezTop = 0.9;

        // desktop fills the canvas: identical to the plain mapping
        Canvas full{ 3840, 2160, { 0, 0, 3840, 2160 } };
        for (double y : { 0.0, 0.3, 1.0 })
        {
            for (double x : { 0.0, 0.4, 1.0 })
            {
                const Vec2 a = MapDesktopToSource(p, full, { x, y });
                const Vec2 b = MapOutputToSource(p, { x, y });
                CHECK(Near(a.x, b.x) && Near(a.y, b.y));
            }
        }

        // letterbox 3840x1600 centered: the warp is evaluated at the canvas position of each desktop pixel
        Canvas letterbox{ 3840, 2160, { 0, 280, 3840, 1600 } };
        const Vec2 top = MapDesktopToSource(p, letterbox, { 0.5, 0.0 });
        const Vec2 expected = MapOutputToSource(p, { 0.5, 280.0 / 2160.0 });
        CHECK(Near(top.x, expected.x));
        CHECK(Near(top.y, (expected.y * 2160.0 - 280.0) / 1600.0));

        // identity warp maps every desktop pixel to itself, whatever the canvas
        WarpParams identity;
        const Vec2 i = MapDesktopToSource(identity, letterbox, { 0.25, 0.75 });
        CHECK(Near(i.x, 0.25) && Near(i.y, 0.75));
    }

    // Values that would produce NaN in the formula (division by zero, pow(0, negative)) are rejected.
    void ConfigRejectsInvalidValues()
    {
        wchar_t dir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, dir);
        const std::wstring path = std::wstring(dir) + L"DesktopWarpTest.ini";
        auto load = [&](const wchar_t* key, const wchar_t* value) {
            DeleteFileW(path.c_str());
            WritePrivateProfileStringW(L"Geometry", key, value, path.c_str());
            Config config;
            std::wstring error;
            return LoadConfig(path, config, error);
        };
        CHECK(load(L"trapezTop", L"0.9"));
        CHECK(!load(L"trapezTop", L"0"));
        CHECK(!load(L"trapezBottom", L"-1"));
        CHECK(!load(L"distortionBowY", L"0"));
        CHECK(load(L"distortionFactorX", L"-0.2"));
        DeleteFileW(path.c_str());
    }
}

int main()
{
    CanvasMapping();
    IdentityMapsToItself();
    CurvatureFollowsParabola();
    BarrelCorrectionKeepsEdges();
    TrapezoidScalesRows();
    LinearityBlends();
    ConfigRejectsInvalidValues();

    if (g_failures == 0)
        std::printf("All tests passed.\n");
    return g_failures == 0 ? 0 : 1;
}
