#include "runners.h"

#include <algorithm>
#include <windows.h>

#include <atomic>
#include <cmath>
#include <iterator>
#include <map>
#include <thread>

#include "../core/util.h"
#include "../dl/ytdlp.h"
#include "../media/cut.h"
#include "../media/probe.h"

namespace ea {

std::wstring tmpDir() {
    std::wstring d = joinPath(dataDir(), L"tmp");
    makeDirs(d);
    return d;
}

void cleanTmp() {
    std::wstring d = tmpDir();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(joinPath(d, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER n{{now.dwLowDateTime, now.dwHighDateTime}};
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        ULARGE_INTEGER t{{fd.ftLastWriteTime.dwLowDateTime, fd.ftLastWriteTime.dwHighDateTime}};
        // The cut editor's previews belong to the window that fetched them.
        if (startsWith(std::wstring(fd.cFileName), L"cut-") || n.QuadPart - t.QuadPart > 2ull * 24 * 3600 * 10000000) DeleteFileW(joinPath(d, fd.cFileName).c_str());
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

std::wstring downloadStem(const std::wstring& title, const std::wstring& secA, const std::wstring& secB) {
    std::wstring base = sanitizeFileName(title);
    if (base.size() > 120) {
        base.resize(120);
        if (base.back() >= 0xd800 && base.back() <= 0xdbff) base.pop_back();  // never half a surrogate pair
        while (!base.empty() && (base.back() == L'.' || base.back() == L' ')) base.pop_back();
    }
    if (!secA.empty() || !secB.empty())
        base += L" (" + replaceAll(secA.empty() ? L"0" : secA, L":", L".") + L"-" + replaceAll(secB.empty() ? L"end" : secB, L":", L".") + L")";
    return base;
}

// The Unix time a file was last written (0 if it is missing), so an analysis left waiting for hours
// is not taken as fresh: its format URLs expire.
static long long fileAgeBase(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return 0;
    ULARGE_INTEGER u;
    u.LowPart = fa.ftLastWriteTime.dwLowDateTime;
    u.HighPart = fa.ftLastWriteTime.dwHighDateTime;
    return (long long)(u.QuadPart / 10000000ULL) - 11644473600LL;
}

bool infoIsFresh(const std::wstring& infoFile) { return !infoFile.empty() && nowUnix() - fileAgeBase(infoFile) < 1800; }

json::Value makeDownloadSpec(const Settings& s, const std::wstring& url, const std::wstring& infoFile, const std::wstring& a,
                             const std::wstring& b) {
    json::Value v = json::Value::object();
    v.set("url", url);
    v.set("out", (int)s.dlOut);
    // At equal quality an H.264 source avoids a re-encode for an H.264 target; Original takes the best codec.
    v.set("preferH264", (s.dlOut == DlOut::MP4 || s.dlOut == DlOut::MOV) && !s.dlHevc);
    v.set("metadata", s.metadata);
    v.set("chapters", s.chapters);
    v.set("thumbnail", s.thumbnail);
    v.set("subs", s.subs);
    v.set("outDir", s.dlDir);
    v.set("keepAudioSource", s.keepAudioSource);
    v.set("crf", s.dlCrf);
    v.set("hevc", s.dlHevc);
    if (s.dlOut != DlOut::Original && s.dlOut != DlOut::AudioOriginal) v.set("channels", s.dlChannels);
    if (!infoFile.empty()) {
        v.set("infoFile", infoFile);
        v.set("infoTime", (long long)fileAgeBase(infoFile));  // when the link was read, not when it was started
    }
    if (!a.empty()) v.set("sectionStart", a);
    if (!b.empty()) v.set("sectionEnd", b);
    return v;
}

bool parseFfProgress(const std::string& line, double& outSec, double& speed, bool& end) {
    size_t eq = line.find('=');
    if (eq == std::string::npos) return false;
    std::string k = line.substr(0, eq), v = trim(line.substr(eq + 1));
    if (k == "out_time_us" || k == "out_time_ms") {  // both are microseconds in FFmpeg
        char* e = nullptr;
        double us = strtod(v.c_str(), &e);
        if (e != v.c_str() && us >= 0) {
            outSec = us / 1e6;
            return true;
        }
    } else if (k == "speed") {
        double x = atof(v.c_str());
        if (x > 0) {
            speed = x;
            return true;
        }
    } else if (k == "progress") {
        end = v == "end";
        return true;
    }
    return false;
}

bool isHwEncoderFailure(const std::string& t) {
    std::string l = lower(t);
    const char* keys[] = {"nvenc", "openencodesessionex", "no capable devices", "nvcuda", "cuda", "mfx", "qsv", "amf", "error while opening encoder",
                          "could not open encoder", "error initializing output stream", "hardware", "d3d11", "device creation failed"};
    for (auto k : keys)
        if (l.find(k) != std::string::npos) return true;
    return false;
}

// Releases a dependency when the runner leaves, so updates can swap it.
struct Hold {
    Deps& d;
    Dep dep;
    bool held = false;
    Hold(Deps& deps, Dep x) : d(deps), dep(x) {
        d.acquire(dep);
        held = true;
    }
    void drop() {
        if (held) d.release(dep);
        held = false;
    }
    ~Hold() { drop(); }
};

static RunResult fail(const std::wstring& e, const std::wstring& hint = L"") {
    RunResult r;
    r.error = e;
    r.hint = hint;
    return r;
}

// Empty when every tool is there; otherwise why not ("Canceled" or the failed install).
static std::wstring waitTools(RunCtx& c, std::initializer_list<Dep> deps) {
    for (Dep d : deps) {
        if (c.deps.ready(d)) continue;
        c.stage(std::wstring(L"waiting for ") + depName(d) + L" to install");
        if (!c.deps.waitReady(d, c.t.cancel)) {
            std::wstring e = c.t.cancel ? L"" : c.deps.view(d).error;
            return e.empty() ? L"Canceled" : std::wstring(depName(d)) + L" is not installed: " + e;
        }
    }
    return L"";
}

static void deleteDownloadLeftovers(const std::wstring& dir, const std::wstring& stemName) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(joinPath(dir, stemName + L".*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring n = fd.cFileName;
        std::wstring ln = lower(n);
        bool partial = ln.size() > 5 && (ln.find(L".part") != std::wstring::npos || ln.find(L".ytdl") != std::wstring::npos || ln.find(L".temp.") != std::wstring::npos);
        if (partial) DeleteFileW(joinPath(dir, n).c_str());
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static std::wstring lastLines(const std::string& text, int n) {
    auto lines = split(text, '\n');
    std::string r;
    int start = std::max(0, (int)lines.size() - n);
    for (int i = start; i < (int)lines.size(); i++)
        if (!trim(lines[i]).empty()) r += trim(lines[i]) + " ";
    return widen(trim(r));
}

static std::string hex32(unsigned v) {
    char b[16];
    snprintf(b, sizeof b, "%08X", v);
    return b;
}

// PCM codecs match whatever byte order the container stores (MP4 lpcm can read back as either).
static bool sameCodec(const std::string& a, const std::string& b) {
    if (a == b) return true;
    if (startsWith(a, "pcm_") && startsWith(b, "pcm_") && a.size() == b.size() && a.size() > 2) return a.substr(0, a.size() - 2) == b.substr(0, b.size() - 2);
    return false;
}

// Every output stream is what the plan asked for: type, codec, size, depth, chroma, channels, rate.
bool checkExpect(const MediaInfo& out, const std::vector<OutExpect>& ex, std::wstring& err) {
    err.clear();
    std::vector<const StreamInfo*> got;
    for (auto& s : out.streams)
        if (s.type != "data") got.push_back(&s);
    if (got.size() != ex.size()) {
        err = L"Output has " + std::to_wstring(got.size()) + L" streams, the plan wrote " + std::to_wstring(ex.size());
        return false;
    }
    for (size_t i = 0; i < ex.size(); i++) {
        const OutExpect& e = ex[i];
        const StreamInfo& s = *got[i];
        std::wstring at = L"stream " + std::to_wstring(i) + L" (" + widen(s.type) + L" " + widen(s.codec) + L")";
        if (s.type != e.type) err = at + L" should be " + widen(e.type);
        else if (!e.codec.empty() && !sameCodec(s.codec, e.codec)) err = at + L" should be " + widen(e.codec);
        else if (e.width && (s.width != e.width || s.height != e.height))
            err = at + L" is " + std::to_wstring(s.width) + L"x" + std::to_wstring(s.height) + L", planned " + std::to_wstring(e.width) + L"x" + std::to_wstring(e.height);
        else if (e.depth && pixFmtDepth(s.pixFmt) != e.depth) err = at + L" is " + widen(s.pixFmt) + L", planned " + std::to_wstring(e.depth) + L"-bit";
        else if (!e.chroma.empty() && pixFmtChroma(s.pixFmt) != e.chroma) err = at + L" is " + widen(s.pixFmt) + L", planned 4:" + widen(e.chroma.substr(1));
        else if (e.channels && s.channels != e.channels) err = at + L" has " + std::to_wstring(s.channels) + L" channels, planned " + std::to_wstring(e.channels);
        else if (e.sampleRate && s.sampleRate != e.sampleRate) err = at + L" is " + std::to_wstring(s.sampleRate) + L" Hz, planned " + std::to_wstring(e.sampleRate);
        else if (!e.layout.empty() && s.layout != e.layout) err = at + L" has channel layout " + (s.layout.empty() ? L"unknown" : widen(s.layout)) + L", planned " + widen(e.layout);
        else if (!e.language.empty() && lower(s.lang) != lower(e.language)) err = at + L" should have language " + widen(e.language);
        if (!err.empty()) return false;
    }
    return true;
}

// Windows of every video and audio stream decode: the start, the middle and the end (a file that opens can
// still be unplayable), and a lossless cut's joins, where a missing reference would show. Up to four windows
// run side by side. At a join any decode error fails (-xerror): the parts there are this app's own work. A
// decoder that crashes (an exception status, not an FFmpeg error) runs once more: on an unstable PC a good
// file must not be thrown away, and a broken one fails again.
static bool decodeCheck(RunCtx& c, const std::wstring& path, double dur, const std::vector<double>& joins, std::wstring& err) {
    struct Window {
        std::vector<std::wstring> args;
        std::wstring what, err;
        bool ok = true;
    };
    std::vector<Window> ws;
    auto add = [&](std::vector<std::wstring> seek, double len, bool strict, const std::wstring& what) {
        Window w;
        w.args = {L"-hide_banner", L"-nostdin", L"-v", L"error"};
        if (strict) w.args.push_back(L"-xerror");
        w.args.insert(w.args.end(), seek.begin(), seek.end());
        w.args.insert(w.args.end(), {L"-i", path, L"-map", L"0:v?", L"-map", L"0:a?", L"-t", fmtFixed(len, 3), L"-f", L"null", L"-"});
        w.what = what;
        ws.push_back(std::move(w));
    };
    bool cutStart = false;  // a lossless cut that starts after the source's start: its first GOP is checked strictly
    for (double j : joins) cutStart = cutStart || j <= 0.5;
    add({}, 5, cutStart, L"start");
    if (dur > 12) add({L"-sseof", L"-5"}, 5, false, L"end");
    if (dur > 60) add({L"-ss", fmtFixed(dur / 2, 3)}, 3, false, L"middle");
    for (double j : joins)
        if (j > 0.5 && j < dur - 0.5) add({L"-ss", fmtFixed(std::max(0.0, j - 2), 3)}, 4, true, L"the join at " + fmtDuration(j));
    ProcOpts opts;
    opts.lowPriority = c.settings.lowPriority;
    auto run = [&](Window& w) {
        for (int attempt = 0; attempt < 2; attempt++) {
            Capture r = runCapture(c.deps.ffmpeg(), w.args, opts, 300000, &c.t.cancel);
            if (c.canceled()) {
                w.ok = false;
                w.err = L"Canceled";
                return;
            }
            if (r.started && r.code == 0) return;
            bool crashed = r.started && (unsigned)r.code >= 0xC0000000u;
            if (crashed && attempt == 0) {
                c.log(L"the decoder crashed (exit 0x" + widen(hex32((unsigned)r.code)) + L"); checking again");
                continue;
            }
            std::wstring why = r.started ? lastLines(r.err, 2) : r.startError;
            if (why.empty()) why = L"FFmpeg exit code 0x" + widen(hex32((unsigned)r.code));
            w.ok = false;
            w.err = L"Output does not decode at " + w.what + L": " + why;
            return;
        }
    };
    std::atomic<size_t> next{0};
    auto work = [&] {
        for (size_t i; (i = next++) < ws.size() && !c.canceled();) run(ws[i]);
    };
    std::vector<std::thread> th;
    for (size_t i = 1; i < std::min<size_t>(ws.size(), 4); i++) th.emplace_back(work);
    work();
    for (auto& t : th) t.join();
    if (c.canceled()) {
        err = L"Canceled";
        return false;
    }
    for (auto& w : ws)
        if (!w.ok) {
            err = w.err;
            return false;
        }
    return true;
}

// A download holds the chosen formats' codecs (it may hold more: subtitles, a cover).
static bool checkCodecs(const MediaInfo& out, const std::vector<std::string>& codecs, std::wstring& err) {
    for (auto& codec : codecs)
        if (std::none_of(out.streams.begin(), out.streams.end(), [&](const StreamInfo& s) { return s.codec == codec; })) {
            err = L"Output is missing the " + widen(codec) + L" stream";
            return false;
        }
    return true;
}

// Checks a written file: it opens, `streams` accepts what it holds, the duration matches and it decodes.
// Fills `summary` with what was confirmed.
static bool verify(RunCtx& c, const std::wstring& path, double expectDur, const std::function<bool(const MediaInfo&, std::wstring&)>& streams,
                   MediaInfo& out, std::wstring& summary, std::wstring& err, const std::vector<double>& joins = {}) {
    if (!probeFile(c.deps.ffprobe(), path, out, &c.t.cancel)) {
        err = L"Output does not open: " + out.error;
        return false;
    }
    if (!streams(out, err)) return false;
    if (expectDur > 1 && out.duration > 0) {
        double tol = std::max(1.5, expectDur * 0.02);
        if (std::fabs(out.duration - expectDur) > tol) {
            err = L"Output duration " + fmtDuration(out.duration) + L" differs from the source " + fmtDuration(expectDur);
            return false;
        }
    }
    if (!decodeCheck(c, path, out.duration, joins, err)) return false;
    auto n = std::count_if(out.streams.begin(), out.streams.end(), [](const StreamInfo& s) { return s.type != "data"; });
    summary = L"verified: " + std::to_wstring(n) + L" streams, " + fmtDuration(out.duration) + L", " + fmtBytes((double)fileSize(path));
    return true;
}

static bool finalizeTmp(const std::wstring& tmp, std::wstring& finalPath) {
    // Never overwrite: if the name was taken meanwhile, pick the next free one.
    for (int i = 0; i < 5; i++) {
        if (!fileExists(finalPath) && MoveFileExW(tmp.c_str(), finalPath.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
        finalPath = uniquePath(finalPath);
    }
    return false;
}

// Runs FFmpeg for a planned job: progress, cancel, verification and the final rename.
// `inputs` replaces "-i input" (a lossless cut joins its parts).
static RunResult runFfmpegPlan(RunCtx& c, const std::wstring& input, const MediaInfo& src, const Plan& plan, std::wstring outPath, double expectDur,
                               std::wstring& finalPath, MediaInfo& outInfo, const std::vector<std::wstring>& inputs = {}) {
    std::wstring tmp = outPath + L"." + std::to_wstring(c.t.id) + L".tmp";
    DeleteFileW(tmp.c_str());
    double need = plan.estBytes > 0 ? plan.estBytes * 1.1 : (double)src.size;
    uint64_t free = freeSpace(dirName(outPath));
    if (free != UINT64_MAX && need > (double)free)
        return fail(L"Not enough disk space: needs about " + fmtBytes(need) + L", " + fmtBytes((double)free) + L" free",
                    L"Free space or pick another output folder, then Retry.");
    // A two-pass encode keeps its pass log in the temp folder, where FFmpeg runs (a relative name needs
    // no escaping inside x265-params).
    std::wstring passLog = L"ea-pass-" + std::to_wstring(c.t.id);
    auto fullPath = [](const std::wstring& path) {
        wchar_t buf[32768];
        DWORD n = GetFullPathNameW(path.c_str(), 32768, buf, nullptr);
        return n > 0 && n < 32768 ? std::wstring(buf, n) : path;
    };
    // FFmpeg runs in the temp folder for two passes: every path it gets is absolute.
    std::wstring inPath = plan.twoPass ? fullPath(input) : input, outFile = plan.twoPass ? fullPath(tmp) : tmp;
    auto passArgs = [&](const std::vector<std::wstring>& planArgs, const std::wstring& out) {
        std::vector<std::wstring> a = {L"-hide_banner", L"-nostdin", L"-y", L"-v", L"error", L"-progress", L"pipe:1", L"-nostats", L"-stats_period", L"0.5"};
        if (inputs.empty()) {
            a.insert(a.end(), plan.inputArgs.begin(), plan.inputArgs.end());
            a.insert(a.end(), {L"-i", inPath});
        }
        else a.insert(a.end(), inputs.begin(), inputs.end());
        for (auto& x : planArgs) a.push_back(replaceAll(x, L"{PASSLOG}", passLog));
        a.push_back(out);
        return a;
    };
    auto removePassLogs = [&] {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(joinPath(tmpDir(), passLog + L"*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do DeleteFileW(joinPath(tmpDir(), fd.cFileName).c_str());
        while (FindNextFileW(h, &fd));
        FindClose(h);
    };
    double dur = expectDur > 0 ? expectDur : src.duration;
    std::string errText;
    std::mutex em;
    ProcOpts opts;
    opts.lowPriority = c.settings.lowPriority;
    if (plan.twoPass) opts.cwd = tmpDir();
    ULONGLONG t0 = GetTickCount64();
    std::wstring startErr;
    int passes = plan.twoPass ? 2 : 1;
    int code = 0;
    for (int pass = 0; pass < passes && code == 0; pass++) {
        double outSec = 0, speed = 0;
        bool end = false;
        if (passes == 2) c.stage(std::wstring(L"encoding") + (plan.encoder.empty() ? L"" : L" (" + plan.encoder + L")") + L", pass " + std::to_wstring(pass + 1) + L" of 2");
        auto args = pass == 0 && passes == 2 ? passArgs(plan.pass1Args, L"NUL") : passArgs(plan.args, outFile);
        code = c.run(c.deps.ffmpeg(), args, opts,
                     [&](const std::string& line, bool isErr) {
                         if (isErr) {
                             std::lock_guard<std::mutex> lk(em);
                             if (errText.size() < 65536) errText += line + "\n";
                             c.log(widen(line));
                             return;
                         }
                         if (parseFfProgress(line, outSec, speed, end) && startsWith(line, "progress")) {
                             double p = dur > 0 ? std::clamp(outSec / dur, 0.0, 1.0) : -1;
                             double eta = (speed > 0 && dur > 0) ? (dur - outSec) / speed : -1;
                             if (passes == 2 && p >= 0) {
                                 p = (pass + p) / 2;
                                 if (pass == 0 && eta >= 0) eta += dur / speed;  // the second pass takes about as long again
                             }
                             std::wstring sp = speed > 0 ? fmtFixed(speed, speed < 10 ? 2 : 1) + L"x" : L"";
                             c.progress(p, eta, sp);
                         }
                     },
                     &startErr);
    }
    if (plan.twoPass) removePassLogs();
    if (c.canceled()) {
        DeleteFileW(tmp.c_str());
        return fail(L"Canceled");
    }
    if (code != 0) {
        DeleteFileW(tmp.c_str());
        RunResult r = fail(startErr.empty() ? L"FFmpeg failed: " + lastLines(errText, 4) : startErr);
        std::string l = lower(errText);
        if (contains(l, "no space left") || contains(l, "disk full")) r.hint = L"The disk is full. Free space, then Retry.";
        else if (contains(l, "invalid data found") || contains(l, "moov atom not found")) r.hint = L"The source file is damaged or incomplete.";
        else if (contains(l, "permission denied")) r.hint = L"The output folder is not writable. Pick another folder.";
        else r.hint = L"Open the log for FFmpeg's full message.";
        if (isHwEncoder(narrow(plan.encoder)) && isHwEncoderFailure(errText) && !c.t.triedSoftware) {
            c.t.triedSoftware = true;
            c.log(L"Hardware encoder failed; retrying with the software encoder.");
            r.retryNow = true;
        }
        return r;
    }
    c.stage(L"verifying");
    std::wstring summary, verr;
    c.log(L"verifying " + std::to_wstring(plan.expect.size()) + L" streams against the plan, then decoding the start and the end");
    std::vector<double> joins;  // a lossless cut's joins, on the output timeline
    if (plan.cut.active()) {
        double at = 0;
        if (plan.cut.keep.front().first > 0.0005) joins.push_back(0);
        for (size_t k = 0; k + 1 < plan.cut.keep.size(); k++) joins.push_back(at += plan.cut.keep[k].second - plan.cut.keep[k].first);
    }
    if (!verify(c, tmp, dur, [&](const MediaInfo& m, std::wstring& e) { return checkExpect(m, plan.expect, e); }, outInfo, summary, verr, joins)) {
        DeleteFileW(tmp.c_str());
        if (c.canceled()) return fail(L"Canceled");
        return fail(L"Verification failed: " + verr, L"Nothing was kept. Open the log, then Retry.");
    }
    finalPath = outPath;
    if (!finalizeTmp(tmp, finalPath)) {
        DeleteFileW(tmp.c_str());
        return fail(L"Could not rename the finished file into place.");
    }
    double secs = (GetTickCount64() - t0) / 1000.0;
    c.log(summary + L" in " + fmtDuration(secs));
    RunResult r;
    r.ok = true;
    r.result = briefMedia(outInfo) + L"  \u00b7  verified";
    return r;
}

// ---------- lossless cut ----------
// Each stream is cut on its own, so no stream's timing decides where another one ends: the video from a
// keyframe up to the next part's keyframe (whole GOPs, counted in decode order), the audio on the packets
// that keep it gapless and in sync (pickAudioPackets), PCM to the sample, subtitles by their cue times.
// The parts go to NUT files (exact timestamps for every codec), then one copy joins them with the
// source's metadata into the final file, which is verified like every other output.

namespace {
struct ProbePacket {
    double pts = 0;
    bool key = false;
};
std::wstring secs(double v) { return fmtFixed(v, 6); }
// The packets of one stream inside `intervals` (ffprobe -read_intervals, absolute times), in file order.
bool probePackets(RunCtx& c, const std::wstring& input, int index, const std::wstring& intervals, double startTime, std::vector<ProbePacket>& out,
                  std::wstring& err) {
    Capture r = runCapture(c.deps.ffprobe(), {L"-v", L"error", L"-select_streams", std::to_wstring(index), L"-read_intervals", intervals,
                                              L"-show_entries", L"packet=pts_time,flags", L"-of", L"csv=p=0", input},
                           {}, 3600000, &c.t.cancel);
    if (c.canceled()) {
        err = L"Canceled";
        return false;
    }
    if (!r.started || r.code != 0) {
        err = L"Could not read the packets of stream #" + std::to_wstring(index) + L": " + (r.started ? lastLines(r.err, 2) : r.startError);
        return false;
    }
    out.clear();
    size_t i = 0;
    while (i < r.out.size()) {
        size_t e = r.out.find('\n', i);
        if (e == std::string::npos) e = r.out.size();
        std::string line = r.out.substr(i, e - i);
        i = e + 1;
        char* end = nullptr;
        double t = strtod(line.c_str(), &end);
        if (end == line.c_str() || !std::isfinite(t)) continue;
        size_t comma = line.find(',');
        out.push_back({t - startTime, comma != std::string::npos && line.find('K', comma) != std::string::npos});
    }
    return true;
}
// An ffprobe read interval from `from` to `to` (relative seconds; from the file's start when from <= 0).
std::wstring span(double from, double to, double startTime) { return (from <= 0 ? L"" : secs(from + startTime)) + L"%" + secs(to + startTime); }
std::string concatPath(const std::wstring& p) { return "'" + narrow(replaceAll(p, L"'", L"'\\''")) + "'"; }
}  // namespace

// LOSSLESS cuts land on keyframes. Points saved before the editor had read the keyframes go to the
// nearest one here (read near each point, or across the whole file when a GOP is longer than that).
static bool snapCutToKeyframes(RunCtx& c, const std::wstring& input, const MediaInfo& mi, CutList& cuts, std::wstring& err) {
    const StreamInfo* v = mi.video();
    if (!v || cuts.points.empty()) return true;
    const double st = mi.startTime;
    auto keysIn = [&](const std::wstring& iv, std::vector<double>& keys) {
        std::vector<ProbePacket> pk;
        if (!probePackets(c, input, v->index, iv, st, pk, err)) return false;
        keys.clear();
        for (auto& p : pk)
            if (p.key) keys.push_back(p.pts);
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end(), [](double a, double b) { return std::fabs(a - b) < 1e-6; }), keys.end());
        return true;
    };
    const double window = 20;
    std::wstring iv;
    for (double p : cuts.points) iv += (iv.empty() ? L"" : L",") + span(p - window, p + window, st);
    std::vector<double> keys;
    if (!keysIn(iv, keys)) return false;
    bool close = !keys.empty();
    for (double p : cuts.points) close = close && std::fabs(nearestIn(keys, p) - p) < window;
    if (!close && !keysIn(span(0, mi.duration + 1, st), keys)) return false;
    if (keys.empty()) {
        err = L"No keyframes could be read in the video.";
        return false;
    }
    auto before = cuts.points;
    cuts.snap(keys, mi.duration);
    if (cuts.points != before) c.log(L"cut: points moved to the nearest keyframes");
    return true;
}

static RunResult runLosslessCut(RunCtx& c, const std::wstring& input, const MediaInfo& mi, const Plan& plan, const std::wstring& outPath,
                                std::wstring& finalPath, MediaInfo& outInfo) {
    const CutJob& job = plan.cut;
    const auto& keep = job.keep;
    const int parts = (int)keep.size();
    const double st = mi.startTime;
    auto atEnd = [&](int k) { return k == parts - 1 && keep[k].second >= mi.duration - 1e-6; };
    uint64_t free = freeSpace(dirName(outPath));
    if (free != UINT64_MAX && plan.estBytes * 2.1 > (double)free)
        return fail(L"Not enough disk space: the cut needs about " + fmtBytes(plan.estBytes * 2.1) + L" while it works, " + fmtBytes((double)free) +
                        L" free",
                    L"Free space or pick another output folder, then Retry.");
    std::vector<std::wstring> temps;
    struct Cleanup {
        std::vector<std::wstring>& f;
        ~Cleanup() {
            for (auto& x : f) DeleteFileW(x.c_str());
        }
    } cleanup{temps};
    std::wstring base = outPath + L"." + std::to_wstring(c.t.id) + L".cut";
    ProcOpts opts;
    opts.lowPriority = c.settings.lowPriority;
    std::wstring err;
    auto ff = [&](std::vector<std::wstring> args) {
        std::vector<std::wstring> a = {L"-hide_banner", L"-nostdin", L"-y", L"-v", L"error"};
        a.insert(a.end(), args.begin(), args.end());
        std::string errText;
        std::mutex em;
        std::wstring startErr;
        int code = c.run(c.deps.ffmpeg(), a, opts,
                         [&](const std::string& line, bool isErr) {
                             if (!isErr) return;
                             std::lock_guard<std::mutex> lk(em);
                             if (errText.size() < 65536) errText += line + "\n";
                             c.log(widen(line));
                         },
                         &startErr);
        if (c.canceled()) err = L"Canceled";
        else if (code != 0) err = startErr.empty() ? L"FFmpeg failed while cutting: " + lastLines(errText, 3) : startErr;
        return !c.canceled() && code == 0;
    };
    const std::wstring dropEarly = L"noise=drop=lt(pts*tb\\,0)";  // packets the seek returned from before the cut
    const int steps = parts * (int)job.tracks.size();
    int step = 0;
    std::vector<std::wstring> inputs;
    for (size_t ti = 0; ti < job.tracks.size(); ti++) {
        const CutTrack& t = job.tracks[ti];
        const std::wstring idx = std::to_wstring(t.index);
        const wchar_t* what = t.mode == CutTrack::Video ? L"video" : t.mode == CutTrack::Subtitle ? L"subtitles" : L"audio";
        std::string list = "ffconcat version 1.0\n";
        double offset = 0;  // where the first part starts on the output timeline (a stream that starts late, AAC priming)
        auto entry = [&](const std::wstring& file, double duration, bool inpoint) {
            list += "file " + concatPath(file) + "\n";
            if (inpoint) list += "inpoint 0\n";
            if (duration > 0) list += "duration " + narrow(secs(duration)) + "\n";
        };
        // NUT keeps every timestamp exactly; it cannot hold subtitles, which go in their own kind of file.
        const bool movText = t.mode == CutTrack::Subtitle && t.codec == "mov_text";
        const std::wstring partFmt = t.mode != CutTrack::Subtitle ? L"nut" : movText ? L"mp4" : L"matroska";
        auto partFile = [&](int k) {
            std::wstring f = base + L"-s" + idx + L"-p" + std::to_wstring(k) + (t.mode != CutTrack::Subtitle ? L".nut" : movText ? L".mp4" : L".mkv");
            temps.push_back(f);
            return f;
        };
        // Part k of this stream into its own file. From the start of the file nothing is dropped; anywhere
        // else `seek` is where to open the input, and the packets it returns from before the cut are left out.
        struct Piece {
            bool fromStart = true;
            double seek = 0, length = 0;  // length 0: to the end
            long long frames = -1;        // video: this many packets instead
        };
        auto extract = [&](int k, const Piece& p, std::wstring& file) {
            const bool pcm = t.mode == CutTrack::Pcm;  // decoded: trimmed to the sample
            file = partFile(k);
            std::vector<std::wstring> args;
            if (!p.fromStart) args.insert(args.end(), {L"-ss", secs(p.seek)});
            args.insert(args.end(), {L"-i", input, L"-map", L"0:" + idx, L"-c", pcm ? widen(t.codec) : L"copy"});
            if (!p.fromStart && !pcm) args.insert(args.end(), {L"-bsf:0", dropEarly});
            if (p.frames >= 0) args.insert(args.end(), {L"-frames:0", std::to_wstring(p.frames)});
            if (p.length > 0) args.insert(args.end(), {L"-t", secs(p.length)});  // counts from the cut (or the file's start)
            args.insert(args.end(), {L"-f", partFmt, file});
            return ff(args);
        };
        auto stepStage = [&](int k) {
            c.stage(L"cutting " + std::wstring(what) + L" #" + idx + L", part " + std::to_wstring(k + 1) + L" of " + std::to_wstring(parts));
            c.progress(steps ? 0.85 * step / steps : 0, -1, L"");
            step++;
        };
        // A stream from the very start of the file: where its first packet is (a late start, a priming packet).
        auto firstPts = [&](double& v) {
            std::vector<ProbePacket> pk;
            if (!probePackets(c, input, t.index, L"%+#32", st, pk, err)) return false;
            if (pk.empty()) {
                v = 0;
                return true;
            }
            v = pk[0].pts;
            for (auto& p : pk) v = std::min(v, p.pts);
            return true;
        };
        if (t.mode == CutTrack::Video) {
            for (int k = 0; k < parts; k++) {
                stepStage(k);
                double a = keep[k].first, b = keep[k].second, len = b - a;
                bool fromStart = a <= 0.0005;
                // Whole GOPs: from the keyframe at the cut up to the next part's keyframe in decode order. Frames
                // that come after that keyframe in decode order but show before it (open GOPs) need it, so they stay out.
                long long frames = -1;
                const double tol = 0.002;
                if (!atEnd(k) || !fromStart) {
                    std::vector<ProbePacket> pk;
                    if (!probePackets(c, input, t.index, span(a - 1, atEnd(k) ? a + 1 : b + 2, st), st, pk, err)) return fail(err);
                    size_t ia = 0, ib = pk.size();
                    if (!fromStart) {
                        ia = pk.size();
                        for (size_t i = 0; i < pk.size(); i++)
                            if (pk[i].key && std::fabs(pk[i].pts - a) <= tol) {
                                ia = i;
                                break;
                            }
                        if (ia == pk.size())
                            return fail(L"The cut at " + fmtFixed(a, 3) + L" s is not on a keyframe of this file.", L"Open the cut editor again: it shows the keyframes.");
                    }
                    if (!atEnd(k)) {
                        ib = pk.size();
                        for (size_t i = ia + 1; i < pk.size(); i++)
                            if (pk[i].key && std::fabs(pk[i].pts - b) <= tol) {
                                ib = i;
                                break;
                            }
                        if (ib == pk.size())
                            return fail(L"The cut at " + fmtFixed(b, 3) + L" s is not on a keyframe of this file.", L"Open the cut editor again: it shows the keyframes.");
                        frames = 0;  // from the start of the file nothing is dropped, so every packet counts
                        for (size_t i = ia; i < ib; i++)
                            if (fromStart || pk[i].pts >= a - tol) frames++;
                    }
                }
                std::wstring f;
                if (!extract(k, {fromStart, a - 0.0005, 0, frames}, f)) return fail(err);
                if (fromStart && !firstPts(offset)) return fail(err);
                entry(f, atEnd(k) ? 0 : len - (fromStart ? offset : 0), false);
            }
        } else if (t.mode == CutTrack::Pcm || t.mode == CutTrack::Subtitle) {
            const bool sub = t.mode == CutTrack::Subtitle;
            for (int k = 0; k < parts; k++) {
                stepStage(k);
                double a = keep[k].first, len = atEnd(k) ? 0 : keep[k].second - a;
                bool fromStart = a <= 0.0005;
                if (fromStart && !sub && !firstPts(offset)) return fail(err);
                std::wstring f;
                if (!extract(k, {fromStart, a, len}, f)) return fail(err);
                // Cues keep their place in the part (not moved to its start).
                entry(f, len > 0 && fromStart ? len - offset : len, sub);
            }
        } else {
            // Packets near every cut, then the parts: the audio's own timeline (`placed`) follows the picture's (`at`).
            std::wstring iv;
            for (int k = 0; k < parts; k++) {
                double a = keep[k].first, b = keep[k].second;
                iv += (iv.empty() ? L"" : L",") + (a <= 0.0005 ? std::wstring(L"%+#32") : span(a - 1, a + 1, st));
                if (!atEnd(k)) iv += L"," + span(b - 1, b + 1, st);
            }
            std::vector<ProbePacket> raw;
            if (!probePackets(c, input, t.index, iv, st, raw, err)) return fail(err);
            std::vector<CutPacket> pk;
            for (auto& p : raw) pk.push_back({p.pts});
            std::sort(pk.begin(), pk.end(), [](const CutPacket& x, const CutPacket& y) { return x.pts < y.pts; });
            pk.erase(std::unique(pk.begin(), pk.end(), [](const CutPacket& x, const CutPacket& y) { return std::fabs(x.pts - y.pts) < 1e-7; }), pk.end());
            double placed = 0, at = 0;
            for (int k = 0; k < parts; k++) {
                stepStage(k);
                double a = keep[k].first, len = keep[k].second - a;
                bool fromStart = a <= 0.0005;
                AudioCut ac = pickAudioPackets(pk, placed, at, a, atEnd(k) ? 0 : len, fromStart);
                if (!ac.ok) return fail(L"Audio #" + idx + L" has no packets near the cut at " + fmtFixed(a, 3) + L" s.");
                if (fromStart) placed = offset = ac.first;
                std::wstring f;
                // Stops before the packet that starts the next part (copied packets stop by their timestamps).
                if (!extract(k, {fromStart, ac.first - 0.0001, ac.length > 0 && fromStart ? ac.first + ac.length : ac.length}, f)) return fail(err);
                entry(f, ac.length, false);
                placed += ac.length;
                at += len;
            }
        }
        std::wstring listFile = base + L"-s" + idx + L".txt";
        temps.push_back(listFile);
        if (!writeFileAtomic(listFile, list)) return fail(L"Cannot write the cut list beside the output.");
        if (std::fabs(offset) > 1e-6) inputs.insert(inputs.end(), {L"-itsoffset", secs(offset)});
        inputs.insert(inputs.end(), {L"-f", L"concat", L"-safe", L"0", L"-i", listFile});
        c.log(L"cut " + std::wstring(what) + L" #" + idx + L": " + std::to_wstring(parts) + L" parts" +
              (std::fabs(offset) > 1e-6 ? L", starts at " + fmtFixed(offset, 3) + L" s" : L""));
    }
    inputs.insert(inputs.end(), {L"-i", input});
    c.stage(L"joining the parts");
    c.progFrom = 0.85;
    c.progSpan = 0.15;
    RunResult r = runFfmpegPlan(c, input, mi, plan, outPath, plan.outDuration, finalPath, outInfo, inputs);
    c.progFrom = 0;
    c.progSpan = 1;
    return r;
}

// ---------- download ----------

RunResult runDownload(RunCtx& c) {
    json::Value sp = c.spec();  // copy: the UI thread reads the task's spec under the queue lock
    std::wstring url = sp["url"].wstr();
    if (sp["followDownloadSettings"].boolean()) {
        // Snapshot once when a worker actually starts, not when Start All submits it.
        // Retries and interrupted downloads keep exactly that snapshot.
        auto current = makeDownloadSpec(c.settings, url, L"", L"", L"");
        current.set("channels", c.settings.dlChannels);
        current.set("followDownloadSettings", false);
        for (auto& kv : current.o) c.specSet(kv.first, kv.second);
        sp = c.spec();
        c.saveSpec();
    }
    DlOut out = (DlOut)std::clamp((int)sp["out"].num(0), 0, 5);
    if (auto why = waitTools(c, {Dep::YtDlp, Dep::FFmpeg, Dep::Deno}); !why.empty()) return fail(why);
    Hold hy(c.deps, Dep::YtDlp), hf(c.deps, Dep::FFmpeg), hd(c.deps, Dep::Deno);
    const std::wstring ytVersion = c.deps.view(Dep::YtDlp).version;  // held: it does not change while this runs
    DlOptions o;
    o.cookiesBrowser = c.settings.cookiesBrowser;
    o.cookiesFile = c.settings.cookiesFile;
    o.deno = c.deps.deno();
    o.ffmpegDir = c.deps.ffmpegDir();
    ProcOpts popts;
    popts.env = {{L"PYTHONIOENCODING", L"utf-8"}, {L"PYTHONUTF8", L"1"}};
    popts.pathPrepend = {c.deps.ffmpegDir(), dirName(c.deps.deno())};
    popts.lowPriority = c.settings.lowPriority;  // yt-dlp starts FFmpeg itself

    auto handleYtError = [&](const std::string& errText) -> RunResult {
        std::wstring msg, hint;
        DlError e = classifyError(errText, msg, hint);
        RunResult r = fail(msg.empty() ? L"yt-dlp failed" : msg, hint);
        const bool refused = contains(lower(errText), "http error 403");
        if (e == DlError::Extraction && !c.t.triedUpdate) {
            c.stage(L"site changed: updating yt-dlp");
            hy.drop();
            std::wstring note;
            auto update = c.deps.updateYtDlpNow(ytVersion, c.settings.nightlyFallback, note);
            c.log(note);
            c.t.triedUpdate = update != Deps::YtUpdate::Staged;  // a staged one is not in use yet: look again next time
            if (update == Deps::YtUpdate::Newer) {
                c.specSet("infoFile", "");
                r.retryNow = true;
            } else if (update == Deps::YtUpdate::Staged) {
                c.specSet("infoFile", "");
                r.retryAfterMs = 30000 * (c.t.autoRetries + 1);
                r.hint = L"A newer yt-dlp is ready and takes over once the other running downloads finish. Retry then.";
            } else if (refused) {
                // A refused stream URL is often a one-off: read the link again (fresh URLs) and retry, twice at most.
                c.specSet("infoFile", "");
                r.retryAfterMs = 4000 * (c.t.autoRetries + 1);
                r.hint = L"The site refused the stream (HTTP 403). Encode All reads the link again and retries.";
            } else {
                r.hint = L"yt-dlp is already the newest build and still cannot read this page. Try again later; the fix usually ships within days.";
            }
        } else if (e == DlError::Network) {
            r.retryAfterMs = 5000 * (c.t.autoRetries + 1);
        } else if (e == DlError::Extraction && refused) {
            c.specSet("infoFile", "");  // yt-dlp was updated on an earlier try: fresh URLs are all that is left
            r.retryAfterMs = 4000 * (c.t.autoRetries + 1);
        } else if (e == DlError::Format && !c.t.triedUpdate) {
            c.t.triedUpdate = true;
            c.specSet("infoFile", "");
            r.retryNow = true;
        }
        return r;
    };

    // 1. Info (reuse the analysis if it is fresh: format URLs expire after a few hours).
    std::string infoText;
    std::wstring infoFile = sp["infoFile"].wstr();
    bool fresh = !infoFile.empty() && fileExists(infoFile) && nowUnix() - sp["infoTime"].integer(0) < 1800 && readFile(infoFile, infoText);
    if (!fresh) {
        c.stage(L"reading video info");
        std::string errText;
        std::mutex em;
        std::wstring startErr;
        int code = c.run(c.deps.ytdlp(), buildInfoArgs(url, false, o.deno, &o), popts,
                         [&](const std::string& line, bool) {
                             std::lock_guard<std::mutex> lk(em);
                             errText += line + "\n";
                             c.log(widen(line));
                         },
                         &startErr, &infoText);
        if (c.canceled()) return fail(L"Canceled");
        if (code != 0) return startErr.empty() ? handleYtError(errText) : fail(startErr);
        infoFile = joinPath(tmpDir(), L"info-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(c.t.id) + L".json");
        writeFileAtomic(infoFile, infoText);
        c.specSet("infoFile", infoFile);
        c.specSet("infoTime", (long long)nowUnix());
    }
    YtResult yr = parseYtJson(infoText);
    if (!yr.ok) return fail(yr.error);
    if (yr.playlist) return fail(L"This link is a playlist; analyse it to choose entries.");
    DlPrefs prefs;
    prefs.out = out;
    prefs.preferH264 = sp["preferH264"].boolean(true);
    prefs.crf = std::clamp((int)sp["crf"].num(16), 0, 51);
    prefs.hevc = sp["hevc"].boolean(false);
    prefs.channels = out == DlOut::Original || out == DlOut::AudioOriginal ? 0 : std::clamp((int)sp["channels"].num(0), 0, 2);
    Selection sel = selectFormats(yr.info, prefs);
    if (!sel.ok) return fail(sel.error);
    c.setTitle(widen(yr.info.title));
    c.log(L"formats: " + widen(sel.formatSpec()) + L"  " + sel.summary);
    for (auto& n : sel.notes) c.log(n);

    // 2. Output name, fixed on the first run so a resume continues the same .part files.
    std::wstring outDir = sp["outDir"].wstr();
    if (outDir.empty()) outDir = c.settings.dlDir;
    if (!makeDirs(outDir)) return fail(L"Cannot create the output folder " + outDir);
    std::wstring finalExt = sel.finalExt.empty() ? sel.ext : sel.finalExt;
    std::wstring secA = sp["sectionStart"].wstr(), secB = sp["sectionEnd"].wstr();
    // A cut made in the cut editor applies to the whole video, once it is here.
    CutList cuts = CutList::fromJson(sp["cuts"]);
    const bool cut = cuts.active();
    if (cut) secA.clear(), secB.clear();
    if (out == DlOut::Original || out == DlOut::AudioOriginal) cuts.lossless = true;  // nothing is re-encoded there
    else if (dlOutIsAudio(out)) cuts.lossless = false;                                // the sound is written again anyway: cut to the sample
    const std::wstring wholeStem = downloadStem(widen(yr.info.title), secA, secB);
    const std::wstring titleStem = wholeStem + (cut ? kCutSuffix : L"");  // the published name
    std::wstring stemName = sp["stem"].wstr();
    if (stemName.empty()) {
        std::wstring base = titleStem + L".ea-" + std::to_wstring(c.t.id);  // the working name: unique per task
        std::wstring cand = base;
        for (int i = 1; i < 10000; i++) {
            bool taken = fileExists(joinPath(outDir, cand + finalExt)) || fileExists(joinPath(outDir, cand + L".src" + sel.ext));
            if (!taken) break;
            cand = base + L" (" + std::to_wstring(i) + L")";
        }
        stemName = cand;
        c.specSet("stem", stemName);
        c.saveSpec();
    }
    // 3. Disk space: the parts plus the merged file.
    double need = sel.estBytes * 2.1;
    if (out == DlOut::AudioWAV) need += yr.info.duration * 48000 * 2 * 4;
    uint64_t freeB = freeSpace(outDir);
    if (need > 0 && freeB != UINT64_MAX && need > (double)freeB)
        return fail(L"Not enough disk space: needs about " + fmtBytes(need) + L", " + fmtBytes((double)freeB) + L" free", L"Free space or change the folder, then Retry.");

    // 4. Download (bit-for-bit; merging and remuxing copy streams).
    o.url = url;
    o.infoJsonPath = infoFile;
    o.outDir = outDir;
    // A download that is cut or converted afterwards gets a ".src" name so the result can take the plain one.
    const bool working = sel.needsConvert || cut;
    std::wstring dlStem = working ? stemName + L".src" : stemName;
    o.outStem = dlStem;
    o.sel = sel;
    o.audioExtract = dlOutIsAudio(out);
    o.metadata = sp["metadata"].boolean(true);
    o.chapters = sp["chapters"].boolean(true) && yr.info.chapters > 0;
    o.thumbnail = sp["thumbnail"].boolean(false);
    o.subs = sp["subs"].boolean(false) && yr.info.hasSubs;
    o.fragments = c.settings.fragments;
    o.sectionStart = secA;
    o.sectionEnd = secB;
    o.pathFile = joinPath(tmpDir(), L"path-" + std::to_wstring(c.t.id) + L"-" + std::to_wstring(GetTickCount64()) + L".txt");
    DeleteFileW(o.pathFile.c_str());
    c.setClass(QualityClass::Copy);
    c.stage(L"downloading");
    std::map<std::string, std::pair<double, double>> parts;  // format id -> done, total
    double vBytes = sel.v.bytes(yr.info.duration), aBytes = sel.audioId.empty() ? 0 : sel.a.bytes(yr.info.duration);
    std::string errText;
    std::mutex em;
    std::wstring startErr;
    int code = c.run(c.deps.ytdlp(), buildDownloadArgs(o), popts,
                     [&](const std::string& line, bool isErr) {
                         DlProgress p;
                         if (parseProgressLine(line, p)) {
                             if (p.isDownload) {
                                 parts[p.formatId] = {p.done, p.total};
                                 double done = 0, total = 0;
                                 bool known = true;
                                 for (auto& kv : parts) {
                                     done += std::max(0.0, kv.second.first);
                                     if (kv.second.second > 0) total += kv.second.second;
                                     else known = false;
                                 }
                                 // Formats not started yet still count toward the total.
                                 if (!sel.audioId.empty() && parts.size() < 2) total += parts.count(sel.videoId) ? aBytes : vBytes;
                                 double frac = (known && total > 0) ? std::clamp(done / total, 0.0, 1.0) : -1;
                                 std::wstring speed = p.speed > 0 ? fmtBytes(p.speed) + L"/s" : L"";
                                 double eta = (p.speed > 0 && total > done) ? (total - done) / p.speed : p.eta;
                                 if (frac < 0 && p.done > 0) speed = fmtBytes(done) + (speed.empty() ? L"" : L"  " + speed);
                                 c.progress(frac, eta, speed);
                             } else if (p.isPost && p.status == "started") {
                                 std::wstring pp = widen(p.postprocessor);
                                 c.stage(pp == L"Merger" ? L"merging streams (copy)" : pp == L"ExtractAudio" ? L"extracting audio (copy)"
                                                         : pp == L"FFmpegMetadata" ? L"writing metadata (copy)" : L"finishing: " + pp);
                             }
                             return;
                         }
                         if (isErr || startsWith(line, "ERROR") || startsWith(line, "WARNING")) {
                             std::lock_guard<std::mutex> lk(em);
                             if (errText.size() < 65536) errText += line + "\n";
                         }
                         c.log(widen(line));
                     },
                     &startErr);
    if (c.canceled()) {
        // A user cancel discards the partial files; an app shutdown keeps them so the next start resumes.
        if (!c.interrupted()) deleteDownloadLeftovers(outDir, dlStem);
        return fail(L"Canceled");
    }
    if (code != 0) return startErr.empty() ? handleYtError(errText) : fail(startErr);

    // 5. Locate and verify.
    std::string pathText;
    std::wstring got;
    if (readFile(o.pathFile, pathText)) {
        auto lines = split(pathText, '\n');
        for (auto& l : lines)
            if (!trim(l).empty()) got = widen(trim(l));
    }
    DeleteFileW(o.pathFile.c_str());
    if (got.empty() || !fileExists(got)) got = joinPath(outDir, dlStem + sel.ext);
    if (!fileExists(got)) return fail(L"yt-dlp finished but the file is missing", L"Open the log; Retry downloads it again.");
    c.setOutput(got);
    c.stage(L"verifying");
    MediaInfo mi;
    std::vector<std::string> codecs;
    std::string vc = normalizeYtCodec(sel.v.vcodec), ac = normalizeYtCodec(sel.a.acodec);
    if (!o.audioExtract && !vc.empty() && vc != "unknown") codecs.push_back(vc);
    if ((o.audioExtract || !sel.audioId.empty()) && !ac.empty() && ac != "unknown") codecs.push_back(ac);
    double expDur = (secA.empty() && secB.empty()) ? yr.info.duration : 0;
    std::wstring summary, verr;
    if (!verify(c, got, expDur, [&](const MediaInfo& m, std::wstring& err) { return checkCodecs(m, codecs, err); }, mi, summary, verr)) {
        if (c.canceled()) return fail(L"Canceled");
        return fail(L"Verification failed: " + verr, L"The file was kept for inspection: " + got);
    }
    c.log(L"download " + summary);
    if (!o.audioExtract && sel.v.width && mi.video() && (mi.video()->width != sel.v.width || mi.video()->height != sel.v.height))
        c.log(L"note: stream is " + std::to_wstring(mi.video()->width) + L"x" + std::to_wstring(mi.video()->height) + L", listed as " +
              std::to_wstring(sel.v.width) + L"x" + std::to_wstring(sel.v.height));
    // The verified download takes the published name when it is the result (Original) or is kept beside
    // the finished file; otherwise it is deleted once that one is verified, or when the user cancels.
    auto publish = [&](std::wstring& path) {
        std::wstring to = joinPath(outDir, wholeStem + extension(path));
        if (!finalizeTmp(path, to)) return false;
        path = to;
        return true;
    };
    auto keepOrDelete = [&](std::wstring src) {
        if (!sp["keepAudioSource"].boolean(false)) DeleteFileW(src.c_str());
        else if (!publish(src)) c.log(L"note: the original download stays as " + src);
    };
    struct Working {  // the files between the download and the result
        RunCtx& c;
        std::wstring source, cutFile;
        ~Working() {
            if (!cutFile.empty()) DeleteFileW(cutFile.c_str());
            if (!source.empty() && c.canceled() && !c.interrupted()) DeleteFileW(source.c_str());
        }
    } files{c, working ? got : L"", L""};
    const bool original = out == DlOut::Original || out == DlOut::AudioOriginal;
    std::wstring finalPath = got;
    if (original && !cut) {
        if (!publish(finalPath)) return fail(L"Could not name the verified download", got);
        c.setOutput(finalPath);
    }
    RunResult r;
    r.ok = true;
    r.result = briefMedia(mi) + L"  \u00b7  verified";
    std::wstring input = got;  // what the conversion reads: the download, or its lossless cut

    // 6. The cut, when it lands on keyframes: every stream copied, as on Convert. An EXACT one is part of the
    // conversion below.
    if (cut && cuts.lossless) {
        std::wstring err;
        if (!snapCutToKeyframes(c, got, mi, cuts, err)) return fail(err, L"Use EXACT in the cut editor to cut this video on any frame.");
        Plan plan = planLosslessCut(mi, cuts);
        if (!plan.ok) return fail(plan.error, L"The kept parts are shorter than the distance between keyframes: keep more, or cut with EXACT.");
        for (auto& l : plan.lines) c.log(L"plan: " + l);
        for (auto& w : plan.warnings) c.log(L"note: " + w);
        c.stage(L"cutting");
        std::wstring target = original ? uniquePath(joinPath(outDir, titleStem + plan.ext)) : joinPath(outDir, stemName + L".cut" + plan.ext);
        if (!original) {
            DeleteFileW(target.c_str());  // this task's own, from a run that was interrupted
            files.cutFile = target;
        }
        MediaInfo cutInfo;
        std::wstring cutPath;
        RunResult rr = runLosslessCut(c, got, mi, plan, target, cutPath, cutInfo);
        if (!rr.ok) return rr;
        r.result = rr.result;
        mi = cutInfo;
        if (original) {
            keepOrDelete(got);
            finalPath = cutPath;
            c.setOutput(finalPath);
        } else {
            input = files.cutFile = cutPath;
        }
    }

    // 7. The conversion, for every output but Original.
    if (!original) {
        const CutList* exact = cut && !cuts.lossless ? &cuts : nullptr;
        ConvertSpec cs;
        cs.channels = prefs.channels;  // a change re-encodes the audio (AAC in MP4, exact PCM in MOV)
        std::wstring doing;
        if (dlOutIsAudio(out)) {  // MP3 is a labelled lossy step; WAV is an exact decode
            cs.audio = out == DlOut::AudioMP3 ? AudioTarget::MP3 : AudioTarget::WAV;
            cs.mp3Vbr = false;
            cs.mp3Kbps = 320;
            doing = out == DlOut::AudioMP3 ? L"encoding MP3 320 kb/s (lossy)" : L"decoding to WAV (exact)";
        } else {  // MP4 (H.264 or H.265 at the chosen CRF + AAC) or MOV (exact audio), copying what already fits
            cs.container = out == DlOut::MP4 ? Container::MP4 : Container::MOV;
            cs.keepSubs = true;
            const StreamInfo* v = mi.video();
            const StreamInfo* au = mi.audio();
            // Video already in the codec is copied; an exact cut has to encode it.
            cs.vcodec = !exact && v && v->codec == (prefs.hevc ? "hevc" : "h264") ? VCodec::Copy : prefs.hevc ? VCodec::H265 : VCodec::H264;
            cs.accel = c.t.triedSoftware ? Accel::Software : c.settings.dlEncoder();
            downloadVideo(cs, prefs.crf, c.caps);
            cs.aacKbps = 320;  // stereo 320k, mono 160k, surround 80k per channel (aacKbpsFor)
            // MOV: planConvert decodes to exact PCM what it cannot copy.
            cs.acodec = out == DlOut::MOV || !au || au->codec == "aac" ? ACodec::Copy : ACodec::AAC;
            doing = cs.vcodec == VCodec::Copy ? L"converting audio" : prefs.hevc ? L"encoding H.265" : L"encoding H.264";
        }
        Plan plan = planConvert(mi, cs, c.caps, exact);
        if (!plan.ok) return fail(plan.error);
        if (!dlOutIsAudio(out) && !plan.encoder.empty() && plan.encoder != L"copy") doing += isHwEncoder(narrow(plan.encoder)) ? L" on the graphics card" : L" on the CPU";
        c.setClass(plan.cls);
        for (auto& l : plan.lines) c.log(L"plan: " + l);
        for (auto& w : plan.warnings) c.log(L"note: " + w);
        c.stage(plan.cls == QualityClass::Copy ? L"remuxing (copy)" : doing);
        std::wstring target = uniquePath(joinPath(outDir, titleStem + plan.ext));
        MediaInfo outInfo;
        RunResult rr = runFfmpegPlan(c, input, mi, plan, target, plan.outDuration > 0 ? plan.outDuration : mi.duration, finalPath, outInfo);
        if (!rr.ok) return rr;
        keepOrDelete(got);
        c.setOutput(finalPath);
        r.result = rr.result;
    }
    if (!infoFile.empty()) DeleteFileW(infoFile.c_str());
    appendHistory({nowStamp(), widen(yr.info.title), url, finalPath});
    return r;
}

// ---------- convert and remux ----------

static RunResult runEncodeTask(RunCtx& c, bool remux) {
    json::Value sp = c.spec();
    std::wstring input = sp["input"].wstr();
    if (!fileExists(input)) return fail(L"Source file not found: " + input, L"It was moved or deleted.");
    if (auto why = waitTools(c, {Dep::FFmpeg}); !why.empty()) return fail(why);
    Hold hf(c.deps, Dep::FFmpeg);
    c.stage(L"analysing");
    MediaInfo mi;
    if (!probeFile(c.deps.ffprobe(), input, mi, &c.t.cancel)) return fail(mi.error);
    Plan plan;
    CutList cuts = remux ? CutList() : CutList::fromJson(sp["cuts"]);
    bool cut = cuts.active();
    if (remux) {
        plan = planRemux(mi, RemuxSpec::fromJson(sp["remux"]));
    } else if (cut && cuts.lossless) {
        std::wstring err;
        if (!snapCutToKeyframes(c, input, mi, cuts, err)) return fail(err, L"Use EXACT in the cut editor to cut this file on any frame.");
        plan = planLosslessCut(mi, cuts);  // every stream copied: the Convert options do not apply
    } else {
        ConvertSpec cs = ConvertSpec::fromJson(sp["convert"]);
        cs.accel = c.t.triedSoftware ? Accel::Software : c.settings.convertEncoder();
        plan = planConvert(mi, cs, c.caps, cut ? &cuts : nullptr);
    }
    if (!plan.ok) return fail(plan.error);
    c.setClass(plan.cls);
    for (auto& l : plan.lines) c.log(L"plan: " + l);
    for (auto& w : plan.warnings) c.log(L"note: " + w);
    std::wstring outDir = sp["outDir"].wstr();
    if (outDir.empty()) outDir = dirName(input);
    if (!makeDirs(outDir)) return fail(L"Cannot create the output folder " + outDir);
    std::wstring outPath = uniquePath(joinPath(outDir, stem(input) + (cut ? kCutSuffix : L"") + plan.ext));
    c.setOutput(outPath);
    c.stage(remux ? L"remuxing" : plan.cut.active() ? L"cutting" : (plan.cls == QualityClass::Copy ? L"copying" : L"encoding" + (plan.encoder.empty() ? L"" : L" (" + plan.encoder + L")")));
    std::wstring finalPath;
    MediaInfo outInfo;
    RunResult r = plan.cut.active() ? runLosslessCut(c, input, mi, plan, outPath, finalPath, outInfo)
                                    : runFfmpegPlan(c, input, mi, plan, outPath, plan.outDuration > 0 ? plan.outDuration : mi.duration, finalPath, outInfo);
    if (r.ok) c.setOutput(finalPath);
    return r;
}

RunResult runConvert(RunCtx& c) { return runEncodeTask(c, false); }
RunResult runRemux(RunCtx& c) { return runEncodeTask(c, true); }

}  // namespace ea
