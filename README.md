# Blend

A lightweight, high-performance **frame blending tool** that replicates the Vegas Pro Frame Blend rendering effect.  
Uses FFmpeg's `libavfilter` (tmix / minterpolate) directly from C++ to handle high-FPS footage (700fps+).

Ships with both a **GUI** (Dear ImGui + DirectX 11) and a **CLI**.

---

## Features

| Feature | Description |
|---------|-------------|
| **Frame Blending** | Averages N input frames to produce smooth motion blur |
| **FPS Upscaling** | Motion-compensated interpolation via `minterpolate` (e.g. 30fps → 60fps) |
| **Resolution Scaling** | Up/down scaling with automatic algorithm selection (lanczos / bicubic) |
| **Encoder Selection** | Auto / libx264 / H.264 / NVENC with per-encoder optimal quality settings |
| **CRF Control** | Slider for CRF 0–51 with real-time output size estimation |
| **Batch Processing** | Drag & drop multiple files or folders for sequential processing |
| **Preset Management** | Save, load, and delete named presets (FPS, encoder, CRF, etc.) |
| **Video Info** | Auto-detect resolution, FPS, and duration on file selection (ffprobe) |
| **Test Output** | Process only the first 5 seconds for quick preview |
| **Audio Options** | Copy (lossless) / None (mute) |
| **Post-Processing** | Open folder / Play video / Shutdown PC after completion |
| **Log Window** | Real-time raw FFmpeg log output with copy-to-clipboard |
| **Dark Mode** | System-aware dark mode including title bar (DWM) |
| **Power Saving** | Auto-throttle rendering FPS when unfocused or idle |
| **UI Animations** | Smooth button hover fades and progress bar easing (can be disabled) |

---

## Build Requirements

- **C++17** compiler (MSVC recommended)
- **CMake** 3.16+
- **FFmpeg** libraries (`avformat`, `avcodec`, `avfilter`, `avutil`, `swscale`)
- **Dear ImGui** v1.91.0 (auto-fetched via CMake FetchContent)
- **DirectX 11** SDK (included in Windows SDK)

Set `VCPKG_ROOT` on Windows for automatic library detection.

## Build

```bash
# With vcpkg
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%/scripts/buildsystems/vcpkg.cmake
cmake --build build --config Release
```

Output binaries in `build/Release/`:

| Binary | Description |
|--------|-------------|
| `blend_gui.exe` | GUI application (main) |
| `blend_cli.exe` | Command-line version |

> **Note**: Copy FFmpeg DLLs (`avcodec-*.dll`, `avformat-*.dll`, etc.) to the same folder as the exe.

## CLI Usage

```bash
blend_cli.exe input.mp4 output.mp4 30
```

- Arg 1: Input video path
- Arg 2: Output video path
- Arg 3: Target FPS (e.g. `30`, `60`)

Automatically detects input FPS and averages `N = round(input_fps / target_fps)` frames via `tmix`.  
When the target FPS exceeds the input, `minterpolate` is used for motion-interpolated frame generation.

## GUI Usage

1. Launch `blend_gui.exe`
2. Drag & drop video files onto the window (multiple files supported)
3. Configure FPS / Encoder / CRF / Resolution / Audio
4. Click **Start**

---

## Technical Details

### Filter Graphs

```
[FPS Downscale]  buffer → tmix(N) → fps(target) → [scale] → format(yuv420p) → buffersink
[FPS Upscale]    buffer → minterpolate(target)   → [scale] → format(yuv420p) → buffersink
```

### Per-Encoder Quality Control

| Encoder | Quality Mode |
|---------|-------------|
| libx264 | Pure CRF mode |
| h264_nvenc | constqp + qp (NVENC native) |
| Others (h264_mf, etc.) | CRF attempt + bitrate fallback |

## License

Blend source code is licensed under the **MIT License**. See [LICENSE](LICENSE).

Bundled FFmpeg DLLs are licensed under **LGPL 2.1**. Blend links to FFmpeg dynamically (shared libraries), satisfying the LGPL requirements. FFmpeg source code is available at [ffmpeg.org](https://ffmpeg.org/).
