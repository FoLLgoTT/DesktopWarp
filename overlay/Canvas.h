#pragma once

#include "WarpMath.h"

#include <string>

// Determines the canvas (projection surface) of a display and where its desktop is shown on it.
//   setting "auto"    : from the Windows display configuration (output signal size and GPU scaling mode)
//   setting "desktop" : canvas = desktop (warp follows the desktop resolution)
//   setting "WxH"     : fixed canvas size, desktop centered without scaling
// gdiName: e.g. \\.\DISPLAY1, desktopWidth/Height: current desktop resolution of that display.
bool DetectCanvas(const std::wstring& gdiName, unsigned desktopWidth, unsigned desktopHeight, const std::wstring& setting,
                  Canvas& canvas, std::wstring& description, std::wstring& error);

bool IsValidCanvasSetting(const std::wstring& setting);

// "SDR content brightness" of an HDR display as scRGB value of SDR white (1.0 = 80 nits), 1.0 if unknown.
double QuerySdrWhiteLevel(const std::wstring& gdiName);
