#pragma once

#include "WarpMath.h"

#include <string>

struct Settings
{
    std::wstring display;                           // empty = auto, list index or GDI name like \\.\DISPLAY2
    std::wstring canvas = L"auto";                  // auto, desktop or WxH (projection surface)
};

struct Config
{
    WarpParams params;
    Settings settings;
};

std::wstring DefaultConfigPath();
bool ParseDouble(const std::wstring& text, double& value);
bool LoadConfig(const std::wstring& path, Config& config, std::wstring& error);
bool SaveParams(const std::wstring& path, const WarpParams& params, std::wstring& error);
