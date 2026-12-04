FrameGen Enhance — smoother videos with frame generation
=======================================================

Run FrameGenEnhance.exe (no installation needed; keep the files in this folder together).

1. Drop one or more videos on the window, or click it to pick files.
2. Choose the smoothness (2x, 3x, 4x or an exact frame rate such as 60), the engine and the format.
3. Press "Make it smooth". The result is saved next to the original as "<name> (60fps).mp4".

"Detect scene cuts" (on by default) keeps cuts sharp. Untick it to generate frames between every
pair of frames, cuts included.

Engines:
- NVIDIA VFG: AI frame generation, the best picture. NVIDIA RTX 40 / 50 series.
- AMD FSR: 2x only (other rates use Smoothest). Most DirectX 12 graphics cards.
- Smoothest and Low latency: FrameGen's own engines, any DirectX 11 graphics card.

The app isn't code-signed, so Windows SmartScreen may warn: More info > Run anyway.

Command line: framegen-enhance-cli.exe <video> [--fps 60] [--mult 2] [--raw] [--hevc] (--help for more)
Settings: %APPDATA%\FrameGen\settings.ini. Log: %LOCALAPPDATA%\FrameGen\FrameGenEnhance.log.
Licences: LICENSE.txt (MIT) and THIRD_PARTY_NOTICES.txt.
