#pragma once

#include <array>
#include <string>
#include <vector>

// Geometry parameters, identical in name and meaning to the constants in
// https://github.com/FoLLgoTT/Warping/blob/main/warping.hlsl (except anamorphicFactor, a DesktopWarp addition)
struct WarpParams
{
    double distortionFactorX = 0.0;    // higher = more curved distortion
    double distortionFactorY = 0.0;    // higher = more curved distortion
    double distortionCenterX = 1.0;    // 1 = symmetrical. 0 = only bottom. 2 = only top.
    double distortionCenterY = 1.0;    // 1 = symmetrical. 0 = only bottom. 2 = only top.
    double distortionBowY = 1.0;       // 1 = none. >1 bow to bottom. <1 bow to top
    double trapezTop = 1.0;            // trapezoid factor for the top (use values < 1.0 to avoid cutting the edges)
    double trapezBottom = 1.0;         // trapezoid factor for the bottom (use values < 1.0 to avoid cutting the edges)
    double linearityCorrectionX = 1.0; // horizontal linearity for anamorphic lens
    double linearityCorrectionY = 1.0; // vertical linearity for anamorphic lens
    double anamorphicFactor = 1.0;     // aspect ratio change of an anamorphic lens (e.g. 1.33), 1 = no lens
    double edgeBrightnessX = 0.0;      // brightens the left and right edge relative to the center (0.2 = 20 %), 0 = off
    double edgeBrightnessY = 0.0;      // brightens the top and bottom edge relative to the center

    // Free-form correction before the formula: offsets (x, y) of a gridSize x gridSize grid of points spread evenly
    // over the canvas (row by row, in canvas widths/heights). A point moves the image content at its position by its
    // offset on the screen; in between the offsets are interpolated smoothly. All 0 = off.
    // Only the first gridSize * gridSize * 2 values are used, the rest is always 0.
    static constexpr int kMinGridSize = 3;
    static constexpr int kMaxGridSize = 9;
    int gridSize = 5;
    std::array<double, kMaxGridSize * kMaxGridSize * 2> grid{};
};

struct ParamInfo
{
    const wchar_t* name;
    double WarpParams::*member;
    double defaultValue;
    double step;
    double minimum; // smaller values would divide by zero or raise 0 to a negative power in the formula
    const wchar_t* label;  // readable name for the calibration display
    double barMinimum;     // usual range, shown as the bar of the calibration display (values outside are allowed)
    double barMaximum;
};

const std::vector<ParamInfo>& GetParamTable();
const ParamInfo* FindParam(const std::wstring& name);
bool IsIdentity(const WarpParams& params);
bool SameParams(const WarpParams& a, const WarpParams& b);  // all parameters and the grid
bool HasGrid(const WarpParams& params);

struct Vec2
{
    double x;
    double y;
};

// Port of main() in warping.hlsl: maps a normalized output position (0..1, origin top left)
// to the normalized source position that is shown there. The shader's zoom is 1 because the
// warp is applied at the native resolution of the display.
Vec2 MapOutputToSource(const WarpParams& params, Vec2 output);

// Interpolated grid offset at a normalized canvas position (Catmull-Rom through the grid points, linear beyond the
// outer points). MapOutputToSource applies it first: output - GridOffset(output) goes into the formula.
Vec2 GridOffset(const WarpParams& params, Vec2 canvasPosition);
// Normalized canvas position of grid point (column, row) without offset.
Vec2 GridPoint(int gridSize, int column, int row);
// Changes the number of grid points; the new points take the interpolated offsets of the old grid (same shape).
void ResizeGrid(WarpParams& params, int gridSize);

struct Rect
{
    double x;
    double y;
    double width;
    double height;
};

// The projection surface (= full output signal of the display, e.g. 3840x2160) and the area the Windows
// desktop occupies on it. They differ when a smaller desktop resolution is shown without scaling
// (black bars), e.g. a per-movie resolution like 3840x1600 on a 3840x2160 projector.
struct Canvas
{
    double width = 1.0;
    double height = 1.0;
    Rect desktop{ 0.0, 0.0, 1.0, 1.0 };  // in canvas pixels
};

// Squeezes the image horizontally around the canvas center by 1 / anamorphicFactor so that the lens, which
// stretches it by anamorphicFactor, restores the original aspect ratio. Takes and returns canvas coordinates.
Vec2 ApplyAnamorphic(double anamorphicFactor, Vec2 canvasPosition);

// Same as MapOutputToSource followed by ApplyAnamorphic, but the warp is defined on the whole canvas: takes and
// returns normalized desktop coordinates (0..1 = desktop area).
Vec2 MapDesktopToSource(const WarpParams& params, const Canvas& canvas, Vec2 desktopOutput);
