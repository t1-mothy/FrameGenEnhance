cmake_minimum_required(VERSION 3.21)
project(FrameGenEnhance VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")   # static CRT: no VC++ redist needed

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# The engines (src/*.cpp) come from FrameGen (the capture card app) and are kept in step with it;
# the video app itself is in src/enhance/.
set(FGE_SOURCES
  src/Core.cpp
  src/Prefs.cpp
  src/Gpu.cpp
  src/Capture.cpp
  src/Synthetic.cpp
  src/Interpolators.cpp
  src/FlowEngine.cpp
  src/VfgEngine.cpp
  src/FsrEngine.cpp
  src/Hud.cpp
  src/DlssG.cpp
  src/Install.cpp
  src/enhance/Video.cpp
  src/enhance/Enhancer.cpp
  src/enhance/EnhanceMain.cpp
)

set(FG_LIBS d3d11 dxgi d3dcompiler d2d1 dwrite windowscodecs
            mfplat mfreadwrite mf mfuuid ole32 oleaut32 uuid
            d3d12 wintrust crypt32 dbghelp avrt winmm comctl32 shlwapi dwmapi setupapi cfgmgr32 propsys shell32 user32 gdi32)

set(FG_DEFS UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
            FG_VERSION="${PROJECT_VERSION}" FG_VER_MAJOR=${PROJECT_VERSION_MAJOR} FG_VER_MINOR=${PROJECT_VERSION_MINOR} FG_VER_PATCH=${PROJECT_VERSION_PATCH})

# FrameGenEnhance.exe: the window (no console on double-click).
add_executable(FrameGenEnhance WIN32 ${FGE_SOURCES} src/enhance/enhance.rc src/app.manifest)
target_compile_definitions(FrameGenEnhance PRIVATE ${FG_DEFS})
# framegen-enhance-cli.exe: the same program as a console app (command line, --check, --log).
add_executable(framegen-enhance-cli ${FGE_SOURCES} src/enhance/enhance.rc src/app.manifest)
target_compile_definitions(framegen-enhance-cli PRIVATE ${FG_DEFS} FG_CONSOLE=1)
set(FG_ALL_TARGETS FrameGenEnhance framegen-enhance-cli)

foreach(t ${FG_ALL_TARGETS})
  target_link_libraries(${t} PRIVATE ${FG_LIBS})
  target_compile_options(${t} PRIVATE /W3 /we4129 /utf-8 /MP /permissive-)
  target_include_directories(${t} PRIVATE ${CMAKE_SOURCE_DIR}/external/fidelityfx/api/include ${CMAKE_SOURCE_DIR}/external/fidelityfx/framegeneration/include)
endforeach()

# Optional: NVIDIA VFG runtime (NVIDIA's DLLs, not committed — see docs/VFG.md).
# Anything in third_party/nvvfx/runtime is copied next to the app as nvidia-vfx\.
set(VFX_RT ${CMAKE_SOURCE_DIR}/third_party/nvvfx/runtime)
if(EXISTS ${VFX_RT}/NVVideoEffects.dll)
  message(STATUS "NVIDIA VFG runtime found: copied to nvidia-vfx")
  foreach(t ${FG_ALL_TARGETS})
    add_custom_command(TARGET ${t} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${VFX_RT} $<TARGET_FILE_DIR:${t}>/nvidia-vfx)
  endforeach()
endif()

# Optional: AMD FSR Frame Generation. Headers in external/fidelityfx (MIT); AMD's signed DLLs in
# third_party/fidelityfx/bin (tools/get_fidelityfx.ps1; not committed), copied next to the app as amd-fsr\.
set(FFX_DIR ${CMAKE_SOURCE_DIR}/third_party/fidelityfx)
set(FFX_DLLS amd_fidelityfx_loader_dx12.dll amd_fidelityfx_framegeneration_dx12.dll)
if(EXISTS ${FFX_DIR}/bin/amd_fidelityfx_framegeneration_dx12.dll)
  message(STATUS "AMD FSR runtime found: copied to amd-fsr")
  foreach(t ${FG_ALL_TARGETS})
    foreach(d ${FFX_DLLS})
      add_custom_command(TARGET ${t} POST_BUILD COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:${t}>/amd-fsr
                         COMMAND ${CMAKE_COMMAND} -E copy_if_different ${FFX_DIR}/bin/${d} $<TARGET_FILE_DIR:${t}>/amd-fsr/${d})
    endforeach()
  endforeach()
endif()
