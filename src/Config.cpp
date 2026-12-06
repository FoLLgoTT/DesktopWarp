#include "Config.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <filesystem>

namespace
{
    const wchar_t* kGeometrySection = L"Geometry";
    const wchar_t* kSettingsSection = L"Settings";
    const wchar_t* kGridKey = L"grid";
    const wchar_t* kGridSizeKey = L"gridSize";

    std::wstring ReadString(const std::wstring& path, const wchar_t* section, const wchar_t* key, bool* present = nullptr)
    {
        const wchar_t missing[] = L"\x01";
        std::vector<wchar_t> buffer(1024);
        for (;;)
        {
            const DWORD length = GetPrivateProfileStringW(section, key, missing, buffer.data(), static_cast<DWORD>(buffer.size()), path.c_str());
            if (length + 1 < buffer.size() || buffer.size() >= 65536)  // length == size - 1: truncated
                break;
            buffer.assign(buffer.size() * 2, L'\0');
        }
        if (present)
            *present = wcscmp(buffer.data(), missing) != 0;
        if (wcscmp(buffer.data(), missing) == 0)
            return {};
        std::wstring value = buffer.data();
        // ";" or "#" start a comment at the beginning or after whitespace, so they can still be part of a value (path)
        for (size_t i = 0; i < value.size(); ++i)
        {
            if ((value[i] == L';' || value[i] == L'#') && (i == 0 || iswspace(value[i - 1])))
            {
                value.erase(i);
                break;
            }
        }
        while (!value.empty() && iswspace(value.back()))
            value.pop_back();
        return value;
    }

    bool ParseSwitch(const std::wstring& text, bool& value)
    {
        for (const wchar_t* on : { L"on", L"1", L"true", L"yes" })
        {
            if (_wcsicmp(text.c_str(), on) == 0)
            {
                value = true;
                return true;
            }
        }
        for (const wchar_t* off : { L"off", L"0", L"false", L"no" })
        {
            if (_wcsicmp(text.c_str(), off) == 0)
            {
                value = false;
                return true;
            }
        }
        return false;
    }

    std::wstring FormatNumber(double value)
    {
        wchar_t text[64];
        swprintf_s(text, L"%.6g", value);
        return text;
    }
}

const std::vector<FilterInfo>& GetFilterTable()
{
    static const std::vector<FilterInfo> table = {
        { L"sharp", L"sharp", 0.0, 1.0 },                   // cubic convolution a = -1
        { L"catmullrom", L"Catmull-Rom", 0.0, 0.5 },
        { L"mitchell", L"Mitchell", 1.0 / 3.0, 1.0 / 3.0 },
        { L"lanczos", L"Lanczos 3", 0.0, 0.0, true },
    };
    return table;
}

std::wstring DefaultConfigPath()
{
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::filesystem::path exeDir = std::filesystem::path(exe).parent_path();
    const std::filesystem::path local = exeDir / L"DesktopWarp.ini";

    // An installation in Program Files (required for UIAccess) is read-only for the user: use %APPDATA% instead
    // and seed it with the INI next to the exe.
    const HANDLE probe = CreateFileW((exeDir / L"DesktopWarp.write-test").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                     FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (probe != INVALID_HANDLE_VALUE)
    {
        CloseHandle(probe);
        return local.wstring();
    }
    wchar_t appData[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return local.wstring();
    const std::filesystem::path dir = std::filesystem::path(appData) / L"DesktopWarp";
    const std::filesystem::path roaming = dir / L"DesktopWarp.ini";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (!std::filesystem::exists(roaming, ec) && std::filesystem::exists(local, ec))
        std::filesystem::copy_file(local, roaming, ec);
    return roaming.wstring();
}

bool ParseDouble(const std::wstring& text, double& value)
{
    if (text.empty())
        return false;
    wchar_t* end = nullptr;
    value = wcstod(text.c_str(), &end);
    while (end && iswspace(*end))
        ++end;
    return end && *end == L'\0' && std::isfinite(value);
}

std::vector<std::wstring> ParseProcessList(const std::wstring& text)
{
    std::vector<std::wstring> names;
    size_t start = 0;
    while (start <= text.size())
    {
        size_t end = text.find(L',', start);
        if (end == std::wstring::npos)
            end = text.size();
        std::wstring name = text.substr(start, end - start);
        while (!name.empty() && iswspace(name.front()))
            name.erase(name.begin());
        while (!name.empty() && iswspace(name.back()))
            name.pop_back();
        if (const auto slash = name.find_last_of(L"\\/"); slash != std::wstring::npos)
            name.erase(0, slash + 1);
        if (!name.empty())
        {
            if (name.size() < 4 || _wcsicmp(name.c_str() + name.size() - 4, L".exe") != 0)
                name += L".exe";
            names.push_back(name);
        }
        start = end + 1;
    }
    return names;
}

bool LoadConfig(const std::wstring& path, Config& config, std::wstring& error)
{
    const std::wstring fullPath = std::filesystem::absolute(path).wstring();
    if (!std::filesystem::exists(fullPath))
    {
        error = L"Configuration file not found: " + fullPath;
        return false;
    }

    for (const auto& info : GetParamTable())
    {
        const std::wstring text = ReadString(fullPath, kGeometrySection, info.name);
        if (text.empty())
            continue;
        if (!ParseDouble(text, config.params.*info.member) || config.params.*info.member < info.minimum)
        {
            error = L"Invalid value for " + std::wstring(info.name) + L": " + text;
            if (std::isfinite(info.minimum))
                error += L" (minimum " + FormatNumber(info.minimum) + L")";
            return false;
        }
    }

    if (const std::wstring text = ReadString(fullPath, kGeometrySection, kGridSizeKey); !text.empty())
    {
        double size = 0.0;
        if (!ParseDouble(text, size) || size != std::floor(size) || size < WarpParams::kMinGridSize || size > WarpParams::kMaxGridSize)
        {
            error = L"Invalid value for " + std::wstring(kGridSizeKey) + L": " + text + L" (" + std::to_wstring(WarpParams::kMinGridSize) +
                    L" to " + std::to_wstring(WarpParams::kMaxGridSize) + L")";
            return false;
        }
        config.params.gridSize = static_cast<int>(size);
    }
    if (const std::wstring text = ReadString(fullPath, kGeometrySection, kGridKey); !text.empty())
    {
        // comma separated: x, y offset of each point, row by row
        std::vector<double> values;
        size_t start = 0;
        bool valid = true;
        while (valid && start <= text.size())
        {
            size_t end = text.find(L',', start);
            if (end == std::wstring::npos)
                end = text.size();
            std::wstring item = text.substr(start, end - start);
            while (!item.empty() && iswspace(item.front()))
                item.erase(item.begin());
            double v = 0.0;
            valid = ParseDouble(item, v);
            values.push_back(v);
            start = end + 1;
        }
        const size_t expected = static_cast<size_t>(config.params.gridSize * config.params.gridSize * 2);
        if (!valid || values.size() != expected)
        {
            error = L"Invalid value for " + std::wstring(kGridKey) + L": expected " + std::to_wstring(expected) + L" numbers (gridSize " +
                    std::to_wstring(config.params.gridSize) + L") separated by commas.";
            return false;
        }
        std::copy(values.begin(), values.end(), config.params.grid.begin());
    }

    Settings& s = config.settings;
    if (auto v = ReadString(fullPath, kSettingsSection, L"display"); !v.empty())
        s.display = v;
    if (auto v = ReadString(fullPath, kSettingsSection, L"canvas"); !v.empty())
        s.canvas = v;
    bool present = false;
    const std::wstring processes = ReadString(fullPath, kSettingsSection, L"anamorphicOffProcesses", &present);
    if (present)
        s.anamorphicOffProcesses = ParseProcessList(processes);  // empty = never switch off
    s.lutOffProcesses = ParseProcessList(ReadString(fullPath, kSettingsSection, L"lutOffProcesses"));
    for (auto [key, target] : { std::pair{ L"lutSdr", &s.lutSdr }, std::pair{ L"lutHdr", &s.lutHdr } })
    {
        auto v = ReadString(fullPath, kSettingsSection, key);
        if (v.empty())
            continue;
        if (v.size() >= 2 && v.front() == L'"' && v.back() == L'"')
            v = v.substr(1, v.size() - 2);
        std::filesystem::path lut(v);
        if (lut.is_relative())
            lut = std::filesystem::path(fullPath).parent_path() / lut;  // relative to the INI
        *target = lut.lexically_normal().wstring();
    }

    if (auto v = ReadString(fullPath, kSettingsSection, L"hdr"); !v.empty())
    {
        if (_wcsicmp(v.c_str(), L"auto") == 0)
            s.hdr = true;
        else if (_wcsicmp(v.c_str(), L"off") == 0)
            s.hdr = false;
        else
        {
            error = L"Invalid value for hdr: " + v + L" (auto or off)";
            return false;
        }
    }
    if (auto v = ReadString(fullPath, kSettingsSection, L"antiAliasing"); !v.empty())
    {
        if (!ParseSwitch(v, s.antiAliasing))
        {
            error = L"Invalid value for antiAliasing: " + v + L" (on or off)";
            return false;
        }
    }
    if (auto v = ReadString(fullPath, kSettingsSection, L"linearLight"); !v.empty())
    {
        if (!ParseSwitch(v, s.linearLight))
        {
            error = L"Invalid value for linearLight: " + v + L" (on or off)";
            return false;
        }
    }
    if (auto v = ReadString(fullPath, kSettingsSection, L"filter"); !v.empty())
    {
        const auto& filters = GetFilterTable();
        const auto it = std::find_if(filters.begin(), filters.end(), [&](const FilterInfo& f) { return _wcsicmp(v.c_str(), f.name) == 0; });
        if (it != filters.end())
            s.filter = static_cast<int>(it - filters.begin());
        else
        {
            error = L"Invalid value for filter: " + v + L" (sharp, catmullrom, mitchell or lanczos)";
            return false;
        }
    }
    if (auto v = ReadString(fullPath, kSettingsSection, L"antiRinging"); !v.empty())
    {
        if (!ParseSwitch(v, s.antiRinging))
        {
            error = L"Invalid value for antiRinging: " + v + L" (on or off)";
            return false;
        }
    }
    if (auto v = ReadString(fullPath, kSettingsSection, L"calibrationKeys"); !v.empty())
    {
        if (_wcsicmp(v.c_str(), L"all") == 0)
            s.calibrationBlocksAllKeys = true;
        else if (_wcsicmp(v.c_str(), L"own") == 0)
            s.calibrationBlocksAllKeys = false;
        else
        {
            error = L"Invalid value for calibrationKeys: " + v + L" (all or own)";
            return false;
        }
    }
    return true;
}

bool SaveParams(const std::wstring& path, const WarpParams& params, std::wstring& error)
{
    const std::wstring fullPath = std::filesystem::absolute(path).wstring();
    for (const auto& info : GetParamTable())
    {
        if (!WritePrivateProfileStringW(kGeometrySection, info.name, FormatNumber(params.*info.member).c_str(), fullPath.c_str()))
        {
            error = L"Could not write: " + fullPath;
            return false;
        }
    }
    // the grid only when used (an unused grid would be a long line of zeros)
    std::wstring grid;
    if (HasGrid(params))
    {
        for (size_t i = 0; i < static_cast<size_t>(params.gridSize * params.gridSize * 2); ++i)
        {
            if (i > 0)
                grid += (i % 2 == 0) ? L",  " : L", ";
            grid += FormatNumber(params.grid[i]);
        }
    }
    const std::wstring gridSize = std::to_wstring(params.gridSize);
    const bool writeSize = !grid.empty() || params.gridSize != WarpParams{}.gridSize;
    if ((!WritePrivateProfileStringW(kGeometrySection, kGridSizeKey, writeSize ? gridSize.c_str() : nullptr, fullPath.c_str()) && writeSize) ||
        (!WritePrivateProfileStringW(kGeometrySection, kGridKey, grid.empty() ? nullptr : grid.c_str(), fullPath.c_str()) && !grid.empty()))
    {
        error = L"Could not write: " + fullPath;
        return false;
    }
    return true;
}

bool SaveImageSettings(const std::wstring& path, bool linearLight, int filter, bool antiRinging, std::wstring& error)
{
    const std::wstring fullPath = std::filesystem::absolute(path).wstring();
    const auto& filters = GetFilterTable();
    const wchar_t* name = filters[static_cast<size_t>(std::clamp(filter, 0, static_cast<int>(filters.size()) - 1))].name;
    if (!WritePrivateProfileStringW(kSettingsSection, L"linearLight", linearLight ? L"on" : L"off", fullPath.c_str()) ||
        !WritePrivateProfileStringW(kSettingsSection, L"filter", name, fullPath.c_str()) ||
        !WritePrivateProfileStringW(kSettingsSection, L"antiRinging", antiRinging ? L"on" : L"off", fullPath.c_str()))
    {
        error = L"Could not write: " + fullPath;
        return false;
    }
    return true;
}
