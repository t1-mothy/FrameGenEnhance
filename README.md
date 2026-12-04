# FrameGen Enhance

Smoother videos with frame generation, on Windows. Drop a 30 fps video (a camera clip, a screen
recording) and get a 60 fps copy, or 3×, 4×, or any exact frame rate (24 → 60, 30 → 50, …).

It uses the same frame generation engines as FrameGen, the capture
card app: NVIDIA VFG (AI frame generation), AMD FSR Frame Generation, and FrameGen's own
motion engines, which run on any DirectX 11 GPU.

## Download

Get `FrameGenEnhance-<version>-win64.zip` from [Releases](https://github.com/t1-mothy/FrameGenEnhance/releases),
unzip it anywhere and run `FrameGenEnhance.exe` (no installation). It includes NVIDIA VFG and AMD
FSR. The app isn't code-signed, so SmartScreen may warn: *More info › Run anyway*.

## Use it

- `FrameGenEnhance.exe`: drop one or more videos on the window (or click it to pick files), choose
  the smoothness, engine and format, press **Make it smooth**. The result is saved next to the
  original as `<name> (60fps).mp4`. An existing file is never overwritten: ` 2`, ` 3`, … is added.
  Your choices are remembered in `%APPDATA%\FrameGen\settings.ini` (`enhance.*` keys). The log is
  in `%LOCALAPPDATA%\FrameGen\FrameGenEnhance.log`.
- **Detect scene cuts** (on by default) keeps cuts sharp: across a cut, the old shot stays until the
  new shot's first real frame. Untick it for raw frame generation between every pair of frames.
- `framegen-enhance-cli.exe <video> [-o out.mp4] [--mult 2|3|4] [--fps 60] [--engine vfg|quality|fast|fsr]
  [--raw] [--hevc] [--quality 1.0] [--log]` does the same from a terminal.

## Build

Visual Studio 2022 or newer (Build Tools are enough) with "Desktop development with C++":

```powershell
.\build.ps1
```

→ `build\FrameGenEnhance.exe` and `build\framegen-enhance-cli.exe`. Shaders compile at run time.

Optional runtimes (not in the repository):
- NVIDIA VFG: put NVIDIA's four DLLs in `third_party\nvvfx\runtime` (see [docs/VFG.md](docs/VFG.md)).
- AMD FSR: `.\tools\get_fidelityfx.ps1`.

Self-test (needs a GPU): `build\framegen-enhance-cli.exe --check`.

`.\package.ps1` builds the release download, `dist\FrameGenEnhance-<version>-win64.zip`, with
whichever of those runtimes are present. GitHub Actions builds every push; its zip has FrameGen's
own engines only.

## How it works

`src/enhance/Video.cpp` decodes with Media Foundation (hardware decoding through the shared D3D11
device when available, CPU otherwise; `FG_ENHANCE_SW=1` forces the CPU path) to NV12, converts to
RGBA with the file's colour matrix, and encodes RGBA → NV12 (BT.709 limited) to H.264 / HEVC MP4
with the GPU's hardware encoder. Audio: AAC is copied unchanged. Anything else (LPCM from cameras,
…) is decoded, resampled to 48 kHz when needed, and encoded as 192 kbit/s AAC.

`src/enhance/Enhancer.cpp` places output frame k at k / outFps. Every output time between real
frames A and B is either A itself or a generated frame at phase (t − tA) / (tB − tA). A whole-number
multiple therefore passes every real frame through untouched, and other rates get uneven phases. A
target within 0.2% of a whole multiple (60 for 29.97) snaps to the exact multiple (59.94).
Timestamps within 10% of the frame grid are snapped to it.

- **Engines**: NVIDIA VFG uses its *high* model, since there is no real-time limit here
  (`FG_VFG_MODEL` overrides). DLSS Frame Generation can't be used: it only generates frames on
  screen. AMD FSR makes halfway frames only; other phases use Smoothest. If an engine fails
  mid-video, Smoothest takes over.
- **Scene cuts**: sparse luma samples and a 32-bin histogram per frame. A cut is one of these:
  - a big histogram change together with a big pixel change;
  - a pixel change far above the recent motion;
  - a gap of over 0.5 s.
- The HUD stabiliser is off (videos have no game HUD).

The engine code in `src/*.cpp` comes from FrameGen and is kept in step with it.

## Measurements (RTX 5080, `framegen-enhance-cli --check`)

The self-test writes a 30 fps clip from every other frame of the 60 fps test pattern, with a scene
cut at frame 60. It runs each engine at 2× and compares every output frame with the true 60 fps
frame (PSNR in dB, 1280×720):

| engine | real frames | new frames | repeating instead | frame at the cut |
|---|---|---|---|---|
| NVIDIA VFG | 34.3 | 33.1 | 19.5 | 19.5 |
| Smoothest | 34.3 | 31.8 | 19.5 | 19.5 (raw: 13.5, a blend of both shots) |
| Low latency | 34.3 | 31.8 | 19.5 | 19.5 |
| AMD FSR | 34.3 | 31.8 | 19.5 | 19.5 |

Speed in output frames/s, including decoding and encoding:

| engine | speed |
|---|---|
| NVIDIA VFG | ~90 at 720p, ~75–100 at 1080p, ~80 at 4K |
| Smoothest | ~60 |
| Low latency | ~450 |

NVIDIA VFG blends nothing across the cut even in raw mode; it seems to detect cuts itself.

## Limits

- HDR (PQ / HLG) is converted to 8-bit standard range, so colours look flat. 10-bit output is planned.
- Output is always MP4 (H.264 / HEVC), at the same picture size as the input.
- No installer: the download is a portable zip.

## Licence

MIT (`LICENSE`). NVIDIA's and AMD's runtimes are not included; see `THIRD_PARTY_NOTICES.txt`.
