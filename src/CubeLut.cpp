#include "CubeLut.h"

#include <Windows.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <sstream>

namespace
{
    std::wstring Widen(const std::string& text)
    {
        if (text.empty())
            return {};
        const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
        std::wstring wide(static_cast<size_t>(length), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
        return wide;
    }

    bool IsSpace(char c)
    {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
    }

    // Splits a line into whitespace separated tokens.
    std::vector<std::string> Tokens(const std::string& line)
    {
        std::vector<std::string> tokens;
        size_t i = 0;
        while (i < line.size())
        {
            while (i < line.size() && IsSpace(line[i]))
                ++i;
            const size_t start = i;
            while (i < line.size() && !IsSpace(line[i]))
                ++i;
            if (i > start)
                tokens.push_back(line.substr(start, i - start));
        }
        return tokens;
    }

    // Locale independent (the decimal separator is always a dot in .cube files).
    bool ParseFloat(const std::string& text, float& value)
    {
        const char* first = text.data();
        const char* last = first + text.size();
        if (first != last && *first == '+')
            ++first;
        const auto result = std::from_chars(first, last, value);
        return result.ec == std::errc() && result.ptr == last && std::isfinite(value);
    }

    std::wstring LineInfo(int line)
    {
        return L" (line " + std::to_wstring(line) + L")";
    }
}

bool ParseCubeLut(const std::string& text, Lut3D& lut, std::wstring& error)
{
    Lut3D result;
    size_t expected = 0;
    std::istringstream stream(text);
    std::string line;
    int lineNumber = 0;
    while (std::getline(stream, line))
    {
        ++lineNumber;
        if (lineNumber == 1 && line.size() >= 3 && line.compare(0, 3, "\xEF\xBB\xBF") == 0)
            line.erase(0, 3);  // UTF-8 BOM
        if (const size_t hash = line.find('#'); hash != std::string::npos)
            line.erase(hash);
        const auto tokens = Tokens(line);
        if (tokens.empty())
            continue;
        const std::string& key = tokens[0];

        if (key == "TITLE")
        {
            const size_t open = line.find('"'), close = line.rfind('"');
            result.title = Widen(open != std::string::npos && close > open ? line.substr(open + 1, close - open - 1)
                                                                           : (tokens.size() > 1 ? tokens[1] : std::string()));
            continue;
        }
        if (key == "LUT_1D_SIZE")
        {
            error = L"1D LUTs are not supported, only 3D LUTs (LUT_3D_SIZE).";
            return false;
        }
        if (key == "LUT_3D_SIZE")
        {
            float size = 0.0f;
            if (tokens.size() != 2 || !ParseFloat(tokens[1], size) || size != std::floor(size) || size < Lut3D::kMinSize ||
                size > Lut3D::kMaxSize)
            {
                error = L"Invalid LUT_3D_SIZE" + LineInfo(lineNumber) + L", supported are " + std::to_wstring(Lut3D::kMinSize) + L" to " +
                        std::to_wstring(Lut3D::kMaxSize) + L".";
                return false;
            }
            if (result.size != 0)
            {
                error = L"LUT_3D_SIZE appears twice" + LineInfo(lineNumber) + L".";
                return false;
            }
            result.size = static_cast<int>(size);
            expected = static_cast<size_t>(result.size) * result.size * result.size;
            result.rgb.reserve(expected * 3);
            continue;
        }
        if (key == "DOMAIN_MIN" || key == "DOMAIN_MAX" || key == "LUT_3D_INPUT_RANGE")
        {
            // Only the default input range 0..1 is supported (what calibration software writes).
            const bool isMin = key == "DOMAIN_MIN";
            bool ok = true;
            for (size_t i = 1; i < tokens.size(); ++i)
            {
                float v = 0.0f;
                const float want = key == "LUT_3D_INPUT_RANGE" ? (i == 1 ? 0.0f : 1.0f) : (isMin ? 0.0f : 1.0f);
                ok = ok && ParseFloat(tokens[i], v) && std::abs(v - want) < 1e-6f;
            }
            ok = ok && tokens.size() == (key == "LUT_3D_INPUT_RANGE" ? 3u : 4u);
            if (!ok)
            {
                error = L"Only the input range 0..1 is supported (" + Widen(key) + L")" + LineInfo(lineNumber) + L".";
                return false;
            }
            continue;
        }

        float values[3];
        const bool numeric = tokens.size() == 3 && ParseFloat(tokens[0], values[0]) && ParseFloat(tokens[1], values[1]) &&
                             ParseFloat(tokens[2], values[2]);
        if (!numeric)
        {
            if ((key[0] >= 'A' && key[0] <= 'Z') || (key[0] >= 'a' && key[0] <= 'z'))
                continue;  // other keywords (e.g. LUT_IN_VIDEO_RANGE from some tools) carry no data for us
            error = L"Invalid line" + LineInfo(lineNumber) + L": expected three numbers.";
            return false;
        }
        if (result.size == 0)
        {
            error = L"Data before LUT_3D_SIZE" + LineInfo(lineNumber) + L".";
            return false;
        }
        if (result.rgb.size() >= expected * 3)
        {
            error = L"More than " + std::to_wstring(expected) + L" entries" + LineInfo(lineNumber) + L".";
            return false;
        }
        result.rgb.insert(result.rgb.end(), values, values + 3);
    }

    if (result.size == 0)
    {
        error = L"No LUT_3D_SIZE found (not a 3D .cube file).";
        return false;
    }
    if (result.rgb.size() != expected * 3)
    {
        error = L"Expected " + std::to_wstring(expected) + L" entries for size " + std::to_wstring(result.size) + L", found " +
                std::to_wstring(result.rgb.size() / 3) + L".";
        return false;
    }
    lut = std::move(result);
    return true;
}

bool LoadCubeLut(const std::wstring& path, Lut3D& lut, std::wstring& error)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        error = L"Could not open the LUT: " + path;
        return false;
    }
    std::ostringstream content;
    content << file.rdbuf();
    if (!ParseCubeLut(content.str(), lut, error))
    {
        error = path + L": " + error;
        return false;
    }
    return true;
}

std::array<float, 3> ApplyLut3D(const Lut3D& lut, float r, float g, float b)
{
    const int n = lut.size;
    const float scale = static_cast<float>(n - 1);
    const float p[3] = { std::clamp(r, 0.0f, 1.0f) * scale, std::clamp(g, 0.0f, 1.0f) * scale, std::clamp(b, 0.0f, 1.0f) * scale };
    int base[3];
    float f[3];
    for (int i = 0; i < 3; ++i)
    {
        base[i] = std::min(static_cast<int>(p[i]), n - 2);
        f[i] = p[i] - static_cast<float>(base[i]);
    }
    auto at = [&](int dr, int dg, int db) {
        const size_t index = ((static_cast<size_t>(base[2] + db) * n + (base[1] + dg)) * n + (base[0] + dr)) * 3;
        return &lut.rgb[index];
    };

    // The cube cell is split into 6 tetrahedra along the gray diagonal; the one containing the point is chosen by the
    // order of the fractions. Walk from corner 000 along the axes in decreasing fraction to corner 111.
    int order[3] = { 0, 1, 2 };
    std::sort(order, order + 3, [&](int a, int c) { return f[a] > f[c] || (f[a] == f[c] && a < c); });
    int corner1[3] = { 0, 0, 0 };
    corner1[order[0]] = 1;
    int corner2[3] = { corner1[0], corner1[1], corner1[2] };
    corner2[order[1]] = 1;
    const float* c0 = at(0, 0, 0);
    const float* c1 = at(corner1[0], corner1[1], corner1[2]);
    const float* c2 = at(corner2[0], corner2[1], corner2[2]);
    const float* c3 = at(1, 1, 1);
    const float w1 = f[order[0]], w2 = f[order[1]], w3 = f[order[2]];
    std::array<float, 3> out{};
    for (int i = 0; i < 3; ++i)
        out[i] = c0[i] + w1 * (c1[i] - c0[i]) + w2 * (c2[i] - c1[i]) + w3 * (c3[i] - c2[i]);
    return out;
}
