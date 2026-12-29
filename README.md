<p align="center">
  <img src="docs/logo.png" alt="DesktopWarp logo" width="180">
</p>

# DesktopWarp

Warps the entire Windows desktop, including the mouse pointer, for projection onto a curved screen, also with an
anamorphic lens.

![Test pattern before and after warping](docs/example.png)

*Built-in test pattern (Ctrl+Alt+Shift+T) with `distortionFactorX=0.05`, `distortionFactorY=0.08`, `distortionBowY=1.1`.
The mouse pointer is warped together with the desktop.*

- **Geometry:** curvature, trapezoid and linearity, adjusted live in an on-screen calibration
- **Grid correction:** free-form fine tuning with the mouse (3 x 3 to 9 x 9 points)
- **Anamorphic lens:** squeezes the desktop for the lens, switched off automatically while a video player runs
- **Virtual resolutions:** the warp stays on the screen when the resolution changes (black bars)
- **HDR:** HDR desktops are warped in full brightness and color range
- **Color calibration:** 3D LUTs for SDR and HDR
- **Image quality:** bicubic or Lanczos 3 filter, linear light, anti-aliasing, anti-ringing, edge brightness compensation

Works with any DirectX 11 GPU (NVIDIA, AMD, Intel) and adds about one frame of latency. It runs in the tray and is
configured with `DesktopWarp.ini`.

## Installation

### Setup (recommended)

Download `DesktopWarp-Setup-<version>.exe` from [Releases](https://github.com/FoLLgoTT/DesktopWarp/releases) and run
it. The setup asks for administrator rights and

- installs the UIAccess build (see below) as `C:\Program Files\DesktopWarp\DesktopWarp.exe`,
- signs it on this computer with a self-signed certificate that only this computer trusts
  (`tools\UIAccessCert.ps1`; the private key is deleted right after signing, so nothing else can be signed with it),
- offers "Start DesktopWarp with Windows" (same entry as the tray menu) and a desktop icon,
- closes a running DesktopWarp before updating and starts it again at the end.

Uninstall via Settings > Apps: removes the program, the certificate and the autostart entry.
The configuration `%APPDATA%\DesktopWarp\DesktopWarp.ini` is kept; it is created from the default INI on first start.

### Why UIAccess

Windows puts the Start menu, search, Alt+Tab, the notification center, toast notifications and, while the Start menu
is open, also the taskbar into window bands above all "always on top" windows. With a normal program they appear
unwarped on top of the overlay. Only a program with **UIAccess** can place its window above these bands, and Windows
only starts it if it is signed with a trusted certificate and located in a secure folder such as Program Files: that is
what the setup takes care of. The log shows `Window band: UIAccess` when it works.

### Without the setup

The build (see [Development](#development)) produces `DesktopWarp.exe` and the UIAccess variant `DesktopWarpUIA.exe`
(same program, manifest with `uiAccess="true"`).

- `DesktopWarp.exe` runs from any folder, without UIAccess. Its INI is `DesktopWarp.ini` next to the exe.
- `DesktopWarpUIA.exe` started from the build folder fails with "A referral was returned from the server". Install
  it with the setup built locally (`cmake --build build --target installer`, requires
  [Inno Setup](https://jrsoftware.org/isinfo.php) 6.3+, e.g. `winget install JRSoftware.InnoSetup`; the script is
  `installer\DesktopWarp.iss`), or in an **administrator** PowerShell with:

  ```powershell
  powershell -ExecutionPolicy Bypass -File tools\Install-UIAccess.ps1             # install / update after a rebuild
  powershell -ExecutionPolicy Bypass -File tools\Install-UIAccess.ps1 -Uninstall  # remove everything again
  ```

  The script does the same as the setup (without the autostart option) and copies the build folder's INI as template
  (copy a calibrated `build\DesktopWarp.ini` to `%APPDATA%\DesktopWarp` if you want to keep your values).
  Start the installed program via the shortcut, Explorer or `ShellExecute` (`Start-Process`, `start`);
  `CreateProcess` cannot start UIAccess programs.

## Quick start

1. Start DesktopWarp. It runs in the notification area (tray); right-click opens the menu.
2. Open the calibration with Ctrl+Alt+Shift+K, switch the test pattern on with T and adjust the geometry
   (see [Calibration](#calibration)). Press S to save.
3. Tick "Start with Windows" in the tray menu.

| Hotkey | Function |
|---|---|
| Ctrl+Alt+Shift+W | Warp on/off |
| Ctrl+Alt+Shift+T | Next test pattern (geometry, convergence, white, gray, off) |
| Ctrl+Alt+Shift+K | Open the calibration |
| Ctrl+Alt+Shift+Q | Quit |

The configuration is `%APPDATA%\DesktopWarp\DesktopWarp.ini` when the program folder is read-only (installed with the
setup), otherwise `DesktopWarp.ini` next to the exe. Changes to it are applied automatically; the tray menu also has
"Edit configuration". All settings are listed in the [Configuration reference](#configuration-reference).

**Start with Windows** adds the running exe to `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` (per user, no
admin rights; also shown in Task Manager > Startup apps; or run `DesktopWarp --autostart on`). Enable it from the copy
you actually use, e.g. the installed UIAccess version. If the overlay starts before the display is ready, it retries
automatically.

## Calibration

The calibration (`--calibrate`, hotkey or tray menu) shows an on-screen display directly in the overlay. It is drawn
into the desktop image before the warp, so it appears on the screen exactly like the desktop and stays readable while you
correct the geometry. Each parameter is shown as a bar over its usual range, filled from the default value (marked) to
the current one. Below the geometry, **Linear light** (on/off), **Filter** (sharp, Catmull-Rom, Mitchell, Lanczos 3)
and **Anti-ringing** (on/off) set the image quality (see [Image quality](#image-quality)); S saves them as
`linearLight`, `filter` and `antiRinging` in `[Settings]`. Every
change is applied immediately:

| Key | Function |
|---|---|
| Up/Down | select parameter |
| Left/Right | change value (Shift = finer, Ctrl = coarser), switch linear light or anti-ringing, next/previous filter |
| R / 0 | reset the parameter / all parameters, the grid, linear light, the filter and anti-ringing |
| Ctrl+Z | undo (repeated changes of the same value count as one step) |
| G | grid mode on/off (see below) |
| T | next test pattern: geometry, convergence (fine 1-pixel grid), white, 50 % gray, off |
| X | crosshair through the mouse pointer on/off |
| W | warp on/off (shows the unwarped image for comparison) |
| L | 3D LUT on/off (see [Color calibration](#color-calibration-3d-lut)) |
| S | save the values to the INI |
| P | move the panel (center, top, bottom) |
| Q / Esc | close the calibration, the warp stays active |

While the calibration is open, the keyboard belongs to it: no key reaches the programs in the background, so nothing
can be triggered there unnoticed. Exceptions are combinations with Alt or the Windows key (e.g. the hotkeys above,
Alt+Tab), the modifier and lock keys, Print and the volume/media keys. With `calibrationKeys=own` in `[Settings]`, only
the calibration keys, Enter and Space are held back and all other keys work as usual. Closing the calibration switches
the test pattern and the crosshair off and the warp on again.
Calibrate at the native resolution if possible: the test pattern then covers the whole canvas.

The **crosshair** is drawn into the desktop image before the warp: two straight desktop lines through the mouse pointer.
On a correctly calibrated screen they look straight from the seat at every position.

### Grid (free-form correction)

If the formula cannot match the screen exactly (slightly wavy screen material, a projector mounted off axis), the grid
corrects what is left. It consists of 5 x 5 points (3 x 3 to 9 x 9 with +/-) spread evenly over the canvas. Each point moves the image content at
its position on the screen; in between, the offsets are interpolated smoothly (Catmull-Rom). The grid is applied on top
of the formula, so set the formula parameters first.

Press G in the calibration: the points appear as circles on the screen (the selected one in yellow) and the geometry
test pattern is switched on.

![Grid calibration with a 4 x 4 grid](docs/grid.png)

*Grid mode with a 4 x 4 grid: six points moved on top of `distortionFactorX=0.03`, `distortionFactorY=0.05`. The panel
is part of the desktop image and is warped with it.*

| Input | Function |
|---|---|
| Mouse | drag a point with the left button (Shift = finer); clicks elsewhere work as usual |
| Tab / Shift+Tab | select the next / previous point |
| Arrow keys | move the selected point by 2 pixels (Shift = 0.5, Ctrl = 20) |
| + / - | more / fewer points (3 x 3 to 9 x 9); the shape of the correction is kept |
| R / 0 | reset the point / everything |
| G | back to the parameters |

While dragging, the mouse pointer stays at the image content under it and travels with the point. The panel moves to
the top or bottom by itself when it would cover the selected point. Start with few points for the large shape and
add more for local corrections: going from 5 x 5 to 9 x 9 keeps the correction exactly, going down smooths it.

The grid is saved with S as `gridSize=` and `grid=` in `[Geometry]` (gridSize² x 2 numbers: x and y offset of each
point in canvas widths/heights, row by row); both are removed from the INI when all points are back at 0 and the
size is the default 5.

### Brightness at the edges

Curved screens often look darker at the sides. `edgeBrightnessX` and `edgeBrightnessY` (calibration or INI) brighten
the left/right and top/bottom edges relative to the center, e.g. 0.2 = edges 20 % brighter. Nothing can be brighter
than white, so the center is dimmed instead and the corners keep their full brightness. Use the white or gray test
pattern to judge it. The compensation is applied in linear light, in SDR and HDR. The 8-bit SDR output is dithered
with noise below half a step, so dark gradients show no bands; values exactly on a step, such as black, stay unchanged.

## Projection setup

### Virtual resolutions and black bars (canvas)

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

The overlay can only draw inside the desktop: image parts that the warp would move into the bars (negative factors,
barrel shape) are cut off. Positive factors pull the image inwards and are not a problem.

### Anamorphic lens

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
anamorphicOffProcesses=mpc-hc64.exe, mpc-hc.exe, mpc-be64.exe, mpc-be.exe, mpv.exe   ; comma separated, ".exe" optional, empty = never
```

### HDR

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

### Color calibration (3D LUT)

A 3D LUT in the `.cube` format corrects the colors, the gray balance and the gamma (SDR) or the PQ tracking (HDR) of
the display, e.g. one created with DisplayCAL/ArgyllCMS, Calman or ColourSpace. There is one for each output mode;
the one of the current mode is applied, and switching HDR on or off in Windows switches the LUT with it:

```ini
lutSdr=luts\projector.cube       ; SDR: path, relative to the INI or absolute; empty = no LUT
lutHdr=luts\projector-hdr.cube   ; HDR: empty = no LUT in HDR
lutOffProcesses=mpv.exe          ; while one of these programs runs, no LUT is applied; empty (default) = never
```

| LUT | Input and output |
|---|---|
| `lutSdr` | display-encoded RGB 0..1 as sent to the display (sRGB/gamma, full range) |
| `lutHdr` | BT.2020 primaries, SMPTE ST 2084 (PQ) encoded 0..1 (0 to 10000 nits): the HDR signal of the display, as used by dwm_lut, ColourSpace and Calman |

- The LUT is applied last, after the warp, the brightness compensation, the test patterns, the OSD and the mouse
  pointer, with tetrahedral interpolation. SDR output is dithered while it is active.
- Windows' own HDR calibration (e.g. from the Windows HDR Calibration app) comes after it: measure with it in place,
  or remove it.
- Sizes 2 to 129 per axis, input range 0..1 only. Changed LUT files are reloaded automatically.
- "3D LUT SDR/HDR" in the tray menu and L in the calibration switch the LUT on and off (not saved). Switch it off
  for measuring a new LUT.
- `lutOffProcesses` works like `anamorphicOffProcesses`, for players that apply their own calibration.
- With `hdr=off` on an HDR display, or without HDR capture, no LUT is applied.

## Image quality

The image is resampled with a bicubic filter (4x4 source pixels) or Lanczos 3 (6x6). Where the warp shrinks the image, for example with the
anamorphic squeeze (1.33 source pixels per output pixel) or a barrel correction, a fixed 4x4 filter would skip
source pixels: fine text and patterns would flicker and show moiré. With `[Settings] antiAliasing=on` (default) the
filter is widened in these areas by the local shrink factor (per axis, up to 3) so that it covers every source pixel.
A slight shrink up to 10 % (typical for a curved screen) hardly aliases and keeps the 4x4 filter; above it the
filter widens gradually and reaches the full shrink factor at 1.5. Where the warp does not shrink the image, the 4x4
filter is used unchanged. `antiAliasing=off` always uses the 4x4 filter.

Further settings in `[Settings]`:

| Setting | Effect |
|---|---|
| `linearLight=on` (default) | SDR is filtered in linear light: the desktop is read through an sRGB view (the GPU converts for free) and encoded again at the end. Between two pixels a thin bright line or text keeps its brightness instead of getting darker and thinner, and colored edges get no dark fringes; where the warp shrinks the image (anamorphic squeeze), fine patterns keep their average brightness. Aliasing on fine detail is slightly weaker. In exchange, thin dark lines on a bright background (dark text in light mode) get a little lighter. `off` filters the sRGB values directly: bright and dark details are softened about equally. HDR is always linear. |
| `filter=sharp` (default) | Cubic convolution with a = -1: the sharpest cubic filter. `catmullrom` overshoots about half as much, `mitchell` is softer and has no seams even without anti-ringing. `lanczos` (Lanczos 3, 6x6 source pixels) is sharper still and keeps fine detail best, at more than twice the cost (see below). |
| `antiRinging=on` (default) | The sharp filters overshoot next to hard edges and draw light and dark seams along them. Anti-ringing limits each pixel to the range of the nearest source pixels (2x2, or the pixels under the widened filter where the image is shrunk): the seams disappear, edges stay just as steep and smooth areas are unchanged. No effect with `mitchell`, which does not overshoot. `off` keeps the overshoot. |

- In HDR, values below zero (overshoot of the filter at hard edges with `antiRinging=off`) are cut off: in scRGB they
  would be colors outside of sRGB and show as colored fringes.
- With `linearLight=on` the OSD and the mouse pointer are blended in linear light, as in HDR.

GPU time per frame at 3840x2160 on an RTX 3060 Ti (rendering only happens when the image changes):

| Warp | Default settings | `filter=lanczos` |
|---|---|---|
| curved screen | 1.4 ms | 3.4 ms |
| curved screen + anamorphic 1.33 | 1.8 ms | about 4 ms |
| curved screen + anamorphic 2.0 | 2.3 ms | about 4.8 ms |

- `linearLight=on` and `antiRinging=on` together take about 0.05 to 0.1 ms of this (0.25 ms at a shrink above 1.5).
- `catmullrom` and `mitchell` cost the same as `sharp`.
- `antiAliasing=off` saves the widened filter with a lens: about 0.3 ms at 1.33 and 1 ms at 2.0.

## Configuration reference

`DesktopWarp.ini` (see [Quick start](#quick-start) for its location). Values set in the calibration are saved with S.

### [Geometry]

| Key | Default | Meaning |
|---|---|---|
| `distortionFactorX` | 0 | curvature of vertical lines (curved screen); negative = barrel shape |
| `distortionFactorY` | 0 | curvature of horizontal lines |
| `distortionCenterX` | 1 | 1 = symmetrical, 0 = only bottom, 2 = only top |
| `distortionCenterY` | 1 | 1 = symmetrical, 0 = only bottom, 2 = only top |
| `distortionBowY` | 1 | 1 = none, >1 bow to the bottom, <1 bow to the top |
| `trapezTop`, `trapezBottom` | 1 | trapezoid factor at the top / bottom (values < 1 avoid cutting the edges) |
| `linearityCorrectionX`, `linearityCorrectionY` | 1 | horizontal / vertical linearity, for an anamorphic lens |
| `anamorphicFactor` | 1 | aspect ratio change of the lens, e.g. 1.33; 1 = no lens ([Anamorphic lens](#anamorphic-lens)) |
| `edgeBrightnessX`, `edgeBrightnessY` | 0 | brighten the edges relative to the center, 0.2 = 20 % ([Brightness at the edges](#brightness-at-the-edges)) |
| `gridSize`, `grid` | 5, none | free-form correction, set with G in the calibration ([Grid](#grid-free-form-correction)) |

### [Settings]

| Key | Default | Meaning |
|---|---|---|
| `display` | empty | empty = the only display, otherwise `\\.\DISPLAY2` or a number from `DesktopWarp --list` |
| `canvas` | `auto` | warp reference: `auto`, `desktop` or e.g. `3840x2160` ([canvas](#virtual-resolutions-and-black-bars-canvas)) |
| `anamorphicOffProcesses` | MPC-HC, MPC-BE, mpv | programs that switch `anamorphicFactor` off while they run; empty = never |
| `hdr` | `auto` | `auto` = warp an HDR desktop in HDR, `off` = 8-bit tone mapped capture ([HDR](#hdr)) |
| `lutSdr`, `lutHdr` | empty | 3D LUT files for SDR / HDR output ([Color calibration](#color-calibration-3d-lut)) |
| `lutOffProcesses` | empty | programs that switch the 3D LUT off while they run |
| `antiAliasing` | `on` | widen the filter where the warp shrinks the image ([Image quality](#image-quality)) |
| `linearLight` | `on` | filter SDR in linear light |
| `filter` | `sharp` | `sharp`, `catmullrom`, `mitchell` or `lanczos` |
| `antiRinging` | `on` | no light/dark seams next to hard edges |
| `calibrationKeys` | `all` | `all` = no key reaches other programs during the calibration, `own` = only its own keys |

Process lists are comma separated; ".exe" is optional. They are checked once per second.

### Command line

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

## Limitations

- Without UIAccess (see [Why UIAccess](#why-uiaccess)): Start menu, search, Alt+Tab, notification center, toast
  notifications and the taskbar while the Start menu is open appear unwarped on top of the overlay.
- Lock screen, UAC prompts and Ctrl+Alt+Del run on a separate desktop and are not warped.
  The overlay rebuilds itself automatically afterwards.
- Copy-protected content (DRM videos, e.g. Netflix in the browser) appears black in the capture.
- Exclusive fullscreen in games bypasses the overlay. Borderless windows or "fullscreen optimizations" work.
- Rotated monitors (portrait) are not supported.
- Animated mouse pointers (busy spinner) are drawn as a still image.
- If the program exits unexpectedly, Windows restores the mouse pointer by itself.

## How it works

1. The monitor is captured via **Desktop Duplication** (GPU texture, no CPU copies).
2. The mouse pointer is composited into the captured image using its real raster operation:
   alpha pointers, mask pointers and inverting pointers such as the text I-beam.
3. A **pixel shader** renders the warped image into a DirectComposition window that covers the monitor. The window is
   - always on top,
   - click-through,
   - never activated,
   - excluded from every capture (`WDA_EXCLUDEFROMCAPTURE`, otherwise it would capture itself).
4. The real mouse pointer is hidden (Magnification API) while it is on the warped monitor.
   Mouse and keyboard work normally: a click always hits what is visible under the warped pointer.

Rendering only happens when the image, the pointer or the parameters change. On an idle desktop the program uses practically no resources.

The native resolution of the monitor is always used; the shader parameters `widthNative`/`heightNative`
are omitted (shader zoom = 1).

## Development

### Building

Windows 10 (2004 or newer) or Windows 11, x64, Visual Studio 2022/2026 with the C++ workload.

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release   # in an "x64 Native Tools" command prompt
cmake --build build
ctest --test-dir build
```

This builds `DesktopWarp.exe` and the UIAccess variant `DesktopWarpUIA.exe` (see [Installation](#without-the-setup)).
`cmake --build build --target installer` also creates the setup `build\installer\DesktopWarp-Setup-<version>.exe`.
The shader `overlay/Warp.hlsl` is compiled at build time with `fxc` from the Windows SDK (part of the C++ workload)
and embedded into the exe, so the program does not compile it at startup.
Alternatively, open the folder in Visual Studio (CMake project). `DesktopWarp.ini` is copied next to the exe on the first build. An existing, calibrated INI there is never overwritten.

With Ninja, the compiler always runs with English messages (`VSLANG=1033`): Ninja finds the header dependencies in
the `/showIncludes` output, whose wording depends on the Visual Studio language.

The icon (a curved projection screen) `res/DesktopWarp.ico` is generated by `res/MakeIcon.ps1`
(`powershell -ExecutionPolicy Bypass -File res\MakeIcon.ps1`) and embedded via `res/DesktopWarp.rc`. The script also
writes `docs/logo.png` (README) and `docs/social-preview.png` (GitHub: Settings > General > Social preview).

### Tests

- `WarpMathTests` checks the CPU port of the formula, the INI handling and the `.cube` parser.
- `WarpShaderTests` renders the shader with the D3D11 software rasterizer (WARP) over a texture that contains its own
  coordinates. It checks the mapping against the CPU formula, the black border, canvas letterboxing/pillarboxing,
  the anti-aliasing filter, the grid correction (3 x 3 to 9 x 9), the test patterns, the edge brightness, the
  crosshair and grid markers, the mouse pointer and OSD compositing in SDR, SDR linear light and HDR, the cubic filter
  variants and Lanczos 3 (also widened), anti-ringing, the exact 8-bit round trip and the brightness of thin lines in
  linear light, the HDR clamp, the dithering and the 3D LUTs for SDR and HDR.

Every push to `main` and every pull request is built and tested by GitHub Actions (`.github/workflows/ci.yml`); the
exes and the setup are kept as a build artifact for 14 days.

### Releases

Push a version tag matching the `project(... VERSION ...)` value in `CMakeLists.txt`, for example `v1.0.0`, to build
and test the Windows setup and create a draft GitHub Release with the installer attached. Review and publish the
draft release manually.
