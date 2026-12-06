#pragma once

#include <array>
#include <string>
#include <vector>

// 3D color lookup table, e.g. a display calibration from DisplayCAL/ArgyllCMS, Calman or ColourSpace.
// Input and output are display-encoded RGB 0..1 (the values sent to the display, not linear light).
struct Lut3D
{
    int size = 0;             // grid points per axis
    std::vector<float> rgb;   // size^3 entries of r, g, b; red changes fastest, then green, then blue (.cube order)
    std::wstring title;       // TITLE of the file, may be empty

    static constexpr int kMinSize = 2;
    static constexpr int kMaxSize = 129;
};

// .cube (Resolve/Adobe): LUT_3D_SIZE, optional TITLE, DOMAIN_MIN/DOMAIN_MAX (only 0 0 0 / 1 1 1), comments with #.
bool ParseCubeLut(const std::string& text, Lut3D& lut, std::wstring& error);
bool LoadCubeLut(const std::wstring& path, Lut3D& lut, std::wstring& error);

// Tetrahedral interpolation (the same as the shader): reference for the tests. Input is clamped to 0..1.
std::array<float, 3> ApplyLut3D(const Lut3D& lut, float r, float g, float b);
