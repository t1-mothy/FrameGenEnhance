# CLAUDE.md — context for Claude Code

## Project
FrameGen Enhance: frame generation for video files on Windows (C++20, Direct3D 11 compute, Media
Foundation). Drop a 30 fps video, get a 60 fps (or 3×, 4×, any rate) MP4 next to it. Simplicity
first: automatic defaults, one small window, plain-English messages.

- `src/enhance/`: the app. `Video.*` decodes and encodes with Media Foundation, `Enhancer.*` does the
  timing and scene cuts, and `EnhanceMain.cpp` holds the window, command line and `--check`.
- `src/*.cpp`: the engines and GPU code, copied from FrameGen (the capture card app,
  `Desktop\capturecardframegen`). Keep them in step: port fixes both ways, and don't fork them
  without a reason.

See README.md for how it works and the measurements.

## Build & test
- `.\build.ps1` gives `build\FrameGenEnhance.exe` and `build\framegen-enhance-cli.exe` (console: tools, `--log`).
- Verify with measurements: `framegen-enhance-cli --check` (PSNR against ground truth, scene cut),
  `--make-test <file> [--audio <file>] [--size WxH]` for test clips. `FG_ENHANCE_SW=1` forces CPU decoding.
- NVIDIA VFG: NVIDIA's four DLLs go in `third_party\nvvfx\runtime` (copied to `build\nvidia-vfx`), see docs/VFG.md.
  AMD FSR: `tools\get_fidelityfx.ps1` → `third_party\fidelityfx\bin` (copied to `build\amd-fsr`).

- Release: `.\package.ps1` → `dist\FrameGenEnhance-<version>-win64.zip` (portable; bundles nvidia-vfx\
  with the VC++ runtime, and amd-fsr\). Version is in CMakeLists.txt. Test the unzipped copy with `--check`.

## Rules
- License is MIT. NVIDIA and AMD binaries are not committed (third_party/ is git-ignored).
- Launching from a terminal must not steal keyboard focus.
- The GPU work is shared by several threads: every bind→dispatch→unbind sequence holds
  `Gpu::lock()`. Never wait for the GPU while holding it.
