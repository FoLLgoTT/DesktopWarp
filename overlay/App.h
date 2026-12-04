#pragma once

#include "WarpMath.h"

#include <string>
#include <utility>
#include <vector>

struct AppOptions
{
    std::wstring configPath;
    bool configExplicit = false;
    std::wstring display;                                         // overrides [Settings] display
    std::wstring canvas;                                          // overrides [Settings] canvas
    std::vector<std::pair<const ParamInfo*, double>> paramOverrides; // applied to the initial INI load only
    bool calibrate = false;
    bool selftest = false;
    double duration = 0.0;                                        // seconds, 0 = until quit
    std::wstring snapshotPath;                                    // save the warped image once after start (diagnostics)
};

int RunApp(const AppOptions& options);

// Thread safe, e.g. from a console control handler.
void RequestQuit();
