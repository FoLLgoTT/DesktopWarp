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

    // anamorphicFactor squeezes horizontally around the canvas center, after the warp.
    void AnamorphicSqueeze()
    {
        WarpParams p;
        p.anamorphicFactor = 4.0 / 3.0;
        CHECK(!IsIdentity(p));

        // full canvas: the desktop occupies the center 3/4 of the width, height unchanged
        const Canvas full{ 3840, 2160, { 0, 0, 3840, 2160 } };
        CHECK(Near(MapDesktopToSource(p, full, { 0.125, 0.3 }).x, 0.0));
        CHECK(Near(MapDesktopToSource(p, full, { 0.875, 0.3 }).x, 1.0));
        CHECK(Near(MapDesktopToSource(p, full, { 0.5, 0.3 }).x, 0.5));
        CHECK(Near(MapDesktopToSource(p, full, { 0.25, 0.3 }).y, 0.3));

        // the squeeze is centered on the native canvas, also with black bars
        const Canvas pillarbox{ 3840, 2160, { 480, 0, 2880, 2160 } };
        const Vec2 s = MapDesktopToSource(p, pillarbox, { 0.0, 0.5 });
        CHECK(Near(s.x * 2880.0 + 480.0, (480.0 / 3840.0 - 0.5) * 4.0 / 3.0 * 3840.0 + 1920.0));

        // applied after the warp, which stays relative to the native canvas
        p.distortionFactorX = 0.05;
        const Vec2 warped = MapOutputToSource(p, { 0.2, 0.1 });
        const Vec2 squeezed = MapDesktopToSource(p, full, { 0.2, 0.1 });
        CHECK(Near(squeezed.x, (warped.x - 0.5) * 4.0 / 3.0 + 0.5) && Near(squeezed.y, warped.y));
    }

    void ProcessList()
    {
        const auto names = ParseProcessList(L" mpc-hc64.exe, MPC-BE ,C:\\Tools\\player.EXE,, ");
        CHECK(names.size() == 3);
        if (names.size() == 3)
        {
            CHECK(names[0] == L"mpc-hc64.exe");
            CHECK(names[1] == L"MPC-BE.exe");
            CHECK(names[2] == L"player.EXE");
        }
        CHECK(ParseProcessList(L"").empty());

        wchar_t dir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, dir);
        const std::wstring path = std::wstring(dir) + L"DesktopWarpProcessTest.ini";
        DeleteFileW(path.c_str());
        WritePrivateProfileStringW(L"Geometry", L"anamorphicFactor", L"1.33", path.c_str());
        Config config;
        std::wstring error;
        CHECK(LoadConfig(path, config, error));
        CHECK(Near(config.params.anamorphicFactor, 1.33));
        CHECK(!config.settings.anamorphicOffProcesses.empty());  // key missing: default list (MPC-HC/BE)
        WritePrivateProfileStringW(L"Settings", L"anamorphicOffProcesses", L"", path.c_str());
        Config empty;
        CHECK(LoadConfig(path, empty, error));
        CHECK(empty.settings.anamorphicOffProcesses.empty());    // empty value: never switch off
        DeleteFileW(path.c_str());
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
        CHECK(!load(L"anamorphicFactor", L"0"));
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
    AnamorphicSqueeze();
    ProcessList();
    ConfigRejectsInvalidValues();

    if (g_failures == 0)
        std::printf("All tests passed.\n");
    return g_failures == 0 ? 0 : 1;
}
