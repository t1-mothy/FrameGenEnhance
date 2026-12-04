// FrameGen Enhance: entry points.
//   FrameGenEnhance.exe              the window: drop videos, pick 2× / 3× / 4× or a frame rate, go
//   framegen-enhance-cli.exe <video> [options]   the same work from a terminal, plus test tools:
//     -o <file>          output file (default: "<name> (<fps>fps).mp4" next to the input)
//     --mult N           2, 3, 4, … (default 2)
//     --fps F            exact output frame rate (overrides --mult)
//     --engine E         vfg | quality | fast | fsr | blend (default: best available)
//     --raw              no scene-cut detection: generate between every pair of frames
//     --hevc             HEVC output (H.264 otherwise)
//     --log              log to the terminal
//     --make-test <file> write a 30 fps test clip (with a scene cut) from the test pattern
//     --check            self-test: test clip → every engine → compare with the true 60 fps frames
#include "Enhancer.h"
#include "Video.h"
#include "../Install.h"
#include "../Prefs.h"
#include "../Synthetic.h"
#include "../VfgEngine.h"
#include "../FsrEngine.h"
#include <commctrl.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <mfapi.h>
#include <timeapi.h>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <thread>

bool g_launchedFromConsole = false;

static std::string fpsText(double f) { return std::abs(f - std::round(f)) < 0.005 ? strf("%.0f", f) : strf("%.2f", f); }

static std::wstring fileName(const std::wstring& p) { return std::filesystem::path(p).filename().wstring(); }

// =============================================================================================
// Window

namespace {
enum : int { kMode = 101, kFps, kEngine, kFormat, kSmart, kGo, kShow, kProgress, kStatus, kRate, kLabel1, kLabel2, kLabel3, kFpsUnit };
constexpr UINT WM_PROGRESS = WM_APP + 1, WM_JOBDONE = WM_APP + 2;

struct EngineChoice { EngineKind kind; const wchar_t* label; };

class EnhanceWindow {
public:
    int run(HINSTANCE inst, int show, const std::vector<std::wstring>& files);

private:
    static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l);
    LRESULT handle(UINT m, WPARAM w, LPARAM l);
    void create();
    void layout();
    int px(double dip) const { return int(std::lround(dip * dpi_ / 96.0)); }
    RECT dropRect() const { RECT r{px(20), px(20), clientW_ - px(20), px(168)}; return r; }
    void paint(HDC dc);
    void addFiles(const std::vector<std::wstring>& f);
    void chooseFiles();
    void probeFirst();
    void updateRate();
    void start();
    void worker(std::vector<std::wstring> files, EnhanceSettings s);
    EnhanceSettings settings();
    void setBusy(bool busy);
    void status(const std::wstring& s) { SetWindowTextW(ctl(kStatus), s.c_str()); }
    HWND ctl(int id) const { return GetDlgItem(hwnd_, id); }

    HWND hwnd_ = nullptr;
    HFONT font_ = nullptr, big_ = nullptr, small_ = nullptr;
    UINT dpi_ = 96;
    int clientW_ = 0, clientH_ = 0;
    std::vector<std::wstring> files_;
    std::wstring firstInfo_;
    VideoInfo firstVideo_;
    bool haveFirst_ = false;
    std::vector<EngineChoice> engines_;
    std::thread thread_;
    std::atomic<bool> cancel_{false};
    bool busy_ = false;
    std::mutex m_;
    EnhanceStatus progress_;
    std::wstring current_, lastOutput_;
    int jobIndex_ = 0, jobCount_ = 0;
    std::wstring doneText_;
};

EnhanceWindow* g_win = nullptr;

int EnhanceWindow::run(HINSTANCE inst, int show, const std::vector<std::wstring>& files) {
    g_win = this;
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"FrameGenEnhance";
    RegisterClassExW(&wc);
    dpi_ = GetDpiForSystem();
    RECT r{0, 0, px(600), px(470)};
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX), FALSE, 0, dpi_);
    hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"FrameGen Enhance", WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX),
                            CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    if (!hwnd_) return 1;
    dpi_ = GetDpiForWindow(hwnd_);
    create();
    DragAcceptFiles(hwnd_, TRUE);
    ShowWindow(hwnd_, g_launchedFromConsole ? SW_SHOWNOACTIVATE : show);
    if (!files.empty()) addFiles(files);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (!IsDialogMessageW(hwnd_, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    if (thread_.joinable()) { cancel_ = true; thread_.join(); }
    return 0;
}

LRESULT CALLBACK EnhanceWindow::proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (g_win && (g_win->hwnd_ == h || !g_win->hwnd_)) { if (!g_win->hwnd_) g_win->hwnd_ = h; return g_win->handle(m, w, l); }
    return DefWindowProcW(h, m, w, l);
}

void EnhanceWindow::create() {
    auto mk = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
        HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, hwnd_, (HMENU)(INT_PTR)id, nullptr, nullptr);
        return c;
    };
    mk(L"STATIC", L"Smoothness", SS_LEFT, kLabel1);
    HWND mode = mk(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, kMode);
    for (auto s : {L"2× — double the frame rate", L"3× — triple the frame rate", L"4× — four times the frame rate", L"Exact frame rate"})
        SendMessageW(mode, CB_ADDSTRING, 0, (LPARAM)s);
    mk(L"EDIT", L"60", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, kFps);
    mk(L"STATIC", L"fps", SS_LEFT, kFpsUnit);
    mk(L"STATIC", L"", SS_LEFT, kRate);
    mk(L"STATIC", L"Engine", SS_LEFT, kLabel2);
    HWND eng = mk(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, kEngine);
    engines_.clear();
    if (Vfg::support().supported) engines_.push_back({EngineKind::Vfg, L"NVIDIA VFG — best quality (AI)"});
    engines_.push_back({EngineKind::Quality, L"Smoothest — FrameGen GPU flow"});
    engines_.push_back({EngineKind::Fast, L"Fast — FrameGen GPU flow"});
    if (Fsr::support().supported) engines_.push_back({EngineKind::Fsr, L"AMD FSR (2× only)"});
    for (auto& e : engines_) SendMessageW(eng, CB_ADDSTRING, 0, (LPARAM)e.label);
    mk(L"STATIC", L"Video format", SS_LEFT, kLabel3);
    HWND fmt = mk(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, kFormat);
    SendMessageW(fmt, CB_ADDSTRING, 0, (LPARAM)L"H.264 MP4 — plays everywhere");
    SendMessageW(fmt, CB_ADDSTRING, 0, (LPARAM)L"HEVC MP4 — smaller files");
    mk(L"BUTTON", L"Detect scene cuts (keeps cuts sharp — untick for raw frame generation on every frame)", BS_AUTOCHECKBOX | WS_TABSTOP, kSmart);
    mk(L"BUTTON", L"Make it smooth", BS_DEFPUSHBUTTON | WS_TABSTOP, kGo);
    mk(L"BUTTON", L"Show in folder", BS_PUSHBUTTON | WS_TABSTOP, kShow);
    mk(PROGRESS_CLASSW, L"", PBS_SMOOTH, kProgress);
    mk(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, kStatus);
    SendMessageW(ctl(kProgress), PBM_SETRANGE32, 0, 1000);

    auto& p = Prefs::get();
    SendMessageW(mode, CB_SETCURSEL, std::clamp(p.integer("enhance.mode", 0), 0, 3), 0);
    SetWindowTextW(ctl(kFps), widen(p.str("enhance.fps", "60")).c_str());
    int ei = 0;
    EngineKind want = engineFromId(p.str("enhance.engine", "vfg")).value_or(EngineKind::Vfg);
    for (size_t i = 0; i < engines_.size(); i++) if (engines_[i].kind == want) ei = int(i);
    SendMessageW(eng, CB_SETCURSEL, ei, 0);
    SendMessageW(fmt, CB_SETCURSEL, p.boolean("enhance.hevc", false) ? 1 : 0, 0);
    SendMessageW(ctl(kSmart), BM_SETCHECK, p.boolean("enhance.smart", true) ? BST_CHECKED : BST_UNCHECKED, 0);
    ShowWindow(ctl(kShow), SW_HIDE);
    layout();
    updateRate();
    status(L"Drop a video (or several) to get started.");
}

void EnhanceWindow::layout() {
    RECT c; GetClientRect(hwnd_, &c);
    clientW_ = c.right; clientH_ = c.bottom;
    if (font_) DeleteObject(font_);
    if (big_) DeleteObject(big_);
    if (small_) DeleteObject(small_);
    auto mkFont = [&](int pt, int weight) {
        return CreateFontW(-MulDiv(pt, dpi_, 72), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    };
    font_ = mkFont(9, FW_NORMAL); big_ = mkFont(15, FW_SEMIBOLD); small_ = mkFont(9, FW_NORMAL);
    for (HWND h = GetWindow(hwnd_, GW_CHILD); h; h = GetWindow(h, GW_HWNDNEXT)) SendMessageW(h, WM_SETFONT, (WPARAM)font_, TRUE);
    auto put = [&](int id, double x, double y, double w, double h) { SetWindowPos(ctl(id), nullptr, px(x), px(y), px(w), px(h), SWP_NOZORDER | SWP_NOACTIVATE); };
    double W = clientW_ * 96.0 / dpi_;
    put(kLabel1, 20, 192, 110, 20); put(kMode, 130, 188, 230, 300); put(kFps, 370, 188, 56, 24); put(kFpsUnit, 432, 192, 30, 20); put(kRate, 462, 192, W - 482, 20);
    put(kLabel2, 20, 230, 110, 20); put(kEngine, 130, 226, 280, 300);
    put(kLabel3, 20, 268, 110, 20); put(kFormat, 130, 264, 280, 200);
    put(kSmart, 20, 304, W - 40, 24);
    put(kGo, 20, 342, 170, 34); put(kShow, 200, 342, 130, 34);
    put(kProgress, 20, 390, W - 40, 14);
    put(kStatus, 20, 412, W - 40, 52);
    InvalidateRect(hwnd_, nullptr, TRUE);
}

void EnhanceWindow::paint(HDC dc) {
    RECT r = dropRect();
    HBRUSH bg = CreateSolidBrush(busy_ ? RGB(244, 246, 250) : RGB(240, 245, 255));
    HPEN pen = CreatePen(PS_DASH, 1, RGB(120, 140, 190));
    auto ob = SelectObject(dc, bg); auto op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, px(14), px(14));
    SelectObject(dc, ob); SelectObject(dc, op); DeleteObject(bg); DeleteObject(pen);
    SetBkMode(dc, TRANSPARENT);
    RECT t1 = r, t2 = r;
    std::wstring line1, line2;
    if (files_.empty()) { line1 = L"Drop videos here"; line2 = L"or click to choose files  ·  MP4, MOV, MKV, AVI, WMV"; }
    else {
        line1 = fileName(files_[0]);
        line2 = firstInfo_;
        if (files_.size() > 1) line2 += strfw(L"   ·   + %d more video%s", int(files_.size() - 1), files_.size() > 2 ? L"s" : L"");
    }
    t1.bottom = r.top + (r.bottom - r.top) / 2 + px(4); t2.top = t1.bottom + px(6);
    SetTextColor(dc, RGB(30, 40, 70));
    SelectObject(dc, big_);
    t1.left += px(16); t1.right -= px(16);
    DrawTextW(dc, line1.c_str(), -1, &t1, DT_CENTER | DT_BOTTOM | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SetTextColor(dc, RGB(90, 100, 125));
    SelectObject(dc, small_);
    t2.left += px(16); t2.right -= px(16);
    DrawTextW(dc, line2.c_str(), -1, &t2, DT_CENTER | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

void EnhanceWindow::addFiles(const std::vector<std::wstring>& f) {
    if (busy_) return;
    files_.clear();
    for (auto& p : f) if (std::filesystem::is_regular_file(p)) files_.push_back(p);
    doneText_.clear(); lastOutput_.clear();
    ShowWindow(ctl(kShow), SW_HIDE);
    SendMessageW(ctl(kProgress), PBM_SETPOS, 0, 0);
    probeFirst();
    updateRate();
    InvalidateRect(hwnd_, nullptr, TRUE);
    if (!files_.empty()) status(files_.size() == 1 ? L"Ready. Press “Make it smooth”." : strfw(L"Ready: %d videos, done one after another.", int(files_.size())));
}

void EnhanceWindow::probeFirst() {
    haveFirst_ = false; firstInfo_.clear();
    if (files_.empty()) return;
    VideoReader rd; std::string err;
    if (rd.open(files_[0], err)) { firstVideo_ = rd.info(); haveFirst_ = true; firstInfo_ = widen(firstVideo_.describe()); }
    else firstInfo_ = widen(err);
}

void EnhanceWindow::chooseFiles() {
    if (busy_) return;
    ComPtr<IFileOpenDialog> d;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return;
    COMDLG_FILTERSPEC spec[] = {{L"Videos", L"*.mp4;*.mov;*.m4v;*.mkv;*.avi;*.wmv;*.mts;*.m2ts;*.3gp"}, {L"All files", L"*.*"}};
    d->SetFileTypes(2, spec);
    DWORD o = 0; d->GetOptions(&o); d->SetOptions(o | FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST);
    d->SetTitle(L"Choose videos to make smoother");
    if (FAILED(d->Show(hwnd_))) return;
    ComPtr<IShellItemArray> items;
    if (FAILED(d->GetResults(&items))) return;
    DWORD n = 0; items->GetCount(&n);
    std::vector<std::wstring> f;
    for (DWORD i = 0; i < n; i++) {
        ComPtr<IShellItem> it; PWSTR p = nullptr;
        if (SUCCEEDED(items->GetItemAt(i, &it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) { f.push_back(p); CoTaskMemFree(p); }
    }
    addFiles(f);
}

EnhanceSettings EnhanceWindow::settings() {
    EnhanceSettings s;
    int mode = int(SendMessageW(ctl(kMode), CB_GETCURSEL, 0, 0));
    wchar_t buf[32] = {}; GetWindowTextW(ctl(kFps), buf, 32);
    if (mode == 3) s.fps = _wtof(buf); else s.multiplier = mode + 2;
    int ei = int(SendMessageW(ctl(kEngine), CB_GETCURSEL, 0, 0));
    if (ei >= 0 && ei < int(engines_.size())) s.engine = engines_[ei].kind;
    s.hevc = SendMessageW(ctl(kFormat), CB_GETCURSEL, 0, 0) == 1;
    s.smart = SendMessageW(ctl(kSmart), BM_GETCHECK, 0, 0) == BST_CHECKED;
    return s;
}

void EnhanceWindow::updateRate() {
    EnhanceSettings s = settings();
    int mode = int(SendMessageW(ctl(kMode), CB_GETCURSEL, 0, 0));
    EnableWindow(ctl(kFps), mode == 3 && !busy_);
    std::wstring t;
    if (haveFirst_) {
        UINT32 n, d;
        enhanceOutputRate(firstVideo_.fpsNum, firstVideo_.fpsDen, s, n, d);
        double out = double(n) / d;
        t = widen(strf("%s → %s fps", fpsText(firstVideo_.fps()).c_str(), fpsText(out).c_str()));
        if (mode == 3 && s.fps > 0 && std::abs(out - s.fps) > 0.005) t += L" (matches the original's timing)";
    }
    SetWindowTextW(ctl(kRate), t.c_str());
    // AMD FSR makes halfway frames only.
    int ei = int(SendMessageW(ctl(kEngine), CB_GETCURSEL, 0, 0));
    if (ei >= 0 && ei < int(engines_.size()) && engines_[ei].kind == EngineKind::Fsr && mode != 0 && !busy_)
        status(L"AMD FSR makes 2× only; other frame rates use Smoothest.");
}

void EnhanceWindow::setBusy(bool b) {
    busy_ = b;
    SetWindowTextW(ctl(kGo), b ? L"Cancel" : L"Make it smooth");
    for (int id : {kMode, kEngine, kFormat, kSmart}) EnableWindow(ctl(id), !b);
    EnableWindow(ctl(kFps), !b && SendMessageW(ctl(kMode), CB_GETCURSEL, 0, 0) == 3);
    if (b) ShowWindow(ctl(kShow), SW_HIDE);
    InvalidateRect(hwnd_, nullptr, TRUE);
}

void EnhanceWindow::start() {
    if (busy_) { cancel_ = true; status(L"Stopping…"); return; }
    if (files_.empty()) { chooseFiles(); if (files_.empty()) return; }
    EnhanceSettings s = settings();
    if (SendMessageW(ctl(kMode), CB_GETCURSEL, 0, 0) == 3 && (s.fps < 1 || s.fps > 1000)) {
        status(L"Type a frame rate between 1 and 1000 fps."); SetFocus(ctl(kFps)); return;
    }
    auto& p = Prefs::get();
    p.set("enhance.mode", int(SendMessageW(ctl(kMode), CB_GETCURSEL, 0, 0)));
    wchar_t buf[32] = {}; GetWindowTextW(ctl(kFps), buf, 32); p.set("enhance.fps", narrow(buf));
    p.set("enhance.engine", std::string(engineId(s.engine)));
    p.setBool("enhance.hevc", s.hevc); p.setBool("enhance.smart", s.smart);
    if (thread_.joinable()) thread_.join();
    cancel_ = false;
    doneText_.clear();
    setBusy(true);
    thread_ = std::thread(&EnhanceWindow::worker, this, files_, s);
}

void EnhanceWindow::worker(std::vector<std::wstring> files, EnhanceSettings s) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);   // don't let the PC sleep mid-video
    int ok = 0, failed = 0;
    std::wstring text, last;
    for (size_t i = 0; i < files.size() && !cancel_; i++) {
        VideoReader probe; std::string perr;
        UINT32 n = 0, d = 1;
        if (probe.open(files[i], perr)) enhanceOutputRate(probe.info().fpsNum, probe.info().fpsDen, s, n, d);
        else n = 60;
        std::wstring out = enhanceOutputPath(files[i], double(n) / d);
        { std::lock_guard<std::mutex> l(m_); current_ = fileName(files[i]); jobIndex_ = int(i); jobCount_ = int(files.size()); progress_ = {}; }
        PostMessageW(hwnd_, WM_PROGRESS, 0, 0);
        EnhanceResult r = enhanceVideo(files[i], out, s, [&](const EnhanceStatus& st) {
            { std::lock_guard<std::mutex> l(m_); progress_ = st; }
            PostMessageW(hwnd_, WM_PROGRESS, 0, 0);
        }, cancel_);
        if (r.ok) { ok++; last = out; text = L"Saved " + fileName(out) + L"\n" + widen(r.summary); }
        else if (r.cancelled) text = L"Cancelled.";
        else { failed++; text = fileName(files[i]) + L": " + widen(r.error); }
    }
    SetThreadExecutionState(ES_CONTINUOUS);
    if (files.size() > 1 && !cancel_) text = strfw(L"Finished %d of %d videos.", ok, int(files.size())) + (failed ? L" Some couldn't be done — see the log." : L" Saved next to the originals.");
    { std::lock_guard<std::mutex> l(m_); doneText_ = text; lastOutput_ = last; }
    PostMessageW(hwnd_, WM_JOBDONE, 0, 0);
    CoUninitialize();
}

LRESULT EnhanceWindow::handle(UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(hwnd_, &ps); paint(dc); EndPaint(hwnd_, &ps); return 0; }
    case WM_CTLCOLORSTATIC: { SetBkMode((HDC)w, TRANSPARENT); return (LRESULT)GetSysColorBrush(COLOR_WINDOW); }
    case WM_LBUTTONUP: { POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)}; RECT r = dropRect(); if (PtInRect(&r, p)) chooseFiles(); return 0; }
    case WM_SETCURSOR: {
        POINT p; GetCursorPos(&p); ScreenToClient(hwnd_, &p); RECT r = dropRect();
        if ((HWND)w == hwnd_ && PtInRect(&r, p) && !busy_) { SetCursor(LoadCursor(nullptr, IDC_HAND)); return TRUE; }
        break;
    }
    case WM_DROPFILES: {
        HDROP d = (HDROP)w;
        UINT n = DragQueryFileW(d, 0xFFFFFFFF, nullptr, 0);
        std::vector<std::wstring> f;
        for (UINT i = 0; i < n; i++) { wchar_t p[MAX_PATH * 4]; if (DragQueryFileW(d, i, p, MAX_PATH * 4)) f.push_back(p); }
        DragFinish(d);
        if (busy_) status(L"Busy with the current videos — drop more when it's done.");
        else addFiles(f);
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case kGo: start(); return 0;
        case kShow: {
            std::wstring p; { std::lock_guard<std::mutex> lk(m_); p = lastOutput_; }
            if (PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(p.c_str())) { SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0); ILFree(pidl); }
            return 0;
        }
        case kMode: case kEngine: case kFps: case kSmart:
            if (HIWORD(w) == CBN_SELCHANGE || HIWORD(w) == EN_CHANGE || HIWORD(w) == BN_CLICKED) updateRate();
            return 0;
        }
        break;
    case WM_PROGRESS: {
        EnhanceStatus st; std::wstring name; int idx, cnt;
        { std::lock_guard<std::mutex> lk(m_); st = progress_; name = current_; idx = jobIndex_; cnt = jobCount_; }
        if (cancel_) return 0;
        double frac = st.framesTotal > 0 ? double(st.framesDone) / st.framesTotal : 0;
        SendMessageW(ctl(kProgress), PBM_SETPOS, int(std::min(1.0, frac) * 1000), 0);
        std::wstring s = cnt > 1 ? strfw(L"Video %d of %d: ", idx + 1, cnt) : L"";
        if (st.framesDone == 0) s += L"Starting " + name + L"…";
        else {
            s += widen(strf("%.0f%%  ·  frame %lld of %lld  ·  %.0f frames/s", frac * 100, (long long)st.framesDone, (long long)st.framesTotal, st.fps));
            if (st.secondsLeft >= 0) { int t = int(st.secondsLeft + 0.5); s += widen(t >= 60 ? strf("  ·  about %d min %02d s left", t / 60, t % 60) : strf("  ·  about %d s left", t)); }
            s += L"\n" + widen(st.engine) + (st.cuts ? widen(strf("  ·  %d scene cut%s found", st.cuts, st.cuts > 1 ? "s" : "")) : L"");
        }
        status(s);
        return 0;
    }
    case WM_JOBDONE: {
        if (thread_.joinable()) thread_.join();
        std::wstring t, out; { std::lock_guard<std::mutex> lk(m_); t = doneText_; out = lastOutput_; }
        setBusy(false);
        updateRate();
        SendMessageW(ctl(kProgress), PBM_SETPOS, out.empty() ? 0 : 1000, 0);
        status(t);
        ShowWindow(ctl(kShow), out.empty() ? SW_HIDE : SW_SHOW);
        if (!out.empty()) FlashWindow(hwnd_, TRUE);
        return 0;
    }
    case WM_DPICHANGED: {
        dpi_ = HIWORD(w);
        RECT* r = (RECT*)l;
        SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_CLOSE:
        if (busy_ && MessageBoxW(hwnd_, L"A video is still being made. Stop it and close?", L"FrameGen Enhance", MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
        cancel_ = true;
        DestroyWindow(hwnd_);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd_, m, w, l);
}
}

// =============================================================================================
// Command line

namespace {
struct Cli {
    std::wstring input, output, makeTest, audio;
    EnhanceSettings s;
    bool check = false, log = false, engineGiven = false;
    int w = 1280, h = 720;
};

Cli parseCli(int argc, wchar_t** argv) {
    Cli c;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        auto next = [&]() -> std::wstring { return i + 1 < argc ? argv[++i] : L""; };
        if (a == L"-o" || a == L"--output") c.output = next();
        else if (a == L"--mult") c.s.multiplier = _wtoi(next().c_str());
        else if (a == L"--fps") c.s.fps = _wtof(next().c_str());
        else if (a == L"--engine" || a == L"--interp") { c.s.engine = engineFromId(narrow(next())).value_or(EngineKind::Vfg); c.engineGiven = true; }
        else if (a == L"--raw") c.s.smart = false;
        else if (a == L"--hevc") c.s.hevc = true;
        else if (a == L"--quality") c.s.quality = _wtof(next().c_str());
        else if (a == L"--log") c.log = true;
        else if (a == L"--check") c.check = true;
        else if (a == L"--make-test") c.makeTest = next();
        else if (a == L"--audio") c.audio = next();
        else if (a == L"--size") { std::wstring v = next(); swscanf(v.c_str(), L"%dx%d", &c.w, &c.h); }
        else if (a == L"--activate" || a == L"--windowed") {}
        else if (!a.empty() && a[0] != L'-') c.input = a;
    }
    return c;
}

int runOne(const Cli& c) {
    std::wstring out = c.output;
    if (out.empty()) {
        VideoReader rd; std::string err;
        if (!rd.open(c.input, err)) { printf("%s\n", err.c_str()); return 1; }
        UINT32 n, d; enhanceOutputRate(rd.info().fpsNum, rd.info().fpsDen, c.s, n, d);
        out = enhanceOutputPath(c.input, double(n) / d);
    }
    std::atomic<bool> cancel{false};
    EnhanceResult r = enhanceVideo(c.input, out, c.s, [&](const EnhanceStatus& st) {
        double f = st.framesTotal ? 100.0 * st.framesDone / st.framesTotal : 0;
        printf("\r  %5.1f%%  frame %lld/%lld  %.0f frames/s  %s   ", f, (long long)st.framesDone, (long long)st.framesTotal, st.fps,
               st.secondsLeft >= 0 ? strf("%.0f s left", st.secondsLeft).c_str() : "");
        fflush(stdout);
    }, cancel);
    printf("\r%80s\r", "");
    if (!r.ok) { printf("Failed: %s\n", r.error.c_str()); return 1; }
    printf("Saved %s\n%s\n", narrow(out).c_str(), r.summary.c_str());
    return 0;
}

// ---- Test tools: a 30 fps clip made from every other frame of the 60 fps test pattern, with a
// scene cut (colours change) halfway, so the 60 fps output can be compared with the truth.

const char* kRecolour = R"(
Texture2D<float4> A : register(t0);
RWTexture2D<unorm float4> O : register(u0);
[numthreads(16, 16, 1)] void main(uint3 id : SV_DispatchThreadID) {
    uint w, h; O.GetDimensions(w, h); if (id.x >= w || id.y >= h) return;
    float4 c = A[id.xy];
    O[id.xy] = float4(1 - c.g, c.b * 0.8 + 0.1, 1 - c.r, 1);
}
)";

struct Truth {
    SyntheticSource syn;
    ImagePtr recoloured;
    int cutAt;   // 60 fps frame index where the second shot starts
    Truth(int w, int h, int cut) : syn(60, w, h), cutAt(cut) { syn.scene = "action"; }
    ImagePtr frame(int i) {
        ImagePtr f = syn.renderRGBA(i, 60);
        if (!f || i < cutAt) return f;
        auto& gpu = Gpu::get();
        if (!recoloured) recoloured = gpu.makeImage(f->w, f->h, DXGI_FORMAT_R8G8B8A8_UNORM);
        auto l = gpu.lock();
        gpu.dispatch(gpu.cs(kRecolour), {f->srv[0].Get()}, {recoloured->uav.Get()}, nullptr, 0, f->w, f->h);
        return recoloured;
    }
};

bool makeTestClip(const std::wstring& path, int w, int h, int frames30, int cut30, std::string& err, const std::wstring& audio = L"") {
    Truth t(w, h, cut30 * 2);
    VideoWriter wr;
    WriterConfig wc; wc.width = w; wc.height = h; wc.fpsNum = 30; wc.fpsDen = 1; wc.bitrate = 40000000; wc.audioFrom = audio;
    if (!wr.open(path, wc, err)) return false;
    for (int i = 0; i < frames30; i++) {
        ImagePtr f = t.frame(i * 2);
        if (!f) { err = "test pattern failed"; return false; }
        if (!wr.write(*f, LONGLONG(i) * 333333, 333333, err)) return false;
    }
    return wr.finish(err);
}

double psnr(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 0;
    double se = 0; size_t n = 0;
    for (size_t i = 0; i < a.size(); i += 4) for (int c = 0; c < 3; c++) { double d = double(a[i + c]) - b[i + c]; se += d * d; n++; }
    double mse = se / n;
    return mse <= 1e-9 ? 99 : 10 * std::log10(255.0 * 255.0 / mse);
}

int runCheck(const Cli& c) {
    auto& gpu = Gpu::get();
    std::filesystem::path dir = std::filesystem::temp_directory_path() / "framegen-enhance-check";
    std::filesystem::create_directories(dir);
    const int frames30 = 120, cut30 = 60;
    std::wstring clip = (dir / "test30.mp4").wstring();
    std::string err;
    printf("Making a %dx%d 30 fps test clip (%d frames, scene cut at frame %d)...\n", c.w, c.h, frames30, cut30);
    if (!makeTestClip(clip, c.w, c.h, frames30, cut30, err)) { printf("Failed: %s\n", err.c_str()); return 1; }
    Truth truth(c.w, c.h, cut30 * 2);

    struct Run { EngineKind k; bool smart; };
    std::vector<Run> runs;
    if (c.engineGiven) runs.push_back({c.s.engine, c.s.smart});
    else {
        if (Vfg::support().supported) runs.push_back({EngineKind::Vfg, true});
        runs.push_back({EngineKind::Quality, true});
        runs.push_back({EngineKind::Fast, true});
        if (Fsr::support().supported) runs.push_back({EngineKind::Fsr, true});
        runs.push_back({runs[0].k, false});
    }
    printf("\nPSNR against the true 60 fps frames (higher is better; dB):\n");
    printf("%-34s %7s %9s %9s %9s %8s %6s %7s\n", "engine", "frames", "real", "new", "repeat", "at cut", "cuts", "fps");
    bool allOk = true;
    for (auto& run : runs) {
        EnhanceSettings s; s.engine = run.k; s.smart = run.smart; s.multiplier = 2;
        std::wstring out = (dir / (std::string(engineId(run.k)) + (run.smart ? "" : "-raw") + ".mp4")).wstring();
        DeleteFileW(out.c_str());
        std::atomic<bool> cancel{false};
        EnhanceResult r = enhanceVideo(clip, out, s, nullptr, cancel);
        if (!r.ok) { printf("%-34s failed: %s\n", engineLabel(run.k), r.error.c_str()); allOk = false; continue; }
        VideoReader rd;
        if (!rd.open(out, err)) { printf("can't read the output: %s\n", err.c_str()); allOk = false; continue; }
        ImagePool pool;
        double sumReal = 0, sumNew = 0, sumRep = 0; int nReal = 0, nNew = 0, i = 0;
        double atCut = 0;
        ImagePtr nv; LONGLONG ts;
        std::vector<uint8_t> got, want, prevTruth;
        while (rd.next(nv, ts, err)) {
            auto rgba = pool.acquire(nv->w, nv->h, DXGI_FORMAT_R8G8B8A8_UNORM);
            gpu.nv12ToRgba(*nv, *rgba, rd.info().yuv);
            gpu.readRGBA(*rgba, got);
            gpu.readRGBA(*truth.frame(i), want);
            double p = psnr(got, want);
            if (i % 2 == 0) { sumReal += p; nReal++; }
            else {
                sumNew += p; nNew++;
                sumRep += psnr(prevTruth, want);
                if (i == cut30 * 2 - 1) atCut = p;   // the in-between frame just before the new shot
            }
            prevTruth = want;
            i++;
        }
        bool frameCountOk = i == frames30 * 2;
        bool cutOk = !run.smart || (r.cuts == 1 && !r.cutFrames.empty() && r.cutFrames[0] == cut30);
        allOk = allOk && frameCountOk && cutOk;
        std::string name = std::string(engineLabel(run.k)) + (run.smart ? "" : " (raw)");
        printf("%-34s %7d %9.2f %9.2f %9.2f %8.2f %6d %7.0f%s%s\n", name.c_str(), i, sumReal / std::max(1, nReal), sumNew / std::max(1, nNew),
               sumRep / std::max(1, nNew), atCut, r.cuts, r.frames / std::max(0.001, r.seconds),
               frameCountOk ? "" : "  << wrong frame count", cutOk ? "" : "  << cut not found where expected");
    }
    printf("\n\"real\" = original frames after re-encoding (the encoder's loss), \"new\" = generated frames,\n"
           "\"repeat\" = what simply repeating the previous frame would score, \"at cut\" = the frame just before the scene cut\n"
           "(smart mode holds the old shot there; raw mode blends the two shots).\nFiles: %s\n", dir.string().c_str());
    printf(allOk ? "CHECK PASSED\n" : "CHECK FAILED\n");
    return allOk ? 0 : 1;
}
}

// =============================================================================================

static int appMain(int argc, wchar_t** argv, int show) {
    Cli c = parseCli(argc, argv);
    g_opt = Options{};
    g_opt.log = c.log;
#ifndef FG_CONSOLE
    {
        std::wstring dir = Install::dataDir();
        MoveFileExW((dir + L"\\FrameGenEnhance.log").c_str(), (dir + L"\\FrameGenEnhance.previous.log").c_str(), MOVEFILE_REPLACE_EXISTING);
        g_opt.logFile = narrow(dir + L"\\FrameGenEnhance.log");
    }
#endif
    logf("[app] FrameGen Enhance %s", FG_VERSION);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    MFStartup(MF_VERSION);
    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS};
    InitCommonControlsEx(&icc);
    if (!Gpu::get().init()) {
        const wchar_t* msg = L"FrameGen Enhance needs a graphics card with DirectX 11 support, and a current graphics driver.";
#ifdef FG_CONSOLE
        printf("%s\n", narrow(msg).c_str());
#else
        MessageBoxW(nullptr, msg, L"FrameGen Enhance", MB_ICONERROR);
#endif
        return 1;
    }
    logf("[app] %s", Gpu::get().adapterName.c_str());
    int rc = 0;
#ifdef FG_CONSOLE
    if (c.check) rc = runCheck(c);
    else if (!c.makeTest.empty()) {
        std::string err;
        rc = makeTestClip(c.makeTest, c.w, c.h, 120, 60, err, c.audio) ? 0 : 1;
        printf(rc ? "Failed: %s\n" : "Wrote %s\n", rc ? err.c_str() : narrow(c.makeTest).c_str());
    } else if (!c.input.empty()) rc = runOne(c);
    else {
        printf("FrameGen Enhance %s — makes videos smoother with frame generation.\n\n"
               "  framegen-enhance-cli <video> [-o out.mp4] [--mult 2|3|4] [--fps 60] [--engine vfg|quality|fast|fsr]\n"
               "                       [--raw] [--hevc] [--quality 1.0] [--log]\n"
               "  framegen-enhance-cli --check [--size 1280x720] [--engine e] [--raw]   self-test against the true frames\n"
               "  framegen-enhance-cli --make-test <file.mp4>                         30 fps test clip with a scene cut\n", FG_VERSION);
        rc = 2;
    }
#else
    {
        std::vector<std::wstring> files;
        for (int i = 1; i < argc; i++) if (argv[i][0] != L'-') files.push_back(argv[i]);
        EnhanceWindow w;
        rc = w.run(GetModuleHandleW(nullptr), show, files);
    }
#endif
    MFShutdown();
    return rc;
}

#ifdef FG_CONSOLE
int wmain(int argc, wchar_t** argv) {
    g_launchedFromConsole = true;
    return appMain(argc, argv, SW_SHOWNOACTIVATE);
}
#else
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int show) {
    DWORD type = GetFileType(GetStdHandle(STD_OUTPUT_HANDLE));
    bool redirected = type == FILE_TYPE_DISK || type == FILE_TYPE_PIPE;
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        g_launchedFromConsole = true;
        if (!redirected) { FILE* f; freopen_s(&f, "CONOUT$", "w", stdout); freopen_s(&f, "CONOUT$", "w", stderr); }
    }
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int rc = appMain(argc, argv, show);
    LocalFree(argv);
    return rc;
}
#endif
