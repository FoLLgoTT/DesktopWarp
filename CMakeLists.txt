cmake_minimum_required(VERSION 3.20)
project(DesktopWarp VERSION 1.4.3 LANGUAGES CXX RC)

# Ninja reads the header dependencies from the /showIncludes output of cl, whose prefix depends on the UI language
# ("Note: including file:", "Hinweis: Einlesen der Datei:", ...). It is detected once at configure time, so a build
# from a shell with a different language silently loses all header dependencies. Always run cl in English instead.
if(MSVC AND CMAKE_GENERATOR MATCHES "Ninja")
	set(CMAKE_CXX_COMPILER_LAUNCHER "${CMAKE_COMMAND}" -E env VSLANG=1033)
	set(CMAKE_CL_SHOWINCLUDES_PREFIX "Note: including file: ")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
	message(FATAL_ERROR "DesktopWarp must be built for x64.")
endif()

add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/W4> $<$<COMPILE_LANGUAGE:CXX>:/utf-8> $<$<COMPILE_LANGUAGE:CXX>:/permissive->)
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

# Shared: warp formula (CPU port) and INI handling
add_library(warpcore STATIC src/WarpMath.cpp src/WarpMath.h src/Config.cpp src/Config.h src/CubeLut.cpp src/CubeLut.h)
target_include_directories(warpcore PUBLIC src)

# D3D11 warp shader
# Compiled at build time: compiling at runtime takes seconds because of the unrolled filter variants.
set(_pf86 "ProgramFiles(x86)")
file(GLOB _sdkBinDirs "$ENV{${_pf86}}/Windows Kits/10/bin/10.*/x64")
list(SORT _sdkBinDirs COMPARE NATURAL ORDER DESCENDING)
find_program(FXC_EXECUTABLE fxc HINTS "$ENV{WindowsSdkVerBinPath}x64" ${_sdkBinDirs} REQUIRED)
set(WARP_HLSL "${CMAKE_CURRENT_SOURCE_DIR}/overlay/Warp.hlsl")
set(WARP_SHADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
add_custom_command(
	OUTPUT "${WARP_SHADER_DIR}/WarpVS.h" "${WARP_SHADER_DIR}/WarpPS.h" "${WARP_SHADER_DIR}/WarpPSLanczos.h"
	COMMAND ${CMAKE_COMMAND} -E make_directory "${WARP_SHADER_DIR}"
	COMMAND "${FXC_EXECUTABLE}" /nologo /T vs_5_0 /E VSMain /O3 /Vn kWarpVS /Fh "${WARP_SHADER_DIR}/WarpVS.h" "${WARP_HLSL}"
	COMMAND "${FXC_EXECUTABLE}" /nologo /T ps_5_0 /E PSMain /O3 /Vn kWarpPS /Fh "${WARP_SHADER_DIR}/WarpPS.h" "${WARP_HLSL}"
	COMMAND "${FXC_EXECUTABLE}" /nologo /T ps_5_0 /E PSMain /O3 /D LANCZOS=1 /Vn kWarpPSLanczos /Fh "${WARP_SHADER_DIR}/WarpPSLanczos.h" "${WARP_HLSL}"
	DEPENDS "${WARP_HLSL}"
	COMMENT "Compiling Warp.hlsl"
	VERBATIM)
set_source_files_properties(overlay/Warp.hlsl PROPERTIES HEADER_FILE_ONLY TRUE)  # not compiled by the Visual Studio generator
add_library(warpshader STATIC overlay/WarpShader.cpp overlay/WarpShader.h overlay/Warp.hlsl
	"${WARP_SHADER_DIR}/WarpVS.h" "${WARP_SHADER_DIR}/WarpPS.h" "${WARP_SHADER_DIR}/WarpPSLanczos.h")
target_include_directories(warpshader PUBLIC overlay PRIVATE "${WARP_SHADER_DIR}")
target_link_libraries(warpshader PUBLIC warpcore d3d11)

# Capture based overlay, works with every GPU
add_library(desktopwarp_app OBJECT
	overlay/main.cpp
	overlay/App.cpp overlay/App.h
	overlay/Autostart.cpp overlay/Autostart.h
	overlay/Overlay.cpp overlay/Overlay.h
	overlay/Canvas.cpp overlay/Canvas.h
	overlay/CursorHider.cpp overlay/CursorHider.h
	overlay/Calibration.cpp overlay/Calibration.h
	overlay/Osd.cpp overlay/Osd.h
	overlay/FrameTiming.cpp overlay/FrameTiming.h
	overlay/Log.cpp overlay/Log.h
	res/DesktopWarp.rc res/resource.h)
target_include_directories(desktopwarp_app PRIVATE res)
target_link_libraries(desktopwarp_app PUBLIC warpshader dxgi dcomp d2d1 dwrite dwmapi magnification user32 gdi32 shell32 advapi32)

add_executable(DesktopWarp WIN32)
target_link_libraries(DesktopWarp PRIVATE desktopwarp_app)

# Same program with uiAccess="true": its overlay can cover the Start menu, search and the taskbar while the Start
# menu is open. Windows only starts it when it is signed with a trusted certificate and located in a secure folder
# (Program Files), see tools/Install-UIAccess.ps1.
add_executable(DesktopWarpUIA WIN32)
target_link_libraries(DesktopWarpUIA PRIVATE desktopwarp_app)
target_link_options(DesktopWarpUIA PRIVATE "/MANIFESTUAC:level='asInvoker' uiAccess='true'")

# Setup (Inno Setup 6.3+): cmake --build build --target installer -> build/installer/DesktopWarp-Setup-<version>.exe
find_program(ISCC_EXECUTABLE ISCC PATHS "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6" "$ENV{${_pf86}}/Inno Setup 6" "$ENV{ProgramFiles}/Inno Setup 6")
if(ISCC_EXECUTABLE)
	add_custom_target(installer
		COMMAND "${ISCC_EXECUTABLE}" /Q "/DAppVersion=${PROJECT_VERSION}" "/DBuildDir=$<TARGET_FILE_DIR:DesktopWarpUIA>"
			"${CMAKE_CURRENT_SOURCE_DIR}/installer/DesktopWarp.iss"
		DEPENDS DesktopWarpUIA
		COMMENT "Building the setup with Inno Setup"
		VERBATIM)
else()
	message(STATUS "Inno Setup (ISCC) not found, target 'installer' is not available.")
endif()

# Only seed the INI; never overwrite a calibrated copy next to the exe.
add_custom_command(TARGET DesktopWarp POST_BUILD
	COMMAND ${CMAKE_COMMAND} -DSRC="${CMAKE_CURRENT_SOURCE_DIR}/DesktopWarp.ini" -DDST="$<TARGET_FILE_DIR:DesktopWarp>/DesktopWarp.ini"
		-P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CopyIfMissing.cmake")

enable_testing()
add_executable(WarpMathTests tests/WarpMathTests.cpp)
target_link_libraries(WarpMathTests PRIVATE warpcore)
add_test(NAME WarpMathTests COMMAND WarpMathTests)

add_executable(WarpShaderTests tests/WarpShaderTests.cpp)
target_link_libraries(WarpShaderTests PRIVATE warpshader)
add_test(NAME WarpShaderTests COMMAND WarpShaderTests)
