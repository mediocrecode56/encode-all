#include "probe.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

#include "../core/json.h"
#include "../core/process.h"
#include "../core/util.h"

namespace ea {

bool StreamInfo::lossyAudio() const {
    static const char* lossless[] = {"flac", "alac", "truehd", "mlp", "wavpack", "tta", "ape", "shorten", "s302m"};
    if (startsWith(codec, "pcm_")) return false;
    for (auto c : lossless)
        if (codec == c) return false;
    if (codec == "dts" && (profile == "DTS-HD MA" || profile == "DTS-HD MA + DTS:X" || contains(profile, "MA"))) return false;
    return true;
}

bool StreamInfo::textSub() const {
    static const char* text[] = {"subrip", "srt", "ass", "ssa", "webvtt", "mov_text", "text", "microdvd", "subviewer", "jacosub", "sami", "realtext", "stl", "ttml", "mpl2", "pjs", "vplayer"};
    for (auto c : text)
        if (codec == c) return true;
    return false;
}

static bool startsAny(const std::string& s, std::initializer_list<const char*> prefixes) {
    for (auto p : prefixes)
        if (startsWith(s, p)) return true;
    return false;
}

int pixFmtDepth(const std::string& name) {
    if (name.empty()) return 0;
    std::string p = name;
    if (p.size() > 2 && (p.compare(p.size() - 2, 2, "le") == 0 || p.compare(p.size() - 2, 2, "be") == 0)) p.resize(p.size() - 2);
    // Packed formats whose number counts the whole pixel, or that carry none.
    if (startsAny(p, {"rgb48", "bgr48", "rgba64", "bgra64", "ayuv64", "xv48"})) return 16;
    if (startsAny(p, {"xv36", "xyz12"})) return 12;
    if (startsAny(p, {"nv20", "v210", "xv30", "v30x", "x2rgb10", "x2bgr10"})) return 10;
    if (startsAny(p, {"nv", "rgb", "bgr"}) && !contains(p, "f")) return 8;
    // Semi-planar and packed families end in two depth digits: p010, p216, y212.
    if (p.size() == 4 && (p[0] == 'p' || p[0] == 'y') && isdigit((unsigned char)p[1])) return atoi(p.c_str() + 2);
    // The rest end in the depth after "p", "gray", "ya" or "f": yuv422p10, gbrap12, gray16, gbrpf32.
    size_t digits = p.find_last_not_of("0123456789");
    if (digits == std::string::npos || digits + 1 == p.size()) return 8;
    if (p[digits] != 'p' && p[digits] != 'f' && p[digits] != 'y' && p[digits] != 'a') return 8;  // "yuyv422", "pal8"
    int d = atoi(p.c_str() + digits + 1);
    return d >= 8 && d <= 32 ? d : 8;
}

bool pixFmtRgb(const std::string& p) { return startsAny(p, {"gbr", "rgb", "bgr", "argb", "abgr", "0rgb", "0bgr", "x2rgb", "x2bgr", "pal8"}); }

bool pixFmtAlpha(const std::string& p) { return startsAny(p, {"yuva", "gbrap", "rgba", "bgra", "argb", "abgr", "ayuv", "vuya", "ya8", "ya16", "yaf"}); }

std::string pixFmtChroma(const std::string& p) {
    if (pixFmtRgb(p)) return "444";
    if (startsAny(p, {"gray", "mono", "ya8", "ya16", "yaf"})) return "400";
    if (startsAny(p, {"nv12", "nv21", "p01"})) return "420";
    if (startsAny(p, {"nv16", "nv20", "p21", "y21", "v210", "uyvy422", "yuyv422", "yvyu422"})) return "422";
    if (startsAny(p, {"nv24", "nv42", "p41", "ayuv", "vuya", "vuyx", "xv3", "xv4", "v30x"})) return "444";
    if (startsWith(p, "yuv")) {  // yuv420p, yuvj422p, yuva444p10le
        size_t d = p.find_first_of("0123456789");
        if (d != std::string::npos) return p.substr(d, 3);
    }
    return "";
}

std::wstring codecLabel(const std::string& c) {
    static const std::pair<const char*, const wchar_t*> t[] = {
        {"h264", L"H.264"}, {"hevc", L"H.265"}, {"av1", L"AV1"}, {"vp9", L"VP9"}, {"vp8", L"VP8"}, {"mpeg2video", L"MPEG-2"}, {"mpeg1video", L"MPEG-1"},
        {"mpeg4", L"MPEG-4"}, {"prores", L"ProRes"}, {"dnxhd", L"DNxHD/HR"}, {"mjpeg", L"MJPEG"}, {"png", L"PNG"}, {"ffv1", L"FFV1"}, {"rawvideo", L"raw"},
        {"vc1", L"VC-1"}, {"aac", L"AAC"}, {"opus", L"Opus"}, {"mp3", L"MP3"}, {"mp2", L"MP2"}, {"flac", L"FLAC"}, {"alac", L"ALAC"}, {"ac3", L"AC-3"},
        {"eac3", L"E-AC-3"}, {"dts", L"DTS"}, {"truehd", L"TrueHD"}, {"vorbis", L"Vorbis"}, {"subrip", L"SRT"}, {"mov_text", L"mov_text"},
        {"ass", L"ASS"}, {"webvtt", L"WebVTT"}, {"hdmv_pgs_subtitle", L"PGS"}, {"dvd_subtitle", L"VobSub"}};
    for (auto& kv : t)
        if (c == kv.first) return kv.second;
    if (startsWith(c, "pcm_")) {
        if (contains(c, "f32") || contains(c, "f64")) return L"PCM float";
        int bits = contains(c, "s16") ? 16 : contains(c, "s24") ? 24 : contains(c, "s32") ? 32 : contains(c, "8") ? 8 : 0;
        return bits ? L"PCM " + std::to_wstring(bits) + L"-bit" : L"PCM";
    }
    std::wstring r = widen(c);
    for (auto& ch : r) ch = (wchar_t)towupper(ch);
    return r;
}

std::wstring resolutionLabel(int w, int h, double fps) {
    static const int std_[] = {4320, 2160, 1440, 1080, 720, 576, 480, 360, 240, 144};
    int shortSide = std::min(w, h);
    bool named = false;
    for (int v : std_) named = named || v == shortSide;
    std::wstring r = named ? std::to_wstring(shortSide) + L"p" : std::to_wstring(w) + L"x" + std::to_wstring(h);
    if (fps > 0) {
        bool whole = std::fabs(fps - std::round(fps)) < 0.01;
        r += named && whole ? std::to_wstring((int)std::lround(fps)) : L" " + fmtFps(fps) + (named ? L"" : L" fps");
    }
    return r;
}

std::wstring channelsLabel(int ch, const std::string& layout) {
    if (ch == 1) return L"mono";
    if (ch == 2) return L"stereo";
    if (!layout.empty() && layout != "unknown") {
        std::string l = layout.substr(0, layout.find('('));
        return widen(l);
    }
    if (ch == 6) return L"5.1";  // the usual arrangement when only the count is known (yt-dlp formats)
    if (ch == 8) return L"7.1";
    return std::to_wstring(ch) + L" ch";
}

std::wstring briefMedia(const MediaInfo& m) {
    std::vector<std::wstring> parts;
    if (const StreamInfo* v = m.video()) {
        std::wstring s = codecLabel(v->codec) + L" " + resolutionLabel(v->width, v->height, v->fps);
        if (v->bitDepth > 8) s += L" " + std::to_wstring(v->bitDepth) + L"-bit";
        if (v->hdr()) s += v->colorTransfer == "arib-std-b67" ? L" HLG" : L" HDR";
        parts.push_back(s);
    }
    int na = m.count("audio");
    if (const StreamInfo* a = m.audio()) {
        std::wstring s = codecLabel(a->codec) + L" " + channelsLabel(a->channels, a->layout);
        if (!m.video() && a->sampleRate && a->sampleRate != 44100 && a->sampleRate != 48000) s += L" " + fmtFixed(a->sampleRate / 1000.0, a->sampleRate % 1000 ? 1 : 0) + L" kHz";
        if (na > 1) s += L" +" + std::to_wstring(na - 1);
        parts.push_back(s);
    }
    int ns = m.count("subtitle");
    if (ns) parts.push_back(std::to_wstring(ns) + (ns == 1 ? L" subtitle" : L" subtitles"));
    if (m.duration > 0) parts.push_back(fmtDuration(m.duration));
    if (m.size) parts.push_back(fmtBytes((double)m.size));
    std::wstring r;
    for (auto& p : parts) r += (r.empty() ? L"" : L"  \u00b7  ") + p;
    return r;
}

// Rotation and HDR metadata, from a stream's or a frame's side data.
static void readSideData(const json::Value& list, StreamInfo& si) {
    for (const auto& sd : list.a) {
        std::string t = sd["side_data_type"].str();
        if (t == "Display Matrix") {
            si.rotation = (int)std::lround(sd["rotation"].num());
        } else if (t == "Mastering display metadata") {
            // x265 wants G(x,y)B(x,y)R(x,y)WP(x,y)L(max,min) in 0.00002 and 0.0001 units; ffprobe gives "num/den".
            auto c = [&](const char* k, double unit) { return (long long)std::llround(parseRate(sd[k].str()) / unit); };
            char b[256];
            snprintf(b, sizeof b, "G(%lld,%lld)B(%lld,%lld)R(%lld,%lld)WP(%lld,%lld)L(%lld,%lld)", c("green_x", 0.00002),
                     c("green_y", 0.00002), c("blue_x", 0.00002), c("blue_y", 0.00002), c("red_x", 0.00002), c("red_y", 0.00002),
                     c("white_point_x", 0.00002), c("white_point_y", 0.00002), c("max_luminance", 0.0001), c("min_luminance", 0.0001));
            si.masterDisplay = b;
        } else if (t == "Content light level metadata") {
            si.maxCll = std::to_string((long long)sd["max_content"].num()) + "," + std::to_string((long long)sd["max_average"].num());
        }
    }
}

const std::vector<const wchar_t*>& mediaExtensions() {
    static const std::vector<const wchar_t*> ext = {
        L".mp4", L".m4v", L".mov", L".mkv", L".webm", L".avi", L".wmv", L".asf", L".flv", L".ts", L".m2ts", L".mts", L".mpg", L".mpeg", L".vob", L".3gp",
        L".ogv", L".mxf", L".dv", L".y4m", L".m4a", L".mp3", L".flac", L".wav", L".aac", L".ac3", L".eac3", L".dts", L".opus", L".ogg", L".oga", L".wma",
        L".aiff", L".aif", L".alac", L".ape", L".wv", L".mka", L".thd", L".caf", L".w64", L".rf64"};
    return ext;
}

bool mediaExtension(const std::wstring& path) {
    const std::wstring e = lower(extension(path));
    for (auto x : mediaExtensions())
        if (e == x) return true;
    return false;
}

bool parseProbeJson(const std::string& text, MediaInfo& m) {
    json::Value v;
    std::string err;
    if (!json::parse(text, v, &err)) {
        m.error = L"ffprobe output unreadable: " + widen(err);
        return false;
    }
    const auto& f = v["format"];
    m.formatName = f["format_name"].str();
    m.duration = f["duration"].num();
    m.startTime = f["start_time"].num();
    m.bitrate = f["bit_rate"].num();
    m.size = (uint64_t)f["size"].num();
    m.chapters = (int)v["chapters"].size();
    for (const auto& s : v["streams"].a) {
        StreamInfo si;
        si.index = (int)s["index"].num();
        si.type = s["codec_type"].str();
        si.codec = s["codec_name"].str();
        si.profile = s["profile"].str();
        si.width = (int)s["width"].num();
        si.height = (int)s["height"].num();
        si.fpsRaw = s["r_frame_rate"].str();
        double avg = parseRate(s["avg_frame_rate"].str());
        double r = parseRate(si.fpsRaw);
        // r_frame_rate can be a field rate or a timebase artefact (e.g. 1000/1); avg is truer then.
        si.fps = (avg > 0 && (r <= 0 || r > avg * 1.5)) ? avg : r;
        if (avg > 0 && r > avg * 1.5) si.fpsRaw = s["avg_frame_rate"].str();
        si.sar = s["sample_aspect_ratio"].str();
        si.pixFmt = s["pix_fmt"].str();
        si.colorRange = s["color_range"].str();
        si.colorSpace = s["color_space"].str();
        si.colorTransfer = s["color_transfer"].str();
        si.colorPrimaries = s["color_primaries"].str();
        si.fieldOrder = s["field_order"].str();
        si.bitDepth = (int)s["bits_per_raw_sample"].num();
        if (si.type == "video") {
            int d = pixFmtDepth(si.pixFmt);
            if (d) si.bitDepth = d;
        }
        si.channels = (int)s["channels"].num();
        si.layout = s["channel_layout"].str();
        si.sampleRate = (int)s["sample_rate"].num();
        si.sampleFmt = s["sample_fmt"].str();
        si.bitsPerSample = (int)s["bits_per_raw_sample"].num();
        if (!si.bitsPerSample) si.bitsPerSample = (int)s["bits_per_sample"].num();
        si.bitrate = s["bit_rate"].num();
        si.duration = s["duration"].num();
        const auto& tags = s["tags"];
        if (si.bitrate <= 0) {
            // Matroska writes statistics tags: BPS or BPS-eng.
            for (const auto& kv : tags.o)
                if (lower(kv.first) == "bps" || startsWith(lower(kv.first), "bps-")) si.bitrate = kv.second.num();
        }
        if (si.duration <= 0) {
            for (const auto& kv : tags.o) {
                if (lower(kv.first) == "duration" || startsWith(lower(kv.first), "duration-")) {
                    double t;
                    std::string d = kv.second.str();
                    if (d.size() > 12) d = d.substr(0, 12);
                    if (parseTime(widen(d), t)) si.duration = t;
                }
            }
        }
        for (const auto& kv : tags.o) {
            std::string k = lower(kv.first);
            if (k == "language") si.lang = kv.second.str();
            else if (k == "title") si.title = kv.second.str();
            else if (k == "filename") si.filename = kv.second.str();
            else if (k == "mimetype") si.mimetype = kv.second.str();
            else if (k == "rotate") si.rotation = (int)kv.second.num();
        }
        if (si.isAudio() && si.title.empty()) {
            std::string handler = tags["handler_name"].str();
            if (handler != "SoundHandler" && handler != "Apple Sound Media Handler") si.title = std::move(handler);
        }
        if (si.lang == "und") si.lang.clear();
        const auto& disp = s["disposition"];
        si.isDefault = disp["default"].num() != 0;
        si.forced = disp["forced"].num() != 0;
        si.attachedPic = disp["attached_pic"].num() != 0;
        readSideData(s["side_data_list"], si);
        m.streams.push_back(std::move(si));
    }
    if (m.duration <= 0)
        for (auto& s : m.streams) m.duration = std::max(m.duration, s.duration);
    m.ok = true;
    return true;
}

bool probeFile(const std::wstring& ffprobe, const std::wstring& path, MediaInfo& m, const std::atomic<bool>* cancel) {
    m = MediaInfo();
    m.path = path;
    const std::vector<std::wstring> args = {L"-v", L"error", L"-print_format", L"json", L"-show_format", L"-show_streams", L"-show_chapters", path};
    auto c = runCapture(ffprobe, args, {}, 60000, cancel);
    if (c.crashed()) c = runCapture(ffprobe, args, {}, 60000, cancel);  // once more: a good file must not be refused for it
    if (!c.started) {
        m.error = c.startError;
        return false;
    }
    if (c.code != 0) {
        std::string e = trim(c.err);
        m.error = L"Not a readable media file" + (e.empty() ? L"" : L": " + widen(e.substr(0, 300)));
        return false;
    }
    if (!parseProbeJson(c.out, m)) return false;
    if (!m.size) m.size = fileSize(path);
    if (m.streams.empty()) {
        m.ok = false;
        m.error = L"No streams found";
        return false;
    }
    // HDR metadata sometimes lives only in the first frame's side data.
    const StreamInfo* v = m.video();
    if (v && v->hdr() && v->masterDisplay.empty()) {
        auto fc = runCapture(ffprobe, {L"-v", L"error", L"-select_streams", L"v:0", L"-read_intervals", L"%+#1", L"-show_frames", L"-show_entries",
                                       L"frame=side_data_list", L"-print_format", L"json", path},
                             {}, 30000, cancel);
        json::Value fv;
        if (fc.code == 0 && json::parse(fc.out, fv)) {
            StreamInfo& s = m.streams[v - m.streams.data()];
            int rotation = s.rotation;  // the stream's own says how it plays
            readSideData(fv["frames"][0]["side_data_list"], s);
            s.rotation = rotation;
        }
    }
    return true;
}

const StreamInfo* MediaInfo::video() const {
    for (auto& s : streams)
        if (s.isVideo()) return &s;
    return nullptr;
}
const StreamInfo* MediaInfo::audio() const {
    for (auto& s : streams)
        if (s.isAudio()) return &s;
    return nullptr;
}
int MediaInfo::count(const char* type) const {
    int n = 0;
    for (auto& s : streams)
        if (s.type == type && !(s.type == std::string("video") && s.attachedPic)) n++;
    return n;
}

double MediaInfo::videoBitrate() const {
    const StreamInfo* v = video();
    if (!v) return 0;
    if (v->bitrate > 0) return v->bitrate;
    double total = bitrate > 0 ? bitrate : (duration > 0 ? size * 8.0 / duration : 0);
    for (auto& s : streams)
        if (s.isAudio()) total -= s.bitrate > 0 ? s.bitrate : 192000;
    return total > 0 ? total : 0;
}

static std::wstring w(const std::string& s) { return widen(s); }

std::wstring describeStream(const StreamInfo& s) {
    std::wstring r = L"#" + std::to_wstring(s.index) + L" ";
    if (s.isVideo()) {
        r += L"video " + w(s.codec);
        if (!s.profile.empty()) r += L" " + w(s.profile);
        r += L" " + std::to_wstring(s.width) + L"x" + std::to_wstring(s.height);
        if (s.fps > 0) r += L" " + fmtFps(s.fps) + L"fps";
        if (s.bitDepth) r += L" " + std::to_wstring(s.bitDepth) + L"-bit";
        std::string ch = pixFmtChroma(s.pixFmt);
        if (!ch.empty() && ch != "420") r += L" " + w(ch);
        if (s.hdr()) r += s.colorTransfer == "arib-std-b67" ? L" HLG" : L" HDR10";
        else if (s.colorPrimaries == "bt2020") r += L" BT.2020";
        if (s.interlaced()) r += L" interlaced";
        if (s.rotation) r += L" rot" + std::to_wstring(s.rotation);
    } else if (s.type == "video" && s.attachedPic) {
        r += L"cover " + w(s.codec);
    } else if (s.isAudio()) {
        r += L"audio " + w(s.codec);
        if (!s.profile.empty() && s.profile != "LC") r += L" " + w(s.profile);
        r += L" " + (s.layout.empty() ? std::to_wstring(s.channels) + L"ch" : w(s.layout));
        if (s.sampleRate) r += L" " + fmtFixed(s.sampleRate / 1000.0, s.sampleRate % 1000 ? 1 : 0) + L"kHz";
        if (!s.lossyAudio() && s.bitsPerSample) r += L" " + std::to_wstring(s.bitsPerSample) + L"-bit";
    } else if (s.isSub()) {
        r += L"subtitle " + w(s.codec) + (s.textSub() ? L" (text)" : L" (image)");
    } else if (s.type == "attachment") {
        r += L"attachment " + (s.filename.empty() ? w(s.codec) : w(s.filename));
    } else {
        r += w(s.type) + L" " + w(s.codec);
    }
    if (s.bitrate > 0 && (s.isVideo() || s.isAudio())) r += L" " + fmtBitrate(s.bitrate);
    if (!s.lang.empty()) r += L" [" + w(s.lang) + L"]";
    if (!s.title.empty()) r += L" \"" + ellipsize(w(s.title), 28) + L"\"";
    if (s.isDefault && !s.isVideo()) r += L" default";
    if (s.forced) r += L" forced";
    return r;
}

std::wstring describeMedia(const MediaInfo& m) {
    std::wstring fmt = w(m.formatName);
    size_t c = fmt.find(L',');
    if (c != std::wstring::npos) fmt = fmt.substr(0, c);
    std::wstring r = fmt + L" | " + fmtDuration(m.duration) + L" | " + fmtBytes((double)m.size);
    if (m.bitrate > 0) r += L" | " + fmtBitrate(m.bitrate);
    if (m.chapters) r += L" | " + std::to_wstring(m.chapters) + L" chapters";
    return r;
}

}  // namespace ea
