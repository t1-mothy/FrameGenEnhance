// FrameGen Enhance: turns a video file into a smoother one (2×, 3×, 4× or any frame rate) with
// FrameGen's frame generation engines.
//
// Timing: output frame k is shown at k / outFps. For each pair of real frames A (time tA) and
// B (tB), every output time in [tA, tB) becomes A itself (phase 0) or a generated frame at phase
// (t − tA) / (tB − tA). With a whole-number multiplier on a constant frame rate the real frames
// pass through untouched; any other target rate (24 → 60, 30 → 50, …) gets uneven phases,
// which the engines take as they come. Timestamps within 10% of the nominal frame grid are
// snapped to it, so encoder rounding can't make phases jitter.
//
// Smart mode (default): a scene cut between A and B is never blended — the old shot stays until
// the new shot's first real frame is due. Raw mode generates between every pair.
#pragma once
#include "../Interpolators.h"
#include <functional>

struct EnhanceSettings {
    int multiplier = 2;            // used when fps == 0
    double fps = 0;                // exact target frame rate (0 = use the multiplier)
    EngineKind engine = EngineKind::Vfg;   // falls back to Smoothest when not available
    bool smart = true;             // scene-cut detection
    bool hevc = false;             // output codec (H.264 otherwise)
    double quality = 1.0;          // bitrate factor
};

struct EnhanceStatus {
    int64_t framesDone = 0, framesTotal = 0;   // output frames
    double fps = 0;                // processing speed (output frames per second)
    double secondsLeft = -1;
    int cuts = 0;
    std::string engine;
};

struct EnhanceResult {
    bool ok = false, cancelled = false;
    std::string error;
    std::string summary;           // plain English, for the window and the log
    int64_t frames = 0, generated = 0;
    int cuts = 0;
    std::vector<int64_t> cutFrames;   // index of the first real frame after each cut (tests)
    double seconds = 0;
};

/// Output file name next to the input: "clip.mp4" → "clip (60fps).mp4" (never overwrites:
/// adds " 2", " 3", … if the name is taken).
std::wstring enhanceOutputPath(const std::wstring& input, double fps);
/// Output frame rate as a fraction (nice values for 23.976 / 29.97 / 59.94 families).
void enhanceOutputRate(UINT32 inNum, UINT32 inDen, const EnhanceSettings& s, UINT32& num, UINT32& den);
/// Which engine will actually run (the preferred one if this PC supports it).
EngineKind enhanceEngine(EngineKind preferred);

EnhanceResult enhanceVideo(const std::wstring& input, const std::wstring& output, const EnhanceSettings& s,
                           const std::function<void(const EnhanceStatus&)>& progress, const std::atomic<bool>& cancel);
