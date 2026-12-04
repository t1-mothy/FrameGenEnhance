#include "Enhancer.h"
#include "Video.h"
#include "../FlowEngine.h"
#include "../VfgEngine.h"
#include "../FsrEngine.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <filesystem>
#include <numeric>

EngineKind enhanceEngine(EngineKind p) {
    if (p == EngineKind::Off || p == EngineKind::DlssG) p = EngineKind::Vfg;   // DLSS-G only generates on screen
    if (EngineSupport::isSupported(p)) return p;
    return EngineKind::Quality;
}

static std::unique_ptr<Interpolator> makeEngine(EngineKind k, std::string& error) {
    if (k == EngineKind::Vfg) {
        // No time limit here: NVIDIA's best model unless asked otherwise.
        std::string m = getenv("FG_VFG_MODEL") ? getenv("FG_VFG_MODEL") : "high";
        return std::make_unique<VfgEngine>(m == "low" ? VfgEngine::Model::Low : m == "medium" ? VfgEngine::Model::Medium : VfgEngine::Model::High);
    }
    return makeInterpolator(k, error);
}

static void reduce(UINT32& n, UINT32& d) { UINT32 g = std::gcd(n, d); if (g > 1) { n /= g; d /= g; } }

void enhanceOutputRate(UINT32 inNum, UINT32 inDen, const EnhanceSettings& s, UINT32& num, UINT32& den) {
    double in = double(inNum) / inDen;
    if (s.fps <= 0) { num = inNum * UINT32(std::max(1, s.multiplier)); den = inDen; reduce(num, den); return; }
    // A target that's (almost) a whole multiple of the original — 60 for 29.97 — uses the exact
    // multiple, so every real frame passes through untouched and the timing never drifts.
    double ratio = s.fps / in, r = std::round(ratio);
    if (r >= 1 && std::abs(ratio - r) < 0.002 * ratio) { num = inNum * UINT32(r); den = inDen; reduce(num, den); return; }
    double n = s.fps * 1.001;
    if (std::abs(s.fps - std::round(s.fps)) > 0.002 && std::abs(n - std::round(n)) < 0.002) { num = UINT32(std::round(n)) * 1000; den = 1001; }
    else { num = UINT32(std::llround(s.fps * 1000)); den = 1000; }
    reduce(num, den);
}

static std::wstring fpsLabel(double f) {
    if (std::abs(f - std::round(f)) < 0.005) return strfw(L"%.0f", f);
    return strfw(L"%.2f", f);
}

std::wstring enhanceOutputPath(const std::wstring& input, double fps) {
    namespace fs = std::filesystem;
    fs::path p(input);
    std::wstring base = (p.parent_path() / p.stem()).wstring() + L" (" + fpsLabel(fps) + L"fps)";
    std::wstring out = base + L".mp4";
    for (int i = 2; fs::exists(out) && i < 1000; i++) out = base + strfw(L" %d", i) + L".mp4";
    return out;
}

namespace {
/// Cheap picture fingerprint for scene-cut detection: sparse luma samples and a 32-bin histogram.
struct Print {
    std::vector<uint8_t> luma;
    std::array<float, 32> hist{};
};

bool fingerprint(const GpuImage& rgba, Print& p) {
    int cols = 0, rows = 0;
    if (!Gpu::get().sparseLuma(rgba, p.luma, cols, rows) || p.luma.empty()) return false;
    p.hist.fill(0);
    for (uint8_t v : p.luma) p.hist[v >> 3] += 1;
    for (auto& h : p.hist) h /= float(p.luma.size());
    return true;
}

struct Diff { double mad = 0, hist = 0; };
Diff compare(const Print& a, const Print& b) {
    Diff d;
    if (a.luma.size() != b.luma.size() || a.luma.empty()) return d;
    uint64_t s = 0;
    for (size_t i = 0; i < a.luma.size(); i++) s += uint64_t(std::abs(int(a.luma[i]) - int(b.luma[i])));
    d.mad = double(s) / a.luma.size();
    for (int i = 0; i < 32; i++) d.hist += std::abs(a.hist[i] - b.hist[i]);
    d.hist *= 0.5;   // 0 = same histogram, 1 = nothing in common
    return d;
}

std::string clock(double s) {
    int t = int(s + 0.5);
    return t >= 3600 ? strf("%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60) : strf("%d:%02d", t / 60, t % 60);
}

std::string thousands(int64_t v) {
    std::string s = std::to_string(v);
    for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
    return s;
}
}

EnhanceResult enhanceVideo(const std::wstring& input, const std::wstring& output, const EnhanceSettings& s,
                           const std::function<void(const EnhanceStatus&)>& progress, const std::atomic<bool>& cancel) {
    EnhanceResult r;
    auto& gpu = Gpu::get();
    const double start = hostNow();
    g_hudLock = false;   // no game HUD to protect in a video file
    VideoReader rd;
    if (!rd.open(input, r.error)) return r;
    const VideoInfo info = rd.info();
    const int W = info.width, H = info.height;

    UINT32 on = 0, od = 1;
    enhanceOutputRate(info.fpsNum, info.fpsDen, s, on, od);
    const double outFps = double(on) / od, srcDur = double(info.fpsDen) / info.fpsNum;

    EngineKind kind = enhanceEngine(s.engine);
    std::string err;
    std::unique_ptr<Interpolator> engine = makeEngine(kind, err), fallback;
    if (!engine) { logf("[enhance] %s unavailable (%s), using Smoothest", engineLabel(kind), err.c_str()); kind = EngineKind::Quality; engine = makeEngine(kind, err); }
    if (!engine) { r.error = "Couldn't start frame generation: " + err; return r; }
    auto getFallback = [&]() -> Interpolator* {
        if (!fallback) fallback = std::make_unique<FlowEngine>(FlowEngine::Quality::High);
        return fallback.get();
    };

    EnhanceStatus st;
    st.engine = engine->name();
    st.framesTotal = info.duration > 0 ? int64_t(info.duration * outFps + 0.5) : 0;
    logf("[enhance] %s → %u/%u fps (%.3f), engine %s, %s", info.describe().c_str(), on, od, outFps, st.engine.c_str(), s.smart ? "scene-cut detection on" : "raw (every pair generated)");

    // First frame: its timestamp is the new zero (for the audio too).
    ImagePtr nv12; LONGLONG ts = 0;
    if (!rd.next(nv12, ts, r.error)) { if (r.error.empty()) r.error = "The video has no frames."; return r; }
    const LONGLONG first = ts;

    VideoWriter wr;
    WriterConfig wc;
    wc.width = W; wc.height = H; wc.fpsNum = on; wc.fpsDen = od; wc.hevc = s.hevc; wc.rotation = info.rotation;
    // Bits per pixel per frame: generous, since every generated frame is a new picture to encode.
    double bpp = (s.hevc ? 0.13 : 0.20) * std::clamp(s.quality, 0.25, 4.0);
    double bits = bpp * W * H * outFps;
    if (info.bitrate) bits = std::max(bits, info.bitrate * outFps / info.fps() * 0.8 * s.quality);   // keep at least the original's quality
    wc.bitrate = UINT32(std::clamp(bits, 2e6, s.hevc ? 300e6 : 200e6));
    if (info.hasAudio) { wc.audioFrom = input; wc.audioOffset = first; }
    if (!wr.open(output, wc, r.error)) { wr.abandon(); DeleteFileW(output.c_str()); return r; }

    ImagePool rgbaPool;
    auto toRGBA = [&](const ImagePtr& src) -> ImagePtr {
        auto o = rgbaPool.acquire(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
        if (o) gpu.nv12ToRgba(*src, *o, info.yuv);
        return o;
    };
    auto snap = [&](LONGLONG t100) {
        double t = double(t100 - first) / 1e7;
        double g = std::round(t / srcDur) * srcDur;
        return std::abs(t - g) < 0.1 * srcDur ? g : t;
    };

    int64_t k = 0;   // next output frame
    auto outTime = [&](int64_t i) { return double(i) * od / on; };
    auto out100 = [&](int64_t i) { return LONGLONG(std::llround(double(i) * 1e7 * od / on)); };
    double lastReport = 0, tDecode = 0, tEngine = 0, tEncode = 0;
    auto emit = [&](const GpuImage& img, bool generated) -> bool {
        double t0 = hostNow();
        LONGLONG a = out100(k), b = out100(k + 1);
        if (!wr.write(img, a, b - a, r.error)) return false;
        tEncode += hostNow() - t0;
        k++; r.frames++; if (generated) r.generated++;
        double now = hostNow();
        if (progress && now - lastReport > 0.25) {
            lastReport = now;
            st.framesDone = r.frames;
            st.framesTotal = std::max(st.framesTotal, r.frames);
            st.fps = r.frames / std::max(0.001, now - start);
            st.secondsLeft = st.framesTotal > 0 ? (st.framesTotal - r.frames) / std::max(0.1, st.fps) : -1;
            st.cuts = r.cuts;
            progress(st);
        }
        return true;
    };

    struct Real { ImagePtr img; double t = 0; Print print; int64_t index = 0; };
    Real A;
    A.img = toRGBA(nv12); A.t = 0;
    if (!A.img) { r.error = "Out of video memory."; return r; }
    if (s.smart) fingerprint(*A.img, A.print);
    std::deque<double> recentMad;   // motion of the last few ordinary pairs
    bool engineFailed = false;
    int64_t realIndex = 0;

    for (;;) {
        if (cancel) { r.cancelled = true; break; }
        if (gpu.deviceLost) { r.error = "The graphics driver stopped responding. Try again (and update the graphics driver if it keeps happening)."; break; }
        double t0 = hostNow();
        if (!rd.next(nv12, ts, r.error)) break;
        Real B;
        B.img = toRGBA(nv12);
        if (!B.img) { r.error = "Out of video memory."; break; }
        B.t = snap(ts); B.index = ++realIndex;
        tDecode += hostNow() - t0;
        if (B.t <= A.t + 1e-6) continue;   // duplicate or out-of-order timestamp
        const double dt = B.t - A.t, e = dt * 1e-3;

        std::vector<double> phases;   // every output frame that falls in [A, B)
        for (int64_t i = k; outTime(i) < B.t - e; i++) phases.push_back(std::max(0.0, (outTime(i) - A.t) / dt));

        bool cut = false;
        Diff d;
        if (s.smart) {
            fingerprint(*B.img, B.print);
            d = compare(A.print, B.print);
            double avg = recentMad.empty() ? 0 : std::accumulate(recentMad.begin(), recentMad.end(), 0.0) / recentMad.size();
            cut = (d.hist > 0.35 && d.mad > 15) || (d.hist > 0.12 && d.mad > 40 && d.mad > 3 * avg + 10) ||
                  (dt > 0.5 && dt > 3 * srcDur);   // a long gap (recording paused): don't morph across it
            if (cut) {
                r.cuts++; r.cutFrames.push_back(B.index);
                logf("[enhance] scene cut at %s (frame %lld): change %.1f, histogram %.2f, recent motion %.1f", clock(B.t).c_str(), (long long)B.index, d.mad, d.hist, avg);
            } else {
                recentMad.push_back(d.mad);
                if (recentMad.size() > 8) recentMad.pop_front();
            }
        }

        std::vector<float> gen;
        for (double p : phases) if (p > 1e-3) gen.push_back(float(p));
        std::vector<ImagePtr> outs;
        if (!gen.empty() && !cut) {
            VideoFrame fa, fb;
            fa.image = A.img; fa.time = A.t;
            fb.image = B.img; fb.time = B.t; fb.motion = s.smart ? d.mad : 10;
            Interpolator* use = engine.get();
            if (engineFailed || (kind == EngineKind::Fsr && !(gen.size() == 1 && std::abs(gen[0] - 0.5f) < 1e-3))) use = getFallback();   // FSR: halfway only
            std::string ierr;
            double t1 = hostNow();
            bool ok = use->interpolate(fa, fb, gen, outs, ierr) && outs.size() == gen.size();
            if (!ok && use == engine.get()) {
                logf("[enhance] %s failed (%s); using Smoothest from here on", engine->name().c_str(), ierr.c_str());
                engineFailed = true; st.engine = getFallback()->name();
                outs.clear(); ierr.clear();
                ok = getFallback()->interpolate(fa, fb, gen, outs, ierr) && outs.size() == gen.size();
            }
            if (!ok) { logf("[enhance] frame generation failed (%s): repeating frames", ierr.c_str()); outs.clear(); }
            tEngine += hostNow() - t1;
        }
        size_t j = 0;
        bool good = true;
        for (double p : phases) {
            if (p <= 1e-3) good = emit(*A.img, false);
            else if (cut) good = emit(*A.img, false);   // the new shot starts when its first real frame does
            else if (outs.empty()) good = emit(p < 0.5 ? *A.img : *B.img, false);
            else good = emit(*outs[j++], true);
            if (!good) break;
        }
        if (!good) break;
        A = std::move(B);
    }

    // The last real frame stays on screen for one frame time of the original.
    if (r.error.empty() && !r.cancelled)
        while (outTime(k) < A.t + srcDur - srcDur * 1e-3 && emit(*A.img, false)) {}

    if (!r.error.empty() || r.cancelled) {
        wr.abandon();
        DeleteFileW(output.c_str());
        if (r.cancelled) r.error = "Cancelled.";
        logf("[enhance] stopped: %s", r.error.c_str());
        return r;
    }
    if (!wr.finish(r.error)) { DeleteFileW(output.c_str()); return r; }
    r.ok = true;
    r.seconds = hostNow() - start;
    double f = outFps;
    std::string fs = std::abs(f - std::round(f)) < 0.005 ? strf("%.0f", f) : strf("%.2f", f);
    r.summary = strf("%s frames at %s fps (%s new) with %s in %s", thousands(r.frames).c_str(), fs.c_str(), thousands(r.generated).c_str(), st.engine.c_str(), clock(r.seconds).c_str());
    if (s.smart) r.summary += r.cuts == 1 ? " · 1 scene cut kept sharp" : r.cuts > 1 ? strf(" · %d scene cuts kept sharp", r.cuts) : "";
    if (!wr.audioNote.empty() && info.hasAudio) r.summary += " · " + wr.audioNote;
    if (info.hdr) r.summary += " · HDR converted to standard range (colours may look flat)";
    logf("[enhance] done: %s", r.summary.c_str());
    logf("[enhance] time: decode+convert %.1f s, frame generation %.1f s, encode %.1f s, total %.1f s (%.1f frames/s)", tDecode, tEngine, tEncode, r.seconds, r.frames / r.seconds);
    return r;
}
