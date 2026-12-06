#include "../src/WarpMath.h"
#include "../src/Config.h"
#include "../src/CubeLut.h"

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
        CHECK(empty.settings.lutOffProcesses.empty() && empty.settings.lutSdr.empty());

        // LUT: relative to the INI, quotes removed; its own process list
        WritePrivateProfileStringW(L"Settings", L"lutSdr", L"\"luts\\my display.cube\"   ; comment", path.c_str());
        WritePrivateProfileStringW(L"Settings", L"lutOffProcesses", L"madvr, mpv", path.c_str());
        Config lut;
        CHECK(LoadConfig(path, lut, error));
        CHECK(lut.settings.lutSdr == std::wstring(dir) + L"luts\\my display.cube");
        CHECK(lut.settings.lutOffProcesses.size() == 2 && lut.settings.lutOffProcesses[1] == L"mpv.exe");
        WritePrivateProfileStringW(L"Settings", L"lutSdr", L"C:\\cal\\x.cube", path.c_str());
        WritePrivateProfileStringW(L"Settings", L"lutHdr", L"hdr.cube", path.c_str());
        CHECK(LoadConfig(path, lut, error) && lut.settings.lutSdr == L"C:\\cal\\x.cube" &&
              lut.settings.lutHdr == std::wstring(dir) + L"hdr.cube");
        DeleteFileW(path.c_str());
    }

    // .cube files: identity and a nonlinear LUT, errors; the interpolation hits the grid points exactly and is
    // tetrahedral in between (on the gray axis only the gray entries count).
    void CubeLutParsing()
    {
        Lut3D lut;
        std::wstring error;
        const std::string identity2 =
            "\xEF\xBB\xBF# comment\r\nTITLE \"My display\"\r\nLUT_3D_SIZE 2\r\nDOMAIN_MIN 0 0 0\r\nDOMAIN_MAX 1.0 1 1\r\n"
            "0 0 0\r\n1 0 0\r\n0 1 0\r\n1 1 0\r\n0 0 1\r\n1 0 1\r\n0 1 1\r\n1 1 1\r\n";
        CHECK(ParseCubeLut(identity2, lut, error));
        CHECK(lut.size == 2 && lut.rgb.size() == 24 && lut.title == L"My display");
        const auto mid = ApplyLut3D(lut, 0.2f, 0.7f, 0.4f);
        CHECK(Near(mid[0], 0.2, 1e-6) && Near(mid[1], 0.7, 1e-6) && Near(mid[2], 0.4, 1e-6));
        const auto clamped = ApplyLut3D(lut, -1.0f, 2.0f, 0.5f);
        CHECK(Near(clamped[0], 0.0, 1e-6) && Near(clamped[1], 1.0, 1e-6) && Near(clamped[2], 0.5, 1e-6));

        // size 5, out = (g^2, b, r): exact on the grid points
        std::string text = "LUT_3D_SIZE 5\n";
        for (int b = 0; b < 5; ++b)
            for (int g = 0; g < 5; ++g)
                for (int r = 0; r < 5; ++r)
                {
                    char row[96];
                    std::snprintf(row, sizeof(row), "%.6f %.6f %.6f\n", (g / 4.0) * (g / 4.0), b / 4.0, r / 4.0);
                    text += row;
                }
        CHECK(ParseCubeLut(text, lut, error));
        const auto grid = ApplyLut3D(lut, 0.75f, 0.5f, 0.25f);
        CHECK(Near(grid[0], 0.25, 1e-6) && Near(grid[1], 0.25, 1e-6) && Near(grid[2], 0.75, 1e-6));
        // between grid points: linear channels stay exact, g^2 follows the chord between g = 0.5 and 0.75 (not 0.36)
        const auto between = ApplyLut3D(lut, 0.1f, 0.6f, 0.3f);
        CHECK(Near(between[1], 0.3, 1e-6) && Near(between[2], 0.1, 1e-6) && Near(between[0], 0.375, 1e-5));

        CHECK(!ParseCubeLut("LUT_1D_SIZE 4\n0 0 0\n", lut, error));
        CHECK(!ParseCubeLut("0 0 0\n", lut, error));                                  // data before the size
        CHECK(!ParseCubeLut("LUT_3D_SIZE 2\n0 0 0\n1 0 0\n", lut, error));            // too few entries
        CHECK(!ParseCubeLut("LUT_3D_SIZE 1\n0 0 0\n", lut, error));                   // too small
        CHECK(!ParseCubeLut("LUT_3D_SIZE 2\nDOMAIN_MAX 2 2 2\n", lut, error));        // other input range
        CHECK(!ParseCubeLut("LUT_3D_SIZE 2\n0 0 x\n", lut, error));
        CHECK(!ParseCubeLut(identity2 + "1 1 1\n", lut, error));                       // too many entries
        CHECK(lut.size == 5);  // a failed parse leaves the LUT unchanged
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
        CHECK(!load(L"edgeBrightnessX", L"-0.1"));
        CHECK(!load(L"grid", L"0.1, 0.2"));  // wrong count

        auto keys = [&](const wchar_t* value, bool& blocksAll) {
            DeleteFileW(path.c_str());
            WritePrivateProfileStringW(L"Settings", L"calibrationKeys", value, path.c_str());
            Config config;
            std::wstring error;
            const bool ok = LoadConfig(path, config, error);
            blocksAll = config.settings.calibrationBlocksAllKeys;
            return ok;
        };
        bool blocksAll = false;
        CHECK(keys(L"own", blocksAll) && !blocksAll);
        CHECK(keys(L"all", blocksAll) && blocksAll);
        CHECK(!keys(L"some", blocksAll));

        auto settings = [&](const wchar_t* key, const wchar_t* value, Settings& s) {
            DeleteFileW(path.c_str());
            WritePrivateProfileStringW(L"Settings", key, value, path.c_str());
            Config config;
            std::wstring error;
            const bool ok = LoadConfig(path, config, error);
            s = config.settings;
            return ok;
        };
        Settings s;
        CHECK(settings(L"filter", L"catmullrom", s) && s.filter == 1 && GetFilterTable()[1].c == 0.5);
        CHECK(settings(L"filter", L"Mitchell", s) && s.filter == 2 && std::abs(GetFilterTable()[2].b - 1.0 / 3.0) < 1e-12);
        CHECK(settings(L"filter", L"sharp", s) && s.filter == 0 && GetFilterTable()[0].b == 0.0 && GetFilterTable()[0].c == 1.0);
        CHECK(settings(L"filter", L"lanczos", s) && s.filter == 3 && GetFilterTable()[3].lanczos && !GetFilterTable()[0].lanczos);
        CHECK(!settings(L"filter", L"original", s));
        CHECK(settings(L"linearLight", L"off", s) && !s.linearLight);
        CHECK(!settings(L"linearLight", L"maybe", s));
        CHECK(settings(L"antiRinging", L"off", s) && !s.antiRinging);
        CHECK(!settings(L"antiRinging", L"1x", s));
        CHECK(Settings{}.linearLight && Settings{}.filter == 0 && Settings{}.antiRinging);

        // saved from the calibration and read back
        DeleteFileW(path.c_str());
        std::wstring error;
        CHECK(SaveImageSettings(path, false, 3, false, error));
        Config saved;
        CHECK(LoadConfig(path, saved, error) && !saved.settings.linearLight && saved.settings.filter == 3 && !saved.settings.antiRinging);
        DeleteFileW(path.c_str());
    }

    // The interpolation passes through the grid points, is smooth in between and moves the image content.
    void GridCorrection()
    {
        WarpParams p;
        CHECK(!HasGrid(p));
        const int center = 2 * p.gridSize + 2;
        p.grid[center * 2] = 0.02;
        p.grid[center * 2 + 1] = -0.01;
        CHECK(HasGrid(p) && !IsIdentity(p));
        const Vec2 atPoint = GridOffset(p, GridPoint(5, 2, 2));
        CHECK(Near(atPoint.x, 0.02) && Near(atPoint.y, -0.01));
        const Vec2 neighbour = GridOffset(p, GridPoint(5, 3, 2));
        CHECK(Near(neighbour.x, 0.0) && Near(neighbour.y, 0.0));
        const Vec2 between = GridOffset(p, { 0.625, 0.5 });
        CHECK(between.x > 0.0 && between.x < 0.02);
        // content at the point appears offset: output (point + offset) shows source (point)
        const Vec2 s = MapOutputToSource(p, { 0.5 + 0.02, 0.5 - 0.01 });
        CHECK(Near(s.x, 0.5, 2e-3) && Near(s.y, 0.5, 2e-3));

        // saved and loaded with the INI
        wchar_t dir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, dir);
        const std::wstring path = std::wstring(dir) + L"DesktopWarpGridTest.ini";
        DeleteFileW(path.c_str());
        WritePrivateProfileStringW(L"Geometry", L"distortionFactorX", L"0", path.c_str());
        std::wstring error;
        CHECK(SaveParams(path, p, error));
        Config config;
        CHECK(LoadConfig(path, config, error));
        CHECK(SameParams(config.params, p));
        CHECK(SaveParams(path, WarpParams{}, error));  // unused grid: key removed
        wchar_t value[16] = {};
        GetPrivateProfileStringW(L"Geometry", L"grid", L"missing", value, 16, path.c_str());
        CHECK(std::wstring(value) == L"missing");

        // another grid size: saved with gridSize, the number of values must match
        WarpParams fine = p;
        ResizeGrid(fine, 9);
        CHECK(fine.gridSize == 9);
        CHECK(SaveParams(path, fine, error));
        Config fineConfig;
        CHECK(LoadConfig(path, fineConfig, error));
        CHECK(SameParams(fineConfig.params, fine));
        WritePrivateProfileStringW(L"Geometry", L"gridSize", L"7", path.c_str());
        Config mismatch;
        CHECK(!LoadConfig(path, mismatch, error));
        WritePrivateProfileStringW(L"Geometry", L"gridSize", L"10", path.c_str());
        CHECK(!LoadConfig(path, mismatch, error));
        DeleteFileW(path.c_str());
    }

    // Changing the grid size keeps the shape of the correction: 5 -> 9 is exact at the old points (9 contains the
    // 5 x 5 positions), and back to 5 restores the original offsets.
    void GridResize()
    {
        WarpParams p;
        p.grid[(1 * 5 + 3) * 2] = 0.02;
        p.grid[(2 * 5 + 2) * 2 + 1] = -0.015;
        p.grid[(4 * 5 + 0) * 2] = 0.01;
        WarpParams fine = p;
        ResizeGrid(fine, 9);
        bool same = true;
        for (double y = 0.0; y <= 1.0; y += 0.25)
        {
            for (double x = 0.0; x <= 1.0; x += 0.25)
            {
                const Vec2 a = GridOffset(p, { x, y }), b = GridOffset(fine, { x, y });
                same = same && Near(a.x, b.x, 1e-6) && Near(a.y, b.y, 1e-6);
            }
        }
        CHECK(same);
        WarpParams back = fine;
        ResizeGrid(back, 5);
        CHECK(SameParams(back, p));
        // coarser grid: values beyond the used points stay 0
        WarpParams coarse = p;
        ResizeGrid(coarse, 3);
        bool tailZero = true;
        for (size_t i = 3 * 3 * 2; i < coarse.grid.size(); ++i)
            tailZero = tailZero && coarse.grid[i] == 0.0;
        CHECK(coarse.gridSize == 3 && tailZero);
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
    CubeLutParsing();
    ConfigRejectsInvalidValues();
    GridCorrection();
    GridResize();

    if (g_failures == 0)
        std::printf("All tests passed.\n");
    return g_failures == 0 ? 0 : 1;
}
