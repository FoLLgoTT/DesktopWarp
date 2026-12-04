// DesktopWarp: warps the Windows desktop with the formula of https://github.com/FoLLgoTT/Warping
// by capturing it (Desktop Duplication) and showing the warped image in a click-through overlay.

#include "App.h"
#include "Autostart.h"
#include "Config.h"
#include "CursorHider.h"
#include "Log.h"
#include "Overlay.h"

#include <Windows.h>
#include <shellapi.h>

#include <filesystem>

namespace
{
    std::wstring Usage()
    {
        std::wstring text =
            L"DesktopWarp - warps the Windows desktop (including the mouse pointer) for curved screens\n"
            L"Formula: https://github.com/FoLLgoTT/Warping (warping.hlsl), works with any DirectX 11 graphics card.\n\n"
            L"Usage: DesktopWarp [options]\n\n"
            L"  --list                list monitors\n"
            L"  --autostart on|off    start with Windows (this exe, plus --config if given), then exit\n"
            L"  --config <file>       INI file (default: DesktopWarp.ini next to the exe, or\n"
            L"                        %APPDATA%\\DesktopWarp\\DesktopWarp.ini if that folder is read-only)\n"
            L"  --display <d>         number from --list or GDI name, e.g. \\\\.\\DISPLAY2\n"
            L"  --canvas <c>          warp reference: auto (output signal including black bars), desktop\n"
            L"                        or a fixed canvas, e.g. 3840x2160 (desktop centered)\n"
            L"  --calibrate           start with the calibration console\n"
            L"  --<parameter> <value> override a parameter at startup, e.g. --distortionFactorX 0.05\n"
            L"  --log <file>          write messages to a file\n"
            L"  --selftest            function test (click-through, mouse pointer, capture exclusion)\n"
            L"  --snapshot <file>     save the warped image as BMP after startup (the overlay is invisible in screenshots)\n"
            L"  --duration <s>        exit after s seconds\n\n"
            L"Controls: tray icon or hotkeys\n"
            L"  Ctrl+Alt+Shift+W  warp on/off           Ctrl+Alt+Shift+T  test pattern\n"
            L"  Ctrl+Alt+Shift+K  calibrate             Ctrl+Alt+Shift+Q  quit\n\n"
            L"Parameters (as in the shader, plus anamorphicFactor):\n";
        for (const auto& info : GetParamTable())
        {
            wchar_t line[96];
            swprintf_s(line, L"  %-22s default %g\n", info.name, info.defaultValue);
            text += line;
        }
        return text;
    }

    void ShowText(const std::wstring& text, bool error)
    {
        Print(text);
        if (error)
            MessageBoxW(nullptr, text.c_str(), L"DesktopWarp", MB_ICONERROR | MB_OK);
    }

    BOOL WINAPI CtrlHandler(DWORD type)
    {
        CursorHider::EmergencyShow();
        RequestQuit();
        if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT)
            return TRUE;
        Sleep(500);  // give the main loop time to clean up before the process is terminated
        return TRUE;
    }

    int ListOutputs()
    {
        const auto outputs = EnumerateOutputs();
        if (outputs.empty())
        {
            Print(L"No monitors found.\n");
            return 1;
        }
        for (size_t i = 0; i < outputs.size(); ++i)
        {
            const OutputInfo& o = outputs[i];
            wchar_t line[512];
            swprintf_s(line, L"[%zu] %s  %ldx%ld @ %ld,%ld  %s%s\n", i + 1, o.deviceName.c_str(), o.rect.right - o.rect.left,
                       o.rect.bottom - o.rect.top, o.rect.left, o.rect.top, o.adapterName.c_str(),
                       (o.rotation == DXGI_MODE_ROTATION_IDENTITY || o.rotation == DXGI_MODE_ROTATION_UNSPECIFIED) ? L"" : L"  (rotated, not supported)");
            Print(line);
        }
        return 0;
    }
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    AppOptions options;
    std::wstring logFile;
    bool list = false;
    bool help = false;
    std::wstring autostart;
    std::wstring error;
    for (int i = 1; i < argc && error.empty(); ++i)
    {
        const std::wstring arg = argv[i];
        auto value = [&](std::wstring& out) {
            if (i + 1 >= argc)
            {
                error = L"Missing value for " + arg;
                return false;
            }
            out = argv[++i];
            return true;
        };
        std::wstring v;
        if (arg == L"--help" || arg == L"-h" || arg == L"/?" || arg == L"-?")
            help = true;
        else if (arg == L"--list")
            list = true;
        else if (arg == L"--autostart")
        {
            if (value(autostart) && autostart != L"on" && autostart != L"off")
                error = L"Invalid value for --autostart (on or off): " + autostart;
        }
        else if (arg == L"--calibrate")
            options.calibrate = true;
        else if (arg == L"--selftest")
            options.selftest = true;
        else if (arg == L"--config")
        {
            if (value(v))
            {
                options.configPath = std::filesystem::absolute(v).wstring();
                options.configExplicit = true;
            }
        }
        else if (arg == L"--display")
            value(options.display);
        else if (arg == L"--canvas")
            value(options.canvas);
        else if (arg == L"--log")
            value(logFile);
        else if (arg == L"--snapshot")
        {
            if (value(v))
                options.snapshotPath = std::filesystem::absolute(v).wstring();
        }
        else if (arg == L"--duration")
        {
            if (value(v) && (!ParseDouble(v, options.duration) || options.duration < 0))
                error = L"Invalid duration: " + v;
        }
        else if (arg.rfind(L"--", 0) == 0 && FindParam(arg.substr(2)))
        {
            double number = 0;
            if (value(v))
            {
                if (ParseDouble(v, number) && number >= FindParam(arg.substr(2))->minimum)
                    options.paramOverrides.emplace_back(FindParam(arg.substr(2)), number);
                else
                    error = L"Invalid value for " + arg + L": " + v;
            }
        }
        else
            error = L"Unknown option: " + arg;
    }
    LocalFree(argv);

    const bool console = help || list || !autostart.empty() || options.selftest || !error.empty();
    LogInit(logFile, console);

    if (!error.empty())
    {
        ShowText(error + L"\n\n" + Usage(), true);
        return 2;
    }
    if (help)
    {
        Print(Usage());
        return 0;
    }
    if (list)
        return ListOutputs();
    if (!autostart.empty())
    {
        const bool enable = autostart == L"on";
        if (!SetAutostart(enable, options.configExplicit ? options.configPath : std::wstring(), error))
        {
            ShowText(error + L"\n", true);
            return 1;
        }
        Print(enable ? L"Start with Windows: on.\n" : L"Start with Windows: off.\n");
        return 0;
    }

    if (options.configPath.empty())
        options.configPath = DefaultConfigPath();

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\DesktopWarp.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        ShowText(L"DesktopWarp is already running (tray icon).\n", !console);
        return 1;
    }

    SetConsoleCtrlHandler(CtrlHandler, TRUE);
    Log(L"DesktopWarp started, configuration: " + options.configPath);
    const int result = RunApp(options);
    CursorHider::EmergencyShow();
    if (mutex)
        CloseHandle(mutex);
    return result;
}
