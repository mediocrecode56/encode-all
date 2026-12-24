// Turns a probed file plus user settings into an FFmpeg plan: arguments, a plain explanation,
// the quality class (copy / lossless / lossy), warnings and a size estimate.
#pragma once
#include <map>
#include <string>
#include <vector>

#include "../core/json.h"
#include "compat.h"
#include "probe.h"

namespace ea {

enum class VCodec { Copy, H264, H265, DNxHR_LB, DNxHR_SQ, DNxHR_HQ, DNxHR_HQX, DNxHR_444 };
enum class Accel { Auto, Software, NVENC, QSV, AMF };
enum class RateMode { Quality, Bitrate, Lossless };  // persisted values
enum class Framing { Fit, Fill, Stretch, Center };
enum class ACodec { Copy, AAC, PCM };
enum class AudioTarget { None, FLAC, MP3, WAV };  // None = video conversion
enum class Preset { Lossless, MaxQuality, Balanced, Compact, Custom };

struct ConvertSpec {
    AudioTarget audio = AudioTarget::None;
    Container container = Container::MP4;
    VCodec vcodec = VCodec::H265;
    Accel accel = Accel::Auto;
    RateMode rate = RateMode::Quality;
    int quality = 22;     // CRF scale (x264/x265); hardware CQ/QP is mapped from it
    double mbps = 8;      // bitrate mode, video only
    bool maxBitrate = false;  // cap instead of an average target
    std::string speed = "medium";  // x264/x265 preset; hardware presets are mapped
    int width = 0, height = 0;     // 0 = source; one side 0 keeps the aspect ratio
    Framing framing = Framing::Fit;  // used with an explicit WxH canvas
    double fps = 0;                // 0 = source
    std::string pixFmt;            // empty = source (or nearest the encoder takes)
    ACodec acodec = ACodec::Copy;
    int aacKbps = 256;
    int pcmBits = 0;  // 0 = exact (source depth for lossless, 32-bit float for lossy sources), 16, 24
    // audio targets
    int flacLevel = 8;
    bool mp3Vbr = false;
    int mp3Kbps = 320;
    int mp3Quality = 0;  // VBR V0..V9
    int bitDepth = 0;    // 0 = source (FLAC/WAV)
    int sampleRate = 0;  // 0 = source
    int channels = 0;    // 0 = source (copied), 1 mono, 2 stereo (every audio track; see remixTo)
    bool keepSubs = true;
    // filters (0 = off); video ones apply only when the video is encoded
    int deinterlace = 0;  // 1 auto (interlaced frames only), 2 every frame, 3 every field (double rate)
    int rotate = 0;       // 1 90 clockwise, 2 90 counter-clockwise, 3 180, 4 mirror, 5 flip
    int denoise = 0;      // 1 light, 2 medium, 3 strong (hqdn3d)
    int sharpen = 0;      // 1 light, 2 medium (unsharp)
    int loudness = 0;     // 1 -23 LUFS (EBU R128), 2 -16 LUFS, 3 -14 LUFS (loudnorm); audio is re-encoded

    bool hasVideoFilters() const;
    json::Value toJson() const;
    static ConvertSpec fromJson(const json::Value& v);
};

void applyPreset(ConvertSpec& s, Preset p);
const wchar_t* vcodecName(VCodec c);
const wchar_t* accelName(Accel a);
bool isDnxhr(VCodec c);
bool isHwEncoder(const std::string& encoder);  // NVENC, Quick Sync or AMF

struct EncoderCaps {
    bool probed = false;
    std::map<std::string, bool> works;                       // "h264_nvenc" -> true
    std::map<std::string, std::vector<std::string>> pixFmts;  // encoder -> supported pix_fmts
    bool has(const std::string& enc) const;
    bool supportsPix(const std::string& enc, const std::string& pix) const;
    json::Value toJson() const;
    static EncoderCaps fromJson(const json::Value& v);
};

enum class QualityClass { Copy, Lossless, Lossy };

// What one output stream must be after the job (checked with FFprobe before the file gets its name).
struct OutExpect {
    std::string type, codec;  // empty codec: not checked (attachments)
    int width = 0, height = 0;  // 0: not checked
    int depth = 0;              // video bit depth, 0: not checked
    std::string chroma;         // "420", "422", "444", empty: not checked
    int channels = 0, sampleRate = 0;
    std::string layout, language;
};

// A lossless cut (cut.h): the runner extracts every stream's kept parts, then joins them with Plan::args.
struct CutTrack {
    enum Mode { Video, Packets, Pcm, Subtitle } mode = Packets;
    int index = -1;     // source stream
    std::string codec;  // PCM tracks are decoded and written again in their own codec (identical samples)
};
struct CutJob {
    std::vector<std::pair<double, double>> keep;  // [start, end) from the file's start; the last may end at the duration
    std::vector<CutTrack> tracks;                  // in join input order (the source is the input after them)
    bool active() const { return !tracks.empty(); }
};

struct VideoPreview {
    int sourceIndex = -1, width = 0, height = 0;
    std::wstring filters;  // identical to the first encoded video stream's filter chain
};

struct Plan {
    bool ok = false;
    std::wstring error;
    std::vector<std::wstring> inputArgs;  // before "-i input" (an exact cut opens the input near its first kept frame)
    std::vector<std::wstring> args;       // after "-i input", before the output path
    std::wstring ext;                // ".mp4"
    QualityClass cls = QualityClass::Copy;
    std::wstring encoder;            // libx265, h264_nvenc, ... (empty for copy)
    std::vector<std::wstring> lines;     // what happens to each stream
    std::vector<std::wstring> warnings;  // anything the user should know before starting
    double estBytes = 0;
    bool estVariable = false, estCapped = false;
    VideoPreview preview;
    std::wstring estText;
    std::vector<OutExpect> expect;         // every output stream, in order (checked after the job)
    // Two-pass (x264/x265 at a target bitrate): pass1Args run first to the null muxer. "{PASSLOG}" in
    // either list is the pass log's name, relative to the folder FFmpeg runs in.
    bool twoPass = false;
    std::vector<std::wstring> pass1Args;
    double outDuration = 0;  // the output's length when it differs from the source's (cuts)
    CutJob cut;              // set for a lossless cut

    void add(std::initializer_list<std::wstring> a) { args.insert(args.end(), a); }
    Plan& fail(const std::wstring& why) {
        error = why;
        return *this;
    }
};

const wchar_t* className(QualityClass c);  // "STREAM COPY (bit-for-bit)", ...

// Auto takes the fastest encoder that works here: NVENC, then Quick Sync, then AMF, then x264/x265.
std::string pickEncoder(VCodec c, Accel a, RateMode r, const EncoderCaps& caps, std::wstring* why = nullptr);
int pcmBitsOr0(int bits);               // a stored depth: 16, 24 or 32, anything else is 0 (exact)
const wchar_t* pcmBitsName(int bits);  // exact, 16-bit, 24-bit, 32-bit float
// AAC quality is named by its stereo bitrate; mono gets half, surround a quarter per channel (max 512k).
int aacKbpsFor(int quality, int channels);
int aacSampleRate(int sourceRate);  // the source rate when AAC (and MP3) takes it, else 48000 or 44100
// The channel count a track changes to for the CHANNELS choice (0 source, 1 mono, 2 stereo), or 0 when it
// stays as it is. Downmixes use FFmpeg's standard matrix; mono to stereo duplicates the channel.
int remixTo(int sourceChannels, int want);
const wchar_t* channelsChoiceName(int want);  // "source", "mono", "stereo"
struct CutList;
// `cuts` (EXACT mode, see cut.h): the removed parts are dropped frame-exactly; the audio is encoded.
Plan planConvert(const MediaInfo& m, const ConvertSpec& s, const EncoderCaps& caps, const CutList* cuts = nullptr);
// The speed and quality of an MP4/MOV download, once its codec and encoder are set: CRF 12 extreme, 14 high,
// 16 normal. Normal is the everyday choice, so it takes the fast preset; on a graphics encoder it also takes
// the level that matches x264/x265 at CRF 16 (measured with VMAF), at about half the size of asking for 16.
void downloadVideo(ConvertSpec& s, int crf, const EncoderCaps& caps);
// NVENC's efficiency options for one output stream (`idx`): 32-frame lookahead, spatial and temporal adaptive
// quantisation, three B-frames used as references and, with `multipass`, a full-resolution analysis pass (it
// halves the speed; left out of the fast presets). Only where the encoder probe accepted them (EncoderCaps
// "<encoder>+tuned").
std::vector<std::wstring> nvencTunedArgs(const std::wstring& idx, bool multipass = true);
// Bump when detectEncoders tests something new: a cached probe from an older build is redone.
constexpr const char* kCapsVersion = "caps2";

enum class TrackAction { Copy, ToAAC, ToPCM, ToText, Exclude };
const wchar_t* trackActionName(TrackAction a);

enum class RemuxAudio { Original, PCM, AAC };

struct RemuxSpec {
    Container container = Container::MP4;
    std::map<int, TrackAction> actions;  // by source stream index; missing = default
    // Original keeps the audio (PCM only where the container needs it); PCM decodes every track;
    // AAC encodes every track that is not AAC already (lossy, labelled).
    RemuxAudio audio = RemuxAudio::Original;
    int pcmBits = 0;        // 0 = exact (source depth, 32-bit float for lossy sources), 16, 24, 32 (float)
    int aacKbps = 256;      // AAC quality (stereo bitrate, see aacKbpsFor)
    int channels = 0;       // 0 source, 1 mono, 2 stereo: every audio track not explicitly set to COPY
    bool chapters = true;
    bool faststart = true;
    json::Value toJson() const;
    static RemuxSpec fromJson(const json::Value& v);
};

TrackAction defaultAction(Container c, const StreamInfo& s, RemuxAudio audio = RemuxAudio::Original);
std::vector<TrackAction> allowedActions(Container c, const StreamInfo& s);
// What Remux does with one track: its own choice when allowed, else the mode's default. A channel
// change turns a default copy into AAC (MP4, or the AAC mode) or exact PCM (MOV); an explicit COPY
// stays bit-for-bit. `to` receives the new channel count (0 = unchanged).
TrackAction remuxTrack(const RemuxSpec& s, const StreamInfo& st, int* to = nullptr);
Plan planRemux(const MediaInfo& m, const RemuxSpec& s);

// Copy / Remux / Convert advice for a file and the target the user picked.
struct Advice {
    enum Mode { Copy, Remux, Convert } mode = Convert;
    std::wstring text;
};
Advice adviseConvert(const MediaInfo& m, const ConvertSpec& s);

// Codec efficiency relative to H.264 (lower = fewer bits for the same quality).
double codecEfficiency(const std::string& codec);

}  // namespace ea
