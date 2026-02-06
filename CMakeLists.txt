cmake_minimum_required(VERSION 3.16)

project(blend LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static-link MSVC runtime so users don't need VC++ Redistributable
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# ---- FFmpeg ----
find_path(FFMPEG_INCLUDE_DIR
  NAMES libavformat/avformat.h
  HINTS ENV FFMPEG_ROOT ENV VCPKG_ROOT
  PATH_SUFFIXES include
)
find_library(AVFORMAT_LIB NAMES avformat HINTS ENV FFMPEG_ROOT ENV VCPKG_ROOT PATH_SUFFIXES lib)
find_library(AVCODEC_LIB  NAMES avcodec  HINTS ENV FFMPEG_ROOT ENV VCPKG_ROOT PATH_SUFFIXES lib)
find_library(AVFILTER_LIB NAMES avfilter HINTS ENV FFMPEG_ROOT ENV VCPKG_ROOT PATH_SUFFIXES lib)
find_library(AVUTIL_LIB   NAMES avutil   HINTS ENV FFMPEG_ROOT ENV VCPKG_ROOT PATH_SUFFIXES lib)
find_library(SWSCALE_LIB  NAMES swscale  HINTS ENV FFMPEG_ROOT ENV VCPKG_ROOT PATH_SUFFIXES lib)

if(NOT FFMPEG_INCLUDE_DIR OR NOT AVFORMAT_LIB OR NOT AVCODEC_LIB OR NOT AVFILTER_LIB OR NOT AVUTIL_LIB)
  message(FATAL_ERROR "FFmpeg not found. Set FFMPEG_ROOT or VCPKG_ROOT.")
endif()

set(FFMPEG_LIBS ${AVFORMAT_LIB} ${AVCODEC_LIB} ${AVFILTER_LIB} ${AVUTIL_LIB} ${SWSCALE_LIB})

# ---- CLI ----
add_executable(blend_cli src/main.cpp src/blend_core.cpp)
target_include_directories(blend_cli PRIVATE src ${FFMPEG_INCLUDE_DIR})
target_link_libraries(blend_cli PRIVATE ${FFMPEG_LIBS})

# ---- Dear ImGui (auto-download) ----
include(FetchContent)
FetchContent_Declare(imgui
  URL https://github.com/ocornut/imgui/archive/refs/tags/v1.91.0.zip
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(imgui)
set(IMGUI_DIR ${imgui_SOURCE_DIR})

# ---- GUI (ImGui + DX11) ----
add_executable(blend_gui WIN32
  src/gui_main.cpp
  src/blend_core.cpp
  ${IMGUI_DIR}/imgui.cpp
  ${IMGUI_DIR}/imgui_draw.cpp
  ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
  ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
)

target_include_directories(blend_gui PRIVATE
  src
  ${FFMPEG_INCLUDE_DIR}
  ${IMGUI_DIR}
  ${IMGUI_DIR}/backends
)

target_link_libraries(blend_gui PRIVATE
  ${FFMPEG_LIBS}
  d3d11 dxgi d3dcompiler dwmapi
  comdlg32 shell32 ole32
)

if(MSVC)
  target_compile_definitions(blend_cli PRIVATE _CRT_SECURE_NO_WARNINGS)
  target_compile_definitions(blend_gui PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
