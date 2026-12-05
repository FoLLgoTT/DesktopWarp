#pragma once

#include "WarpMath.h"

#include <string>
#include <vector>

struct Settings
{
    std::wstring display;                           // empty = auto, list index or GDI name like \\.\DISPLAY2
    std::wstring canvas = L"auto";                  // auto, desktop or WxH (projection surface)
    // While one of these programs runs, anamorphicFactor is ignored (the player scales for the lens itself).
    // Executable names, case-insensitive; ".exe" is optional in the INI.
    std::vector<std::wstring> anamorphicOffProcesses = { L"mpc-hc64.exe", L"mpc-hc.exe", L"mpc-be64.exe", L"mpc-be.exe" };
    bool hdr = true;           // hdr=auto: HDR desktops are captured and shown in HDR (scRGB); off = tone mapped 8 bit
    bool antiAliasing = true;  // widen the filter where the warp shrinks the image
    bool linearLight = true;   // SDR: filter in linear light instead of on the sRGB values
    int filter = 0;            // index in GetFilterTable(), 0 = sharp
    // While the calibration is open, keys without Alt/Windows key never reach other programs (not only its own keys).
    bool calibrationBlocksAllKeys = true;
};

// Cubic filters (filter= in [Settings]) as Mitchell-Netravali B and C. Index 0 is the default.
struct FilterInfo
{
    const wchar_t* name;   // INI value
    const wchar_t* label;  // calibration display
    double b;
    double c;
};
const std::vector<FilterInfo>& GetFilterTable();

struct Config
{
    WarpParams params;
    Settings settings;
};

std::wstring DefaultConfigPath();
bool ParseDouble(const std::wstring& text, double& value);
// Comma separated executable names -> normalized names with ".exe".
std::vector<std::wstring> ParseProcessList(const std::wstring& text);
bool LoadConfig(const std::wstring& path, Config& config, std::wstring& error);
bool SaveParams(const std::wstring& path, const WarpParams& params, std::wstring& error);
// linearLight and filter in [Settings] (changed in the calibration)
bool SaveImageSettings(const std::wstring& path, bool linearLight, int filter, std::wstring& error);
