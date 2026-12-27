// Fast logic tests (no processes, no network). Run: build\unit_tests.exe
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>

#include "../src/app/appupdate.h"
#include "../src/app/deps.h"
#include "../src/app/runners.h"
#include "../src/app/settings.h"
#include "../src/app/shellmenu.h"
#include "../src/core/json.h"
#include "../src/core/net.h"
#include "../src/core/util.h"
#include "../src/version.h"
#include "../src/dl/analyze.h"
#include "../src/dl/ytdlp.h"
#include "../src/media/cut.h"
#include "../src/media/encode.h"
#include "../src/media/hwenc.h"
#include "../src/media/probe.h"

using namespace ea;

static int g_fail = 0, g_pass = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (c) g_pass++;                                                 \
        else {                                                           \
            g_fail++;                                                    \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);          \
        }                                                                \
    } while (0)

static bool hasArg(const std::vector<std::wstring>& a, const std::wstring& x) {
    for (auto& s : a)
        if (s == x) return true;
    return false;
}
static bool hasPair(const std::vector<std::wstring>& a, const std::wstring& k, const std::wstring& v) {
    for (size_t i = 0; i + 1 < a.size(); i++)
        if (a[i] == k && a[i + 1] == v) return true;
    return false;
}
static bool anyContains(const std::vector<std::wstring>& a, const std::wstring& x) {
    for (auto& s : a)
        if (s.find(x) != std::wstring::npos) return true;
    return false;
}

static void testJson() {
    json::Value v;
    CHECK(json::parse(R"({"a":1,"b":[true,null,"x\u00e9\ud83d\ude00"],"c":{"d":-2.5e3},"n":NaN})", v));
    CHECK(v["a"].num() == 1);
    CHECK(v["b"][0].boolean());
    CHECK(v["b"][1].isNull());
    CHECK(v["b"][2].str() == "x\xc3\xa9\xf0\x9f\x98\x80");
    CHECK(v["c"]["d"].num() == -2500);
    CHECK(v["missing"]["deep"].isNull());
    CHECK(v["n"].num(7) == 7);  // NaN reads as the default
    json::Value back;
    CHECK(json::parse(json::dump(v, true), back));
    CHECK(back["b"][2].str() == v["b"][2].str());
    CHECK(!json::parse("{\"a\":}", v));
    CHECK(!json::parse("[1,2", v));
    CHECK(json::Value("123").num() == 123);
}

static void testUtil() {
    double t;
    CHECK(parseTime(L"1:02:03.5", t) && t == 3723.5);
    CHECK(parseTime(L"02:03", t) && t == 123);
    CHECK(parseTime(L"90", t) && t == 90);
    CHECK(!parseTime(L"1:2:3:4", t));
    CHECK(!parseTime(L"abc", t));
    CHECK(!parseTime(L".", t) && !parseTime(L"1:.", t) && !parseTime(L"1:", t));  // a field without a digit
    CHECK(parseTime(L".5", t) && t == 0.5);
    CHECK(parseTime(L"1:.5", t) && t == 60.5);
    std::vector<int> r;
    CHECK(parseRanges(L"1 - 3", 10, r) && r.size() == 3 && r.back() == 3);
    CHECK(parseRanges(L"8-;2", 10, r) && r.size() == 4);
    CHECK(parseRanges(L"1-3,5, 8-", 10, r) && r.size() == 7 && r[0] == 1 && r[3] == 5 && r.back() == 10);
    CHECK(parseRanges(L"12", 5, r) == false);
    CHECK(quoteArg(L"a b") == L"\"a b\"");
    CHECK(quoteArg(L"C:\\dir\\") == L"C:\\dir\\");
    CHECK(quoteArg(L"C:\\my dir\\") == L"\"C:\\my dir\\\\\"");
    CHECK(quoteArg(L"say \"hi\"") == L"\"say \\\"hi\\\"\"");
    CHECK(fmtDuration(3723) == L"1:02:03");
    CHECK(fmtDuration(65) == L"01:05");
    CHECK(fmtFps(23.976023) == L"23.976");
    CHECK(fmtFps(30.0) == L"30");
    CHECK(parseRate("24000/1001") > 23.97 && parseRate("24000/1001") < 23.98);
    CHECK(sanitizeFileName(L"a:b?c*.") == L"a_b_c_");
    CHECK(sanitizeFileName(L"CON.trailer") == L"_CON.trailer");
    CHECK(extension(L"C:\\x\\Movie.MKV") == L".mkv");
    CHECK(stem(L"C:\\x\\Movie.final.mkv") == L"Movie.final");
}

static const char* kProbe = R"({
 "streams":[
  {"index":0,"codec_name":"h264","codec_type":"video","profile":"High 10","width":1920,"height":1080,"pix_fmt":"yuv420p10le",
   "r_frame_rate":"24000/1001","avg_frame_rate":"24000/1001","color_transfer":"smpte2084","color_primaries":"bt2020","color_space":"bt2020nc",
   "disposition":{"default":1,"attached_pic":0},"tags":{"BPS":"8000000"},
   "side_data_list":[{"side_data_type":"Mastering display metadata","red_x":"35400/50000","red_y":"14600/50000","green_x":"8500/50000","green_y":"39850/50000",
     "blue_x":"6550/50000","blue_y":"2300/50000","white_point_x":"15635/50000","white_point_y":"16450/50000","min_luminance":"50/10000","max_luminance":"10000000/10000"},
     {"side_data_type":"Content light level metadata","max_content":1000,"max_average":400}]},
  {"index":1,"codec_name":"truehd","codec_type":"audio","channels":8,"channel_layout":"7.1","sample_rate":"48000","sample_fmt":"s32","bits_per_raw_sample":"24",
   "disposition":{"default":1},"tags":{"language":"eng"}},
  {"index":2,"codec_name":"aac","codec_type":"audio","channels":2,"sample_rate":"48000","sample_fmt":"fltp","bit_rate":"192000","disposition":{"default":0},"tags":{"language":"spa"}},
  {"index":3,"codec_name":"hdmv_pgs_subtitle","codec_type":"subtitle","disposition":{"default":0},"tags":{"language":"eng"}},
  {"index":4,"codec_name":"subrip","codec_type":"subtitle","disposition":{"default":0}},
  {"index":5,"codec_name":"ttf","codec_type":"attachment","tags":{"filename":"font.ttf","mimetype":"font/ttf"}}
 ],
 "chapters":[{"id":0},{"id":1}],
 "format":{"format_name":"matroska,webm","duration":"600.0","size":"700000000","bit_rate":"9333333"}
})";

static void testProbe() {
    MediaInfo m;
    CHECK(parseProbeJson(kProbe, m));
    CHECK(m.streams.size() == 6);
    CHECK(m.chapters == 2);
    const StreamInfo* v = m.video();
    CHECK(v && v->width == 1920 && v->bitDepth == 10 && v->hdr());
    CHECK(v->bitrate == 8000000);
    CHECK(v->masterDisplay == "G(8500,39850)B(6550,2300)R(35400,14600)WP(15635,16450)L(10000000,50)");
    CHECK(v->maxCll == "1000,400");
    CHECK(m.streams[1].bitsPerSample == 24 && !m.streams[1].lossyAudio());
    CHECK(m.streams[2].lossyAudio());
    CHECK(m.streams[4].textSub() && !m.streams[3].textSub());
    CHECK(describeStream(*v).find(L"HDR10") != std::wstring::npos);
}

static void testPixFmts() {
    struct {
        const char* name;
        int depth;
        const char* chroma;
        bool rgb, alpha;
    } t[] = {
        {"yuv420p", 8, "420", false, false},       {"yuvj422p", 8, "422", false, false},     {"yuv410p", 8, "410", false, false},
        {"yuv440p10le", 10, "440", false, false},  {"yuv411p", 8, "411", false, false},      {"yuv422p10le", 10, "422", false, false},
        {"yuv444p16be", 16, "444", false, false},  {"yuva444p10le", 10, "444", false, true}, {"yuva420p", 8, "420", false, true},
        {"yuva444p12le", 12, "444", false, true},  {"nv12", 8, "420", false, false},         {"nv16", 8, "422", false, false},
        {"nv24", 8, "444", false, false},          {"nv20le", 10, "422", false, false},      {"p010le", 10, "420", false, false},
        {"p012le", 12, "420", false, false},       {"p016le", 16, "420", false, false},      {"p210le", 10, "422", false, false},
        {"p416le", 16, "444", false, false},       {"y210le", 10, "422", false, false},      {"y212le", 12, "422", false, false},
        {"v210", 10, "422", false, false},         {"yuyv422", 8, "422", false, false},      {"uyvy422", 8, "422", false, false},
        {"xv30le", 10, "444", false, false},       {"xv36le", 12, "444", false, false},      {"gray", 8, "400", false, false},
        {"gray10le", 10, "400", false, false},     {"gray16be", 16, "400", false, false},    {"ya8", 8, "400", false, true},
        {"ya16le", 16, "400", false, true},        {"gbrp", 8, "444", true, false},          {"gbrp10le", 10, "444", true, false},
        {"gbrap12le", 12, "444", true, true},      {"gbrpf32le", 32, "444", true, false},    {"rgb24", 8, "444", true, false},
        {"rgba", 8, "444", true, true},            {"bgr0", 8, "444", true, false},          {"argb", 8, "444", true, true},
        {"rgb48le", 16, "444", true, false},       {"rgba64be", 16, "444", true, true},      {"x2rgb10le", 10, "444", true, false},
        {"pal8", 8, "444", true, false},           {"", 0, "", false, false},
    };
    for (auto& f : t) {
        bool ok = pixFmtDepth(f.name) == f.depth && pixFmtChroma(f.name) == f.chroma && pixFmtRgb(f.name) == f.rgb && pixFmtAlpha(f.name) == f.alpha;
        if (!ok) printf("  %s: depth %d, chroma %s\n", f.name, pixFmtDepth(f.name), pixFmtChroma(f.name).c_str());
        CHECK(ok);
    }
}

static void testCompat() {
    StreamInfo s;
    s.type = "audio";
    s.codec = "opus";
    CHECK(fitStream(Container::MP4, s) == Fit::Copy);
    CHECK(fitStream(Container::MOV, s) == Fit::Convert);
    s.codec = "truehd";
    CHECK(fitStream(Container::MP4, s) == Fit::Convert);
    CHECK(fitStream(Container::MKV, s) == Fit::Copy);
    s.codec = "pcm_s24le";
    CHECK(fitStream(Container::MP4, s) == Fit::Convert);  // PCM in MP4 plays wrongly in most players
    CHECK(fitStream(Container::MOV, s) == Fit::Copy);
    s.type = "video";
    s.codec = "vp9";
    CHECK(fitStream(Container::MP4, s) == Fit::Copy);
    CHECK(fitStream(Container::MOV, s) == Fit::No);
    s.codec = "prores";
    CHECK(fitStream(Container::MP4, s) == Fit::No);
    CHECK(fitStream(Container::MOV, s) == Fit::Copy);
    s.type = "subtitle";
    s.codec = "hdmv_pgs_subtitle";
    CHECK(fitStream(Container::MP4, s) == Fit::No);
    CHECK(fitStream(Container::MKV, s) == Fit::Copy);
    s.codec = "subrip";
    CHECK(fitStream(Container::MP4, s) == Fit::Convert);
    CHECK(normalizeYtCodec("vp09.02.51.10.01.09.16.09.00") == "vp9");
    CHECK(normalizeYtCodec("mp4a.40.2") == "aac" && normalizeYtCodec("mp4a.40.5") == "aac" && normalizeYtCodec("mp4a.40.34") == "mp3");
    CHECK(normalizeYtCodec("mp4a.6B") == "mp3" && normalizeYtCodec("mp4a.a5") == "ac3" && normalizeYtCodec("mp4a.a6") == "eac3");
    CHECK(normalizeYtCodec("ec-3") == "eac3" && normalizeYtCodec("ac-3") == "ac3" && normalizeYtCodec("opus") == "opus");
    MediaInfo m;
    parseProbeJson(kProbe, m);
    ContainerAdvice a = adviseContainer(Container::MP4, m);
    CHECK(a.best == Container::MP4);  // neither MP4 nor MOV holds PGS + a font: Remux offers no MKV
    CHECK(a.impossible >= 2);  // PGS + attachment
    MediaInfo chap;
    parseProbeJson(R"({"streams":[{"index":0,"codec_type":"video","codec_name":"h264"},{"index":1,"codec_type":"audio","codec_name":"aac"},
      {"index":2,"codec_type":"data","codec_name":"bin_data"}],"chapters":[{"id":0}],"format":{"duration":"19"}})", chap);
    ContainerAdvice ca = adviseContainer(Container::MP4, chap);
    CHECK(ca.best == Container::MP4 && ca.impossible == 0);  // the MP4 chapter text track does not push to another container
}

static YtFormat F(const char* id, const char* v, const char* a, int w, int h, double fps, double tbr, const char* proto = "https", const char* dr = "SDR") {
    YtFormat f;
    f.id = id;
    f.vcodec = v;
    f.acodec = a;
    f.width = w;
    f.height = h;
    f.fps = fps;
    f.tbr = tbr;
    if (std::string(v) == "none") f.abr = tbr;
    else f.vbr = tbr;
    f.protocol = proto;
    f.dynamicRange = dr;
    f.ext = std::string(v) == "none" ? (std::string(a) == "opus" ? "webm" : "m4a") : (std::string(v).rfind("avc", 0) == 0 || std::string(v).rfind("av01", 0) == 0 ? "mp4" : "webm");
    return f;
}

static void testFormats() {
    YtInfo in;
    in.duration = 100;
    in.formats = {F("140", "none", "mp4a.40.2", 0, 0, 0, 129.8), F("251", "none", "opus", 0, 0, 0, 135.0), F("251-drc", "none", "opus", 0, 0, 0, 140.0),
                  F("137", "avc1.640028", "none", 1920, 1080, 30, 4000), F("248", "vp9", "none", 1920, 1080, 30, 2500),
                  F("399", "av01.0.08M.08", "none", 1920, 1080, 30, 2000), F("313", "vp9", "none", 3840, 2160, 30, 16000),
                  F("18", "avc1.42001E", "mp4a.40.2", 640, 360, 30, 500), F("230", "avc1.4D401F", "none", 1920, 1080, 30, 9000, "m3u8_native")};
    DlPrefs p;
    p.out = DlOut::MP4;
    p.preferH264 = true;
    Selection s = selectFormats(in, p);
    CHECK(s.ok);
    CHECK(s.videoId == "313");  // 4K VP9 beats 1080p H.264 even with the H.264 preference
    CHECK(s.audioId == "251");  // more data, DRC skipped
    CHECK(s.finalExt == L".mp4" && s.needsConvert && s.container == Container::WEBM);  // downloaded as is, then H.264/AAC
    in.formats.erase(in.formats.begin() + 6);  // drop 4K
    s = selectFormats(in, p);
    CHECK(s.videoId == "137");  // equal 1080p30: H.264 preferred, DASH over HLS
    p.preferH264 = true;
    {
        DlPrefs aac = p;
        std::vector<YtFormat> keep = in.formats;
        in.formats.erase(in.formats.begin() + 1);  // drop Opus so AAC is the best audio
        Selection h = selectFormats(in, aac);
        CHECK(h.videoId == "137" && h.audioId == "140" && !h.needsConvert && h.container == Container::MP4);  // already H.264/AAC: pure copy
        // CHANNELS: stereo AAC stays a copy for "stereo"; "mono" converts the audio; an unknown count converts (checked after the download).
        for (auto& f : in.formats)
            if (f.id == "140") f.channels = 2;
        aac.channels = 2;
        h = selectFormats(in, aac);
        CHECK(!h.needsConvert && h.brief.find(L"AAC stereo") != std::wstring::npos);
        aac.channels = 1;
        h = selectFormats(in, aac);
        CHECK(h.needsConvert && h.brief.find(L"\u2192 MP4 AAC mono") != std::wstring::npos);
        aac.out = DlOut::AudioWAV;
        h = selectFormats(in, aac);
        CHECK(h.needsConvert && h.brief.find(L"WAV mono") != std::wstring::npos);
        aac.out = DlOut::MP4;
        aac.channels = 0;
        aac.hevc = true;
        h = selectFormats(in, aac);
        CHECK(h.needsConvert && h.summary.find(L"H.265 normal") != std::wstring::npos);  // H.264 source re-encoded for an H.265 target
        aac.hevc = false;
        aac.out = DlOut::MOV;
        h = selectFormats(in, aac);
        CHECK(h.needsConvert && h.finalExt == L".mov");
        in.formats = keep;
    }
    p.preferH264 = false;
    s = selectFormats(in, p);
    CHECK(s.videoId == "399");  // best codec when no preference
    in.formats.push_back(F("400", "av01.0.09M.10", "none", 1920, 1080, 30, 3000, "https", "HDR10"));
    p.preferH264 = true;
    s = selectFormats(in, p);
    CHECK(s.videoId == "400");  // HDR keeps more colour information than an SDR H.264 encode
    in.formats.push_back(F("600", "none", "vorbis", 0, 0, 0, 300));
    s = selectFormats(in, p);
    CHECK(s.audioId == "600" && s.needsConvert);  // best audio wins whatever the codec; MP4 converts it to AAC
    p.out = DlOut::Original;
    s = selectFormats(in, p);
    CHECK(!s.needsConvert && s.finalExt == s.ext);  // ORIGINAL: as it comes
    CHECK(s.outputBytes == s.estBytes && s.outputBytes > 0);
    DlPrefs mp3; mp3.out = DlOut::AudioMP3;
    CHECK(selectFormats(in, mp3).outputBytes == 40000 * in.duration);
    p.out = DlOut::MP4;
    p.out = DlOut::AudioOriginal;
    s = selectFormats(in, p);
    CHECK(s.ok && s.videoId == "600" && s.audioId.empty() && s.ext == L".ogg");
    p.out = DlOut::Original;
    in.formats = {F("22", "avc1.64001F", "mp4a.40.2", 1280, 720, 30, 2000)};
    s = selectFormats(in, p);
    CHECK(s.ok && s.videoId == "22" && s.audioId.empty() && s.container == Container::MP4);
}

static void testYtArgs() {
    auto info = buildInfoArgs(L"https://example.com/list", true, L"", nullptr);
    CHECK(hasArg(info, L"-j") && hasArg(info, L"--lazy-playlist") && hasArg(info, L"--flat-playlist") && !hasArg(info, L"-J"));
    info = buildInfoArgs(L"https://example.com/v", false, L"", nullptr);
    CHECK(hasArg(info, L"-J") && hasArg(info, L"--no-playlist") && !hasArg(info, L"--lazy-playlist"));
    DlOptions o;
    o.url = L"https://example.com/v";
    o.outDir = L"C:\\Out";
    o.outStem = L"Title [id]";
    o.sel.videoId = "137";
    o.sel.audioId = "140";
    o.sel.container = Container::MP4;
    o.sel.ext = L".mp4";
    o.sectionStart = L"10";
    o.sectionEnd = L"1:00";
    auto a = buildDownloadArgs(o);
    CHECK(hasPair(a, L"-f", L"137+140"));
    CHECK(hasPair(a, L"--merge-output-format", L"mp4"));
    CHECK(hasPair(a, L"--download-sections", L"*10-1:00"));
    CHECK(!hasArg(a, L"--force-keyframes-at-cuts"));
    CHECK(!hasArg(a, L"--recode-video"));
    CHECK(!hasArg(a, L"--audio-format"));
    CHECK(!hasArg(a, L"--postprocessor-args"));
    // A percent sign in the title or folder is text, not a yt-dlp field.
    o.outDir = L"C:\\100%";
    o.outStem = L"50% off %(id)s";
    a = buildDownloadArgs(o);
    CHECK(anyContains(a, L"50%% off %%(id)s."));
    o.audioExtract = true;
    o.sel.audioId.clear();
    a = buildDownloadArgs(o);
    CHECK(hasArg(a, L"-x") && !hasArg(a, L"--audio-format"));
    // The cut editor's small copy: a lower height for a longer video, never the full-quality format IDs.
    a = buildPreviewArgs(o, 120);
    CHECK(anyContains(a, L"res:720") && hasPair(a, L"--merge-output-format", L"mkv") && !hasArg(a, L"--download-sections"));
    CHECK(anyContains(buildPreviewArgs(o, 1000), L"res:480") && anyContains(buildPreviewArgs(o, 20000), L"res:240"));
    DlProgress p;
    CHECK(parseProgressLine("EAP|downloading|1048576|4194304|NA|524288.5|6|137", p));
    CHECK(p.isDownload && p.done == 1048576 && p.total == 4194304 && p.formatId == "137" && p.eta == 6);
    CHECK(parseProgressLine("EAP|downloading|100|NA|5000|NA|NA|140", p) && p.total == 5000 && p.speed < 0);
    CHECK(parseProgressLine("EAPP|started|Merger", p) && p.isPost && p.postprocessor == "Merger");
    std::wstring m, h;
    CHECK(classifyError("ERROR: [youtube] abc: Sign in to confirm you're not a bot", m, h) == DlError::Auth);
    CHECK(classifyError("ERROR: [youtube] abc: nsig extraction failed", m, h) == DlError::Extraction);
    CHECK(classifyError("ERROR: unable to download video data: HTTP Error 403: Forbidden", m, h) == DlError::Extraction);
    CHECK(classifyError("ERROR: [youtube] x: Video unavailable", m, h) == DlError::Unavailable);
    CHECK(classifyError("ERROR: Unable to download webpage: <urlopen error timed out>", m, h) == DlError::Network);
    CHECK(classifyError("OSError: [Errno 28] No space left on device", m, h) == DlError::Disk);
}

// The streamed analysis: one -j line per playlist entry, or one for a single video.
static void testPlaylistLines() {
    YtResult e = parseYtLine(R"({"_type":"url","ie_key":"Youtube","id":"abc","url":"https://www.youtube.com/watch?v=abc","title":"One","playlist_index":7,"playlist_title":"List"})", 1);
    CHECK(e.ok && e.playlist && e.entries.size() == 1 && e.entries[0].index == 7 && e.playlistTitle == "List");
    CHECK(e.entries[0].thumb == "https://i.ytimg.com/vi/abc/mqdefault.jpg");
    // A full info dict inside a playlist: its "url" is media, the page is webpage_url.
    YtResult f = parseYtLine(R"({"id":"x","title":"Full","url":"https://cdn.example/x.mp4","webpage_url":"https://example.com/x","playlist_index":2,"playlist":"P"})", 2);
    CHECK(f.ok && f.playlist && f.entries.size() == 1 && f.entries[0].url == "https://example.com/x" && f.playlistTitle == "P");
    YtResult n = parseYtLine(R"({"_type":"url","url":"https://example.com/y","playlist_index":null})", 5);
    CHECK(n.ok && n.playlist && n.entries.size() == 1 && n.entries[0].index == 5);
    YtResult v = parseYtLine(R"({"id":"v","title":"Video","formats":[{"format_id":"18","vcodec":"avc1","acodec":"mp4a","height":360}],"playlist_index":null})", 1);
    CHECK(v.ok && !v.playlist && v.info.formats.size() == 1);
    YtResult live = parseYtLine(R"({"id":"v","live_status":"is_live","formats":[]})", 1);
    CHECK(!live.ok && !live.playlist && !live.error.empty());
    CHECK(!parseYtLine("not json", 1).ok);

    // analyzeLink over a canned stdout: batches arrive, the cap holds, a single video is kept whole.
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring file = std::wstring(tmp) + L"ea-unit-lines.txt";
    std::wstring cmd = L"C:\\Windows\\System32\\cmd.exe";
    auto run = [&](const std::string& body, std::vector<YtEntry>& got, std::string& title, std::function<bool()> cancel = nullptr) {
        writeFileAtomic(file, body);
        got.clear();
        return analyzeLink(cmd, {L"/c", L"type", file}, {}, cancel, [&](const std::string& t, std::vector<YtEntry>&& b) {
            title = t;
            for (auto& x : b) got.push_back(std::move(x));
        }, 10, 20000);
    };
    std::string body, title;
    for (int i = 1; i <= kPlaylistMax + 5; i++)
        body += R"({"_type":"url","url":"https://example.com/)" + std::to_string(i) + R"(","playlist_index":)" + std::to_string(i) + R"(,"playlist_title":"Big"})" + "\r\n";
    std::vector<YtEntry> got;
    AnalyzeResult a = run(body, got, title);
    CHECK(a.started && !a.video && a.capped && a.error.empty() && !a.note.empty());
    CHECK((int)got.size() == kPlaylistMax && a.entries == kPlaylistMax && title == "Big" && got.back().index == kPlaylistMax);
    a = run(body.substr(0, body.find('\n') + 1), got, title);
    CHECK(a.error.empty() && got.size() == 1 && !a.capped && a.note.empty());
    std::string big(1 << 21, 'a');  // longer than any line Process splits itself
    a = run(R"({"id":"v","title":")" + big + R"(","formats":[{"format_id":"18","vcodec":"avc1","acodec":"mp4a"}]})", got, title);
    CHECK(a.video && got.empty() && a.info.title.size() == big.size() && a.infoJson.size() > big.size());
    a = run("", got, title);
    CHECK(!a.video && got.empty() && !a.error.empty());
    a = run(body, got, title, [] { return true; });
    CHECK(a.canceled);
    DeleteFileW(file.c_str());
}

static void testPlans() {
    MediaInfo m;
    parseProbeJson(kProbe, m);
    EncoderCaps caps;  // nothing probed: software only
    ConvertSpec s;
    applyPreset(s, Preset::Balanced);
    Plan p = planConvert(m, s, caps);
    CHECK(p.ok);
    CHECK(hasPair(p.args, L"-c:0", L"libx265"));
    CHECK(hasPair(p.args, L"-crf:0", L"22"));
    CHECK(anyContains(p.args, L"master-display=G(8500,39850)"));
    CHECK(hasPair(p.args, L"-color_trc:0", L"smpte2084"));
    CHECK(hasPair(p.args, L"-c:1", L"aac") && !anyContains(p.args, L"pcm_"));  // TrueHD cannot be copied into MP4, which holds no PCM: AAC
    CHECK(hasPair(p.args, L"-c:2", L"copy"));       // AAC copied
    CHECK(hasPair(p.args, L"-c:3", L"mov_text"));   // SRT converted, PGS left out with a warning
    CHECK(anyContains(p.warnings, L"image-based"));
    CHECK(anyContains(p.warnings, L"font.ttf"));
    CHECK(p.cls == QualityClass::Lossy);
    CHECK(p.estVariable && p.estBytes > 0);
    CHECK(!hasArg(p.args, L"-pix_fmt:0"));  // 10-bit source kept as is by x265
    // H.264 lossless with the 10-bit source: x264 takes yuv420p10le; the preset picks MOV, which keeps TrueHD as exact PCM.
    applyPreset(s, Preset::Lossless);
    p = planConvert(m, s, caps);
    CHECK(p.ext == L".mov" && hasPair(p.args, L"-c:1", L"pcm_s24le"));
    CHECK(hasPair(p.args, L"-qp:0", L"0") && hasPair(p.args, L"-c:0", L"libx264"));
    CHECK(p.cls == QualityClass::Lossless);
    // NVENC H.264 cannot take 10-bit: falls to 8-bit and says so.
    caps.works["h264_nvenc"] = true;
    s = ConvertSpec();
    s.vcodec = VCodec::H264;
    s.accel = Accel::NVENC;
    p = planConvert(m, s, caps);
    CHECK(hasPair(p.args, L"-c:0", L"h264_nvenc"));
    CHECK(hasPair(p.args, L"-pix_fmt:0", L"yuv420p"));
    CHECK(anyContains(p.warnings, L"Bit depth drops from 10 to 8"));
    // DNxHR HQX forces MOV and 10-bit 4:2:2.
    s.vcodec = VCodec::DNxHR_HQX;
    p = planConvert(m, s, caps);
    CHECK(p.ext == L".mov" && hasPair(p.args, L"-profile:0", L"dnxhr_hqx") && hasPair(p.args, L"-pix_fmt:0", L"yuv422p10le"));
    // Bitrate above what the source needs is flagged.
    s = ConvertSpec();
    s.vcodec = VCodec::H264;
    s.rate = RateMode::Bitrate;
    s.mbps = 40;
    p = planConvert(m, s, caps);
    CHECK(anyContains(p.warnings, L"exceeds what the source needs"));
    CHECK(hasPair(p.args, L"-b:0", L"40000k") && !hasArg(p.args, L"-maxrate:0"));
    s.maxBitrate = true;
    s.width = 1080;
    s.height = 1920;
    p = planConvert(m, s, caps);
    CHECK(p.ok && p.estCapped && hasPair(p.args, L"-maxrate:0", L"40000k") && !hasArg(p.args, L"-crf:0"));
    CHECK(p.expect[0].width == 1080 && p.expect[0].height == 1920);
    CHECK(hasPair(p.args, L"-filter:0", p.preview.filters) && p.preview.filters.find(L"pad=1080:1920") != std::wstring::npos);
    s.framing = Framing::Fill;
    p = planConvert(m, s, caps);
    CHECK(p.preview.filters.find(L"crop=1080:1920") != std::wstring::npos);
    s.framing = Framing::Stretch;
    p = planConvert(m, s, caps);
    CHECK(p.preview.filters == L"scale=1080:1920:flags=lanczos,setsar=1");
    s.framing = Framing::Center;
    p = planConvert(m, s, caps);
    CHECK(p.preview.filters.find(L"crop=1080:1080") != std::wstring::npos && p.preview.filters.find(L"pad=1080:1920") != std::wstring::npos);
    CHECK(ConvertSpec::fromJson(s.toJson()).framing == Framing::Center && ConvertSpec::fromJson(s.toJson()).maxBitrate);
    CHECK(hasPair(p.args, L"-movflags", L"+faststart"));
    // Audio targets.
    ConvertSpec a;
    a.audio = AudioTarget::WAV;
    CHECK(!planConvert(m, a, caps).ok);  // WAV cannot hold two independent tracks
    MediaInfo oneTrack = m;
    oneTrack.streams.erase(oneTrack.streams.begin() + 2);
    p = planConvert(oneTrack, a, caps);
    CHECK(p.ok && hasPair(p.args, L"-c:0", L"pcm_s24le") && p.cls == QualityClass::Lossless);  // TrueHD 24-bit decoded exactly
    a.audio = AudioTarget::MP3;
    p = planConvert(oneTrack, a, caps);
    CHECK(p.cls == QualityClass::Lossy && hasPair(p.args, L"-b:0", L"320k"));
    a.audio = AudioTarget::FLAC;
    p = planConvert(oneTrack, a, caps);
    CHECK(p.cls == QualityClass::Lossless && hasPair(p.args, L"-bits_per_raw_sample:0", L"24"));
    // Remux: MKV keeps everything bit-for-bit; MP4 lists what it cannot hold.
    RemuxSpec r;
    r.container = Container::MKV;
    p = planRemux(m, r);
    CHECK(p.ok && p.cls == QualityClass::Copy && p.expect.size() == 6);
    r.container = Container::MOV;
    p = planRemux(m, r);
    CHECK(p.ok && p.cls == QualityClass::Lossless && hasPair(p.args, L"-c:1", L"pcm_s24le"));  // TrueHD -> PCM is exact
    r.container = Container::MP4;
    p = planRemux(m, r);
    CHECK(p.ok && p.cls == QualityClass::Lossy && hasPair(p.args, L"-c:1", L"aac"));  // MP4 holds no PCM: AAC, labelled
    CHECK(p.expect.size() == 4);
    {
        bool pcmOffered = false;
        for (TrackAction t : allowedActions(Container::MP4, m.streams[1])) pcmOffered = pcmOffered || t == TrackAction::ToPCM;
        CHECK(!pcmOffered);
    }
    CHECK(anyContains(p.warnings, L"cannot hold it") && !anyContains(p.warnings, L"MKV"));
    CHECK(hasPair(p.args, L"-c:2", L"copy"));  // AAC kept as it is (audio: original)
    // Audio as linear PCM (MOV): every audio track decodes exactly; a fixed depth below the source rounds.
    r.audio = RemuxAudio::PCM;
    p = planRemux(m, r);
    CHECK(!anyContains(p.args, L"pcm_"));  // MP4: the PCM mode never writes PCM
    r.container = Container::MOV;
    p = planRemux(m, r);
    CHECK(p.cls == QualityClass::Lossless && hasPair(p.args, L"-c:1", L"pcm_s24le") && hasPair(p.args, L"-c:2", L"pcm_f32le"));
    r.pcmBits = 16;
    p = planRemux(m, r);
    CHECK(p.cls == QualityClass::Lossy && hasPair(p.args, L"-c:1", L"pcm_s16le") && anyContains(p.warnings, L"rounds the samples"));
    CHECK(anyContains(p.args, L"dither_method=triangular"));  // 24-bit to 16-bit is dithered
    r.pcmBits = 0;
    r.container = Container::MP4;
    r.audio = RemuxAudio::Original;
    CHECK(RemuxSpec::fromJson(r.toJson()).pcmBits == 0);
    // Remux to AAC: other codecs are encoded (lossy, labelled), AAC stays bit-for-bit.
    r.audio = RemuxAudio::AAC;
    r.aacKbps = 256;
    p = planRemux(m, r);
    CHECK(p.ok && p.cls == QualityClass::Lossy && hasPair(p.args, L"-c:1", L"aac") && hasPair(p.args, L"-c:2", L"copy"));
    CHECK(p.expect.size() >= 3 && p.expect[1].codec == "aac" && p.expect[2].codec == "aac");
    CHECK(anyContains(p.lines, L"AAC"));
    // A per-track choice still wins over the mode.
    r.actions[1] = TrackAction::ToPCM;
    r.container = Container::MOV;
    p = planRemux(m, r);
    CHECK(hasPair(p.args, L"-c:1", L"pcm_s24le"));
    r.container = Container::MP4;
    r.actions.clear();
    // Old saved specs (1.0.4) carried a PCM switch.
    json::Value old = json::Value::object();
    old.set("audioPcm", true);
    CHECK(RemuxSpec::fromJson(old).audio == RemuxAudio::PCM);
    CHECK(RemuxSpec::fromJson(r.toJson()).audio == RemuxAudio::AAC && RemuxSpec::fromJson(r.toJson()).aacKbps == 256);
    r.audio = RemuxAudio::Original;
    // Remux CHANNELS: a track that changes is decoded (exact PCM where MP4 cannot copy it, AAC for a default
    // copy in MP4, PCM in MOV); a track already at that count is copied; an explicit COPY stays bit-for-bit.
    r.channels = 2;
    p = planRemux(m, r);
    CHECK(hasPair(p.args, L"-c:1", L"aac") && hasPair(p.args, L"-ac:1", L"2") && p.expect[1].channels == 2 && hasPair(p.args, L"-c:2", L"copy"));
    CHECK(p.cls == QualityClass::Lossy && anyContains(p.lines, L"7.1 to stereo"));
    r.channels = 1;
    p = planRemux(m, r);
    CHECK(hasPair(p.args, L"-c:2", L"aac") && hasPair(p.args, L"-ac:2", L"1") && p.expect[2].channels == 1 && p.expect[2].layout == "mono");
    int to = 0;
    CHECK(remuxTrack(r, m.streams[2], &to) == TrackAction::ToAAC && to == 1);
    r.container = Container::MOV;
    CHECK(remuxTrack(r, m.streams[2], &to) == TrackAction::ToPCM && to == 1);
    r.actions[2] = TrackAction::Copy;
    CHECK(remuxTrack(r, m.streams[2], &to) == TrackAction::Copy && to == 0);
    r.actions.clear();
    CHECK(RemuxSpec::fromJson(r.toJson()).channels == 1);
    CHECK(remixTo(1, 2) == 2 && remixTo(2, 2) == 0 && remixTo(6, 1) == 1 && remixTo(0, 2) == 0 && remixTo(6, 0) == 0);
    r.channels = 0;
    r.container = Container::MP4;
    // Auto takes the fastest encoder that works; lossless stays on x264/x265 unless NVENC is chosen.
    EncoderCaps hw;
    hw.works["h264_nvenc"] = true;
    hw.works["h264_qsv"] = true;
    CHECK(pickEncoder(VCodec::H264, Accel::Auto, RateMode::Quality, hw) == "h264_nvenc");
    hw.works["h264_nvenc"] = false;
    CHECK(pickEncoder(VCodec::H264, Accel::Auto, RateMode::Quality, hw) == "h264_qsv");
    CHECK(pickEncoder(VCodec::H264, Accel::Auto, RateMode::Lossless, hw) == "libx264");
    CHECK(pickEncoder(VCodec::H264, Accel::Software, RateMode::Quality, hw) == "libx264");
    r.actions[1] = TrackAction::Exclude;
    r.actions[2] = TrackAction::Exclude;
    r.actions[0] = TrackAction::Exclude;
    r.actions[4] = TrackAction::Exclude;
    p = planRemux(m, r);
    CHECK(!p.ok);
    // Advice: same codec, no changes -> remux.
    ConvertSpec same;
    same.vcodec = VCodec::H264;
    Advice ad = adviseConvert(m, same);
    CHECK(ad.mode != Advice::Convert);
    // Spec round trip.
    ConvertSpec back = ConvertSpec::fromJson(s.toJson());
    CHECK(back.vcodec == s.vcodec && back.mbps == s.mbps && back.rate == s.rate);
}

// A small synthetic file for the planner edge cases.
static MediaInfo fakeMedia(int w, int h, const char* pix, int rotation, const char* acodec, int ch, int sr, const char* sampleFmt = "fltp") {
    MediaInfo m;
    m.ok = true;
    m.duration = 10;
    m.size = 1000000;
    StreamInfo v;
    v.index = 0;
    v.type = "video";
    v.codec = "h264";
    v.width = w;
    v.height = h;
    v.fps = 25;
    v.pixFmt = pix;
    v.bitDepth = pixFmtDepth(pix);
    v.rotation = rotation;
    v.fieldOrder = "progressive";
    m.streams.push_back(v);
    StreamInfo a;
    a.index = 1;
    a.type = "audio";
    a.codec = acodec;
    a.channels = ch;
    a.layout = ch == 1 ? "mono" : ch == 2 ? "stereo" : ch == 6 ? "5.1" : "";
    a.sampleRate = sr;
    a.sampleFmt = sampleFmt;
    m.streams.push_back(a);
    return m;
}


// 1.0.12: the cut model, its filters and the lossless plan.
static void testCuts() {
    const double d = 10;
    CutList c;
    CHECK(!c.active() && c.parts() == 1 && c.keep(d).size() == 1 && c.kept(d) == 10);
    c.split(4, d);
    c.split(2, d);
    c.split(2.0004, d);  // within a millisecond of a point: ignored
    c.split(0, d);       // the very start: ignored
    c.split(d, d);       // the very end: ignored
    CHECK(c.points == std::vector<double>({2, 4}) && c.removed.size() == 3);
    CHECK(c.partAt(1) == 0 && c.partAt(2) == 1 && c.partAt(3.9) == 1 && c.partAt(9) == 2);
    CHECK(c.part(1, d) == Range(2, 4) && c.part(2, d) == Range(4, 10));
    c.removed[1] = 1;
    CHECK(c.active() && c.kept(d) == 8 && c.keep(d).size() == 2);
    c.split(3, d);  // both halves of a removed part stay removed
    CHECK(c.removed == std::vector<char>({0, 1, 1, 0}) && c.keep(d).size() == 2);
    c.erase(1);  // joins two removed parts: removed
    CHECK(c.points == std::vector<double>({2, 4}) && c.removed == std::vector<char>({0, 1, 0}));
    c.erase(0);  // a kept and a removed part join as kept
    CHECK(c.points == std::vector<double>({4}) && !c.active());
    CutList n;
    n.points = {7, 3, 3.0002, -1, 12, NAN};
    n.removed = {0, 1, 0, 0, 0, 0, 0};
    n.normalize(d);
    CHECK(n.points == std::vector<double>({3, 7}) && n.removed.size() == 3);
    CutList s;
    s.points = {1.9, 6.2};
    s.removed = {0, 1, 0};
    s.snap({0, 2, 4, 6, 8}, d);
    CHECK(s.points == std::vector<double>({2, 6}) && s.removed == std::vector<char>({0, 1, 0}));
    CutList merge;
    merge.points = {2.1, 2.4};
    merge.removed = {0, 1, 0};
    merge.snap({0, 2, 4}, d);  // both land on 2: the removed part between them is gone
    CHECK(merge.points == std::vector<double>({2}) && !merge.active());
    CutList all;
    all.points = {5};
    all.removed = {1, 1};
    CHECK(all.active() && all.keep(d).empty() && describeCuts(all, d) == L"every part removed");
    CutList j = CutList::fromJson(c.toJson());
    CHECK(j.points == c.points && j.removed == c.removed && j.lossless);
    c.lossless = false;
    c.removed = {1, 0};
    CHECK(!CutList::fromJson(c.toJson()).lossless && CutList::fromJson(c.toJson()).removed[0] == 1);
    CHECK(!CutList::fromJson(json::Value()).active());
    CHECK(describeCuts(s, d) == L"keeps 2 parts, 00:06 of 00:10");

    // 1.0.13: one In and one Out; a new one replaces the old, inner removed parts stay.
    CutList io;
    CHECK(io.inPoint(d) == 0 && io.outPoint(d) == d);
    io.setIn(2, d);
    io.setIn(3, d);  // replaces: no point left at 2
    CHECK(io.points == std::vector<double>({3}) && io.removed == std::vector<char>({1, 0}) && io.inPoint(d) == 3 && io.outPoint(d) == d);
    io.setOut(8, d);
    io.setOut(7, d);
    CHECK(io.points == std::vector<double>({3, 7}) && io.removed == std::vector<char>({1, 0, 1}) && io.kept(d) == 4);
    io.setIn(1, d);  // earlier: the part between is kept again
    CHECK(io.points == std::vector<double>({1, 7}) && io.inPoint(d) == 1 && io.outPoint(d) == 7);
    io.split(4, d);
    io.split(5, d);
    io.removed[2] = 1;  // 4-5 removed inside
    CHECK(io.innerRemoved(d) == std::vector<Range>({{4, 5}}));
    io.setOut(9, d);
    CHECK(io.points == std::vector<double>({1, 4, 5, 9}) && io.removed == std::vector<char>({1, 0, 1, 0, 1}));
    io.setIn(4.5, d);  // In inside the removed part: kept from 5
    CHECK(io.inPoint(d) == 5 && io.outPoint(d) == 9 && io.keep(d).size() == 1);
    io.setIn(9.5, d);  // at or after Out: Out goes to the end
    CHECK(io.inPoint(d) == 9.5 && io.outPoint(d) == d);
    io.setOut(2, d);  // before In: In goes to the start
    CHECK(io.inPoint(d) == 0 && io.outPoint(d) == 2 && io.points == std::vector<double>({2}));
    io.setOut(d, d);
    CHECK(!io.active() && io.points.empty());
    for (int i = 0; i < 200; i++) {  // never accumulates points
        io.setIn((i * 37 % 97) / 10.0, d);
        io.setOut((i * 53 % 101) / 10.0, d);
        CHECK(io.points.size() <= 2);
    }

    // Frame-exact filters: kept 0-2 and 5-10 (open end), half a frame of guard.
    std::vector<Range> keep{{0, 2}, {5, 10}};
    std::string vf = cutVideoFilter(keep, d, 0.02);
    CHECK(vf == "select='gte(t,-0.020000)*lt(t,1.980000)+gte(t,4.980000)',setpts='PTS-(gte(T,4.980000)*3.000000)/TB'");
    std::string af = cutAudioFilter(keep, d);
    CHECK(af.find("asplit=2") == 0 && af.find("atrim=start=0.000000:end=2.000000[eapart0]") != std::string::npos &&
          af.find("atrim=start=5.000000,asetpts=PTS-STARTPTS[eapart1]") != std::string::npos && af.find("concat=n=2:v=0:a=1") != std::string::npos);
    CHECK(cutAudioFilter({{3, 6}}, d) == "atrim=start=3.000000:end=6.000000,asetpts=PTS-STARTPTS");

    // Keyframes from ffprobe's packet list (relative to the start time; "N/A" skipped).
    auto k = parseKeyframes("1.400000,K__\n1.440000,___\nN/A,K__\n3.400000,K_\n1.400000,K__\n", 1.4);
    CHECK(k.size() == 2 && std::fabs(k[0]) < 1e-9 && std::fabs(k[1] - 2) < 1e-9);
    CHECK(nearestIn(k, 0.9) == k[0] && nearestIn(k, 1.1) == k[1] && nearestIn({}, 3.5) == 3.5);

    // AAC packets every 1024/48000 s from -1024/48000 (priming): five parts of 2 s in a row never drift.
    std::vector<CutPacket> pk;
    const double pd = 1024.0 / 48000;
    for (int i = -1; i < 48000 * 20 / 1024; i++) pk.push_back({i * pd});
    double placed = 0, at = 0, worst = 0;
    for (int part = 0; part < 5; part++) {
        double start = part * 4.0, len = 2;  // keeps 0-2, 4-6, 8-10, ...
        AudioCut ac = pickAudioPackets(pk, placed, at, start, len, part == 0);
        CHECK(ac.ok);
        if (part == 0) {
            CHECK(ac.first == -pd);  // the priming packet stays
            placed = ac.first;
        }
        worst = std::max(worst, std::fabs((placed - at) - (ac.first - start)));
        placed += ac.length;
        at += len;
        worst = std::max(worst, std::fabs(placed - at));
    }
    CHECK(worst <= pd / 2 + 1e-9);

    // The lossless plan: every stream copied, the same container, chapters and data listed as not included.
    MediaInfo m = fakeMedia(1920, 1080, "yuv420p", 0, "aac", 2, 48000);
    m.path = L"C:\\x\\clip.mp4";
    m.chapters = 3;
    StreamInfo sub;
    sub.index = 2;
    sub.type = "subtitle";
    sub.codec = "mov_text";
    m.streams.push_back(sub);
    StreamInfo data;
    data.index = 3;
    data.type = "data";
    data.codec = "bin_data";
    m.streams.push_back(data);
    CutList lc;
    lc.points = {2, 6};
    lc.removed = {0, 1, 0};
    Plan p = planLosslessCut(m, lc);
    CHECK(p.ok && p.cls == QualityClass::Copy && p.ext == L".mp4" && p.outDuration == 6 && p.cut.tracks.size() == 3);
    CHECK(p.cut.tracks[0].mode == CutTrack::Video && p.cut.tracks[1].mode == CutTrack::Packets && p.cut.tracks[2].mode == CutTrack::Subtitle);
    CHECK(hasPair(p.args, L"-map", L"0:0") && hasPair(p.args, L"-map", L"2:0") && hasPair(p.args, L"-map_metadata", L"3") && hasPair(p.args, L"-f", L"mp4"));
    CHECK(std::fabs(p.estBytes - 600000) < 1 && p.expect.size() == 3);
    bool chapterLine = false, dataLine = false;
    for (auto& l : p.lines) {
        chapterLine = chapterLine || l.find(L"chapters: NOT included") != std::wstring::npos;
        dataLine = dataLine || l.find(L"data #3 (bin_data): NOT included") != std::wstring::npos;
    }
    CHECK(chapterLine && dataLine);
    MediaInfo pcm = fakeMedia(1920, 1080, "yuv422p10le", 0, "pcm_s24le", 2, 48000, "s32");
    pcm.path = L"C:\\x\\clip.avi";
    Plan pp = planLosslessCut(pcm, lc);
    CHECK(pp.ok && pp.ext == L".mkv" && pp.cut.tracks[1].mode == CutTrack::Pcm && hasPair(pp.args, L"-f", L"matroska"));
    CHECK(!planLosslessCut(m, all).ok);

    // The exact cut: an encode with the cut filters; copying the video cannot cut it.
    ConvertSpec cs;
    cs.vcodec = VCodec::H264;
    CutList ec;
    ec.points = {1, 3};
    ec.removed = {1, 0, 1};
    ec.lossless = false;
    Plan e = planConvert(m, cs, {}, &ec);
    CHECK(e.ok && e.outDuration == 2 && anyContains(e.args, L"select='gte(t,0.980000)*lt(t,2.980000)'") && anyContains(e.args, L"atrim=start=1.000000:end=3.000000"));
    CHECK(!hasArg(e.inputArgs, L"-ss") && hasPair(e.inputArgs, L"-t", L"5.000"));  // near the start: decoded from 0, up to 2 s past the cut
    // 1.0.13: far from the start the input opens 2 s before the first kept frame, stops 2 s after the last,
    // and the filters count from there.
    m.duration = 100;
    CutList late;
    late.points = {40, 50};
    late.removed = {1, 0, 1};
    late.lossless = false;
    Plan fe = planConvert(m, cs, {}, &late);
    CHECK(fe.ok && fe.outDuration == 10 && hasPair(fe.inputArgs, L"-ss", L"38.000") && hasPair(fe.inputArgs, L"-t", L"14.000"));
    CHECK(anyContains(fe.args, L"select='gte(t,1.980000)*lt(t,11.980000)'") && anyContains(fe.args, L"atrim=start=2.000000:end=12.000000"));
    late.removed = {1, 0, 0};  // to the end: no -t, open-ended filters
    Plan fo = planConvert(m, cs, {}, &late);
    CHECK(fo.ok && hasPair(fo.inputArgs, L"-ss", L"38.000") && !hasArg(fo.inputArgs, L"-t") && anyContains(fo.args, L"select='gte(t,1.980000)'"));
    m.duration = 10;
    cs.vcodec = VCodec::Copy;
    CHECK(!planConvert(m, cs, {}, &ec).ok);
}

// 1.0.10: the 192 kHz PCM-in-MP4 regression, two-pass bitrate encodes, tuned NVENC, 10-bit H.265.
static void testQuality() {
    EncoderCaps caps;
    // The user's clip: ProRes with 192 kHz 16-bit PCM, converted to an MP4 target with audio "copy".
    MediaInfo pro = fakeMedia(2160, 3840, "yuv422p10le", 0, "pcm_s16le", 2, 192000, "s16");
    pro.streams[0].codec = "prores";
    pro.streams[1].bitsPerSample = 16;
    ConvertSpec s;
    s.vcodec = VCodec::H265;
    s.rate = RateMode::Bitrate;
    s.mbps = 13;
    s.width = 1080;
    s.height = 1920;
    Plan p = planConvert(pro, s, caps);
    CHECK(p.ok && hasPair(p.args, L"-c:1", L"aac") && !anyContains(p.args, L"pcm_"));
    CHECK(p.expect[1].sampleRate == 48000 && anyContains(p.args, L"aresample=48000:resampler=soxr"));
    CHECK(anyContains(p.warnings, L"up to 48 kHz"));
    // An explicit PCM choice in MP4 (an old preset) becomes AAC and says so; MOV keeps exact PCM at the source rate.
    s.acodec = ACodec::PCM;
    p = planConvert(pro, s, caps);
    CHECK(hasPair(p.args, L"-c:1", L"aac") && anyContains(p.warnings, L"PCM in MP4"));
    s.container = Container::MOV;
    p = planConvert(pro, s, caps);
    CHECK(hasPair(p.args, L"-c:1", L"pcm_s16le") && p.expect[1].sampleRate == 192000 && !anyContains(p.args, L"aresample"));
    s.container = Container::MP4;
    s.acodec = ACodec::Copy;
    // Remux to MP4: the PCM becomes AAC 48 kHz, never ipcm.
    RemuxSpec r;
    p = planRemux(pro, r);
    CHECK(p.ok && hasPair(p.args, L"-c:0", L"aac") && p.expect[0].sampleRate == 48000);  // ProRes cannot go in MP4: left out, listed
    // A bitrate with x265 is two-pass: pass 1 analyses to the null muxer with the same streams.
    CHECK(p.ok);
    p = planConvert(pro, s, caps);
    CHECK(p.twoPass && anyContains(p.args, L"pass=2:stats={PASSLOG}.log") && anyContains(p.pass1Args, L"pass=1:stats={PASSLOG}.log"));
    CHECK(hasPair(p.pass1Args, L"-f", L"null") && !hasArg(p.pass1Args, L"-movflags") && anyContains(p.lines, L"two-pass"));
    s.vcodec = VCodec::H264;
    p = planConvert(pro, s, caps);
    CHECK(p.twoPass && hasPair(p.args, L"-pass:0", L"2") && hasPair(p.pass1Args, L"-pass:0", L"1") && hasPair(p.args, L"-passlogfile:0", L"{PASSLOG}"));
    // Quality (CRF) mode stays one pass.
    s.rate = RateMode::Quality;
    p = planConvert(pro, s, caps);
    CHECK(!p.twoPass && p.pass1Args.empty());
    // NVENC gets lookahead, AQ and multipass only where the probe accepted them.
    caps.works["hevc_nvenc"] = true;
    s.vcodec = VCodec::H265;
    s.accel = Accel::NVENC;
    p = planConvert(pro, s, caps);
    CHECK(hasPair(p.args, L"-c:0", L"hevc_nvenc") && !hasArg(p.args, L"-spatial-aq:0") && !p.twoPass);
    caps.works["hevc_nvenc+tuned"] = true;
    p = planConvert(pro, s, caps);
    CHECK(hasPair(p.args, L"-spatial-aq:0", L"1") && hasPair(p.args, L"-multipass:0", L"fullres") && hasPair(p.args, L"-rc-lookahead:0", L"32"));
    // Downloads: "normal" takes the fast preset without the second analysis, at the matching level of a graphics
    // encoder; "high" keeps the slow one. On the CPU the CRF is the one asked for.
    ConvertSpec dl;
    dl.vcodec = VCodec::H265;
    downloadVideo(dl, 16, caps);
    CHECK(dl.speed == "fast" && dl.quality == 20 && dl.rate == RateMode::Quality);
    p = planConvert(pro, dl, caps);
    CHECK(hasPair(p.args, L"-preset:0", L"p4") && hasPair(p.args, L"-cq:0", L"21") && hasPair(p.args, L"-spatial-aq:0", L"1") && !hasArg(p.args, L"-multipass:0"));
    downloadVideo(dl, 14, caps);
    CHECK(dl.speed == "slow" && dl.quality == 14);
    dl.accel = Accel::Software;
    downloadVideo(dl, 16, caps);
    CHECK(dl.speed == "fast" && dl.quality == 16);
    s.rate = RateMode::Bitrate;
    p = planConvert(pro, s, caps);
    CHECK(hasPair(p.args, L"-temporal-aq:0", L"1") && hasPair(p.args, L"-tune:0", L"hq") && !p.twoPass);
    // H.265 from an 8-bit 4:2:0 source encodes 10-bit; H.264 and lossless keep the source depth.
    MediaInfo eight = fakeMedia(1920, 1080, "yuv420p", 0, "aac", 2, 48000);
    ConvertSpec h;
    p = planConvert(eight, h, EncoderCaps());
    CHECK(hasPair(p.args, L"-pix_fmt:0", L"yuv420p10le") && p.expect[0].depth == 10 && anyContains(p.lines, L"10-bit encode"));
    CHECK(p.cls == QualityClass::Lossy && !anyContains(p.warnings, L"Bit depth"));
    h.vcodec = VCodec::H264;
    p = planConvert(eight, h, EncoderCaps());
    CHECK(!hasArg(p.args, L"-pix_fmt:0") && p.expect[0].depth == 8);
    h.vcodec = VCodec::H265;
    h.rate = RateMode::Lossless;
    p = planConvert(eight, h, EncoderCaps());
    CHECK(p.expect[0].depth == 8);
    // 16-bit WAV from a 24-bit source is dithered; from a 16-bit source it is untouched.
    MediaInfo deep = fakeMedia(640, 360, "yuv420p", 0, "flac", 2, 48000, "s32");
    deep.streams[1].bitsPerSample = 24;
    ConvertSpec w;
    w.audio = AudioTarget::WAV;
    w.bitDepth = 16;
    p = planConvert(deep, w, caps);
    CHECK(anyContains(p.args, L"dither_method=triangular"));
    MediaInfo cd = fakeMedia(640, 360, "yuv420p", 0, "pcm_s16le", 2, 44100, "s16");
    cd.streams[1].bitsPerSample = 16;
    p = planConvert(cd, w, caps);
    CHECK(!anyContains(p.args, L"dither") && p.cls == QualityClass::Lossless);
}

static void testEdges() {
    EncoderCaps caps;
    // AAC bitrate per channel count, and the rates AAC can store.
    CHECK(aacKbpsFor(320, 2) == 320 && aacKbpsFor(320, 1) == 160 && aacKbpsFor(320, 6) == 480 && aacKbpsFor(320, 8) == 512 && aacKbpsFor(128, 6) == 192);
    CHECK(aacSampleRate(48000) == 48000 && aacSampleRate(96000) == 48000 && aacSampleRate(88200) == 44100 && aacSampleRate(44100) == 44100 && aacSampleRate(192000) == 48000 && aacSampleRate(176400) == 44100);
    // Odd frame sizes are cropped to even sides for 4:2:0 encoders, and said so.
    MediaInfo odd = fakeMedia(321, 241, "yuv420p", 0, "aac", 2, 48000);
    ConvertSpec s;
    s.vcodec = VCodec::H264;
    Plan p = planConvert(odd, s, caps);
    CHECK(p.ok && anyContains(p.args, L"crop=320:240:0:0") && anyContains(p.warnings, L"Odd frame size"));
    CHECK(p.expect.size() == 2 && p.expect[0].width == 320 && p.expect[0].height == 240 && p.expect[0].codec == "h264");
    CHECK(p.expect[1].codec == "aac");  // AAC copied
    // Lossless with a crop is no longer identical: labelled lossy.
    s.rate = RateMode::Lossless;
    p = planConvert(odd, s, caps);
    CHECK(p.cls == QualityClass::Lossy);
    // 4:4:4 keeps odd sizes.
    MediaInfo odd444 = fakeMedia(321, 241, "yuv444p", 0, "aac", 2, 48000);
    p = planConvert(odd444, s, caps);
    CHECK(!anyContains(p.args, L"crop=") && p.cls == QualityClass::Lossless);
    // A rotation tag swaps the sides FFmpeg encodes (autorotate); 720p of a portrait clip is 720 wide.
    MediaInfo rot = fakeMedia(1920, 1080, "yuv420p", -90, "aac", 2, 48000);
    s = ConvertSpec();
    s.vcodec = VCodec::H264;
    s.height = 720;
    p = planConvert(rot, s, caps);
    CHECK(anyContains(p.args, L"scale=406:720") && p.expect[0].width == 406 && p.expect[0].height == 720);
    // Filters: chain order and the rotate filter swapping sides.
    MediaInfo hd = fakeMedia(1920, 1080, "yuv420p", 0, "opus", 6, 48000);
    s = ConvertSpec();
    s.vcodec = VCodec::H265;
    s.deinterlace = 2;
    s.denoise = 1;
    s.rotate = 1;
    s.sharpen = 1;
    s.fps = 30;
    p = planConvert(hd, s, caps);
    std::wstring chain;
    for (size_t i = 0; i + 1 < p.args.size(); i++)
        if (p.args[i] == L"-filter:0") chain = p.args[i + 1];
    CHECK(chain.find(L"bwdif") == 0 && chain.find(L"hqdn3d") < chain.find(L"transpose=clock") && chain.find(L"unsharp") < chain.find(L"fps=30"));
    CHECK(p.expect[0].width == 1080 && p.expect[0].height == 1920);
    // Opus in MP4 copies; loudness forces an AAC encode that goes back to the source rate.
    s = ConvertSpec();
    s.vcodec = VCodec::H264;
    s.loudness = 2;
    p = planConvert(hd, s, caps);
    CHECK(hasPair(p.args, L"-c:1", L"aac") && anyContains(p.args, L"loudnorm=I=-16") && anyContains(p.args, L"aresample=48000"));
    CHECK(hasPair(p.args, L"-b:1", L"" + std::to_wstring(aacKbpsFor(s.aacKbps, 6)) + L"k"));
    // CHANNELS: 5.1 downmixes to stereo (exact PCM in MOV, AAC in MP4); mono becomes stereo by duplication
    // (pan, no -ac level change); a track already stereo is copied.
    s.loudness = 0;
    s.channels = 2;
    s.container = Container::MOV;
    p = planConvert(hd, s, caps);
    CHECK(hasPair(p.args, L"-ac:1", L"2") && p.expect[1].channels == 2 && p.expect[1].layout == "stereo" && startsWith(p.expect[1].codec, "pcm_"));
    CHECK(p.cls == QualityClass::Lossy && anyContains(p.lines, L"5.1 to stereo"));
    MediaInfo mono = fakeMedia(640, 360, "yuv420p", 0, "aac", 1, 44100);
    p = planConvert(mono, s, caps);
    CHECK(!hasArg(p.args, L"-ac:1") && hasPair(p.args, L"-filter:1", L"pan=stereo|c0=c0|c1=c0") && p.expect[1].channels == 2);
    s.container = Container::MP4;
    p = planConvert(mono, s, caps);
    CHECK(hasPair(p.args, L"-c:1", L"aac") && hasPair(p.args, L"-b:1", std::to_wstring(aacKbpsFor(s.aacKbps, 2)) + L"k") && anyContains(p.lines, L"mono to stereo"));
    MediaInfo st2 = fakeMedia(640, 360, "yuv420p", 0, "aac", 2, 48000);
    p = planConvert(st2, s, caps);
    CHECK(hasPair(p.args, L"-c:1", L"copy") && p.cls == QualityClass::Lossy);  // the video is encoded; the audio is untouched
    s.channels = 1;
    s.loudness = 2;
    p = planConvert(st2, s, caps);
    CHECK(hasPair(p.args, L"-ac:1", L"1") && anyContains(p.args, L"loudnorm") && p.expect[1].channels == 1 && p.expect[1].layout == "mono");
    s.loudness = 0;
    s.channels = 2;
    s.container = Container::MOV;
    // MP3 holds stereo at most and up to 48 kHz.
    MediaInfo hi = fakeMedia(640, 360, "yuv420p", 0, "flac", 6, 192000, "s32");
    hi.streams[1].bitsPerSample = 24;
    ConvertSpec a;
    a.audio = AudioTarget::MP3;
    p = planConvert(hi, a, caps);
    CHECK(hasPair(p.args, L"-ac:0", L"2") && anyContains(p.args, L"aresample=48000:resampler=soxr") && p.expect[0].channels == 2 && p.expect[0].sampleRate == 48000);
    // AAC from 192 kHz FLAC is resampled to a rate AAC stores.
    s = ConvertSpec();
    s.vcodec = VCodec::Copy;
    s.acodec = ACodec::AAC;
    p = planConvert(hi, s, caps);
    CHECK(anyContains(p.args, L"aresample=48000:resampler=soxr") && p.expect[1].sampleRate == 48000 && p.expect[1].channels == 6);
    // FLAC and WAV keep the source exactly.
    a.audio = AudioTarget::FLAC;
    p = planConvert(hi, a, caps);
    CHECK(p.cls == QualityClass::Lossless && !hasArg(p.args, L"-ar:0") && p.expect[0].sampleRate == 192000);
    a.audio = AudioTarget::WAV;
    a.bitDepth = 32;
    p = planConvert(hi, a, caps);
    CHECK(p.cls == QualityClass::Lossless);  // 24-bit integers fit 32-bit float exactly
    // Every plan describes each output stream.
    MediaInfo full;
    parseProbeJson(kProbe, full);
    ConvertSpec b;
    applyPreset(b, Preset::Balanced);
    p = planConvert(full, b, caps);
    CHECK(p.ok && p.expect.size() == (size_t)std::count(p.args.begin(), p.args.end(), L"-map"));
    RemuxSpec r;
    p = planRemux(full, r);
    CHECK(p.ok && p.expect.size() == (size_t)std::count(p.args.begin(), p.args.end(), L"-map"));
    // The verifier: right streams pass, a wrong codec or size fails.
    MediaInfo out = fakeMedia(320, 240, "yuv420p", 0, "aac", 2, 48000);
    std::vector<OutExpect> ex(2);
    ex[0].type = "video";
    ex[0].codec = "h264";
    ex[0].width = 320;
    ex[0].height = 240;
    ex[0].depth = 8;
    ex[0].chroma = "420";
    ex[1].type = "audio";
    ex[1].codec = "aac";
    ex[1].channels = 2;
    std::wstring err;
    CHECK(checkExpect(out, ex, err));
    ex[0].codec = "hevc";
    CHECK(!checkExpect(out, ex, err) && err.find(L"hevc") != std::wstring::npos);
    ex[0].codec = "h264";
    ex[0].width = 322;
    CHECK(!checkExpect(out, ex, err));
    ex[0].width = 320;
    ex[1].channels = 6;
    CHECK(!checkExpect(out, ex, err));
    ex.pop_back();
    CHECK(!checkExpect(out, ex, err));  // a stream the plan did not write
    out.streams[1].codec = "pcm_s24be";
    ex.push_back(OutExpect{"audio", "pcm_s24le"});
    CHECK(checkExpect(out, ex, err));  // byte order is the container's business
    // Filter spec round trip; the lossless preset clears every filter.
    ConvertSpec f;
    f.rotate = 2;
    f.denoise = 3;
    f.loudness = 1;
    f.deinterlace = 3;
    f.sharpen = 2;
    ConvertSpec g = ConvertSpec::fromJson(f.toJson());
    CHECK(g.rotate == 2 && g.denoise == 3 && g.loudness == 1 && g.deinterlace == 3 && g.sharpen == 2);
    applyPreset(g, Preset::Lossless);
    CHECK(!g.hasVideoFilters() && !g.loudness && !g.channels);
    // Labels for list rows.
    CHECK(codecLabel("hevc") == L"H.265" && codecLabel("pcm_s24le") == L"PCM 24-bit" && codecLabel("opus") == L"Opus");
    CHECK(resolutionLabel(1920, 1080, 60) == L"1080p60" && resolutionLabel(1080, 1920, 30) == L"1080p30" && resolutionLabel(1000, 750, 0) == L"1000x750");
    CHECK(resolutionLabel(1920, 1080, 24000.0 / 1001) == L"1080p 23.976");
    std::wstring b2 = briefMedia(out);
    CHECK(b2.find(L"H.264 240p25") == 0 && b2.find(L"00:10") != std::wstring::npos);
}

// Conversions that change the pixels or samples in ways the format names hide.
static void testLosses() {
    EncoderCaps caps;
    ConvertSpec s;
    s.vcodec = VCodec::H264;
    s.rate = RateMode::Lossless;
    s.acodec = ACodec::Copy;
    s.container = Container::MKV;
    Plan p = planConvert(fakeMedia(1920, 1080, "yuv420p", 0, "aac", 2, 48000), s, caps);
    CHECK(p.ok && p.cls == QualityClass::Lossless);
    // An alpha channel, RGB pixels and full chroma are all gone after the encode: LOSSY, and said.
    p = planConvert(fakeMedia(1920, 1080, "yuva444p10le", 0, "aac", 2, 48000), s, caps);
    CHECK(p.ok && p.cls == QualityClass::Lossy && anyContains(p.warnings, L"alpha"));
    p = planConvert(fakeMedia(1920, 1080, "gbrp", 0, "aac", 2, 48000), s, caps);
    CHECK(p.ok && p.cls == QualityClass::Lossy && anyContains(p.warnings, L"RGB"));
    // NVENC takes deep 4:4:4 as 16-bit frames and writes 10-bit: that is what the output is checked against.
    EncoderCaps nv;
    nv.works["hevc_nvenc"] = true;
    ConvertSpec h;
    h.accel = Accel::NVENC;
    h.vcodec = VCodec::H265;
    p = planConvert(fakeMedia(1920, 1080, "yuv444p10le", 0, "aac", 2, 48000), h, nv);
    CHECK(p.ok && hasPair(p.args, L"-c:0", L"hevc_nvenc") && p.expect[0].depth == 10 && p.expect[0].chroma == "444" && !anyContains(p.warnings, L"Bit depth"));
    p = planConvert(fakeMedia(1920, 1080, "yuv444p12le", 0, "aac", 2, 48000), h, nv);
    CHECK(p.ok && p.expect[0].depth == 10 && anyContains(p.warnings, L"from 12 to 10"));
    // A new rate and 16-bit dither: resampled first, dithered last, never one without the other.
    ConvertSpec w;
    w.audio = AudioTarget::WAV;
    w.bitDepth = 16;
    w.sampleRate = 44100;
    p = planConvert(fakeMedia(1920, 1080, "yuv420p", 0, "pcm_s24le", 2, 96000, "s32"), w, caps);
    bool ordered = false;
    for (auto& a : p.args) {
        size_t rate = a.find(L"44100"), dither = a.find(L"dither_method");
        ordered = ordered || (rate != a.npos && dither != a.npos && a.find(L"aresample=") < dither && rate < dither);
    }
    CHECK(p.ok && ordered && p.cls == QualityClass::Lossy && p.expect[0].sampleRate == 44100);
    // Filters and loudness are not something Remux does.
    MediaInfo m = fakeMedia(1920, 1080, "yuv420p", 0, "aac", 2, 48000);
    ConvertSpec same;
    same.container = Container::MP4;
    same.vcodec = VCodec::H264;
    same.acodec = ACodec::AAC;
    CHECK(adviseConvert(m, same).mode != Advice::Convert);
    same.rotate = 1;
    CHECK(adviseConvert(m, same).mode == Advice::Convert);
    same.rotate = 0;
    same.loudness = 1;
    CHECK(adviseConvert(m, same).mode == Advice::Convert);
    // No duration: the size is the best guess.
    m.duration = 0;
    m.size = 5000000;
    CHECK(planRemux(m, RemuxSpec()).estBytes == 5000000);
}

static void testQueue() {
    makeDirs(dataDir());
    DeleteFileW(joinPath(dataDir(), L"queue.json").c_str());
    Deps deps;
    Settings s;
    s.maxDownloads = 2;
    s.maxEncodes = 0;  // conversions stay waiting
    std::atomic<int> runs{0};
    auto task = [](TaskKind k, const wchar_t* title, const char* mode = "ok") {
        json::Value spec = json::Value::object();
        spec.set("mode", mode);
        return NewTask{k, title, spec};
    };
    auto setUp = [&](Queue& q) {
        q.setRunner(TaskKind::Download, [&](RunCtx& c) {
            runs++;
            RunResult r;
            std::string mode = c.spec()["mode"].str();
            if (mode == "hold")
                while (!c.canceled()) Sleep(5);
            r.ok = mode == "ok";
            if (mode == "fail") r.error = L"no";
            return r;
        });
        q.init(&deps, [&] { return s; }, [] { return EncoderCaps(); }, nullptr);
    };
    auto count = [](Queue& q, TaskState st) {
        int n = 0;
        for (auto& t : q.snapshot()) n += t.state == st;
        return n;
    };
    auto until = [](const std::function<bool()>& f) {
        for (int i = 0; i < 400; i++) {
            if (f()) return true;
            Sleep(5);
        }
        return false;
    };
    {
        Queue q;
        setUp(q);
        CHECK(q.add({}) == 0 && !q.busy());
        uint64_t first = q.add({task(TaskKind::Download, L"a"), task(TaskKind::Download, L"b", "fail"), task(TaskKind::Download, L"c")});
        CHECK(first != 0 && q.snapshot().size() == 3 && q.snapshot()[0].id == first);
        CHECK(until([&] { return count(q, TaskState::Done) == 2 && count(q, TaskState::Failed) == 1 && q.running() == 0; }));
        CHECK(!q.busy() && runs == 3);
        // Only failed tasks of that kind start again.
        CHECK(q.retryFailed(TaskKind::Convert) == 0 && q.retryFailed(TaskKind::Download) == 1);
        CHECK(until([&] { return runs == 4 && count(q, TaskState::Failed) == 1 && q.running() == 0; }));
        q.clearFinished(TaskKind::Download);
        CHECK(q.snapshot().size() == 1);
        // Auto-clear: only the tasks named, even one whose thread has just ended.
        uint64_t two = q.add({task(TaskKind::Download, L"d"), task(TaskKind::Download, L"e")});
        CHECK(until([&] { return count(q, TaskState::Done) == 2; }));
        q.clearFinished(std::vector<uint64_t>{two, q.snapshot()[0].id});  // the failed one stays
        CHECK(q.snapshot().size() == 2 && count(q, TaskState::Failed) == 1 && count(q, TaskState::Done) == 1);
        q.removeAll(TaskKind::Download);
        CHECK(q.snapshot().empty());
        // Waiting and paused tasks count as busy: an app update must not come between them.
        uint64_t w = q.add(TaskKind::Convert, L"w", json::Value::object());
        CHECK(q.busy() && q.running() == 0);
        q.pauseAll(TaskKind::Download);
        CHECK(count(q, TaskState::Paused) == 0);
        q.pauseAll(TaskKind::Convert);
        CHECK(count(q, TaskState::Paused) == 1 && q.busy());
        q.resumeAll(TaskKind::Convert);
        CHECK(count(q, TaskState::Waiting) == 1);
        q.cancel(w);
        CHECK(count(q, TaskState::Canceled) == 1 && !q.busy());
        q.retry(w);
        // Two run, two wait; a running one removed leaves at once, and ends.
        q.add({task(TaskKind::Download, L"1", "hold"), task(TaskKind::Download, L"2", "hold"), task(TaskKind::Download, L"3", "hold"),
               task(TaskKind::Download, L"4", "hold")});
        CHECK(until([&] { return count(q, TaskState::Running) == 2; }));
        CHECK(q.running() == 2 && count(q, TaskState::Waiting) == 3);
        q.remove(q.snapshot()[1].id);
        CHECK(q.snapshot().size() == 4);
        CHECK(until([&] { return count(q, TaskState::Running) == 2; }));  // the next one took its place
        q.shutdown();
    }
    {
        // After a restart the running ones wait again, in order; the removed one stays gone.
        s.maxDownloads = 0;
        Queue q;
        setUp(q);
        auto v = q.snapshot();
        CHECK(v.size() == 4 && count(q, TaskState::Waiting) == 4);
        CHECK(v.size() == 4 && v[0].title == L"w" && v[1].title == L"2" && v[3].title == L"4");
        q.removeAll(TaskKind::Download);
        q.removeAll(TaskKind::Convert);
        q.shutdown();
    }
    {
        Queue q;
        setUp(q);
        CHECK(q.snapshot().empty());
        q.shutdown();
    }
    // A cancel that lands while the process is starting still stops it, and the working files go.
    {
        s.maxDownloads = 1;
        const std::wstring dir = joinPath(dataDir(), L"discard"), stemName = L"My.part one.ea-1f-1";
        makeDirs(dir);
        auto left = [&] { return filesStartingWith(dir, L"My").size(); };
        auto put = [&] {
            for (auto n : {L".src.webm", L".src.f137.mp4", L".src.f251.webm.part", L".src.temp.mkv"}) writeFileAtomic(joinPath(dir, stemName + n), "x");
            writeFileAtomic(joinPath(dir, L"My.part one.mp4"), "x");  // the user's own file
        };
        std::atomic<bool> starting{false}, go{false};
        std::atomic<int> code{-5};
        Queue q;
        setUp(q);
        q.setDiscard(discardDownload);
        q.setRunner(TaskKind::Download, [&](RunCtx& c) {
            RunResult r;
            r.error = L"no";
            if (c.spec()["mode"].str() == "fail") return r;
            Process p;
            starting = true;
            while (!go) Sleep(1);
            wchar_t sys[MAX_PATH];
            GetSystemDirectoryW(sys, MAX_PATH);
            if (!p.start(joinPath(sys, L"ping.exe"), {L"-n", L"30", L"127.0.0.1"}, {}, nullptr)) return r;
            c.q.attach(c.t, &p);
            code = p.wait();
            c.q.attach(c.t, nullptr);
            return r;
        });
        auto withFiles = [&](const char* mode) {
            NewTask t = task(TaskKind::Download, L"x", mode);
            t.spec.set("outDir", dir);
            t.spec.set("stem", stemName);
            return t;
        };
        put();
        uint64_t id = q.add({withFiles("ping")});
        CHECK(until([&] { return starting.load(); }));
        q.cancel(id);
        go = true;
        CHECK(until([&] { return count(q, TaskState::Canceled) == 1 && q.running() == 0; }));
        CHECK(code == 1);
        CHECK(until([&] { return left() == 1; }) && fileExists(joinPath(dir, L"My.part one.mp4")));
        // Removed after a failure: the complete download stays, the unfinished parts go.
        put();
        id = q.add({withFiles("fail")});
        CHECK(until([&] { return count(q, TaskState::Failed) == 1 && q.running() == 0; }) && left() == 5);
        q.remove(id);
        CHECK(until([&] { return left() == 2; }) && fileExists(joinPath(dir, stemName + L".src.webm")));
        q.removeAll(TaskKind::Download);
        q.shutdown();
        removeTree(dir);
    }
}

static void testMisc() {
    CHECK(findHash("abc\n" + std::string(64, 'a') + "  yt-dlp.exe\n" + std::string(64, 'b') + " *yt-dlp_x86.exe\n", "yt-dlp.exe") == std::string(64, 'a'));
    CHECK(extractHash("Algorithm : SHA256\r\nHash      : CBA84B26E0DF5AE7F74FC66B86A95B866872A86292EBD84FA1E959927EDD93BF\r\nPath : x", "") ==
          "cba84b26e0df5ae7f74fc66b86a95b866872a86292ebd84fa1e959927edd93bf");
    CHECK(extractHash(std::string(64, 'c') + "  ./x/ffmpeg-master-latest-win64-gpl.zip", "ffmpeg-master-latest-win64-gpl.zip") == std::string(64, 'c'));
    CHECK(sha256Data("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    std::string v, z, h;
    CHECK(parseReleaseSums(std::string(64, 'd') + "  EncodeAll-Setup-1.2.3.exe\n" + std::string(64, 'e') + "  EncodeAll-1.2.3-win64.zip\n", v, z, h));
    CHECK(v == "1.2.3" && z == "EncodeAll-1.2.3-win64.zip" && h == std::string(64, 'e'));
    CHECK(compareVersions("1.0.10", "1.0.9") > 0 && compareVersions("1.0", "1.0.0") == 0 && compareVersions("0.9.9", "1.0.0") < 0);
    double sec = 0, sp = 0;
    bool end = false;
    CHECK(parseFfProgress("out_time_us=1500000", sec, sp, end) && sec == 1.5);
    CHECK(parseFfProgress("speed=2.35x", sec, sp, end) && sp > 2.34);
    CHECK(parseFfProgress("progress=end", sec, sp, end) && end);
    CHECK(isHwEncoderFailure("[h264_nvenc @ 0x1] OpenEncodeSessionEx failed: unsupported device (2)"));
    CHECK(!isHwEncoderFailure("Invalid data found when processing input"));
    CHECK(pickThumb({{"https://i.ytimg.com/vi/fOT0BUpITw8/hqdefault.jpg?sqp=-oay&rs=AOn", 336}}) == "https://i.ytimg.com/vi/fOT0BUpITw8/mqdefault.jpg");
    CHECK(pickThumb({{"https://i.ytimg.com/vi_webp/abc/maxresdefault.webp", 0}}) == "https://i.ytimg.com/vi/abc/mqdefault.jpg");
    CHECK(pickThumb({{"https://cdn.example/t_small.jpg", 120}, {"https://cdn.example/t_med.jpg", 320}, {"https://cdn.example/t_big.webp", 330}}) == "https://cdn.example/t_med.jpg");
    auto pf = parsePixFmts("Encoder libx264 [libx264 H.264]:\n    Supported pixel formats: yuv420p yuvj420p yuv422p\n");
    CHECK(pf.size() == 3 && pf[2] == "yuv422p");
    // Download names: the title, then the segment; long titles are cut on a clean edge.
    CHECK(downloadStem(L"My: clip?", L"", L"") == L"My_ clip_");
    CHECK(downloadStem(L"Talk", L"1:30", L"") == L"Talk (1.30-end)");
    CHECK(downloadStem(L"Talk", L"", L"90") == L"Talk (0-90)");
    CHECK(downloadStem(std::wstring(119, L'a') + L". b", L"", L"").size() == 119);
    CHECK(isYouTubeUrl(L"https://www.youtube.com/watch?v=x") && isYouTubeUrl(L"https://youtu.be/x") && isYouTubeUrl(L"https://music.youtube.com/x"));
    CHECK(!isYouTubeUrl(L"https://vimeo.com/1") && !isYouTubeUrl(L"https://youtube.com.evil.example/x") && !isYouTubeUrl(L"youtube.com"));
    // A video opened from a playlist or a mix comes alone; a playlist's own link and other sites stay whole.
    for (auto [in, out] : std::initializer_list<std::pair<const wchar_t*, const wchar_t*>>{
             {L"https://www.youtube.com/watch?v=abc&list=PL1&index=3", L"https://www.youtube.com/watch?v=abc"},
             {L"https://www.youtube.com/watch?list=RDabc&v=abc&start_radio=1&t=42s#x", L"https://www.youtube.com/watch?v=abc&t=42s#x"},
             {L"https://music.youtube.com/watch?v=abc&list=RDAMVMabc", L"https://music.youtube.com/watch?v=abc"},
             {L"https://YouTu.be/abc?list=PL1", L"https://YouTu.be/abc"},
             {L"https://youtu.be/abc?si=q&list=PL1&t=5", L"https://youtu.be/abc?si=q&t=5"},
             {L"https://www.youtube.com/shorts/abc?list=PL1", L"https://www.youtube.com/shorts/abc"}})
        CHECK(withoutPlaylist(in) == out);
    for (auto same : {L"https://www.youtube.com/playlist?list=PL1", L"https://www.youtube.com/watch?list=PL1", L"https://www.youtube.com/watch?v=&list=PL1",
                      L"https://www.youtube.com/embed/videoseries?list=PL1", L"https://www.youtube.com/watch?v=abc&index=3", L"https://youtu.be/?list=PL1",
                      L"https://youtu.be/abc", L"https://www.youtube.com?list=PL1", L"https://www.youtube.com/@name/videos#list=1", L"https://vimeo.com/1?v=a&list=b", L"text"})
        CHECK(withoutPlaylist(same) == same);
}

// Each section's CPU only switch is its own, and 1.0.14's app-wide one stays with Convert.
static void testSettings() {
    json::Value v = json::Value::object();
    Settings s;
    s.fromJson(v);
    CHECK(!s.dlCpu && !s.convertCpu && s.gpu == Accel::Auto && s.autoClear && !s.autoPaste);
    v.set("encoder", (int)Accel::Software);
    s.fromJson(v);
    CHECK(s.convertCpu && !s.dlCpu && s.convertEncoder() == Accel::Software && s.dlEncoder() == Accel::Auto);
    v.set("encoder", (int)Accel::QSV);
    s.fromJson(v);
    CHECK(!s.convertCpu && s.convertEncoder() == Accel::QSV && s.dlEncoder() == Accel::QSV);
    s.dlCpu = true;
    s.autoClear = false;
    s.autoPaste = true;
    s.explorerMenu = false;
    Settings t;
    t.fromJson(s.toJson());
    CHECK(t.dlEncoder() == Accel::Software && t.convertEncoder() == Accel::QSV && !t.autoClear && t.autoPaste && !t.explorerMenu);
}

// Explorer's menu, under a key of the tests' own.
static void testExplorerMenu() {
    const std::wstring root = L"Software\\EncodeAllTest", exe = L"C:\\Apps\\Encode All\\EncodeAll.exe", key = root + L"\\.mp4\\shell\\EncodeAll.Convert";
    auto read = [&](const std::wstring& k, const wchar_t* name) {
        wchar_t b[1024];
        DWORD n = sizeof b;
        return RegGetValueW(HKEY_CURRENT_USER, k.c_str(), name, RRF_RT_REG_SZ, nullptr, b, &n) == ERROR_SUCCESS ? std::wstring(b) : std::wstring();
    };
    RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
    RegSetKeyValueW(HKEY_CURRENT_USER, (root + L"\\.mkv\\shell\\Other").c_str(), nullptr, REG_SZ, L"x", 4);  // another program's
    CHECK(setExplorerMenu(true, exe, root) && setExplorerMenu(true, exe, root));
    CHECK(read(key + L"\\command", nullptr) == L"\"" + exe + L"\" \"%1\"" && read(key, L"MultiSelectModel") == L"Player");
    CHECK(read(root + L"\\.ts\\shell\\EncodeAll.Convert", nullptr).empty());  // TypeScript sources
    CHECK(setExplorerMenu(false, L"D:\\Other\\EncodeAll.exe", root) && !read(key, nullptr).empty());  // another copy's entry stays
    CHECK(setExplorerMenu(false, exe, root) && read(key, nullptr).empty());
    HKEY h = nullptr;
    CHECK(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\.mp4").c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS);  // nothing left behind
    CHECK(read(root + L"\\.mkv\\shell\\Other", nullptr) == L"x");
    RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, root.c_str());
}

// History: entries come back newest first, and clearing forgets them all (in the tests' own data folder).
static void testHistory() {
    CHECK(clearHistory() && loadHistory().empty());
    appendHistory({L"2026-12-09 10:00:00", L"one", L"https://a.example/1", L"C:\\x\\one.mp4"});
    appendHistory({L"2026-12-09 10:01:00", L"two", L"https://a.example/2", L"C:\\x\\two.mp4"});
    auto h = loadHistory();
    CHECK(h.size() == 2 && h[0].title == L"two" && h[1].url == L"https://a.example/1");
    CHECK(clearHistory() && loadHistory().empty() && clearHistory());
}

static void testUpdateMarker() {
    const std::wstring marker = joinPath(dataDir(), L"update.json");
    auto left = [&](const char* to) {
        json::Value m = json::Value::object();
        m.set("to", to);
        m.set("trials", 0);
        writeFileAtomic(marker, json::dump(m));
        AppUpdater::markHealthy();
        return fileExists(marker);
    };
    CHECK(!left(EA_VERSION));
    CHECK(left("999.0.0"));  // staged while this version runs: its own first starts still count
    DeleteFileW(marker.c_str());
}

// FFmpeg copies chapters unless told not to: a cut file must not carry the source's times.
static void testCutChapters() {
    MediaInfo m;
    m.ok = true;
    m.duration = 20;
    m.chapters = 2;
    StreamInfo v, a;
    v.type = "video", v.codec = "h264", v.pixFmt = "yuv420p", v.width = 640, v.height = 360, v.fps = 25;
    a.index = 1, a.type = "audio", a.codec = "aac", a.channels = 2, a.sampleRate = 48000, a.layout = "stereo";
    m.streams = {v, a};
    CutList cuts;
    cuts.lossless = false;
    cuts.points = {5};
    cuts.removed = {1, 0};
    CHECK(cuts.active());
    ConvertSpec s;
    s.vcodec = VCodec::H264;
    CHECK(hasPair(planConvert(m, s, {}, &cuts).args, L"-map_chapters", L"-1"));
    CHECK(hasPair(planConvert(m, s, {}).args, L"-map_chapters", L"0"));
    s.audio = AudioTarget::MP3;
    CHECK(hasPair(planConvert(m, s, {}, &cuts).args, L"-map_chapters", L"-1"));
    CHECK(!hasPair(planConvert(m, s, {}).args, L"-map_chapters", L"-1"));
}

int wmain() {
    SetConsoleOutputCP(CP_UTF8);
    // Before any test: the default folder is the real app's (its queue, log and history).
    setDataDir(joinPath(joinPath(dirName(exePath()), L"test-data"), L"unit"));
    testJson();
    testUtil();
    testProbe();
    testPixFmts();
    testCompat();
    testFormats();
    testYtArgs();
    testPlaylistLines();
    testPlans();
    testEdges();
    testQuality();
    testLosses();
    testQueue();
    testCuts();
    testMisc();
    testSettings();
    testExplorerMenu();
    testHistory();
    testUpdateMarker();
    testCutChapters();
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
