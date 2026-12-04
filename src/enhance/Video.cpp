#include "Video.h"
#include <mferror.h>
#include <codecapi.h>
#include <propvarutil.h>
#include <algorithm>

static std::string codecName(const GUID& g) {
    if (g == MFVideoFormat_H264) return "H.264";
    if (g == MFVideoFormat_HEVC) return "HEVC";
    if (g == MFVideoFormat_MJPG) return "Motion JPEG";
    if (g == MFVideoFormat_MP4V) return "MPEG-4";
    if (g == MFVideoFormat_MPEG2) return "MPEG-2";
    if (g == MFVideoFormat_VP90) return "VP9";
    if (g == MFVideoFormat_AV1) return "AV1";
    if (g == MFVideoFormat_WVC1) return "VC-1";
    return "video";
}

std::string VideoInfo::describe() const {
    int s = int(duration + 0.5);
    std::string len = duration > 0 ? (s >= 3600 ? strf(" · %d:%02d:%02d", s / 3600, s / 60 % 60, s % 60) : strf(" · %d:%02d", s / 60, s % 60)) : "";
    double f = fps();
    std::string fs = std::abs(f - std::round(f)) < 0.005 ? strf("%.0f", f) : strf("%.2f", f);
    return strf("%d×%d · %s fps · %s%s%s%s", width, height, fs.c_str(), codecName(codec).c_str(), hdr ? " HDR" : "",
                interlaced ? " (interlaced)" : "", len.c_str());
}

// ---------------------------------------------------------------------------------------------
// VideoReader

bool VideoReader::open(const std::wstring& path, std::string& error) {
    bool sw = getenv("FG_ENHANCE_SW") != nullptr;
    if (!sw && openReader(path, true, error)) return true;
    if (!sw) logf("[enhance] hardware decoding not available (%s), decoding on the CPU", error.c_str());
    error.clear();
    return openReader(path, false, error);
}

bool VideoReader::openReader(const std::wstring& path, bool hw, std::string& error) {
    auto& gpu = Gpu::get();
    reader_.Reset();
    hw_ = hw;
    ComPtr<IMFAttributes> a;
    MFCreateAttributes(&a, 4);
    if (hw) {
        a->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, gpu.mfManager.Get());
        a->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    }
    a->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);   // any decoder output → NV12, deinterlacing
    HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), a.Get(), &reader_);
    if (FAILED(hr)) {
        error = hr == MF_E_UNSUPPORTED_BYTESTREAM_TYPE || hr == MF_E_INVALID_FILE_FORMAT
                    ? "Windows can't open this kind of file. Try an MP4, MOV, MKV or WMV video."
                    : "Couldn't open the video (" + hr2str(hr) + ").";
        return false;
    }
    reader_->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    reader_->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    ComPtr<IMFMediaType> nt;
    if (FAILED(reader_->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &nt))) { error = "This file has no video in it."; return false; }

    info_ = {};
    nt->GetGUID(MF_MT_SUBTYPE, &info_.codec);
    UINT32 n = 0, d = 0;
    if (SUCCEEDED(MFGetAttributeRatio(nt.Get(), MF_MT_FRAME_RATE, &n, &d)) && n && d) { info_.fpsNum = n; info_.fpsDen = d; }
    UINT32 v;
    if (SUCCEEDED(nt->GetUINT32(MF_MT_YUV_MATRIX, &v))) info_.yuv.bt709 = v != MFVideoTransferMatrix_BT601;
    if (SUCCEEDED(nt->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &v))) info_.yuv.fullRange = v == MFNominalRange_0_255;
    if (SUCCEEDED(nt->GetUINT32(MF_MT_TRANSFER_FUNCTION, &v))) info_.hdr = v == MFVideoTransFunc_2084 || v == MFVideoTransFunc_HLG;
    if (SUCCEEDED(nt->GetUINT32(MF_MT_VIDEO_ROTATION, &v))) info_.rotation = v;
    if (SUCCEEDED(nt->GetUINT32(MF_MT_AVG_BITRATE, &v))) info_.bitrate = v;
    if (SUCCEEDED(nt->GetUINT32(MF_MT_INTERLACE_MODE, &v))) info_.interlaced = v == MFVideoInterlace_FieldInterleavedUpperFirst || v == MFVideoInterlace_FieldInterleavedLowerFirst ||
                                                                             v == MFVideoInterlace_FieldSingleUpper || v == MFVideoInterlace_FieldSingleLower;   // "mixed" = progressive H.264
    UINT32 nw = 0, nh = 0;
    MFGetAttributeSize(nt.Get(), MF_MT_FRAME_SIZE, &nw, &nh);
    if (FAILED(nt->GetUINT32(MF_MT_YUV_MATRIX, &v))) info_.yuv.bt709 = nh >= 720;   // untagged: HD = BT.709
    {
        ComPtr<IMFMediaType> at;
        info_.hasAudio = SUCCEEDED(reader_->GetNativeMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &at));
    }
    PROPVARIANT pv; PropVariantInit(&pv);
    if (SUCCEEDED(reader_->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &pv)) && pv.vt == VT_UI8)
        info_.duration = double(pv.uhVal.QuadPart) / 1e7;
    PropVariantClear(&pv);

    ComPtr<IMFMediaType> t;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    hr = reader_->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, t.Get());
    if (FAILED(hr)) {
        error = "Windows has no decoder for this video's format (" + codecName(info_.codec) + ")." +
                (info_.codec == MFVideoFormat_HEVC ? " Install \"HEVC Video Extensions\" from the Microsoft Store." :
                 info_.codec == MFVideoFormat_AV1 ? " Install \"AV1 Video Extension\" from the Microsoft Store." : "");
        if (hw) error = hr2str(hr);
        return false;
    }
    ComPtr<IMFMediaType> cur;
    reader_->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur);
    UINT32 bw = 0, bh = 0;
    MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &bw, &bh);
    bufW_ = int(bw); bufH_ = int(bh);
    int w = nw ? int(nw) : bufW_, h = nh ? int(nh) : bufH_;
    MFVideoArea area{}; UINT32 sz = 0;
    if (SUCCEEDED(cur->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8*)&area, sizeof area, &sz)) ||
        SUCCEEDED(nt->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8*)&area, sizeof area, &sz)))
        if (area.Area.cx > 0 && area.Area.cy > 0) { w = area.Area.cx; h = area.Area.cy; }
    info_.width = std::min(w, bufW_) & ~1;
    info_.height = std::min(h, bufH_) & ~1;
    if (info_.width < 16 || info_.height < 16) { error = "The video's picture size couldn't be read."; return false; }
    logf("[enhance] opened %s: %s (decoder output %dx%d, %s decoding)", narrow(path).c_str(), info_.describe().c_str(), bufW_, bufH_, hw ? "hardware" : "CPU");
    return true;
}

bool VideoReader::next(ImagePtr& nv12, LONGLONG& time, std::string& error) {
    for (int empty = 0; empty < 10000; empty++) {
        DWORD flags = 0; LONGLONG ts = 0;
        ComPtr<IMFSample> s;
        HRESULT hr = reader_->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &s);
        if (FAILED(hr)) { error = "The video couldn't be decoded (" + hr2str(hr) + ")."; return false; }
        if (flags & MF_SOURCE_READERF_ERROR) { error = "The video couldn't be decoded."; return false; }
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            ComPtr<IMFMediaType> cur;
            reader_->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur);
            UINT32 bw = 0, bh = 0;
            MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &bw, &bh);
            bufW_ = int(bw); bufH_ = int(bh);
            stage_.Reset();
            if (bufW_ < info_.width || bufH_ < info_.height) { error = "The video changes its picture size partway through, which isn't supported."; return false; }
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) return false;
        if (!s) continue;   // a gap in the stream
        time = ts;
        return upload(s.Get(), nv12, error);
    }
    error = "The video stopped delivering frames.";
    return false;
}

bool VideoReader::upload(IMFSample* sample, ImagePtr& out, std::string& error) {
    auto& gpu = Gpu::get();
    const int W = info_.width, H = info_.height;
    out = pool_.acquire(W, H, DXGI_FORMAT_NV12);
    if (!out) { error = "Out of video memory."; return false; }
    ComPtr<IMFMediaBuffer> b;
    if (FAILED(sample->GetBufferByIndex(0, &b))) { error = "Empty video frame."; return false; }
    ComPtr<IMFDXGIBuffer> db;
    if (SUCCEEDED(b.As(&db))) {
        ComPtr<ID3D11Texture2D> t;
        UINT sub = 0;
        if (FAILED(db->GetResource(IID_PPV_ARGS(&t))) || FAILED(db->GetSubresourceIndex(&sub))) { error = "Couldn't read a decoded frame."; return false; }
        D3D11_BOX box{0, 0, 0, UINT(W), UINT(H), 1};
        auto l = gpu.lock();
        gpu.ctx->CopySubresourceRegion(out->tex.Get(), 0, 0, 0, 0, t.Get(), sub, &box);
        return true;
    }
    // Decoded in system memory: copy into a CPU-writable texture, then into the image.
    BYTE* p = nullptr; LONG pitch = 0;
    ComPtr<IMF2DBuffer> b2;
    DWORD len = 0;
    bool locked2d = SUCCEEDED(b.As(&b2)) && SUCCEEDED(b2->Lock2D(&p, &pitch));
    if (!locked2d) {
        if (FAILED(b->Lock(&p, nullptr, &len))) { error = "Couldn't read a decoded frame."; return false; }
        pitch = bufW_;
    }
    const BYTE* y = p; const BYTE* uv = p + size_t(pitch) * bufH_;
    {
        auto l = gpu.lock();
        if (!stage_) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DYNAMIC; td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(gpu.dev->CreateTexture2D(&td, nullptr, &stage_))) {
                td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0;
                gpu.dev->CreateTexture2D(&td, nullptr, &stage_);
            }
        }
        D3D11_TEXTURE2D_DESC sd{}; if (stage_) stage_->GetDesc(&sd);
        D3D11_MAPPED_SUBRESOURCE m{};
        HRESULT hr = stage_ ? gpu.ctx->Map(stage_.Get(), 0, sd.Usage == D3D11_USAGE_DYNAMIC ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE, 0, &m) : E_FAIL;
        if (SUCCEEDED(hr)) {
            BYTE* dy = (BYTE*)m.pData; BYTE* duv = dy + size_t(m.RowPitch) * H;
            for (int r = 0; r < H; r++) memcpy(dy + size_t(r) * m.RowPitch, y + size_t(r) * pitch, W);
            for (int r = 0; r < H / 2; r++) memcpy(duv + size_t(r) * m.RowPitch, uv + size_t(r) * pitch, W);
            gpu.ctx->Unmap(stage_.Get(), 0);
            gpu.ctx->CopyResource(out->tex.Get(), stage_.Get());
        }
        if (locked2d) b2->Unlock2D(); else b->Unlock();
        if (FAILED(hr)) { error = "Couldn't upload a frame to the graphics card (" + hr2str(hr) + ")."; return false; }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// VideoWriter

VideoWriter::~VideoWriter() { if (writer_) abandon(); }

bool VideoWriter::open(const std::wstring& path, const WriterConfig& cfg, std::string& error) {
    cfg_ = cfg;
    ComPtr<IMFAttributes> a;
    MFCreateAttributes(&a, 4);
    a->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    a->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
    HRESULT hr = MFCreateSinkWriterFromURL(path.c_str(), nullptr, a.Get(), &writer_);
    if (FAILED(hr)) { error = "Couldn't create the output file (" + hr2str(hr) + "). Is the folder writable?"; return false; }

    auto colours = [&](IMFMediaType* t) {
        t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
        t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    };
    ComPtr<IMFMediaType> o;
    MFCreateMediaType(&o);
    o->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    o->SetGUID(MF_MT_SUBTYPE, cfg.hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264);
    o->SetUINT32(MF_MT_AVG_BITRATE, cfg.bitrate);
    o->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(o.Get(), MF_MT_FRAME_SIZE, cfg.width, cfg.height);
    MFSetAttributeRatio(o.Get(), MF_MT_FRAME_RATE, cfg.fpsNum, cfg.fpsDen);
    MFSetAttributeRatio(o.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    o->SetUINT32(MF_MT_MPEG2_PROFILE, cfg.hevc ? eAVEncH265VProfile_Main_420_8 : eAVEncH264VProfile_High);
    if (cfg.rotation) o->SetUINT32(MF_MT_VIDEO_ROTATION, cfg.rotation);
    colours(o.Get());
    hr = writer_->AddStream(o.Get(), &video_);
    if (FAILED(hr)) { error = std::string("Couldn't set up the ") + (cfg.hevc ? "HEVC" : "H.264") + " encoder (" + hr2str(hr) + ")."; return false; }

    ComPtr<IMFMediaType> in;
    MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, cfg.width, cfg.height);
    MFSetAttributeRatio(in.Get(), MF_MT_FRAME_RATE, cfg.fpsNum, cfg.fpsDen);
    MFSetAttributeRatio(in.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    in->SetUINT32(MF_MT_DEFAULT_STRIDE, cfg.width);
    colours(in.Get());
    hr = writer_->SetInputMediaType(video_, in.Get(), nullptr);
    if (FAILED(hr)) {
        error = std::string("This PC has no ") + (cfg.hevc ? "HEVC" : "H.264") + " encoder for " + strf("%dx%d at %.2f fps", cfg.width, cfg.height, double(cfg.fpsNum) / cfg.fpsDen) +
                (cfg.hevc ? ". Try H.264 instead." : ".") + " (" + hr2str(hr) + ")";
        return false;
    }
    if (!cfg.audioFrom.empty() && !setupAudio(error)) return false;
    hr = writer_->BeginWriting();
    if (FAILED(hr)) { error = "Couldn't start writing the output file (" + hr2str(hr) + ")."; return false; }

    ComPtr<IMFSinkWriterEx> ex;
    if (SUCCEEDED(writer_.As(&ex))) {
        GUID cat; ComPtr<IMFTransform> t;
        for (DWORD i = 0; SUCCEEDED(ex->GetTransformForStream(video_, i, &cat, &t)); i++, t.Reset()) {
            if (cat != MFT_CATEGORY_VIDEO_ENCODER) continue;
            ComPtr<IMFAttributes> ta;
            if (SUCCEEDED(t->GetAttributes(&ta))) {
                wchar_t name[256] = {};
                if (SUCCEEDED(ta->GetString(MFT_FRIENDLY_NAME_Attribute, name, 256, nullptr))) encoderName = narrow(name);
                UINT32 urlLen = 0;
                bool hwEnc = SUCCEEDED(ta->GetStringLength(MFT_ENUM_HARDWARE_URL_Attribute, &urlLen));
                if (encoderName.empty()) encoderName = hwEnc ? "hardware encoder" : "software encoder";
            }
        }
    }
    logf("[enhance] writing %dx%d at %u/%u fps, %s %.1f Mbit/s, encoder: %s; %s", cfg.width, cfg.height, cfg.fpsNum, cfg.fpsDen, cfg.hevc ? "HEVC" : "H.264",
         cfg.bitrate / 1e6, encoderName.empty() ? "?" : encoderName.c_str(), audioNote.c_str());
    return true;
}

bool VideoWriter::setupAudio(std::string& error) {
    HRESULT hr = MFCreateSourceReaderFromURL(cfg_.audioFrom.c_str(), nullptr, &audioReader_);
    ComPtr<IMFMediaType> nt;
    if (FAILED(hr) || FAILED(audioReader_->GetNativeMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &nt))) { audioNote = "no audio"; audioReader_.Reset(); return true; }
    audioReader_->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    audioReader_->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);
    GUID sub{}; nt->GetGUID(MF_MT_SUBTYPE, &sub);
    // AAC goes into the MP4 unchanged (no quality loss).
    if (sub == MFAudioFormat_AAC && !getenv("FG_ENHANCE_REENCODE_AUDIO")) {
        hr = writer_->AddStream(nt.Get(), &audio_);
        if (SUCCEEDED(hr)) {
            audioReader_->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, nt.Get());
            hr = writer_->SetInputMediaType(audio_, nt.Get(), nullptr);
            if (FAILED(hr)) { error = "Couldn't copy the audio (" + hr2str(hr) + ")."; return false; }
            hasAudio_ = true;
            audioNote = "audio copied unchanged";
            return true;
        }
    }
    // Anything else: decode to 16-bit PCM and encode AAC.
    ComPtr<IMFMediaType> pcm;
    MFCreateMediaType(&pcm);
    pcm->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    pcm->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    pcm->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    // AAC takes 44.1 / 48 kHz with 1, 2 or 6 channels: ask Windows' resampler for that when the
    // original is something else (22.05 kHz, 4 channels, …).
    UINT32 nrate = MFGetAttributeUINT32(nt.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0), nch = MFGetAttributeUINT32(nt.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0);
    if ((nrate != 44100 && nrate != 48000) || (nch != 1 && nch != 2 && nch != 6)) {
        ComPtr<IMFMediaType> rs;
        MFCreateMediaType(&rs);
        UINT32 ch = nch == 1 ? 1 : nch >= 6 ? 6 : 2;
        rs->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        rs->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        rs->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        rs->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
        rs->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch);
        rs->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, ch * 2);
        rs->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 48000 * ch * 2);
        if (SUCCEEDED(audioReader_->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, rs.Get()))) pcm = rs;
    }
    if (pcm->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &nrate) == S_OK) {}   // already set (resampled)
    else if (FAILED(audioReader_->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, pcm.Get()))) {
        audioNote = "audio left out (Windows can't decode its format)"; audioReader_.Reset(); return true;
    }
    ComPtr<IMFMediaType> cur;
    audioReader_->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, &cur);
    UINT32 rate = MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0), ch = MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0);
    if ((rate != 44100 && rate != 48000) || (ch != 1 && ch != 2 && ch != 6)) {
        audioNote = strf("audio left out (%u Hz, %u channels can't be stored as AAC)", rate, ch); audioReader_.Reset(); return true;
    }
    ComPtr<IMFMediaType> aac;
    MFCreateMediaType(&aac);
    aac->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    aac->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    aac->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    aac->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    aac->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch);
    aac->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000);   // 192 kbit/s
    hr = writer_->AddStream(aac.Get(), &audio_);
    if (SUCCEEDED(hr)) hr = writer_->SetInputMediaType(audio_, cur.Get(), nullptr);
    if (FAILED(hr)) { error = "Couldn't set up the audio encoder (" + hr2str(hr) + ")."; return false; }
    hasAudio_ = true;
    audioNote = "audio re-encoded as AAC";
    return true;
}

bool VideoWriter::pumpAudio(LONGLONG until, std::string& error) {
    while (hasAudio_ && !audioDone_) {
        DWORD flags = 0; LONGLONG ts = 0;
        ComPtr<IMFSample> s;
        // Peek: the reader has no peek, so read and hold one sample beyond `until`.
        auto& held = heldAudio_;
        auto& heldTs = heldTs_;
        if (held) { s = held; ts = heldTs; held.Reset(); }
        else {
            HRESULT hr = audioReader_->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, &ts, &s);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR)) { logf("[enhance] audio read failed: %s", hr2str(hr).c_str()); audioDone_ = true; break; }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { audioDone_ = true; break; }
            if (!s) continue;
            ts -= cfg_.audioOffset;
            if (ts < 0) continue;   // audio from before the first video frame
            s->SetSampleTime(ts);
        }
        if (ts > until) { held = s; heldTs = ts; break; }
        HRESULT hr = writer_->WriteSample(audio_, s.Get());
        if (FAILED(hr)) { error = "Couldn't write the audio (" + hr2str(hr) + ")."; return false; }
    }
    return true;
}

bool VideoWriter::write(const GpuImage& rgba, LONGLONG time, LONGLONG duration, std::string& error) {
    auto& gpu = Gpu::get();
    const int W = cfg_.width, H = cfg_.height;
    if (!nv12_) nv12_ = gpu.makeImage(W, H, DXGI_FORMAT_NV12);
    if (!stage_) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        gpu.dev->CreateTexture2D(&td, nullptr, &stage_);
    }
    if (!nv12_ || !stage_) { error = "Out of video memory."; return false; }
    {
        auto l = gpu.lock();
        gpu.rgbaToNv12(rgba, *nv12_);
        gpu.ctx->CopyResource(stage_.Get(), nv12_->tex.Get());
    }
    gpu.waitIdle();   // never wait for the GPU while holding its lock
    ComPtr<IMFMediaBuffer> buf;
    DWORD size = DWORD(W) * H * 3 / 2;
    if (FAILED(MFCreateMemoryBuffer(size, &buf))) { error = "Out of memory."; return false; }
    BYTE* dst = nullptr;
    buf->Lock(&dst, nullptr, nullptr);
    HRESULT hr;
    {
        auto l = gpu.lock();
        D3D11_MAPPED_SUBRESOURCE m{};
        hr = gpu.ctx->Map(stage_.Get(), 0, D3D11_MAP_READ, 0, &m);
        if (SUCCEEDED(hr)) {
            const BYTE* sy = (const BYTE*)m.pData; const BYTE* suv = sy + size_t(m.RowPitch) * H;
            for (int r = 0; r < H; r++) memcpy(dst + size_t(r) * W, sy + size_t(r) * m.RowPitch, W);
            for (int r = 0; r < H / 2; r++) memcpy(dst + size_t(W) * H + size_t(r) * W, suv + size_t(r) * m.RowPitch, W);
            gpu.ctx->Unmap(stage_.Get(), 0);
        }
    }
    buf->Unlock();
    if (FAILED(hr)) { error = "Couldn't read a frame back from the graphics card (" + hr2str(hr) + ")."; return false; }
    buf->SetCurrentLength(size);
    ComPtr<IMFSample> s;
    MFCreateSample(&s);
    s->AddBuffer(buf.Get());
    s->SetSampleTime(time);
    s->SetSampleDuration(duration);
    hr = writer_->WriteSample(video_, s.Get());
    if (FAILED(hr)) { error = "Couldn't encode the video (" + hr2str(hr) + ")."; return false; }
    return pumpAudio(time + duration, error);
}

bool VideoWriter::finish(std::string& error) {
    if (!writer_) return false;
    if (!pumpAudio(LLONG_MAX, error)) return false;
    HRESULT hr = writer_->Finalize();
    writer_.Reset();
    audioReader_.Reset();
    if (FAILED(hr)) { error = "Couldn't finish the output file (" + hr2str(hr) + ")."; return false; }
    return true;
}

void VideoWriter::abandon() {
    if (writer_) writer_->Finalize();
    writer_.Reset();
    audioReader_.Reset();
}
