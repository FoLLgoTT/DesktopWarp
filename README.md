# DesktopWarp

Warps the entire Windows desktop, including the mouse pointer, for projection onto a curved screen.
The geometry formula is a 1:1 port of `main()` from
[FoLLgoTT/Warping `warping.hlsl`](https://github.com/FoLLgoTT/Warping). The parameters have the same names and the same meaning;
`anamorphicFactor` is added for projectors with an anamorphic lens.

![Test pattern before and after warping](docs/example.png)

*Built-in test pattern (Ctrl+Alt+Shift+T) with `distortionFactorX=0.05`, `distortionFactorY=0.08`, `distortionBowY=1.1`.
The mouse pointer is warped together with the desktop.*

`DesktopWarp.exe` works with any DirectX 11 GPU (NVIDIA, AMD, Intel), uses the shader's bicubic filter
(widened where the warp shrinks the image, see [Image quality](#image-quality)), supports HDR desktops
and adds about one frame of latency. It runs in the tray and is configured with `DesktopWarp.ini`.

## How it works

1. The monitor is captured via **Desktop Duplication** (GPU texture, no CPU copies).
2. The mouse pointer is composited into the captured image using its real raster operation:
   alpha pointers, mask pointers and inverting pointers such as the text I-beam.
3. The **pixel shader from `warping.hlsl`**, including its bicubic filter, renders the warped image into a
   DirectComposition window that covers the monitor. The window is
   - always on top,
   - click-through,
   - never activated,
   - excluded from every capture (`WDA_EXCLUDEFROMCAPTURE`, otherwise it would capture itself).
4. The real mouse pointer is hidden (Magnification API) while it is on the warped monitor.
   Mouse and keyboard work normally: a click always hits what is visible under the warped pointer.

Rendering only happens when the image, the pointer or the parameters change. On an idle desktop the program uses practically no resources.

## Usage

Start `DesktopWarp.exe`. It runs in the notification area (tray); right-click opens the menu.

| Hotkey | Function |
|---|---|
| Ctrl+Alt+Shift+W | Warp on/off |
| Ctrl+Alt+Shift+T | Test pattern (grid, circle, cross, red frame) on/off |
| Ctrl+Alt+Shift+K | Open the calibration |
| Ctrl+Alt+Shift+Q | Quit |

Changes to `DesktopWarp.ini` are applied automatically; the tray menu also has "Edit configuration".

```text
DesktopWarp [options]
  --list                list monitors
  --autostart on|off    start with Windows (this exe, plus --config if given), then exit
  --config <file>       INI file (default: DesktopWarp.ini next to the exe, or
                        %APPDATA%\DesktopWarp\DesktopWarp.ini if that folder is read-only)
  --display <d>         number from --list or GDI name, e.g. \\.\DISPLAY2 (otherwise [Settings] display)
  --canvas <c>          warp reference: auto, desktop or e.g. 3840x2160 (otherwise [Settings] canvas)
  --calibrate           start with the calibration
  --<parameter> <value> override a parameter at startup, e.g. --distortionFactorX 0.05
  --log <file>          write messages to a file
  --selftest            function test: click-through, mouse pointer, capture exclusion, frame rate
  --snapshot <file>     save the warped image as BMP (the overlay is invisible in screenshots)
  --duration <s>        exit after s seconds
```

**Start with Windows:** tick "Start with Windows" in the tray menu (or run `DesktopWarp --autostart on`).
This adds the running exe to `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` (per user, no admin rights;
also shown in Task Manager > Startup apps). Enable it from the copy you actually use, e.g. the installed UIAccess
version. If the overlay starts before the display is ready, it retries automatically.

## Calibration

The calibration (`--calibrate`, hotkey or tray menu) shows an on-screen display directly in the overlay. It is drawn
into the desktop image before the warp, so it appears on the screen exactly like the desktop and stays readable while you
correct the geometry. Each parameter is shown as a bar over its usual range, filled from the default value (marked) to
the current one. Every change is applied immediately:

| Key | Function |
|---|---|
| Up/Down | select parameter |
| Left/Right | change value (Shift = finer, Ctrl = coarser) |
| R / 0 | reset the parameter / all parameters |
| T | test pattern on/off |
| W | warp on/off (shows the unwarped image for comparison) |
| S | save the values to the INI |
| P | move the panel (center, top, bottom) |
| Q / Esc | close the calibration, the warp stays active |

While the calibration is open, these keys belong to it and do not reach other programs; all other keys work as usual,
as do combinations with Alt or the Windows key (e.g. the hotkeys above, Alt+Tab). Closing the calibration switches the
test pattern off and the warp on again.
Calibrate at the native resolution if possible: the test pattern then covers the whole canvas.

## Virtual resolutions and black bars (canvas)

The projection screen keeps its size even when, for example, a MovieStarter sets 3840x1600 for a movie.
The warp is therefore relative to the entire output signal including black bars, not to the desktop.
This way the same values fit every resolution.

`[Settings] canvas` controls this:

| Value | Meaning |
|---|---|
| `auto` (default) | Read the Windows display configuration: signal size, GPU scaling (no scaling/centered, aspect ratio, full screen) and position of the desktop |
| `desktop` | Warp relative to the desktop only (previous behavior) |
| `3840x2160` | Fixed canvas, the desktop sits unscaled in the center. For the case that the projector centers instead of the GPU |

Detection runs every second and on every mode change. The current mapping is shown in the log and in the calibration display,
e.g. `Canvas 3840x2160, desktop 2560x1600 at 640,280 (no scaling, centered)`.
If the driver sends a smaller resolution directly as the signal (e.g. 1920x1080) and the projector scales it to the full area,
the canvas equals the desktop again. This is correct because the formula works with normalized coordinates.

Limitation: the overlay can only draw inside the desktop.
Image parts that the warp would move into the bars (negative factors, barrel shape) are cut off.
Positive factors pull the image inwards and are not a problem.

## Anamorphic lens

An anamorphic lens stretches the projected image horizontally (e.g. by 1.33). `[Geometry] anamorphicFactor` compensates
for it: the desktop is squeezed horizontally by 1/factor around the center of the native canvas, and the lens
stretches it back to the correct aspect ratio (black bars left and right on the panel). With a lens that compresses
vertically instead, enter its aspect ratio change as well (e.g. 1/0.75 = 1.33). `1` = no lens.

- The warp stays relative to the native canvas (the full output signal); the squeeze is applied on top of it,
  so the geometry values do not change when the factor changes. The mouse pointer follows, clicks hit what is visible.
- The factor can be set in the INI, with `--anamorphicFactor 1.33` or in the calibration display (and saved with S).
- The test pattern is not squeezed, so it still covers the whole canvas for the geometry calibration. Only its circle
  is drawn squeezed: it looks round on the screen when the factor is right.

Video players scale for the lens themselves. While one of the programs in `[Settings] anamorphicOffProcesses` runs,
the squeeze is switched off automatically and switched on again when they exit (checked once per second, shown in the
log and the calibration display):

```ini
anamorphicOffProcesses=mpc-hc64.exe, mpc-hc.exe, mpc-be64.exe, mpc-be.exe, mpv.exe   ; default; comma separated, ".exe" optional, empty = never
```

## HDR

With HDR switched on in Windows, the desktop is captured and shown as linear scRGB (16-bit float): HDR videos and
games keep their full brightness and color range through the warp. `[Settings] hdr=off` uses the 8-bit capture
instead, which Windows delivers tone mapped (changing it rebuilds the overlay).

- The mouse pointer and the test pattern are drawn at the "SDR content brightness" set in the Windows HDR settings
  (read every second).
- `--snapshot` writes an SDR image: everything brighter than SDR white is clipped.
- Switching HDR on or off while DesktopWarp runs is detected (mode change or changed capture format): the overlay
  rebuilds itself automatically in the new mode.
- The current state is shown in the tray tooltip (e.g. `active on \\.\DISPLAY1, HDR, SDR white 240 nits`,
  `HDR display in 8 bit` or `SDR`), in the `HDR:` line of the calibration display and in the log.

## Image quality

The filter is the bicubic filter of `warping.hlsl`. Where the warp shrinks the image, for example with the
anamorphic squeeze (1.33 source pixels per output pixel) or a barrel correction, a fixed 4x4 filter would skip
source pixels: fine text and patterns would flicker and show moiré. With `[Settings] antiAliasing=on` (default) the
filter is widened in these areas by the local shrink factor (per axis, up to 3) so that it covers every source pixel.
A slight shrink up to 10 % (typical for a curved screen) hardly aliases and keeps the original filter; above it the
filter widens gradually and reaches the full shrink factor at 1.5. Where the warp does not shrink the image, the result
is exactly the original filter. `antiAliasing=off` always uses the 4x4 filter.

GPU time per frame at 3840x2160 on an RTX 3060 Ti (rendering only happens when the image changes):

| Warp | `antiAliasing=off` | `on` |
|---|---|---|
| curved screen or barrel correction only | 0.76 ms | 0.76 ms |
| curved screen + anamorphic 1.33 | 0.66 ms | 0.95 ms |
| curved screen + anamorphic 2.0 | 0.56 ms | 1.51 ms |

## Start menu and taskbar (UIAccess)

Windows puts the Start menu, search, Alt+Tab, the notification center, toast notifications and, while the Start menu
is open, also the taskbar into window bands above all "always on top" windows. With the normal `DesktopWarp.exe` they
appear unwarped on top of the overlay.

Only a program with **UIAccess** can place its window above these bands. The build therefore also produces
`DesktopWarpUIA.exe` (same program, manifest with `uiAccess="true"`). Windows only starts it if it is signed with a
trusted certificate and located in a secure folder; started from the build folder it fails with
"A referral was returned from the server".

### Setup (recommended)

`cmake --build build --target installer` creates `build\installer\DesktopWarp-Setup-<version>.exe`
(requires [Inno Setup](https://jrsoftware.org/isinfo.php) 6.3+, e.g. `winget install JRSoftware.InnoSetup`;
the script is `installer\DesktopWarp.iss`). The setup asks for administrator rights and

- installs the UIAccess build as `C:\Program Files\DesktopWarp\DesktopWarp.exe`,
- signs it on this computer with a self-signed certificate that only this computer trusts
  (`tools\UIAccessCert.ps1`; the private key is deleted right after signing, so nothing else can be signed with it),
- offers "Start DesktopWarp with Windows" (same entry as the tray menu) and a desktop icon,
- closes a running DesktopWarp before updating and starts it again at the end.

Uninstall via Settings > Apps: removes the program, the certificate and the autostart entry.
The configuration `%APPDATA%\DesktopWarp\DesktopWarp.ini` is kept; it is created from the default INI on first start
(copy a calibrated `build\DesktopWarp.ini` there if you want to keep your values).

### Script

Without Inno Setup, in an **administrator** PowerShell:

```powershell
powershell -ExecutionPolicy Bypass -File tools\Install-UIAccess.ps1             # install / update after a rebuild
powershell -ExecutionPolicy Bypass -File tools\Install-UIAccess.ps1 -Uninstall  # remove everything again
```

The script does the same as the setup (without the autostart option) and copies the build folder's INI as template.

Start it via the shortcut, Explorer or `ShellExecute` (`Start-Process`, `start`); `CreateProcess` cannot start UIAccess
programs. The log shows `Window band: UIAccess` when it works.

## Limitations

- Without UIAccess (see above): Start menu, search, Alt+Tab, notification center, toast notifications and the taskbar
  while the Start menu is open appear unwarped on top of the overlay.
- Lock screen, UAC prompts and Ctrl+Alt+Del run on a separate desktop and are not warped.
  The overlay rebuilds itself automatically afterwards.
- Copy-protected content (DRM videos, e.g. Netflix in the browser) appears black in the capture.
- Exclusive fullscreen in games bypasses the overlay. Borderless windows or "fullscreen optimizations" work.
- Rotated monitors (portrait) are not supported.
- Animated mouse pointers (busy spinner) are drawn as a still image.
- If the program exits unexpectedly, Windows restores the mouse pointer by itself.

## Building

Windows 10 (2004 or newer) or Windows 11, x64, Visual Studio 2022/2026 with the C++ workload.

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release   # in an "x64 Native Tools" command prompt
cmake --build build
ctest --test-dir build
```

This builds `DesktopWarp.exe` and the UIAccess variant `DesktopWarpUIA.exe` (see above).
The shader `overlay/Warp.hlsl` is compiled at build time with `fxc` from the Windows SDK (part of the C++ workload)
and embedded into the exe, so the program does not compile it at startup.
Alternatively, open the folder in Visual Studio (CMake project). `DesktopWarp.ini` is copied next to the exe on the first build. An existing, calibrated INI there is never overwritten.

The icon (a curved projection screen) `res/DesktopWarp.ico` is generated by `res/MakeIcon.ps1`
(`powershell -ExecutionPolicy Bypass -File res\MakeIcon.ps1`) and embedded via `res/DesktopWarp.rc`.

Tests:

- `WarpMathTests` checks the CPU port of the formula.
- `WarpShaderTests` renders the shader with the D3D11 software rasterizer (WARP) over a texture that contains its own
  coordinates. It checks the mapping against the CPU formula, the black border, canvas letterboxing/pillarboxing,
  the anti-aliasing filter and the mouse pointer compositing in SDR and HDR.

The shader parameters `widthNative`/`heightNative` are omitted. The native resolution of the monitor is always used (shader zoom = 1).

## Releases

Push a version tag matching the `project(... VERSION ...)` value in `CMakeLists.txt`, for example `v1.0.0`, to build
and test the Windows setup and create a draft GitHub Release with the installer attached. Review and publish the
draft release manually.
