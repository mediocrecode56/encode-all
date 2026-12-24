#include "encode.h"

#include "cut.h"

#include <algorithm>
#include <cmath>

#include "../core/util.h"

namespace ea {

// ---------- names, presets, json ----------

const wchar_t* vcodecName(VCodec c) {
    switch (c) {
        case VCodec::Copy: return L"copy";
        case VCodec::H264: return L"H.264";
        case VCodec::H265: return L"H.265";
        case VCodec::DNxHR_LB: return L"DNxHR LB";
        case VCodec::DNxHR_SQ: return L"DNxHR SQ";
        case VCodec::DNxHR_HQ: return L"DNxHR HQ";
        case VCodec::DNxHR_HQX: return L"DNxHR HQX";
        case VCodec::DNxHR_444: return L"DNxHR 444";
    }
    return L"";
}

const wchar_t* accelName(Accel a) {
    switch (a) {
        case Accel::Auto: return L"auto";
        case Accel::Software: return L"software";
        case Accel::NVENC: return L"NVENC";
        case Accel::QSV: return L"Quick Sync";
        case Accel::AMF: return L"AMF";
    }
    return L"";
}

bool isDnxhr(VCodec c) { return c >= VCodec::DNxHR_LB; }

const wchar_t* className(QualityClass c) {
    switch (c) {
        case QualityClass::Copy: return L"STREAM COPY - bit-for-bit, no re-encode";
        case QualityClass::Lossless: return L"LOSSLESS ENCODE - mathematically identical pixels/samples";
        case QualityClass::Lossy: return L"LOSSY ENCODE - smaller, measurably different";
    }
    return L"";
}

void applyPreset(ConvertSpec& s, Preset p) {
    if (s.audio != AudioTarget::None) {
        switch (p) {
            case Preset::Lossless: s.audio = AudioTarget::FLAC; s.flacLevel = 8; s.bitDepth = 0; s.sampleRate = 0; s.channels = 0; break;
            case Preset::MaxQuality: s.audio = AudioTarget::MP3; s.mp3Vbr = false; s.mp3Kbps = 320; break;
            case Preset::Balanced: s.audio = AudioTarget::MP3; s.mp3Vbr = true; s.mp3Quality = 0; break;
            case Preset::Compact: s.audio = AudioTarget::MP3; s.mp3Vbr = true; s.mp3Quality = 4; break;
            case Preset::Custom: break;
        }
        return;
    }
    switch (p) {
        case Preset::Lossless:  // nothing that changes a pixel or a sample; MOV keeps any audio exact (PCM)
            s.vcodec = VCodec::H264; s.rate = RateMode::Lossless; s.speed = "veryfast"; s.container = Container::MOV;
            s.acodec = ACodec::Copy; s.width = s.height = 0; s.fps = 0; s.pixFmt.clear();
            s.deinterlace = s.rotate = s.denoise = s.sharpen = s.loudness = s.channels = 0;
            break;
        case Preset::MaxQuality:
            s.vcodec = VCodec::H265; s.rate = RateMode::Quality; s.quality = 16; s.speed = "slow";
            s.acodec = ACodec::Copy; s.aacKbps = 320;
            break;
        case Preset::Balanced:
            s.vcodec = VCodec::H265; s.rate = RateMode::Quality; s.quality = 22; s.speed = "medium";
            s.acodec = ACodec::Copy; s.aacKbps = 192;
            break;
        case Preset::Compact:
            s.vcodec = VCodec::H265; s.rate = RateMode::Quality; s.quality = 28; s.speed = "medium";
            s.acodec = ACodec::AAC; s.aacKbps = 128;
            break;
        case Preset::Custom: break;
    }
}

json::Value ConvertSpec::toJson() const {
    json::Value v = json::Value::object();
    v.set("audio", (int)audio);
    v.set("container", (int)container);
    v.set("vcodec", (int)vcodec);
    v.set("accel", (int)accel);
    v.set("rate", (int)rate);
    v.set("quality", quality);
    v.set("mbps", mbps);
    v.set("maxBitrate", maxBitrate);
    v.set("speed", speed);
    v.set("width", width);
    v.set("height", height);
    v.set("framing", (int)framing);
    v.set("fps", fps);
    v.set("pixFmt", pixFmt);
    v.set("acodec", (int)acodec);
    v.set("aacKbps", aacKbps);
    v.set("pcmBits", pcmBits);
    v.set("flacLevel", flacLevel);
    v.set("mp3Vbr", mp3Vbr);
    v.set("mp3Kbps", mp3Kbps);
    v.set("mp3Quality", mp3Quality);
    v.set("bitDepth", bitDepth);
    v.set("sampleRate", sampleRate);
    v.set("channels", channels);
    v.set("keepSubs", keepSubs);
    v.set("deinterlace", deinterlace);
    v.set("rotate", rotate);
    v.set("denoise", denoise);
    v.set("sharpen", sharpen);
    v.set("loudness", loudness);
    return v;
}

bool ConvertSpec::hasVideoFilters() const { return width || height || fps > 0 || !pixFmt.empty() || deinterlace || rotate || denoise || sharpen; }

ConvertSpec ConvertSpec::fromJson(const json::Value& v) {
    ConvertSpec s;
    if (!v.isObj()) return s;
    auto clampEnum = [](double x, int max) { return std::clamp((int)x, 0, max); };
    s.audio = (AudioTarget)clampEnum(v["audio"].num(0), 3);
    s.container = (Container)clampEnum(v["container"].num(0), (int)Container::WEBM);
    s.vcodec = (VCodec)clampEnum(v["vcodec"].num(2), (int)VCodec::DNxHR_444);
    s.accel = (Accel)clampEnum(v["accel"].num(0), 4);
    s.rate = (RateMode)clampEnum(v["rate"].num(0), 2);
    s.quality = std::clamp((int)v["quality"].num(22), 0, 51);
    s.mbps = std::clamp(v["mbps"].num(8), 0.1, 2000.0);
    s.maxBitrate = v["maxBitrate"].boolean(false);
    s.speed = v["speed"].str("medium");
    s.width = std::clamp((int)v["width"].num(0), 0, 16384);
    s.height = std::clamp((int)v["height"].num(0), 0, 16384);
    // Older WxH presets explicitly stretched; keep their appearance on upgrade.
    s.framing = (Framing)clampEnum(v["framing"].num(s.width && s.height ? (int)Framing::Stretch : 0), 3);
    s.fps = std::clamp(v["fps"].num(0), 0.0, 1000.0);
    s.pixFmt = v["pixFmt"].str();
    s.acodec = (ACodec)clampEnum(v["acodec"].num(0), 2);
    s.aacKbps = std::clamp((int)v["aacKbps"].num(256), 32, 512);
    s.pcmBits = (int)v["pcmBits"].num(0);
    if (s.pcmBits != 16 && s.pcmBits != 24 && s.pcmBits != 32) s.pcmBits = 0;
    s.flacLevel = std::clamp((int)v["flacLevel"].num(8), 0, 12);
    s.mp3Vbr = v["mp3Vbr"].boolean(false);
    s.mp3Kbps = std::clamp((int)v["mp3Kbps"].num(320), 32, 320);
    s.mp3Quality = std::clamp((int)v["mp3Quality"].num(0), 0, 9);
    s.bitDepth = (int)v["bitDepth"].num(0);
    if (s.bitDepth != 16 && s.bitDepth != 24 && s.bitDepth != 32) s.bitDepth = 0;
    s.sampleRate = std::clamp((int)v["sampleRate"].num(0), 0, 384000);
    s.channels = std::clamp((int)v["channels"].num(0), 0, 2);
    s.keepSubs = v["keepSubs"].boolean(true);
    s.deinterlace = clampEnum(v["deinterlace"].num(0), 3);
    s.rotate = clampEnum(v["rotate"].num(0), 5);
    s.denoise = clampEnum(v["denoise"].num(0), 3);
    s.sharpen = clampEnum(v["sharpen"].num(0), 2);
    s.loudness = clampEnum(v["loudness"].num(0), 3);
    return s;
}

json::Value RemuxSpec::toJson() const {
    json::Value v = json::Value::object();
    v.set("container", (int)container);
    v.set("audio", (int)audio);
    v.set("pcmBits", pcmBits);
    v.set("aacKbps", aacKbps);
    v.set("channels", channels);
    v.set("chapters", chapters);
    v.set("faststart", faststart);
    json::Value a = json::Value::object();
    for (auto& kv : actions) a.set(std::to_string(kv.first), (int)kv.second);
    v.set("actions", a);
    return v;
}

RemuxSpec RemuxSpec::fromJson(const json::Value& v) {
    RemuxSpec s;
    s.container = (Container)std::clamp((int)v["container"].num(0), 0, (int)Container::WEBM);
    // 1.0.4 and earlier stored a PCM switch.
    s.audio = v.has("audio") ? (RemuxAudio)std::clamp((int)v["audio"].num(0), 0, 2) : v["audioPcm"].boolean(false) ? RemuxAudio::PCM : RemuxAudio::Original;
    s.pcmBits = (int)v["pcmBits"].num(0);
    if (s.pcmBits != 16 && s.pcmBits != 24 && s.pcmBits != 32) s.pcmBits = 0;
    s.aacKbps = std::clamp((int)v["aacKbps"].num(256), 64, 512);
    s.channels = std::clamp((int)v["channels"].num(0), 0, 2);
    s.chapters = v["chapters"].boolean(true);
    s.faststart = v["faststart"].boolean(true);
    for (auto& kv : v["actions"].o) s.actions[atoi(kv.first.c_str())] = (TrackAction)std::clamp((int)kv.second.num(0), 0, 4);
    return s;
}

// ---------- encoder capabilities ----------

bool isHwEncoder(const std::string& e) { return contains(e, "_nvenc") || contains(e, "_qsv") || contains(e, "_amf"); }

bool EncoderCaps::has(const std::string& enc) const {
    auto it = works.find(enc);
    if (it != works.end()) return it->second;
    return !isHwEncoder(enc);  // software encoders ship in every build we install
}

static const std::vector<std::string>& fallbackPix(const std::string& enc) {
    static const std::map<std::string, std::vector<std::string>> t = {
        {"libx264", {"yuv420p", "yuvj420p", "yuv422p", "yuvj422p", "yuv444p", "yuvj444p", "nv12", "nv16", "yuv420p10le", "yuv422p10le", "yuv444p10le", "gray", "gray10le"}},
        {"libx265", {"yuv420p", "yuvj420p", "yuv422p", "yuvj422p", "yuv444p", "yuvj444p", "gbrp", "yuv420p10le", "yuv422p10le", "yuv444p10le", "gbrp10le", "yuv420p12le", "yuv422p12le", "yuv444p12le", "gray", "gray10le", "gray12le"}},
        {"h264_nvenc", {"yuv420p", "nv12", "yuv444p"}},
        {"hevc_nvenc", {"yuv420p", "nv12", "p010le", "yuv444p", "p016le", "yuv444p16le"}},
        {"h264_qsv", {"nv12"}},
        {"hevc_qsv", {"nv12", "p010le"}},
        {"h264_amf", {"nv12", "yuv420p"}},
        {"hevc_amf", {"nv12", "yuv420p", "p010le"}},
        {"dnxhd", {"yuv422p", "yuv422p10le", "yuv444p10le", "gbrp10le"}},
    };
    static const std::vector<std::string> none;
    auto it = t.find(enc);
    return it == t.end() ? none : it->second;
}

bool EncoderCaps::supportsPix(const std::string& enc, const std::string& pix) const {
    // H.264 hardware encoders list 10-bit formats that only the newest GPUs accept; keep them 8-bit.
    if ((enc == "h264_nvenc" || enc == "h264_qsv" || enc == "h264_amf") && pixFmtDepth(pix) > 8) return false;
    auto it = pixFmts.find(enc);
    const auto& l = (it != pixFmts.end() && !it->second.empty()) ? it->second : fallbackPix(enc);
    if (l.empty()) return true;
    return std::find(l.begin(), l.end(), pix) != l.end();
}

json::Value EncoderCaps::toJson() const {
    json::Value v = json::Value::object();
    v.set("probed", probed);
    json::Value w = json::Value::object();
    for (auto& kv : works) w.set(kv.first, kv.second);
    v.set("works", w);
    json::Value p = json::Value::object();
    for (auto& kv : pixFmts) {
        json::Value a = json::Value::array();
        for (auto& f : kv.second) a.push(f);
        p.set(kv.first, a);
    }
    v.set("pixFmts", p);
    return v;
}

EncoderCaps EncoderCaps::fromJson(const json::Value& v) {
    EncoderCaps c;
    c.probed = v["probed"].boolean(false);
    for (auto& kv : v["works"].o) c.works[kv.first] = kv.second.boolean(false);
    for (auto& kv : v["pixFmts"].o)
        for (auto& f : kv.second.a) c.pixFmts[kv.first].push_back(f.str());
    return c;
}

std::string pickEncoder(VCodec c, Accel a, RateMode r, const EncoderCaps& caps, std::wstring* why) {
    if (c == VCodec::Copy) return "copy";
    if (isDnxhr(c)) return "dnxhd";
    bool h265 = c == VCodec::H265;
    std::string sw = h265 ? "libx265" : "libx264";
    std::string nv = h265 ? "hevc_nvenc" : "h264_nvenc";
    std::string qs = h265 ? "hevc_qsv" : "h264_qsv";
    std::string am = h265 ? "hevc_amf" : "h264_amf";
    auto note = [&](const std::wstring& t) {
        if (why) *why = t;
    };
    if (r == RateMode::Lossless) {
        // Auto stays on x264/x265 here: only they keep every source exactly (10-bit, 4:2:2, 4:4:4).
        if (a == Accel::NVENC && caps.has(nv)) return nv;
        if (a == Accel::QSV || a == Accel::AMF) note(L"lossless needs the software encoder (or NVENC); using " + widen(sw));
        return sw;
    }
    switch (a) {
        case Accel::Software: return sw;
        case Accel::NVENC: if (caps.has(nv)) return nv; note(L"NVENC not available here; using " + widen(sw)); return sw;
        case Accel::QSV: if (caps.has(qs)) return qs; note(L"Quick Sync not available here; using " + widen(sw)); return sw;
        case Accel::AMF: if (caps.has(am)) return am; note(L"AMF not available here; using " + widen(sw)); return sw;
        case Accel::Auto:
            if (caps.has(nv)) return nv;
            if (caps.has(qs)) return qs;
            if (caps.has(am)) return am;
            return sw;
    }
    return sw;
}

// Whether going from chroma `a` to `b` throws colour resolution away.
static bool dropsChroma(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty() || a == b || a == "400" || a == "410" || b == "444") return false;
    return !(b == "422" && (a == "420" || a == "411"));
}

// Nearest pixel format the encoder accepts, preferring the same bit depth, then the same chroma.
static std::string nearestPix(const std::string& enc, const std::string& want, const EncoderCaps& caps) {
    if (want.empty() || caps.supportsPix(enc, want)) return want;
    int depth = pixFmtDepth(want);
    std::string chroma = pixFmtChroma(want);
    if (chroma == "440") chroma = "444";  // full width, half height: only 4:4:4 holds it
    if (chroma == "411") chroma = "422";
    // Same data, different layout: no loss.
    static const std::map<std::string, std::string> repack = {{"yuv420p10le", "p010le"}, {"yuv420p", "nv12"}, {"nv12", "yuv420p"},
                                                              {"p010le", "yuv420p10le"}, {"yuvj420p", "yuv420p"}, {"yuvj422p", "yuv422p"},
                                                              {"yuvj444p", "yuv444p"}, {"yuv444p10le", "yuv444p16le"}};
    auto r = repack.find(want);
    if (r != repack.end() && caps.supportsPix(enc, r->second)) return r->second;
    std::vector<std::string> order;
    auto add = [&](const char* p) { order.push_back(p); };
    if (depth > 8) {
        if (chroma == "444") { add("yuv444p10le"); add("yuv444p16le"); }
        if (chroma == "422" || chroma == "444") { add("yuv422p10le"); }
        add("yuv420p10le"); add("p010le");
    }
    if (chroma == "444") add("yuv444p");
    if (chroma == "422" || chroma == "444") add("yuv422p");
    add("yuv420p"); add("nv12");
    for (auto& p : order)
        if (caps.supportsPix(enc, p)) return p;
    return "yuv420p";
}

double codecEfficiency(const std::string& c) {
    if (c == "hevc") return 0.6;
    if (c == "av1") return 0.5;
    if (c == "vp9") return 0.65;
    if (c == "h264") return 1.0;
    if (c == "mpeg4" || c == "msmpeg4v3" || c == "vc1" || c == "wmv3") return 1.4;
    if (c == "mpeg2video" || c == "mpeg1video") return 2.0;
    if (c == "prores" || c == "dnxhd" || c == "mjpeg" || c == "cfhd" || c == "dvvideo") return 6.0;
    if (c == "rawvideo" || c == "ffv1" || c == "utvideo" || c == "huffyuv") return 20.0;
    return 1.2;
}

static double dnxhrMbps1080p30(VCodec c) {
    switch (c) {
        case VCodec::DNxHR_LB: return 45;
        case VCodec::DNxHR_SQ: return 145;
        case VCodec::DNxHR_HQ: return 220;
        case VCodec::DNxHR_HQX: return 220;
        case VCodec::DNxHR_444: return 440;
        default: return 0;
    }
}

static const char* dnxhrProfile(VCodec c) {
    switch (c) {
        case VCodec::DNxHR_LB: return "dnxhr_lb";
        case VCodec::DNxHR_SQ: return "dnxhr_sq";
        case VCodec::DNxHR_HQ: return "dnxhr_hq";
        case VCodec::DNxHR_HQX: return "dnxhr_hqx";
        case VCodec::DNxHR_444: return "dnxhr_444";
        default: return "";
    }
}

static std::wstring W(const std::string& s) { return widen(s); }
static std::wstring I(int n) { return std::to_wstring(n); }

static bool floatAudio(const StreamInfo& a);

static std::string pcmCodecFor(const StreamInfo& a, int bits) {
    if (bits == 16) return "pcm_s16le";
    if (bits == 24) return "pcm_s24le";
    if (bits == 32) return "pcm_f32le";
    // Exact: integer sources keep their depth; float decoders (every lossy codec) keep float.
    if (floatAudio(a)) return "pcm_f32le";
    int d = a.bitsPerSample;
    if (d == 0) d = (a.sampleFmt == "s16" || a.sampleFmt == "s16p") ? 16 : 24;
    if (d <= 16) return "pcm_s16le";
    if (d <= 24) return "pcm_s24le";
    return "pcm_s32le";
}

static double pcmBitrate(const StreamInfo& a, const std::string& codec, int sr, int ch) {
    int bits = contains(codec, "16") ? 16 : contains(codec, "24") ? 24 : 32;
    return (double)(sr ? sr : a.sampleRate ? a.sampleRate : 48000) * (ch ? ch : a.channels ? a.channels : 2) * bits;
}

static void colorArgs(std::vector<std::wstring>& args, int o, const StreamInfo& v) {
    auto put = [&](const char* opt, const std::string& val) {
        if (val.empty() || val == "unknown" || val == "reserved") return;
        args.push_back(W(std::string("-") + opt + ":" + std::to_string(o)));
        args.push_back(W(val));
    };
    put("color_primaries", v.colorPrimaries);
    put("color_trc", v.colorTransfer);
    put("colorspace", v.colorSpace);
    put("color_range", v.colorRange);
}

static std::string nvencPreset(const std::string& s) {
    if (s == "veryslow" || s == "slower" || s == "placebo") return "p7";
    if (s == "slow") return "p6";
    if (s == "medium") return "p5";
    if (s == "fast") return "p4";
    if (s == "faster") return "p3";
    if (s == "veryfast") return "p2";
    return "p1";
}

static bool fastSpeed(const std::string& s) { return s == "fast" || s == "faster" || s == "veryfast" || s == "superfast" || s == "ultrafast"; }

std::vector<std::wstring> nvencTunedArgs(const std::wstring& idx, bool multipass) {
    std::vector<std::wstring> a;
    if (multipass) a = {L"-multipass:" + idx, L"fullres"};
    a.insert(a.end(), {L"-rc-lookahead:" + idx, L"32", L"-spatial-aq:" + idx, L"1", L"-temporal-aq:" + idx, L"1", L"-bf:" + idx, L"3", L"-b_ref_mode:" + idx, L"middle"});
    return a;
}

void downloadVideo(ConvertSpec& s, int crf, const EncoderCaps& caps) {
    const bool normal = crf >= 16;
    s.rate = RateMode::Quality;
    s.speed = normal ? "fast" : "slow";
    s.quality = normal && isHwEncoder(pickEncoder(s.vcodec, s.accel, s.rate, caps)) ? crf + 4 : crf;
}

// The first pass of a two-pass encode: the same streams and options, analysis only (nothing is written
// but the pass log), so the stream indexes of every per-stream option still match.
static std::vector<std::wstring> firstPassArgs(const std::vector<std::wstring>& args) {
    std::vector<std::wstring> r;
    for (size_t i = 0; i < args.size(); i++) {
        const std::wstring& a = args[i];
        bool hasValue = i + 1 < args.size();
        if ((a == L"-movflags" || a == L"-f") && hasValue) {
            i++;
            continue;
        }
        if (startsWith(a, L"-pass:") && hasValue) {
            r.insert(r.end(), {a, L"1"});
            i++;
            continue;
        }
        if (startsWith(a, L"-x265-params:") && hasValue) {
            r.insert(r.end(), {a, replaceAll(args[i + 1], L"pass=2", L"pass=1")});
            i++;
            continue;
        }
        r.push_back(a);
    }
    r.insert(r.end(), {L"-f", L"null"});
    return r;
}

// ---------- audio helpers ----------

static bool floatAudio(const StreamInfo& a) {
    return a.lossyAudio() || a.sampleFmt == "flt" || a.sampleFmt == "fltp" || a.sampleFmt == "dbl" || a.sampleFmt == "dblp";
}

// PCM at `bits` keeps every decoded sample (0 = exact: the source depth, float for float decoders).
static bool pcmExact(const StreamInfo& a, int bits) {
    if (bits == 0) return true;
    if (floatAudio(a)) return bits == 32;
    if (bits == 32) return a.bitsPerSample > 0 && a.bitsPerSample <= 24;  // float holds 24-bit integers exactly
    return a.bitsPerSample > 0 && bits >= a.bitsPerSample;
}

int aacKbpsFor(int quality, int channels) {
    if (channels <= 1) return std::max(64, quality / 2);
    if (channels == 2) return quality;
    return std::min(512, quality * channels / 4);
}

// Players decode AAC at 8 to 48 kHz (Media Foundation, browsers and phones refuse or mis-play 88.2 kHz and
// above), and above 48 kHz AAC only spends bits on inaudible bands: higher rates go to 48 or 44.1 kHz.
int aacSampleRate(int sr) {
    static const int ok[] = {48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000};
    for (int r : ok)
        if (r == sr) return sr;
    return sr > 0 && sr % 11025 == 0 ? 44100 : 48000;
}

// High-quality resampling (SoX resampler, 28-bit precision); FFmpeg's default -ar path is a shorter filter.
static std::string resampleTo(int rate) { return "aresample=" + std::to_string(rate) + ":resampler=soxr:precision=28"; }

static void appendFilter(std::string& chain, const std::string& f) { chain += (chain.empty() ? "" : ",") + f; }

// Rounding to 16-bit adds triangular dither (FFmpeg truncates otherwise, which distorts quiet passages).
static const char* kDither16 = "aresample=osf=s16:dither_method=triangular";
static bool needsDither16(const StreamInfo& a, int outBits) {
    if (outBits != 16) return false;
    if (floatAudio(a)) return true;
    int d = a.bitsPerSample ? a.bitsPerSample : (a.sampleFmt == "s16" || a.sampleFmt == "s16p" || a.sampleFmt == "u8" || a.sampleFmt == "u8p") ? 16 : 24;
    return d > 16;
}

static std::wstring chName(int ch) { return ch == 1 ? L"mono" : ch == 2 ? L"stereo" : I(ch) + L" channels"; }

int remixTo(int src, int want) { return want >= 1 && want <= 2 && src > 0 && want != src ? want : 0; }

const wchar_t* channelsChoiceName(int want) { return want == 1 ? L"mono" : want == 2 ? L"stereo" : L"source"; }

static std::wstring remixText(const StreamInfo& st, int to) { return channelsLabel(st.channels, st.layout) + L" to " + chName(to); }

// A channel change for one output stream: downmixes by -ac (FFmpeg's standard matrix); mono to stereo
// duplicates the channel with pan (exact samples, no level change), placed before any other filter.
static void remixArgs(Plan& p, const std::wstring& idx, int from, int to, std::string& filter) {
    if (!to) return;
    if (from == 1 && to == 2) filter = "pan=stereo|c0=c0|c1=c0" + (filter.empty() ? "" : "," + filter);
    else p.args.insert(p.args.end(), {L"-ac:" + idx, I(to)});
}

// Loudness normalisation (loudnorm resamples to 192 kHz inside; the output goes back to `rate`).
static std::string audioFilter(const ConvertSpec& s, int rate) {
    if (!s.loudness) return "";
    const char* target[] = {"", "-23", "-16", "-14"};
    std::string f = std::string("loudnorm=I=") + target[s.loudness] + ":TP=-1.5:LRA=11";
    return f + "," + resampleTo(rate > 0 ? rate : 48000);
}

static std::wstring loudnessName(int l) { return l == 1 ? L"-23 LUFS" : l == 2 ? L"-16 LUFS" : l == 3 ? L"-14 LUFS" : L""; }

static bool aacKeepsLayout(const StreamInfo& st, int downmix = 0) {
    if (downmix > 0 && downmix <= 2) return true;
    if (st.channels > 8) return false;
    if (st.layout.empty() || st.layout == "unknown") return st.channels <= 2;
    // Native AAC relabels 5.1(side) as back surround, even with an explicit PCE.
    // Other unverified arrangements stay in the source codec or PCM instead.
    for (auto layout : {"mono", "stereo", "3.0", "4.0", "5.0", "5.1", "7.1"})
        if (st.layout == layout) return true;
    return false;
}

static OutExpect audioExpect(const StreamInfo& st, const std::string& codec, int downmix = 0, int sampleRate = 0) {
    OutExpect e;
    e.type = "audio";
    e.codec = codec;
    e.channels = downmix ? downmix : st.channels;
    e.sampleRate = sampleRate ? sampleRate : st.sampleRate;
    e.layout = downmix == 1 ? "mono" : downmix == 2 ? "stereo" : st.layout == "unknown" ? "" : st.layout;
    return e;
}

static void audioMetadata(Plan& p, Container c, const StreamInfo& st, const std::wstring& idx) {
    if (!st.title.empty() && (c == Container::MOV || c == Container::MP4))
        p.args.insert(p.args.end(), {L"-metadata:s:" + idx, L"handler_name=" + W(st.title)});
    // FFmpeg copies the other dispositions from the mapped input. An explicit default flag also
    // prevents it from inventing a default audio track when the source has none.
    p.args.insert(p.args.end(), {L"-disposition:" + idx, st.isDefault ? L"+default" : L"-default"});
}

static void expectLanguage(OutExpect& e, Container c, const StreamInfo& st) {
    if (c == Container::MKV || ((c == Container::MOV || c == Container::MP4) && st.lang.size() == 3))
        e.language = st.lang;
}

// AAC for one stream: the rate and channels the encoder takes, the bitrate for those channels.
// Returns the output bitrate; `what` says what was done.
// `wantCh`: the new channel count (remixTo), 0 keeps the source's.
static double addAac(Plan& p, const StreamInfo& st, const std::wstring& idx, int quality, int wantCh, std::string filter, std::wstring& what) {
    int ch = wantCh ? wantCh : st.channels > 0 ? st.channels : 2;
    int sr = st.sampleRate > 0 ? aacSampleRate(st.sampleRate) : 0;
    int kbps = aacKbpsFor(quality, ch);
    p.args.insert(p.args.end(), {L"-c:" + idx, L"aac", L"-b:" + idx, I(kbps) + L"k"});
    remixArgs(p, idx, st.channels, wantCh, filter);
    if (sr && sr != st.sampleRate) {
        if (filter.find("aresample=") == std::string::npos) appendFilter(filter, resampleTo(sr));
        p.warnings.push_back(describeStream(st) + L": " + I(st.sampleRate) + L" Hz resampled to " + I(sr) +
                             L" Hz for AAC (players decode AAC at up to 48 kHz; a higher rate plays slow and low or not at all).");
    }
    if (!filter.empty()) p.args.insert(p.args.end(), {L"-filter:" + idx, W(filter)});
    what = L"AAC " + I(kbps) + L" kb/s" + (wantCh ? L", " + remixText(st, wantCh) : ch != st.channels ? L" " + chName(ch) : L"") +
           (sr && sr != st.sampleRate ? L" " + I(sr) + L" Hz" : L"");
    p.expect.push_back(audioExpect(st, "aac", wantCh, sr));
    return kbps * 1000.0;
}

static OutExpect copyExpect(const StreamInfo& st) {
    if (st.isAudio()) return audioExpect(st, st.codec);
    OutExpect e;
    e.type = st.type;
    if (st.type != "attachment") e.codec = st.codec;
    return e;
}

// FFmpeg carries chapters over by itself: the source's times would be wrong in a cut file.
static void dropCutChapters(Plan& p, const MediaInfo& m) {
    p.args.insert(p.args.end(), {L"-map_chapters", L"-1"});
    p.lines.push_back(I(m.chapters) + L" chapters: NOT included (the cut moves them)");
}

// ---------- convert ----------

static Plan planAudioTarget(const MediaInfo& m, const ConvertSpec& s, const std::vector<Range>* keep) {
    Plan p;
    int ai = -1;
    for (auto& st : m.streams)
        if (st.isAudio() && (ai < 0 || (st.isDefault && !m.streams[ai].isDefault))) ai = (int)(&st - m.streams.data());
    if (ai < 0) {
        p.error = L"No audio stream in this file";
        return p;
    }
    const StreamInfo& a = m.streams[ai];
    if (m.count("audio") > 1) {
        p.error = L"This target holds one audio track. To keep all tracks, use Remux (MOV or MP4) or choose a video target.";
        return p;
    }
    Container c = s.audio == AudioTarget::FLAC ? Container::FLAC : s.audio == AudioTarget::MP3 ? Container::MP3 : Container::WAV;
    p.ext = containerExt(c);
    p.args = {L"-map", L"0:" + I(a.index)};
    // Output rate and channels: the user's choice, else the source, within what the format holds.
    int sr = s.sampleRate ? s.sampleRate : a.sampleRate;
    int ch = remixTo(a.channels, s.channels) ? s.channels : a.channels;
    if (s.audio == AudioTarget::MP3) {
        if (ch > 2) {
            ch = 2;
            if (!s.channels) p.warnings.push_back(L"MP3 holds mono or stereo: the " + I(a.channels) + L" channels are downmixed to stereo.");
        }
        int ok = aacSampleRate(sr);  // MP3 stores the same rates
        if (sr && ok != sr) {
            p.warnings.push_back(L"MP3 cannot store " + I(sr) + L" Hz: resampled to " + I(ok) + L" Hz.");
            sr = ok;
        }
    } else if (s.audio == AudioTarget::FLAC && ch > 8) {
        p.error = L"FLAC holds at most 8 channels. Choose WAV to preserve them or explicitly choose a downmix.";
        return p;
    }
    bool resample = sr && a.sampleRate && sr != a.sampleRate;
    bool remix = ch && a.channels && ch != a.channels;
    // Loudness ends at the output rate; otherwise a rate change resamples here. Dither (16-bit) comes after both.
    std::string filter = audioFilter(s, sr);
    if (resample && !s.loudness) appendFilter(filter, resampleTo(sr));
    double dur = m.duration > 0 ? m.duration : a.duration;
    if (keep) {
        double kept = 0;
        for (auto& k : *keep) kept += k.second - k.first;
        p.outDuration = dur = kept;
        p.lines.push_back(L"cut: keeps " + I((int)keep->size()) + (keep->size() == 1 ? L" part, " : L" parts, ") + fmtDuration(kept) + L" of " +
                          fmtDuration(m.duration) + L", sample-exact");
    }
    double bps = 0;
    bool lossless = !remix && filter.empty();
    bool copied = false;
    std::wstring line;
    OutExpect ex;
    ex.type = "audio";
    ex.channels = ch;
    ex.sampleRate = sr;
    if (!remix && (s.audio != AudioTarget::WAV || ch > 2) && a.layout != "unknown") ex.layout = a.layout;
    if (s.audio == AudioTarget::MP3) {
        if (a.codec == "mp3" && lossless && !keep) {
            p.args.insert(p.args.end(), {L"-c:0", L"copy"});
            line = L"audio: MP3 copied bit-for-bit (already MP3)";
            copied = true;
            bps = a.bitrate;
        } else {
            p.encoder = L"libmp3lame";
            p.args.insert(p.args.end(), {L"-c:0", L"libmp3lame"});
            if (s.mp3Vbr) {
                p.args.insert(p.args.end(), {L"-q:0", I(s.mp3Quality)});
                static const int vbrKbps[] = {245, 225, 190, 175, 165, 130, 115, 100, 85, 65};
                bps = vbrKbps[std::clamp(s.mp3Quality, 0, 9)] * 1000.0;
                p.estVariable = true;
                line = L"audio: MP3 VBR V" + I(s.mp3Quality) + L" (~" + I((int)(bps / 1000)) + L" kb/s)";
            } else {
                p.args.insert(p.args.end(), {L"-b:0", I(s.mp3Kbps) + L"k"});
                bps = s.mp3Kbps * 1000.0;
                line = L"audio: MP3 CBR " + I(s.mp3Kbps) + L" kb/s";
            }
            lossless = false;
            p.warnings.push_back(L"MP3 is always lossy: no bitrate makes it bit-exact. 320 kb/s CBR is the MP3 maximum. Pick WAV or FLAC for a lossless copy.");
            if (a.lossyAudio() && a.bitrate > 0 && bps > a.bitrate * 1.6)
                p.warnings.push_back(L"The source is lossy at " + fmtBitrate(a.bitrate) + L"; a higher MP3 bitrate cannot restore what it removed.");
            p.args.insert(p.args.end(), {L"-id3v2_version", L"3"});
        }
        ex.codec = "mp3";
    } else if (s.audio == AudioTarget::FLAC) {
        p.encoder = L"flac";
        bool srcFloat = floatAudio(a);
        int depth = s.bitDepth ? s.bitDepth : (srcFloat ? 24 : (a.bitsPerSample ? a.bitsPerSample : 16));
        if (depth > 24) depth = 24;
        p.args.insert(p.args.end(), {L"-c:0", L"flac", L"-compression_level:0", I(s.flacLevel)});
        if (depth <= 16) {
            p.args.insert(p.args.end(), {L"-sample_fmt:0", L"s16"});
            if (needsDither16(a, 16)) appendFilter(filter, kDither16);
        } else {
            p.args.insert(p.args.end(), {L"-sample_fmt:0", L"s32", L"-bits_per_raw_sample:0", I(depth)});
        }
        bps = (double)(sr ? sr : 48000) * (ch ? ch : 2) * depth * 0.6;
        p.estVariable = true;
        line = L"audio: FLAC level " + I(s.flacLevel) + L", " + I(depth) + L"-bit";
        if (a.codec == "flac" && !s.bitDepth && lossless) line += L" (re-packed losslessly; Copy via Remux is identical and faster)";
        if (srcFloat) {
            lossless = false;
            p.warnings.push_back(L"The source is lossy (decoded as floating point). FLAC stores integers, so samples are rounded to " + I(depth) +
                                 L"-bit: inaudible but not bit-exact. WAV (32-bit float) keeps the decode exact.");
        } else if (a.bitsPerSample && depth < a.bitsPerSample) {
            lossless = false;
            p.warnings.push_back(L"Bit depth reduced from " + I(a.bitsPerSample) + L" to " + I(depth) + L" bits.");
        }
        ex.codec = "flac";
    } else {
        std::string codec = pcmCodecFor(a, s.bitDepth);
        if (codec == "pcm_s16le" && needsDither16(a, 16)) appendFilter(filter, kDither16);
        p.encoder = W(codec);
        p.args.insert(p.args.end(), {L"-c:0", W(codec)});
        bps = pcmBitrate(a, codec, sr, ch);
        line = L"audio: WAV " + W(codec);
        if (!pcmExact(a, s.bitDepth)) {
            lossless = false;
            p.warnings.push_back(L"Requested " + I(s.bitDepth) + L"-bit rounds the source samples; leave bit depth on 'source' for an exact decode.");
        }
        if (a.lossyAudio()) p.warnings.push_back(L"The source is lossy: WAV is an exact decode, larger than the source, with no quality gain.");
        if (bps * dur / 8 > 4.0e9) p.warnings.push_back(L"WAV is limited to 4 GiB; FFmpeg writes RF64 beyond that, which some players reject.");
        p.args.insert(p.args.end(), {L"-rf64", L"auto"});
        ex.codec = codec;
    }
    p.cls = copied ? QualityClass::Copy : lossless ? QualityClass::Lossless : QualityClass::Lossy;
    if (resample) {
        line += L", resampled to " + I(sr) + L" Hz";
        if (s.sampleRate) p.warnings.push_back(L"Resampling changes every sample (not lossless).");
    }
    if (s.loudness) line += L", loudness " + loudnessName(s.loudness);
    if (remix) {
        remixArgs(p, L"0", a.channels, ch, filter);
        line += L", " + remixText(a, ch);
        if (s.channels) p.warnings.push_back(a.channels == 1 ? L"Mono to stereo copies the one channel to both sides; the file is larger with nothing added."
                                                             : L"A downmix mixes the channels together: not lossless.");
    }
    if (keep) filter = cutAudioFilter(*keep, m.duration) + (filter.empty() ? "" : "," + filter);
    if (!filter.empty()) p.args.insert(p.args.end(), {L"-filter:0", W(filter)});
    p.lines.push_back(line);
    p.expect.push_back(ex);
    // Cover art: MP3 and FLAC hold one picture.
    for (auto& st : m.streams) {
        if (st.type == "video" && st.attachedPic) {
            if (c != Container::WAV && fitStream(c, st) == Fit::Copy) {
                p.args.insert(p.args.end(), {L"-map", L"0:" + I(st.index), L"-c:1", L"copy", L"-disposition:1", L"attached_pic"});
                p.lines.push_back(L"cover: copied");
                p.expect.push_back(copyExpect(st));
            } else {
                p.lines.push_back(L"cover: dropped (" + std::wstring(containerName(c)) + L" cannot hold this picture)");
            }
            break;
        }
    }
    p.args.insert(p.args.end(), {L"-map_metadata", L"0"});
    if (m.chapters && keep) dropCutChapters(p, m);
    p.args.insert(p.args.end(), {L"-f", W(containerMuxer(c))});
    p.estBytes = bps * dur / 8;
    p.estText = p.estBytes > 0 ? (p.estVariable ? L"~" : L"") + fmtBytes(p.estBytes) + (p.estVariable ? L" (variable bitrate estimate)" : L"") : L"unknown";
    p.ok = true;
    return p;
}

// The video filter chain, in processing order. tw/th/tfps follow the frames through it.
struct VideoChain {
    std::vector<std::string> f;
    std::vector<std::wstring> said;  // what the plan line says
    bool altered = false;            // pixels change (a lossless encode is no longer identical)
};

static double sampleAspect(const std::string& sar) {
    int n = 0, d = 0;
    return sscanf(sar.c_str(), "%d:%d", &n, &d) == 2 && n > 0 && d > 0 ? (double)n / d : 1.0;
}

static void frameVideo(VideoChain& vc, const ConvertSpec& s, double sar, bool even, int& w, int& h, Plan& p) {
    if ((!s.width && !s.height) || w <= 0 || h <= 0) return;
    const double displayW = w * sar, ar = displayW / h;
    int unit = even ? 2 : 1;
    auto dimension = [unit](double n) { return std::max(unit, (int)std::lround(std::clamp(n, 0.0, 65536.0) / unit) * unit); };
    int cw = s.width ? std::max(unit, s.width / unit * unit) : dimension(s.height * ar);
    int ch = s.height ? std::max(unit, s.height / unit * unit) : dimension(s.width / ar);
    int sw = cw, sh = ch;
    bool canvas = s.width && s.height;
    if (canvas && s.framing != Framing::Stretch) {
        double x = cw / displayW, y = (double)ch / h;
        double k = s.framing == Framing::Fill ? std::max(x, y) : s.framing == Framing::Center ? 1.0 : std::min(x, y);
        sw = dimension(displayW * k);
        sh = dimension(h * k);
    }
    // Extreme anamorphic inputs can imply a gigantic cover scale. Reject, rather than silently changing its shape.
    if (sw > 32768 || sh > 32768) {
        p.error = L"This canvas requires an oversized intermediate frame. Pick fit or a smaller resolution.";
        return;
    }
    auto pair = [](int x, int y) { return std::to_string(x) + ":" + std::to_string(y); };
    if (sw != w || sh != h) vc.f.push_back("scale=" + pair(sw, sh) + ":flags=lanczos");
    vc.f.push_back("setsar=1");
    int cropW = std::min(cw, sw), cropH = std::min(ch, sh);
    if (cropW != sw || cropH != sh) vc.f.push_back("crop=" + pair(cropW, cropH) + ":(iw-ow)/2:(ih-oh)/2:exact=1");
    if (cw != cropW || ch != cropH) vc.f.push_back("pad=" + pair(cw, ch) + ":(ow-iw)/2:(oh-ih)/2:black");
    if (sw > displayW + 1 || sh > h) p.warnings.push_back(L"Upscaling adds pixels, not detail.");
    if ((s.width && s.width != cw) || (s.height && s.height != ch)) p.warnings.push_back(L"The encoder requires even canvas dimensions; rounded down.");
    const wchar_t* modes[] = {L"fit", L"fill", L"stretch", L"centered"};
    vc.said.push_back(canvas ? modes[(int)s.framing] : L"scaled to source aspect");
    vc.altered |= sw != w || sh != h || cw != sw || ch != sh || sar != 1.0;
    w = cw;
    h = ch;
}

Plan planConvert(const MediaInfo& m, const ConvertSpec& s, const EncoderCaps& caps, const CutList* cuts) {
    if (!m.ok) {
        Plan p;
        p.error = m.error.empty() ? L"File not analysed" : m.error;
        return p;
    }
    // Exact cuts: every kept frame and sample, re-timed; the streams they touch are encoded.
    bool cutting = cuts && cuts->active();
    std::vector<Range> keep;
    if (cutting) {
        keep = cuts->keep(m.duration);
        if (keep.empty()) {
            Plan p;
            p.error = L"Every part is removed: keep at least one.";
            return p;
        }
    }
    if (s.audio != AudioTarget::None) return planAudioTarget(m, s, cutting ? &keep : nullptr);
    Plan p;
    if (cutting) p.lines.push_back(L"cut: " + describeCuts(*cuts, m.duration) + L", frame-exact");
    // An exact cut decodes only what it needs: the input opens shortly before the first kept frame (an accurate
    // seek moves every timestamp back by exactly `skip`, so the filters use the cut times minus skip) and stops
    // reading shortly after the last one. Nothing outside that span is decoded.
    std::vector<Range> fkeep = keep;
    double fdur = m.duration;
    if (cutting) {
        double skip = keep.front().first > 5 ? std::floor((keep.front().first - 2) * 1000) / 1000 : 0;
        if (skip > 0) {
            p.inputArgs.insert(p.inputArgs.end(), {L"-ss", fmtFixed(skip, 3)});
            for (auto& r : fkeep) r.first -= skip, r.second -= skip;
            fdur -= skip;
        }
        if (keep.back().second < m.duration - 1e-6 && keep.back().second + 2 < m.duration)
            p.inputArgs.insert(p.inputArgs.end(), {L"-t", fmtFixed(keep.back().second - skip + 2, 3)});
        if (!p.inputArgs.empty()) p.lines.push_back(L"decodes only " + fmtDuration(keep.front().first - skip) + L" to " + fmtDuration(std::min(m.duration, keep.back().second + 2)) + L" of the source");
    }
    auto withCut = [&](const std::string& f) { return cutting ? cutAudioFilter(fkeep, fdur) + (f.empty() ? "" : "," + f) : f; };
    Container c = s.container;
    if (isDnxhr(s.vcodec) && c != Container::MOV && c != Container::MKV) {
        c = Container::MOV;
        p.warnings.push_back(L"DNxHR goes in MOV (MP4 cannot hold it): output is .mov.");
    }
    p.ext = containerExt(c);
    std::wstring why;
    std::string enc = pickEncoder(s.vcodec, s.accel, s.rate, caps, &why);
    if (!why.empty()) p.warnings.push_back(why);
    double dur = cutting ? cuts->kept(m.duration) : m.duration;
    if (cutting) p.outDuration = dur;
    double bps = 0;  // estimated output bits per second
    bool anyLossy = false, anyEncode = false;
    int o = 0;
    bool haveVideo = false;
    if (s.vcodec == VCodec::Copy && s.hasVideoFilters())
        p.warnings.push_back(L"Video filters need an encode: they are ignored while the video is copied.");
    for (const auto& st : m.streams) {
        std::wstring idx = I(o);
        if (st.isVideo()) {
            haveVideo = true;
            if (s.vcodec == VCodec::Copy) {
                if (cutting) {
                    p.error = L"An exact cut re-encodes the video: pick a codec instead of copy, or make the cut LOSSLESS (on keyframes, every stream copied).";
                    return p;
                }
                if (fitStream(c, st) != Fit::Copy) {
                    p.error = describeStream(st) + L" cannot be copied into " + containerName(c) + L". Pick a codec instead of copy.";
                    return p;
                }
                p.args.insert(p.args.end(), {L"-map", L"0:" + I(st.index), L"-c:" + idx, L"copy"});
                if (st.codec == "hevc" && (c == Container::MP4 || c == Container::MOV)) p.args.insert(p.args.end(), {L"-tag:" + idx, L"hvc1"});
                p.lines.push_back(L"video #" + I(st.index) + L": copied bit-for-bit (" + W(st.codec) + L")");
                p.expect.push_back(copyExpect(st));
                bps += st.bitrate > 0 ? st.bitrate : m.videoBitrate();
                o++;
                continue;
            }
            anyEncode = true;
            p.encoder = W(enc);
            p.args.insert(p.args.end(), {L"-map", L"0:" + I(st.index), L"-c:" + idx, W(enc)});
            // Frames as FFmpeg decodes them: a rotation tag is applied (autorotate), so 90 degrees swaps the sides.
            int tw = st.width, th = st.height;
            double sar = sampleAspect(st.sar);
            if (std::abs(st.rotation) % 180 == 90) { std::swap(tw, th); sar = 1 / sar; }
            double tfps = st.fps;
            VideoChain vc;
            if (s.deinterlace) {
                bool inter = st.interlaced();
                const char* mode = s.deinterlace == 3 ? "send_field" : "send_frame";
                const char* which = s.deinterlace == 1 ? "interlaced" : "all";
                vc.f.push_back(std::string("bwdif=mode=") + mode + ":deint=" + which);
                vc.said.push_back(s.deinterlace == 3 ? L"deinterlaced (double rate)" : L"deinterlaced");
                vc.altered = vc.altered || s.deinterlace > 1 || inter;
                if (s.deinterlace == 3 && tfps > 0) tfps *= 2;
                if (s.deinterlace == 1 && !inter && st.fieldOrder == "progressive")
                    p.warnings.push_back(L"Deinterlace (auto) does nothing here: the source is progressive.");
            }
            if (s.denoise) {
                const char* d[] = {"", "hqdn3d=2:1.5:3:2.25", "hqdn3d=4:3:6:4.5", "hqdn3d=8:6:12:9"};
                vc.f.push_back(d[s.denoise]);
                vc.said.push_back(s.denoise == 1 ? L"denoise light" : s.denoise == 2 ? L"denoise medium" : L"denoise strong");
                vc.altered = true;
            }
            if (s.rotate) {
                const char* r[] = {"", "transpose=clock", "transpose=cclock", "hflip,vflip", "hflip", "vflip"};
                const wchar_t* n[] = {L"", L"rotated 90 cw", L"rotated 90 ccw", L"rotated 180", L"mirrored", L"flipped"};
                vc.f.push_back(r[s.rotate]);
                vc.said.push_back(n[s.rotate]);
                if (s.rotate <= 2) { std::swap(tw, th); sar = 1 / sar; }
                vc.altered = true;
            }
            // Pixel format.
            std::string wantPix = s.pixFmt.empty() ? st.pixFmt : s.pixFmt;
            // H.265 from an 8-bit 4:2:0 source encodes at 10-bit (Main 10): the same pixels in higher internal
            // precision, which needs fewer bits for the same picture and avoids banding in gradients.
            bool promoted = s.pixFmt.empty() && s.vcodec == VCodec::H265 && s.rate != RateMode::Lossless && (st.pixFmt == "yuv420p" || st.pixFmt == "nv12");
            if (promoted) wantPix = "yuv420p10le";
            if (s.vcodec == VCodec::DNxHR_HQX) wantPix = s.pixFmt.empty() || pixFmtDepth(s.pixFmt) < 10 ? "yuv422p10le" : s.pixFmt;
            else if (s.vcodec == VCodec::DNxHR_444) wantPix = "yuv444p10le";
            else if (isDnxhr(s.vcodec)) wantPix = "yuv422p";
            std::string pix = nearestPix(enc, wantPix, caps);
            if (pix.empty()) pix = "yuv420p";
            int srcDepth = st.bitDepth ? st.bitDepth : pixFmtDepth(st.pixFmt);
            int outDepth = isHwEncoder(enc) ? std::min(pixFmtDepth(pix), 10) : pixFmtDepth(pix);  // 16-bit input (yuv444p16le) is written as 10-bit
            promoted = promoted && outDepth > 8;
            if (promoted) vc.said.push_back(L"10-bit encode (smaller at the same quality, no banding)");
            std::string srcCh = pixFmtChroma(st.pixFmt), outCh = pixFmtChroma(pix);
            if (srcDepth > outDepth)
                p.warnings.push_back(L"Bit depth drops from " + I(srcDepth) + L" to " + I(outDepth) + L" bits (" + W(enc) + L" + " + W(pix) +
                                     L"). " + (isDnxhr(s.vcodec) ? L"DNxHR HQX or 444 keep 10-bit." : L"x264, x265 or NVENC H.265 keep 10-bit."));
            bool fewerColours = dropsChroma(srcCh, outCh);
            if (fewerColours) p.warnings.push_back(L"Chroma is subsampled from 4:" + W(srcCh.substr(1)) + L" to 4:" + W(outCh.substr(1)) + L".");
            bool alpha = pixFmtAlpha(st.pixFmt) && !pixFmtAlpha(pix), toYuv = pixFmtRgb(st.pixFmt) && !pixFmtRgb(pix);
            if (alpha) p.warnings.push_back(std::wstring(vcodecName(s.vcodec)) + L" has no transparency here: the source's alpha channel is left out.");
            if (toYuv && s.rate == RateMode::Lossless) p.warnings.push_back(L"RGB becomes YUV for this encoder: the conversion rounds, so the pixels are not bit-exact.");
            if (srcDepth > outDepth || fewerColours || alpha || toYuv || startsWith(st.pixFmt, "yuvj") != startsWith(pix, "yuvj")) vc.altered = true;
            // 4:2:0, 4:2:2 and DNxHR need even sides (the encoders round silently otherwise, measured): an odd
            // source loses its last column or row, said in the plan. 4:4:4 keeps odd sizes.
            bool even = outCh == "420" || outCh == "422" || isDnxhr(s.vcodec);
            frameVideo(vc, s, sar, even, tw, th, p);
            if (!p.error.empty()) return p;
            if (s.sharpen) {
                vc.f.push_back(s.sharpen == 1 ? "unsharp=5:5:0.5:5:5:0" : "unsharp=5:5:1.0:5:5:0");
                vc.said.push_back(s.sharpen == 1 ? L"sharpen light" : L"sharpen medium");
                vc.altered = true;
            }
            if (s.fps > 0 && std::fabs(s.fps - tfps) > 0.01) {
                char b[32];
                snprintf(b, sizeof b, "fps=%.6g", s.fps);
                vc.f.push_back(b);
                if (s.fps > tfps) p.warnings.push_back(L"Raising the frame rate duplicates frames; motion does not get smoother.");
                else p.warnings.push_back(L"Lowering the frame rate drops frames.");
                tfps = s.fps;
                vc.altered = true;
            }
            int ew = even ? tw & ~1 : tw, eh = even ? th & ~1 : th;
            if ((ew != tw || eh != th) && ew > 0 && eh > 0) {
                vc.f.push_back("crop=" + std::to_string(ew) + ":" + std::to_string(eh) + ":0:0");
                p.warnings.push_back(L"Odd frame size " + I(tw) + L"x" + I(th) + L": the encoder needs even sides, so the last " +
                                     (ew != tw && eh != th ? L"column and row are" : ew != tw ? L"column is" : L"row is") + L" cropped.");
                tw = ew;
                th = eh;
                vc.altered = true;
            }
            if (st.hdr() && outDepth < 10) p.warnings.push_back(L"HDR needs 10-bit: this output will look wrong. Use H.265 10-bit.");
            if (st.hdr() && s.vcodec == VCodec::H264) p.warnings.push_back(L"H.264 HDR plays on very few devices; H.265 is the HDR codec.");
            std::string filters;
            for (const auto& f : vc.f) filters += (filters.empty() ? "" : ",") + f;
            std::string encFilters = filters;  // the preview shows the frames without the cut
            if (cutting) encFilters = cutVideoFilter(fkeep, fdur, st.fps > 0 ? 0.5 / st.fps : 0.001) + (filters.empty() ? "" : "," + filters);
            if (!encFilters.empty()) p.args.insert(p.args.end(), {L"-filter:" + idx, W(encFilters)});
            if (p.preview.sourceIndex < 0) {
                double previewSar = s.width || s.height ? 1.0 : sar;
                double dw = tw * previewSar, dh = th;
                if (dw > 0 && dh > 0) {
                    double k = std::min({1.0, 960 / dw, 720 / dh});
                    p.preview = {st.index, std::max(1, (int)std::lround(dw * k)), std::max(1, (int)std::lround(dh * k)), W(filters)};
                }
            }
            if (pix != st.pixFmt || !vc.f.empty()) p.args.insert(p.args.end(), {L"-pix_fmt:" + idx, W(pix)});
            // Rate control.
            std::wstring rateText;
            double vbps = 0;
            bool twoPassHere = false;
            bool lossless = s.rate == RateMode::Lossless && !isDnxhr(s.vcodec);
            if (isDnxhr(s.vcodec)) {
                p.args.insert(p.args.end(), {L"-profile:" + idx, W(dnxhrProfile(s.vcodec))});
                vbps = dnxhrMbps1080p30(s.vcodec) * 1e6 * ((double)tw * th * (tfps > 0 ? tfps : 30)) / (1920.0 * 1080 * 29.97);
                rateText = L"fixed rate ~" + fmtBitrate(vbps);
                anyLossy = true;
                if (s.rate == RateMode::Lossless) p.warnings.push_back(L"DNxHR is an intermediate codec: visually lossless, not mathematically lossless.");
            } else if (lossless) {
                if (enc == "libx264") p.args.insert(p.args.end(), {L"-preset:" + idx, W(s.speed), L"-qp:" + idx, L"0"});
                else if (enc == "libx265") {}  // lossless goes in x265-params below
                else if (contains(enc, "nvenc")) p.args.insert(p.args.end(), {L"-preset:" + idx, L"p7", L"-tune:" + idx, L"lossless"});
                double raw = (double)tw * th * (tfps > 0 ? tfps : 30) * outDepth * (outCh == "444" ? 3 : outCh == "422" ? 2 : 1.5);
                p.estVariable = true;
                vbps = raw / 3.0;  // lossless H.264/H.265 is typically 2-4x smaller than raw
                rateText = vc.altered ? L"lossless encode of the changed frames" : L"lossless (qp 0)";
                if (vc.altered) anyLossy = true;  // the encode is exact, the frames are not the source's
                if (st.codec != "rawvideo" && codecEfficiency(st.codec) < 3 && m.videoBitrate() > 0)
                    p.warnings.push_back(L"The source is already compressed (" + W(st.codec) +
                                         L"): lossless output keeps every decoded pixel exactly but is many times larger, with no quality gain. Remux copies it bit-for-bit instead.");
            } else if (s.rate == RateMode::Bitrate) {
                vbps = s.mbps * 1e6;
                auto kb = [&](double factor) { return fmtFixed(s.mbps * 1000 * factor, 0) + L"k"; };
                // A cap uses capped VBR (not CRF), with headroom below the VBV peak.
                p.args.insert(p.args.end(), {L"-b:" + idx, kb(s.maxBitrate ? 0.75 : 1.0)});
                if (s.maxBitrate) {
                    p.args.insert(p.args.end(), {L"-maxrate:" + idx, kb(1), L"-bufsize:" + idx, kb(2)});
                    p.estCapped = true;
                }
                if (contains(enc, "nvenc")) p.args.insert(p.args.end(), {L"-rc:" + idx, L"vbr"});
                if (enc == "libx264" || enc == "libx265") p.args.insert(p.args.end(), {L"-preset:" + idx, W(s.speed)});
                else if (contains(enc, "nvenc")) {
                    p.args.insert(p.args.end(), {L"-preset:" + idx, W(nvencPreset(s.speed)), L"-tune:" + idx, L"hq"});
                    if (caps.has(enc + "+tuned")) for (auto& a : nvencTunedArgs(idx, !fastSpeed(s.speed))) p.args.push_back(a);
                }
                // A bitrate is best spent with two passes: the first measures every scene, the second
                // gives the hard ones the bits the easy ones do not need, and the size lands on target.
                if ((enc == "libx264" || enc == "libx265") && !p.twoPass) {
                    p.twoPass = true;
                    twoPassHere = true;
                    if (enc == "libx264") p.args.insert(p.args.end(), {L"-pass:" + idx, L"2", L"-passlogfile:" + idx, L"{PASSLOG}"});
                }
                rateText = (s.maxBitrate ? L"maximum " : L"average target ") + fmtBitrate(vbps) + (twoPassHere ? L", two-pass" : L"");
                anyLossy = true;
                double src = m.videoBitrate();
                if (src > 0) {
                    double outEff = codecEfficiency(s.vcodec == VCodec::H265 ? "hevc" : "h264");
                    double srcEq = src / codecEfficiency(st.codec) * outEff;
                    if (vbps > srcEq * 1.15 && codecEfficiency(st.codec) < 3)
                        p.warnings.push_back(L"Output bitrate " + fmtBitrate(vbps) + L" exceeds what the source needs (" + fmtBitrate(src) + L" " + W(st.codec) +
                                             L" is about " + fmtBitrate(srcEq) + L" in " + vcodecName(s.vcodec) + L"): bigger file, no quality benefit. Quality mode sizes it automatically.");
                }
            } else {
                int q = s.quality;
                if (enc == "libx264" || enc == "libx265") {
                    p.args.insert(p.args.end(), {L"-preset:" + idx, W(s.speed), L"-crf:" + idx, I(q)});
                    rateText = L"CRF " + I(q);
                } else if (contains(enc, "nvenc")) {
                    p.args.insert(p.args.end(), {L"-preset:" + idx, W(nvencPreset(s.speed)), L"-tune:" + idx, L"hq", L"-rc:" + idx, L"vbr", L"-cq:" + idx, I(std::clamp(q + 1, 1, 51)), L"-b:" + idx, L"0"});
                    if (caps.has(enc + "+tuned")) for (auto& a : nvencTunedArgs(idx, !fastSpeed(s.speed))) p.args.push_back(a);
                    rateText = L"CQ " + I(std::clamp(q + 1, 1, 51));
                } else if (contains(enc, "qsv")) {
                    p.args.insert(p.args.end(), {L"-preset:" + idx, W(s.speed == "ultrafast" || s.speed == "superfast" ? std::string("veryfast") : s.speed == "placebo" ? std::string("veryslow") : s.speed),
                                                 L"-global_quality:" + idx, I(std::clamp(q + 2, 1, 51))});
                    rateText = L"ICQ " + I(std::clamp(q + 2, 1, 51));
                } else if (contains(enc, "amf")) {
                    std::string qual = (s.speed == "slow" || s.speed == "slower" || s.speed == "veryslow") ? "quality" : (s.speed == "medium" ? "balanced" : "speed");
                    p.args.insert(p.args.end(), {L"-quality:" + idx, W(qual), L"-rc:" + idx, L"cqp", L"-qp_i:" + idx, I(std::clamp(q + 2, 0, 51)), L"-qp_p:" + idx,
                                                 I(std::clamp(q + 2, 0, 51)), L"-qp_b:" + idx, I(std::clamp(q + 4, 0, 51))});
                    rateText = L"QP " + I(std::clamp(q + 2, 0, 51));
                }
                double bpp = 0.14 * std::pow(2.0, (18.0 - q) / 6.0) * (s.vcodec == VCodec::H265 ? 0.55 : 1.0);
                if (outDepth > 8 && !promoted) bpp *= 1.1;
                vbps = bpp * tw * th * (tfps > 0 ? tfps : 30);
                double src = m.videoBitrate();
                if (src > 0 && codecEfficiency(st.codec) < 3) {
                    double srcEq = src / codecEfficiency(st.codec) * (s.vcodec == VCodec::H265 ? 0.6 : 1.0) * ((double)tw * th / std::max(1, st.width * st.height));
                    vbps = std::clamp(vbps, srcEq * 0.25, srcEq * 1.5);
                }
                p.estVariable = true;
                anyLossy = true;
            }
            if (enc == "libx265") {
                std::string xp = "log-level=error";
                if (lossless) xp += ":lossless=1";
                if (twoPassHere) xp += ":pass=2:stats={PASSLOG}.log";
                if (st.hdr() && outDepth >= 10) {
                    xp += ":hdr10=1:repeat-headers=1";
                    if (!st.masterDisplay.empty()) xp += ":master-display=" + st.masterDisplay;
                    if (!st.maxCll.empty()) xp += ":max-cll=" + st.maxCll;
                }
                p.args.insert(p.args.end(), {L"-x265-params:" + idx, W(xp)});
                if (lossless) p.args.insert(p.args.end(), {L"-preset:" + idx, W(s.speed)});
                if (c == Container::MP4 || c == Container::MOV) p.args.insert(p.args.end(), {L"-tag:" + idx, L"hvc1"});
            } else if (contains(enc, "hevc") && (c == Container::MP4 || c == Container::MOV)) {
                p.args.insert(p.args.end(), {L"-tag:" + idx, L"hvc1"});
            }
            if (st.hdr() && isHwEncoder(enc)) p.warnings.push_back(L"HDR with a hardware encoder: colour tags are kept; mastering-display metadata depends on the driver. Software x265 writes it explicitly.");
            colorArgs(p.args, o, st);
            if (st.interlaced() && !s.deinterlace)
                p.warnings.push_back(L"Interlaced source: fields are kept as woven frames. Pick DEINTERLACE to convert them to progressive frames.");
            std::wstring said;
            for (auto& x : vc.said) said += L", " + x;
            p.lines.push_back(L"video #" + I(st.index) + L": " + W(st.codec) + L" " + I(st.width) + L"x" + I(st.height) + L" -> " + vcodecName(s.vcodec) + L" (" + W(enc) +
                              L") " + I(tw) + L"x" + I(th) + L" " + fmtFps(tfps) + L"fps " + W(pix) + L", " + rateText + said);
            OutExpect e;
            e.type = "video";
            e.codec = isDnxhr(s.vcodec) ? "dnxhd" : s.vcodec == VCodec::H265 ? "hevc" : "h264";
            e.width = tw;
            e.height = th;
            e.depth = outDepth;
            e.chroma = outCh;
            p.expect.push_back(e);
            bps += vbps;
            o++;
        } else if (st.type == "video" && st.attachedPic) {
            if (fitStream(c, st) == Fit::Copy) {
                p.args.insert(p.args.end(), {L"-map", L"0:" + I(st.index), L"-c:" + idx, L"copy", L"-disposition:" + idx, L"attached_pic"});
                p.lines.push_back(L"cover #" + I(st.index) + L": copied");
                p.expect.push_back(copyExpect(st));
                o++;
            } else {
                p.lines.push_back(L"cover #" + I(st.index) + L": not included (" + containerName(c) + L" cannot hold " + W(st.codec) + L" covers)");
            }
        } else if (st.isAudio()) {
            p.args.insert(p.args.end(), {L"-map", L"0:" + I(st.index)});
            int ch = remixTo(st.channels, s.channels);  // 0: the source's channels
            bool fxNeeded = s.loudness || ch || cutting;
            std::wstring fx;
            if (s.loudness) fx += L", loudness " + loudnessName(s.loudness);
            Fit fit = fitStream(c, st);
            ACodec act = s.acodec;
            std::wstring reason;
            if (act == ACodec::Copy && fxNeeded) {
                // Loudness and channel changes need decoded samples: AAC in MP4, exact PCM elsewhere.
                act = c == Container::MP4 ? ACodec::AAC : ACodec::PCM;
                reason = s.loudness || ch ? L" (the audio filters need a re-encode)" : L" (an exact cut needs the decoded audio)";
            } else if (act == ACodec::Copy && fit != Fit::Copy) {
                act = c == Container::MP4 ? ACodec::AAC : ACodec::PCM;
                reason = c == Container::MP4 ? L" (MP4 cannot copy " + W(st.codec) + L"; MOV keeps an exact PCM decode)"
                                             : L" (" + std::wstring(containerName(c)) + L" cannot copy " + W(st.codec) + L"; PCM is the exact decode)";
            } else if (act == ACodec::PCM && c == Container::MP4) {
                // PCM in MP4 (ipcm) is new and rare: most players refuse it or play it at the wrong speed.
                act = ACodec::AAC;
                reason = L" (MP4 players do not play PCM reliably; MOV keeps exact PCM)";
                p.warnings.push_back(L"Audio #" + I(st.index) + L": PCM in MP4 plays wrongly in most players, so it is AAC here. Pick a MOV target for exact PCM.");
            }
            bool layoutFallback = act == ACodec::AAC && !aacKeepsLayout(st, ch);
            bool relabel = false;  // MP4: AAC stores the layout as its nearest standard one
            if (layoutFallback) {
                if (fit == Fit::Copy && !fxNeeded) {
                    act = ACodec::Copy;
                } else if (c == Container::MP4) {
                    if (st.channels > 8) {
                        p.error = describeStream(st) + L": MP4 holds it only as AAC, which takes at most 8 channels. Pick a MOV target (exact PCM) or set CHANNELS to stereo.";
                        return p;
                    }
                    layoutFallback = false;
                    relabel = true;
                    p.warnings.push_back(describeStream(st) + L": MP4 holds it only as AAC, which labels the " + W(st.layout) +
                                         L" layout as its nearest standard one (every channel kept). A MOV target keeps it exactly.");
                } else {
                    act = ACodec::PCM;
                }
                if (layoutFallback) {
                    reason = L" (AAC would not preserve this channel layout)";
                    p.warnings.push_back(describeStream(st) + reason + L"; kept without an AAC downmix.");
                }
            }
            if (act == ACodec::Copy) {
                p.args.insert(p.args.end(), {L"-c:" + idx, L"copy"});
                p.lines.push_back(L"audio #" + I(st.index) + L": copied bit-for-bit (" + W(st.codec) + L")" + reason);
                p.expect.push_back(copyExpect(st));
                bps += st.bitrate > 0 ? st.bitrate : 192000;
            } else if (act == ACodec::AAC) {
                std::wstring what;
                int sr = st.sampleRate > 0 ? aacSampleRate(st.sampleRate) : 0;
                double ab = addAac(p, st, idx, s.aacKbps, ch, withCut(audioFilter(s, sr)), what);
                if (relabel) p.expect.back().layout.clear();
                p.lines.push_back(L"audio #" + I(st.index) + L": " + W(st.codec) + L" -> " + what + fx + reason);
                anyLossy = true;
                anyEncode = true;
                if (st.lossyAudio() && st.bitrate > 0 && ab > st.bitrate * 1.3 && st.codec != "ac3" && st.codec != "dts")
                    p.warnings.push_back(L"Audio #" + I(st.index) + L": AAC " + I((int)(ab / 1000)) + L" kb/s is above the lossy source's " + fmtBitrate(st.bitrate) +
                                         L"; no quality gain." + (fit == Fit::Copy && !fxNeeded ? L" Copy keeps it bit-for-bit." : L""));
                else if (st.lossyAudio() && fit == Fit::Copy && !fxNeeded)
                    p.warnings.push_back(L"Audio #" + I(st.index) + L" is already lossy (" + W(st.codec) + L"); AAC adds generation loss. Copy keeps it bit-for-bit.");
                bps += ab;
            } else {
                int bits = layoutFallback ? 0 : s.pcmBits;
                std::string pc = pcmCodecFor(st, bits);
                std::string filter = audioFilter(s, st.sampleRate);
                bool changed = !filter.empty();
                filter = withCut(filter);
                if (pc == "pcm_s16le" && needsDither16(st, 16)) appendFilter(filter, kDither16);
                p.args.insert(p.args.end(), {L"-c:" + idx, W(pc)});
                remixArgs(p, idx, st.channels, ch, filter);
                if (!filter.empty()) p.args.insert(p.args.end(), {L"-filter:" + idx, W(filter)});
                p.lines.push_back(L"audio #" + I(st.index) + L": " + W(st.codec) + L" -> " + W(pc) + (ch ? L", " + remixText(st, ch) : L"") + fx + reason);
                anyEncode = true;
                if (!pcmExact(st, bits)) {
                    anyLossy = true;
                    p.warnings.push_back(L"Audio #" + I(st.index) + L": " + I(s.pcmBits) + L"-bit PCM rounds the samples; 'exact' keeps them identical.");
                }
                if (changed || ch) anyLossy = true;
                p.expect.push_back(audioExpect(st, pc, ch));
                bps += pcmBitrate(st, pc, 0, ch);
            }
            audioMetadata(p, c, st, idx);
            expectLanguage(p.expect.back(), c, st);
            o++;
        } else if (st.isSub()) {
            if (!s.keepSubs) {
                p.lines.push_back(L"subtitle #" + I(st.index) + L": excluded (subtitles off)");
                continue;
            }
            if (cutting) {
                p.lines.push_back(L"subtitle #" + I(st.index) + L": NOT included (an exact cut re-times only the picture and sound)");
                p.warnings.push_back(L"Subtitle #" + I(st.index) + L" is left out: a LOSSLESS cut keeps subtitles, moved with their parts.");
                continue;
            }
            Fit fit = fitStream(c, st);
            if (fit == Fit::No) {
                p.lines.push_back(L"subtitle #" + I(st.index) + L": NOT included");
                p.warnings.push_back(L"Subtitle #" + I(st.index) + L" (" + W(st.codec) + L", image-based) cannot go in " + containerName(c) + L".");
                continue;
            }
            p.args.insert(p.args.end(), {L"-map", L"0:" + I(st.index)});
            if (fit == Fit::Copy) {
                p.args.insert(p.args.end(), {L"-c:" + idx, L"copy"});
                p.lines.push_back(L"subtitle #" + I(st.index) + L": copied (" + W(st.codec) + L")");
                p.expect.push_back(copyExpect(st));
            } else {
                bool mkv = c == Container::MKV;
                p.args.insert(p.args.end(), {L"-c:" + idx, mkv ? L"srt" : L"mov_text"});
                p.lines.push_back(L"subtitle #" + I(st.index) + L": " + W(st.codec) + L" -> " + (mkv ? L"srt" : L"mov_text") + L" (text kept, styling lost)");
                OutExpect e;
                e.type = "subtitle";
                e.codec = mkv ? "subrip" : "mov_text";
                p.expect.push_back(e);
            }
            o++;
        } else if (st.type == "attachment") {
            if (attachmentsFit(c)) {
                p.args.insert(p.args.end(), {L"-map", L"0:" + I(st.index)});
                p.lines.push_back(L"attachment #" + I(st.index) + L": copied");
                p.expect.push_back(copyExpect(st));
                o++;
            } else {
                p.lines.push_back(L"attachment #" + I(st.index) + L" (" + W(st.filename) + L"): NOT included (" + containerName(c) + L" has no attachments)");
                p.warnings.push_back(L"Attachment " + W(st.filename) + L" (usually a subtitle font) is left out: only MKV holds attachments.");
            }
        } else if (st.codec == "bin_data" && m.chapters) {
            p.lines.push_back(L"data #" + I(st.index) + L": chapter text track (the chapters themselves are carried below)");
        } else {
            p.lines.push_back(W(st.type) + L" #" + I(st.index) + L" (" + W(st.codec) + L"): NOT included (data streams are not carried)");
        }
    }
    if (!haveVideo) {
        p.error = L"No video stream: pick an audio output (FLAC, MP3 or WAV).";
        return p;
    }
    p.args.insert(p.args.end(), {L"-map_metadata", L"0"});
    if (m.chapters && cutting) {
        dropCutChapters(p, m);
    } else if (m.chapters) {
        if (chaptersFit(c)) {
            p.args.insert(p.args.end(), {L"-map_chapters", L"0"});
            p.lines.push_back(I(m.chapters) + L" chapters: kept");
        } else {
            p.args.insert(p.args.end(), {L"-map_chapters", L"-1"});
            p.lines.push_back(I(m.chapters) + L" chapters: NOT included");
        }
    }
    if (c == Container::MP4 || c == Container::MOV) p.args.insert(p.args.end(), {L"-movflags", L"+faststart"});
    p.args.insert(p.args.end(), {L"-max_muxing_queue_size", L"4096", L"-f", W(containerMuxer(c))});
    if (p.twoPass) p.pass1Args = firstPassArgs(p.args);
    p.cls = !anyEncode ? QualityClass::Copy : anyLossy ? QualityClass::Lossy : QualityClass::Lossless;
    p.estBytes = bps * dur / 8 * 1.01;
    if (p.estBytes > 0) {
        if (s.rate == RateMode::Lossless && !isDnxhr(s.vcodec)) p.estText = L"~" + fmtBytes(p.estBytes) + L" (lossless: very rough, content-dependent)";
        else if (p.estCapped) p.estText = L"~" + fmtBytes(p.estBytes) + L" at the video cap; usually smaller";
        else if (p.estVariable) p.estText = L"~" + fmtBytes(p.estBytes) + L" (content-dependent)";
        else p.estText = L"~" + fmtBytes(p.estBytes);
    } else {
        p.estText = L"unknown";
    }
    p.ok = true;
    return p;
}

// ---------- remux ----------

const wchar_t* trackActionName(TrackAction a) {
    switch (a) {
        case TrackAction::Copy: return L"COPY";
        case TrackAction::ToAAC: return L"AAC";
        case TrackAction::ToPCM: return L"PCM";
        case TrackAction::ToText: return L"TEXT";
        case TrackAction::Exclude: return L"EXCLUDE";
    }
    return L"";
}

const wchar_t* pcmBitsName(int bits) {
    return bits == 16 ? L"16-bit" : bits == 24 ? L"24-bit" : bits == 32 ? L"32-bit float" : L"exact";
}

TrackAction defaultAction(Container c, const StreamInfo& s, RemuxAudio audio) {
    Fit f = fitStream(c, s);
    if (s.isAudio()) {
        // MP4 never carries PCM (players mis-play it): there the PCM mode keeps what fits and makes the rest AAC.
        if (audio == RemuxAudio::PCM && c != Container::MP4) return TrackAction::ToPCM;
        if (audio == RemuxAudio::AAC) return s.codec == "aac" && f == Fit::Copy ? TrackAction::Copy : TrackAction::ToAAC;  // AAC stays bit-for-bit
    }
    if (f == Fit::Copy) return TrackAction::Copy;
    if (f == Fit::Convert) {
        if (s.isAudio()) return c == Container::MP4 ? TrackAction::ToAAC : TrackAction::ToPCM;
        if (s.isSub()) return TrackAction::ToText;
    }
    return TrackAction::Exclude;
}

std::vector<TrackAction> allowedActions(Container c, const StreamInfo& s) {
    std::vector<TrackAction> r;
    if (fitStream(c, s) == Fit::Copy) r.push_back(TrackAction::Copy);
    if (s.isAudio()) {
        if (c != Container::MP4) r.push_back(TrackAction::ToPCM);
        r.push_back(TrackAction::ToAAC);
    }
    if (s.isSub() && s.textSub() && fitStream(c, s) != Fit::Copy) r.push_back(TrackAction::ToText);
    r.push_back(TrackAction::Exclude);
    return r;
}

TrackAction remuxTrack(const RemuxSpec& s, const StreamInfo& st, int* to) {
    Container c = s.container;
    auto allowed = allowedActions(c, st);
    auto it = s.actions.find(st.index);
    bool own = it != s.actions.end() && std::find(allowed.begin(), allowed.end(), it->second) != allowed.end();
    TrackAction a = own ? it->second : defaultAction(c, st, s.audio);
    int n = st.isAudio() && a != TrackAction::Exclude && !(own && a == TrackAction::Copy) ? remixTo(st.channels, s.channels) : 0;
    // Mixing channels needs decoded samples: the compact codec where MP4 (or the AAC mode) wants one, exact PCM in MOV.
    if (n && a == TrackAction::Copy) a = c == Container::MP4 || s.audio == RemuxAudio::AAC ? TrackAction::ToAAC : TrackAction::ToPCM;
    if (to) *to = n;
    return a;
}

Plan planRemux(const MediaInfo& m, const RemuxSpec& s) {
    Plan p;
    if (!m.ok) {
        p.error = m.error.empty() ? L"File not analysed" : m.error;
        return p;
    }
    Container c = s.container;
    p.ext = containerExt(c);
    int o = 0;
    bool anyLossy = false, anyEncode = false;
    double bps = 0;
    for (const auto& st : m.streams) {
        int to = 0;
        TrackAction a = remuxTrack(s, st, &to);
        std::wstring idx = I(o), d = describeStream(st);
        if (a == TrackAction::Exclude && st.codec == "bin_data" && m.chapters) {
            p.lines.push_back(d + L"  ->  chapter text track (chapters are carried separately)");
            continue;
        }
        if (a == TrackAction::Exclude) {
            Fit f = fitStream(c, st);
            p.lines.push_back(d + L"  ->  EXCLUDED" + (f == Fit::No ? std::wstring(L" (") + containerName(c) + L" cannot hold it)" : L" (your choice)"));
            if (f == Fit::No && st.type != "data") p.warnings.push_back(d + L" is left out: " + containerName(c) + L" cannot hold it.");
            continue;
        }
        bool layoutFallback = a == TrackAction::ToAAC && !aacKeepsLayout(st, to);
        bool relabel = false;
        if (layoutFallback && c == Container::MP4 && (fitStream(c, st) != Fit::Copy || to)) {
            // MP4 holds no PCM: AAC, labelled with the nearest standard layout.
            if (st.channels > 8) {
                p.error = d + L": MP4 holds it only as AAC, which takes at most 8 channels. Pick MOV (exact PCM) or SOUND stereo.";
                return p;
            }
            layoutFallback = false;
            relabel = true;
            p.warnings.push_back(d + L": MP4 holds it only as AAC, which labels the " + W(st.layout) + L" layout as its nearest standard one (every channel kept). MOV keeps it exactly.");
        }
        if (layoutFallback) {
            a = fitStream(c, st) == Fit::Copy && !to ? TrackAction::Copy : TrackAction::ToPCM;
            p.warnings.push_back(d + L": AAC would not preserve this channel layout; using " + trackActionName(a) + L" instead.");
        }
        p.args.insert(p.args.end(), {L"-map", L"0:" + I(st.index)});
        switch (a) {
            case TrackAction::Copy:
                if (st.type != "attachment") p.args.insert(p.args.end(), {L"-c:" + idx, L"copy"});
                if (st.isVideo() && st.codec == "hevc" && (c == Container::MP4 || c == Container::MOV)) p.args.insert(p.args.end(), {L"-tag:" + idx, L"hvc1"});
                if (st.type == "video" && st.attachedPic) p.args.insert(p.args.end(), {L"-disposition:" + idx, L"attached_pic"});
                p.lines.push_back(d + L"  ->  COPY (bit-for-bit)");
                p.expect.push_back(copyExpect(st));
                bps += st.bitrate > 0 ? st.bitrate : (st.isVideo() ? m.videoBitrate() : st.isAudio() ? 192000 : 0);
                break;
            case TrackAction::ToPCM: {
                int bits = layoutFallback ? 0 : s.pcmBits;
                std::string pc = pcmCodecFor(st, bits), filter;
                if (pc == "pcm_s16le" && needsDither16(st, 16)) appendFilter(filter, kDither16);
                p.args.insert(p.args.end(), {L"-c:" + idx, W(pc)});
                remixArgs(p, idx, st.channels, to, filter);
                if (!filter.empty()) p.args.insert(p.args.end(), {L"-filter:" + idx, W(filter)});
                bool exact = pcmExact(st, bits);
                p.lines.push_back(d + L"  ->  " + W(pc) + (to ? L", " + remixText(st, to) + L" (lossy: channels mixed)"
                                                            : exact ? L" (exact decode, lossless)" : L" (samples rounded)"));
                if (!exact) {
                    anyLossy = true;
                    p.warnings.push_back(d + L": " + I(s.pcmBits) + L"-bit PCM rounds the samples; 'exact' keeps them identical.");
                }
                if (to) anyLossy = true;
                anyEncode = true;
                p.expect.push_back(audioExpect(st, pc, to));
                bps += pcmBitrate(st, pc, 0, to);
                break;
            }
            case TrackAction::ToAAC: {
                std::wstring what;
                bps += addAac(p, st, idx, s.aacKbps, to, "", what);
                if (relabel) p.expect.back().layout.clear();
                p.lines.push_back(d + L"  ->  " + what + L" (lossy)");
                if (st.lossyAudio()) p.warnings.push_back(d + L" is already lossy: AAC adds a second generation of loss.");
                anyLossy = true;
                anyEncode = true;
                break;
            }
            case TrackAction::ToText: {
                bool mkv = c == Container::MKV;
                const wchar_t* to = mkv ? L"srt" : L"mov_text";
                p.args.insert(p.args.end(), {L"-c:" + idx, to});
                p.lines.push_back(d + L"  ->  " + to + L" (text kept, styling lost)");
                if (st.codec == "ass" || st.codec == "ssa") p.warnings.push_back(d + L": ASS styling, fonts and positions are lost in " + to + L".");
                OutExpect e;
                e.type = "subtitle";
                e.codec = mkv ? "subrip" : "mov_text";
                p.expect.push_back(e);
                break;
            }
            default: break;
        }
        if (st.isAudio()) {
            audioMetadata(p, c, st, idx);
            expectLanguage(p.expect.back(), c, st);
        }
        o++;
    }
    if (o == 0) {
        p.error = L"Every track is excluded: nothing to write.";
        return p;
    }
    p.args.insert(p.args.end(), {L"-map_metadata", L"0"});
    if (m.chapters) {
        if (s.chapters && chaptersFit(c)) {
            p.args.insert(p.args.end(), {L"-map_chapters", L"0"});
            p.lines.push_back(I(m.chapters) + L" chapters  ->  kept");
        } else {
            p.args.insert(p.args.end(), {L"-map_chapters", L"-1"});
            p.lines.push_back(I(m.chapters) + L" chapters  ->  EXCLUDED");
        }
    }
    if ((c == Container::MP4 || c == Container::MOV) && s.faststart) p.args.insert(p.args.end(), {L"-movflags", L"+faststart"});
    p.args.insert(p.args.end(), {L"-max_muxing_queue_size", L"4096", L"-f", W(containerMuxer(c))});
    p.cls = !anyEncode ? QualityClass::Copy : anyLossy ? QualityClass::Lossy : QualityClass::Lossless;
    p.estBytes = bps > 0 && m.duration > 0 ? bps * m.duration / 8 * 1.005 : (double)m.size;
    p.estText = L"~" + fmtBytes(p.estBytes);
    p.ok = true;
    return p;
}

Advice adviseConvert(const MediaInfo& m, const ConvertSpec& s) {
    Advice a;
    if (!m.ok) return a;
    const StreamInfo* v = m.video();
    const StreamInfo* au = m.audio();
    if (s.audio != AudioTarget::None) {
        if (!au) {
            a.text = L"No audio stream.";
            return a;
        }
        bool same = (s.audio == AudioTarget::MP3 && au->codec == "mp3") || (s.audio == AudioTarget::FLAC && au->codec == "flac") ||
                    (s.audio == AudioTarget::WAV && startsWith(au->codec, "pcm_"));
        if (same && !s.sampleRate && !s.channels && !s.bitDepth && !s.loudness) {
            a.mode = Advice::Copy;
            a.text = L"COPY recommended: the audio is already " + widen(au->codec) + L". Remux copies it bit-for-bit.";
        } else if (au->lossyAudio() && s.audio != AudioTarget::MP3) {
            a.text = L"Source audio is lossy (" + widen(au->codec) + L"): lossless output preserves the decode exactly but cannot add quality.";
        } else if (!au->lossyAudio() && s.audio == AudioTarget::MP3) {
            a.text = L"Source audio is lossless: FLAC keeps it exactly at roughly half the WAV size; MP3 is lossy.";
        } else {
            a.text = L"Convert.";
        }
        return a;
    }
    if (!v) {
        a.text = L"No video stream: choose an audio output.";
        return a;
    }
    bool sameCodec = (s.vcodec == VCodec::H264 && v->codec == "h264") || (s.vcodec == VCodec::H265 && v->codec == "hevc") ||
                     (isDnxhr(s.vcodec) && v->codec == "dnxhd") || s.vcodec == VCodec::Copy;
    // Remux changes no picture and no loudness (it does change channels, so those do not count).
    ConvertSpec filters = s;
    if (filters.pixFmt == v->pixFmt) filters.pixFmt.clear();
    bool noChange = !filters.hasVideoFilters() && !s.loudness;
    int fitAll = 0, total = 0;
    for (auto& st : m.streams) {
        if (st.type == "data") continue;
        total++;
        if (fitStream(s.container, st) == Fit::Copy) fitAll++;
    }
    if (sameCodec && noChange && s.rate != RateMode::Lossless) {
        a.mode = fitAll == total ? Advice::Copy : Advice::Remux;
        a.text = L"REMUX recommended: the video is already " + widen(v->codec) +
                 L". Copying keeps it bit-for-bit, is near-instant, and re-encoding can only lose quality.";
        return a;
    }
    a.mode = Advice::Convert;
    if (fitStream(s.container, *v) == Fit::Copy && noChange)
        a.text = std::wstring(L"CONVERT. (If you only need a different container, Remux copies ") + widen(v->codec) + L" bit-for-bit.)";
    else
        a.text = sameCodec ? L"CONVERT: the options above change the picture or the sound." : L"CONVERT: the target codec differs from the source.";
    return a;
}

}  // namespace ea
