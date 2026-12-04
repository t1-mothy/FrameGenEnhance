// FrameGen Enhance: reading and writing video files with Media Foundation.
//
// VideoReader decodes a file's first video stream to NV12 GPU images (hardware decoding through
// the shared Direct3D 11 device when Windows offers it, otherwise in system memory and uploaded).
// VideoWriter encodes RGBA GPU images to an MP4 (H.264 or HEVC, the GPU's hardware encoder when
// there is one) and copies the original audio across (unchanged when the MP4 can hold it,
// otherwise re-encoded as AAC).
#pragma once
#include "../Gpu.h"
#include <mfidl.h>
#include <mfreadwrite.h>

struct VideoInfo {
    int width = 0, height = 0;          // picture size (display aperture, even)
    UINT32 fpsNum = 30, fpsDen = 1;     // nominal frame rate from the file
    double duration = 0;                // seconds (0 = unknown)
    GUID codec{};                       // MFVideoFormat_H264, _HEVC, …
    YuvInfo yuv;
    bool hdr = false;                   // PQ / HLG transfer: converted to SDR (colours may look flat)
    bool tenBit = false;
    bool interlaced = false;
    UINT32 bitrate = 0;                 // bits/s (0 = unknown)
    UINT32 rotation = 0;                // degrees (phone videos)
    bool hasAudio = false;
    double fps() const { return double(fpsNum) / fpsDen; }
    std::string describe() const;
};

class VideoReader {
public:
    bool open(const std::wstring& path, std::string& error);
    const VideoInfo& info() const { return info_; }
    /// Next decoded frame as an NV12 image (owned by a pool: hold it only while needed).
    /// `time` is the presentation time in 100 ns units. Returns false at the end of the file
    /// (error empty) or on an error.
    bool next(ImagePtr& nv12, LONGLONG& time, std::string& error);
    bool hardwareDecoding() const { return hw_; }

private:
    bool openReader(const std::wstring& path, bool hw, std::string& error);
    bool upload(IMFSample* sample, ImagePtr& out, std::string& error);
    ComPtr<IMFSourceReader> reader_;
    VideoInfo info_;
    bool hw_ = false;
    int bufW_ = 0, bufH_ = 0;   // decoded buffer size (may be padded, e.g. 1088 rows)
    ImagePool pool_;
    ComPtr<ID3D11Texture2D> stage_;
};

struct WriterConfig {
    int width = 0, height = 0;
    UINT32 fpsNum = 60, fpsDen = 1;
    bool hevc = false;
    UINT32 bitrate = 0;       // bits/s
    UINT32 rotation = 0;
    std::wstring audioFrom;   // copy the audio of this file (empty = no audio)
    LONGLONG audioOffset = 0; // 100 ns: subtracted from the audio's timestamps (the video's first timestamp)
};

class VideoWriter {
public:
    ~VideoWriter();
    bool open(const std::wstring& path, const WriterConfig& cfg, std::string& error);
    /// Encodes one RGBA8 image shown from `time` for `duration` (100 ns units).
    bool write(const GpuImage& rgba, LONGLONG time, LONGLONG duration, std::string& error);
    bool finish(std::string& error);
    void abandon();   // stop without finalising (cancelled); the caller deletes the file
    std::string encoderName, audioNote;

private:
    bool setupAudio(std::string& error);
    bool pumpAudio(LONGLONG until, std::string& error);
    ComPtr<IMFSinkWriter> writer_;
    DWORD video_ = 0, audio_ = 0;
    bool hasAudio_ = false, audioDone_ = false;
    ComPtr<IMFSourceReader> audioReader_;
    ComPtr<IMFSample> heldAudio_;   // read past the current video time, written next
    LONGLONG heldTs_ = 0;
    WriterConfig cfg_;
    ImagePtr nv12_;
    ComPtr<ID3D11Texture2D> stage_;
    std::vector<uint8_t> scratch_;
};
