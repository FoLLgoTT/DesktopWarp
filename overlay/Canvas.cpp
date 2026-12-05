#include "Canvas.h"

#include <Windows.h>

#include <algorithm>
#include <cwchar>
#include <vector>

namespace
{
    bool ParseSize(const std::wstring& text, unsigned& width, unsigned& height)
    {
        unsigned w = 0, h = 0;
        wchar_t rest = 0;
        if (swscanf_s(text.c_str(), L"%ux%u%c", &w, &h, &rest, 1) != 2 || w == 0 || h == 0 || w > 32768 || h > 32768)
            return false;
        width = w;
        height = h;
        return true;
    }

    const wchar_t* ScalingName(DISPLAYCONFIG_SCALING scaling)
    {
        switch (scaling)
        {
        case DISPLAYCONFIG_SCALING_IDENTITY:
            return L"no scaling";
        case DISPLAYCONFIG_SCALING_CENTERED:
            return L"no scaling, centered";
        case DISPLAYCONFIG_SCALING_STRETCHED:
            return L"full screen";
        case DISPLAYCONFIG_SCALING_ASPECTRATIOCENTEREDMAX:
            return L"aspect ratio";
        case DISPLAYCONFIG_SCALING_CUSTOM:
            return L"custom";
        default:
            return L"unknown";
        }
    }

    std::wstring Describe(const Canvas& c, const wchar_t* how)
    {
        wchar_t text[256];
        swprintf_s(text, L"Canvas %.0fx%.0f, desktop %.0fx%.0f at %.0f,%.0f (%s)", c.width, c.height, c.desktop.width, c.desktop.height,
                   c.desktop.x, c.desktop.y, how);
        return text;
    }

    struct PathData
    {
        bool found = false;
        unsigned sourceWidth = 0, sourceHeight = 0;
        unsigned targetWidth = 0, targetHeight = 0;
        bool hasDesktopImage = false;
        POINTL pathSource{};
        RECTL desktopRegion{};
        DISPLAYCONFIG_SCALING scaling = DISPLAYCONFIG_SCALING_IDENTITY;
    };

    bool Query(const std::wstring& gdiName, UINT32 flags, PathData& data)
    {
        UINT32 pathCount = 0, modeCount = 0;
        if (GetDisplayConfigBufferSizes(flags, &pathCount, &modeCount) != ERROR_SUCCESS)
            return false;
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
        if (QueryDisplayConfig(flags, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS)
            return false;

        const bool virtualAware = (flags & QDC_VIRTUAL_MODE_AWARE) != 0;
        for (UINT32 i = 0; i < pathCount; ++i)
        {
            const DISPLAYCONFIG_PATH_INFO& path = paths[i];
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
            source.header = { DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source), path.sourceInfo.adapterId, path.sourceInfo.id };
            if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS || _wcsicmp(source.viewGdiDeviceName, gdiName.c_str()) != 0)
                continue;

            const UINT32 invalid16 = 0xFFFF;
            const UINT32 sourceIdx = virtualAware ? path.sourceInfo.sourceModeInfoIdx : path.sourceInfo.modeInfoIdx;
            const UINT32 targetIdx = virtualAware ? path.targetInfo.targetModeInfoIdx : path.targetInfo.modeInfoIdx;
            const UINT32 desktopIdx = virtualAware ? path.targetInfo.desktopModeInfoIdx : invalid16;
            auto valid = [&](UINT32 idx, DISPLAYCONFIG_MODE_INFO_TYPE type) {
                return idx != invalid16 && idx != DISPLAYCONFIG_PATH_MODE_IDX_INVALID && idx < modeCount && modes[idx].infoType == type;
            };
            if (!valid(sourceIdx, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) || !valid(targetIdx, DISPLAYCONFIG_MODE_INFO_TYPE_TARGET))
                return false;

            data.found = true;
            data.sourceWidth = modes[sourceIdx].sourceMode.width;
            data.sourceHeight = modes[sourceIdx].sourceMode.height;
            data.targetWidth = modes[targetIdx].targetMode.targetVideoSignalInfo.activeSize.cx;
            data.targetHeight = modes[targetIdx].targetMode.targetVideoSignalInfo.activeSize.cy;
            data.scaling = path.targetInfo.scaling;
            if (valid(desktopIdx, DISPLAYCONFIG_MODE_INFO_TYPE_DESKTOP_IMAGE))
            {
                data.hasDesktopImage = true;
                data.pathSource = modes[desktopIdx].desktopImageInfo.PathSourceSize;
                data.desktopRegion = modes[desktopIdx].desktopImageInfo.DesktopImageRegion;
            }
            return true;
        }
        return false;
    }
}

bool IsValidCanvasSetting(const std::wstring& setting)
{
    unsigned w, h;
    return setting.empty() || _wcsicmp(setting.c_str(), L"auto") == 0 || _wcsicmp(setting.c_str(), L"desktop") == 0 || ParseSize(setting, w, h);
}

double QuerySdrWhiteLevel(const std::wstring& gdiName)
{
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS)
        return 1.0;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS)
        return 1.0;
    for (UINT32 i = 0; i < pathCount; ++i)
    {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = { DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source), paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id };
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS || _wcsicmp(source.viewGdiDeviceName, gdiName.c_str()) != 0)
            continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
        white.header = { DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(white), paths[i].targetInfo.adapterId, paths[i].targetInfo.id };
        if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS && white.SDRWhiteLevel > 0)
            return white.SDRWhiteLevel / 1000.0;  // 1000 = 80 nits = scRGB 1.0
        return 1.0;
    }
    return 1.0;
}

bool DetectCanvas(const std::wstring& gdiName, unsigned desktopWidth, unsigned desktopHeight, const std::wstring& setting,
                  Canvas& canvas, std::wstring& description, std::wstring& error)
{
    const double dw = desktopWidth;
    const double dh = desktopHeight;

    if (_wcsicmp(setting.c_str(), L"desktop") == 0)
    {
        canvas = { dw, dh, { 0, 0, dw, dh } };
        description = Describe(canvas, L"canvas=desktop");
        return true;
    }

    unsigned cw = 0, ch = 0;
    if (ParseSize(setting, cw, ch))
    {
        canvas = { static_cast<double>(cw), static_cast<double>(ch), { (cw - dw) / 2.0, (ch - dh) / 2.0, dw, dh } };
        description = Describe(canvas, L"from the configuration, centered");
        return true;
    }
    if (!setting.empty() && _wcsicmp(setting.c_str(), L"auto") != 0)
    {
        error = L"Invalid value for canvas: " + setting + L" (auto, desktop or e.g. 3840x2160)";
        return false;
    }

    PathData data;
    if (!Query(gdiName, QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE, data) && !Query(gdiName, QDC_ONLY_ACTIVE_PATHS, data))
    {
        canvas = { dw, dh, { 0, 0, dw, dh } };
        description = Describe(canvas, L"display configuration not readable, canvas = desktop");
        return true;
    }
    if (data.sourceWidth != desktopWidth || data.sourceHeight != desktopHeight)
    {
        error = L"Display mode is changing.";
        return false;
    }

    // desktop -> path source (Windows may scale the desktop into a region of the path source) -> output signal (GPU scaling)
    const double px = data.hasDesktopImage ? data.pathSource.x : dw;
    const double py = data.hasDesktopImage ? data.pathSource.y : dh;
    Rect region{ 0, 0, px, py };
    if (data.hasDesktopImage && data.desktopRegion.right > data.desktopRegion.left && data.desktopRegion.bottom > data.desktopRegion.top)
    {
        region = { static_cast<double>(data.desktopRegion.left), static_cast<double>(data.desktopRegion.top),
                   static_cast<double>(data.desktopRegion.right - data.desktopRegion.left),
                   static_cast<double>(data.desktopRegion.bottom - data.desktopRegion.top) };
    }

    const double tw = data.targetWidth > 0 ? data.targetWidth : px;
    const double th = data.targetHeight > 0 ? data.targetHeight : py;
    double sx = 1.0, sy = 1.0;
    switch (data.scaling)
    {
    case DISPLAYCONFIG_SCALING_STRETCHED:
        sx = tw / px;
        sy = th / py;
        break;
    case DISPLAYCONFIG_SCALING_ASPECTRATIOCENTEREDMAX:
        sx = sy = std::min(tw / px, th / py);
        break;
    default:  // identity, centered, custom: 1:1 in the middle of the signal
        break;
    }
    const double ox = (tw - px * sx) / 2.0;
    const double oy = (th - py * sy) / 2.0;

    canvas = { tw, th, { ox + region.x * sx, oy + region.y * sy, region.width * sx, region.height * sy } };
    description = Describe(canvas, ScalingName(data.scaling));
    return true;
}
