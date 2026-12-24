#include "cutter.h"

#include <mmsystem.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#include "../core/process.h"
#include "../core/util.h"

namespace ea::ui {

namespace {

const wchar_t* kCutClass = L"EncodeAllCut";
constexpr UINT kFrameMsg = WM_APP + 11, kThumbMsg = WM_APP + 12, kKeysMsg = WM_APP + 13, kPlayMsg = WM_APP + 14, kPlayTickMsg = WM_APP + 15,
               kPlayEndMsg = WM_APP + 16;

// 01:23.456 or 1:02:03.4
std::wstring clockText(double t, int decimals) {
    if (t < 0) t = 0;
    long long unit = decimals == 3 ? 1000 : decimals == 2 ? 100 : decimals == 1 ? 10 : 1;
    long long u = std::llround(t * unit);
    long long whole = u / unit;
    int frac = (int)(u % unit);
    wchar_t b[48];
    if (whole >= 3600) swprintf(b, 48, L"%lld:%02lld:%02lld", whole / 3600, (whole / 60) % 60, whole % 60);
    else swprintf(b, 48, L"%02lld:%02lld", whole / 60, whole % 60);
    std::wstring r = b;
    if (decimals > 0) {
        swprintf(b, 48, L".%0*d", decimals, frac);
        r += b;
    }
    return r;
}

// Keyframes read in this editor session, by file: coming back to a clip is instant, and the next clip's are
// read ahead while you work on this one.
struct KeyCache {
    std::mutex mu;
    std::map<std::wstring, std::vector<double>> keys;
    std::map<std::wstring, std::wstring> errs;
};

struct KeyJob {
    std::wstring path;
    int vidx = -1;
    double startTime = 0;
};

// Frames, thumbnails and keyframes come from FFmpeg on worker threads; the latest request wins.
struct Workers {
    std::mutex mu;
    std::condition_variable cv;
    std::atomic<bool> stop{false};
    HWND hwnd = nullptr;
    Deps* deps = nullptr;
    KeyCache* cache = nullptr;
    std::wstring path;
    int vidx = -1;
    double startTime = 0;
    int picW = 0, picH = 0, thumbW = 0, thumbH = 0;
    std::vector<KeyJob> ahead;  // clips whose keyframes are read after this one's
    // picture
    bool frameWanted = false;
    double frameAt = 0;
    long long frameSeq = 0, frameDoneSeq = 0;  // requests made, and the one the last picture answered
    HBITMAP frameBmp = nullptr;
    std::wstring frameErr;
    bool frameReady = false;
    // filmstrip (keys in ms)
    std::vector<long long> thumbWant;
    std::set<long long> thumbTried;
    std::vector<std::pair<long long, HBITMAP>> thumbDone;
    // keyframes
    std::vector<double> keys;
    std::wstring keysErr;
    bool keysDone = false;
    std::vector<std::thread> threads;

    std::pair<HBITMAP, std::wstring> grab(double at, int w, int h, bool accurate) {
        std::vector<std::wstring> a{L"-hide_banner", L"-nostdin", L"-v", L"error"};
        if (!accurate) a.push_back(L"-noaccurate_seek");
        a.insert(a.end(), {L"-ss", fmtFixed(std::max(0.0, at), 4), L"-i", path, L"-map", L"0:" + std::to_wstring(vidx), L"-frames:v", L"1", L"-vf",
                           L"scale=" + std::to_wstring(w) + L":" + std::to_wstring(h) + L":flags=bicubic,setsar=1", L"-pix_fmt", L"bgra", L"-f",
                           L"rawvideo", L"pipe:1"});
        ProcOpts opts;
        opts.lowPriority = true;
        deps->acquire(Dep::FFmpeg);
        Capture c = runCapture(deps->ffmpeg(), a, opts, 30000, &stop);
        deps->release(Dep::FFmpeg);
        if (stop) return {};
        if (c.code == 0 && c.out.empty()) return {nullptr, L"No picture here (past the last frame)."};
        if (c.code != 0 || c.out.size() != (size_t)w * h * 4)
            return {nullptr, c.timedOut ? L"The frame took too long to decode." : !c.startError.empty() ? c.startError
                                         : !c.err.empty() ? widen(trim(c.err).substr(0, 200)) : L"No frame could be decoded."};
        HBITMAP b = bitmapFromBgra(c.out.data(), w, h);
        return {b, b ? L"" : L"Could not allocate the picture."};
    }

    void frameLoop() {
        for (;;) {
            double t;
            long long seq;
            {
                std::unique_lock<std::mutex> lk(mu);
                cv.wait(lk, [&] { return stop || frameWanted; });
                if (stop) return;
                t = frameAt;
                seq = frameSeq;
                frameWanted = false;
            }
            auto r = grab(t, picW, picH, true);
            if (stop) {
                if (r.first) DeleteObject(r.first);
                return;
            }
            {
                std::lock_guard<std::mutex> lk(mu);
                if (frameBmp) DeleteObject(frameBmp);
                frameBmp = r.first;
                frameErr = r.second;
                frameDoneSeq = seq;
                frameReady = true;
            }
            PostMessageW(hwnd, kFrameMsg, 0, 0);
        }
    }

    void thumbLoop() {
        for (;;) {
            long long key = -1;
            {
                std::unique_lock<std::mutex> lk(mu);
                auto next = [&] {
                    for (long long k : thumbWant)
                        if (!thumbTried.count(k)) return k;
                    return -1LL;
                };
                cv.wait(lk, [&] { return stop || next() >= 0; });
                if (stop) return;
                key = next();
                thumbTried.insert(key);
            }
            // The keyframe at or before the key: a fast seek lands on it without decoding a whole GOP.
            auto r = grab(key / 1000.0 + 0.0008, thumbW, thumbH, false);
            if (stop) {
                if (r.first) DeleteObject(r.first);
                return;
            }
            {
                std::lock_guard<std::mutex> lk(mu);
                thumbDone.push_back({key, r.first});
            }
            PostMessageW(hwnd, kThumbMsg, 0, 0);
        }
    }

    // Reads one file's keyframes into the cache (false: stopped).
    bool readKeys(const KeyJob& j) {
        {
            std::lock_guard<std::mutex> lk(cache->mu);
            if (cache->keys.count(j.path)) return true;
        }
        ProcOpts opts;
        opts.lowPriority = true;
        deps->acquire(Dep::FFmpeg);
        Capture c = runCapture(deps->ffprobe(), {L"-v", L"error", L"-select_streams", std::to_wstring(j.vidx), L"-show_entries", L"packet=pts_time,flags", L"-of",
                                                 L"csv=p=0", j.path}, opts, 900000, &stop);
        deps->release(Dep::FFmpeg);
        if (stop) return false;
        std::vector<double> k = parseKeyframes(c.out, j.startTime);
        std::wstring e;
        if (c.code != 0 || k.empty())
            e = c.timedOut ? L"reading the keyframes took too long" : !c.err.empty() ? widen(trim(c.err).substr(0, 160)) : L"no keyframes were found";
        std::lock_guard<std::mutex> lk(cache->mu);
        cache->keys[j.path] = std::move(k);
        cache->errs[j.path] = e;
        return true;
    }

    void keyLoop() {
        if (!readKeys({path, vidx, startTime})) return;
        {
            std::lock_guard<std::mutex> lk(cache->mu);
            std::lock_guard<std::mutex> lk2(mu);
            keys = cache->keys[path];
            keysErr = cache->errs[path];
            keysDone = true;
        }
        PostMessageW(hwnd, kKeysMsg, 0, 0);
        for (auto& j : ahead)
            if (!readKeys(j)) return;
    }

    void begin() {
        threads.emplace_back([this] { frameLoop(); });
        threads.emplace_back([this] { thumbLoop(); });
        threads.emplace_back([this] { keyLoop(); });
    }

    void finish() {
        {
            std::lock_guard<std::mutex> lk(mu);
            stop = true;
        }
        cv.notify_all();
        for (auto& t : threads)
            if (t.joinable()) t.join();
        threads.clear();
        if (frameBmp) DeleteObject(frameBmp);
        frameBmp = nullptr;
        for (auto& d : thumbDone)
            if (d.second) DeleteObject(d.second);
        thumbDone.clear();
    }
    ~Workers() { finish(); }
};

// Playback from one point: FFmpeg decodes the picture (scaled to the view) and the sound (stereo 48 kHz)
// into pipes; the sound plays through waveOut and starts the clock, and each frame is handed to the window
// when it is due (late frames are skipped, so the picture keeps up with the sound).
struct Player {
    const WPARAM id;  // carried by kPlayEndMsg: a message from a player already stopped must not stop the next
    explicit Player(WPARAM i) : id(i) {}
    static constexpr int kRate = 48000, kBufs = 10, kBufBytes = 2400 * 4;  // 50 ms each
    HWND hwnd = nullptr;
    Deps* deps = nullptr;
    std::wstring path;
    int vidx = -1, aidx = -1, w = 0, h = 0;
    double fps = 25, from = 0;
    std::atomic<bool> stop{false}, audioOk{false}, clockOn{false};
    std::thread ctl;
    Process vp, ap;
    // the frame to show next
    std::mutex mu;
    HBITMAP pending = nullptr;
    double pendingT = 0;
    std::wstring err;
    // clock
    LARGE_INTEGER freq{}, t0{};
    std::mutex clockMu;
    // video reader state
    std::string acc;
    long long frameNo = 0;
    double lastShown = -1;
    // audio out
    HWAVEOUT wo = nullptr;
    HANDLE ev = nullptr;
    WAVEHDR hdr[kBufs]{};
    bool inUse[kBufs]{};
    std::vector<char> mem[kBufs];
    int cur = 0, fill = 0, submitted = 0;

    void startClock() {
        std::lock_guard<std::mutex> lk(clockMu);
        if (clockOn) return;
        QueryPerformanceCounter(&t0);
        clockOn = true;
    }
    double elapsed() {
        if (!clockOn) return 0;
        LARGE_INTEGER n;
        QueryPerformanceCounter(&n);
        return (double)(n.QuadPart - t0.QuadPart) / (double)freq.QuadPart;
    }
    double now() { return from + elapsed(); }

    bool openWave() {
        WAVEFORMATEX f{};
        f.wFormatTag = WAVE_FORMAT_PCM;
        f.nChannels = 2;
        f.nSamplesPerSec = kRate;
        f.wBitsPerSample = 16;
        f.nBlockAlign = 4;
        f.nAvgBytesPerSec = kRate * 4;
        ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!ev || waveOutOpen(&wo, WAVE_MAPPER, &f, (DWORD_PTR)ev, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
            wo = nullptr;
            return false;
        }
        waveOutPause(wo);  // buffers queue up first; the clock starts with the sound
        for (auto& m : mem) m.resize(kBufBytes);
        return true;
    }
    void submit() {
        if (!fill) return;
        WAVEHDR& hh = hdr[cur];
        hh = WAVEHDR{};
        hh.lpData = mem[cur].data();
        hh.dwBufferLength = (DWORD)fill;
        if (waveOutPrepareHeader(wo, &hh, sizeof hh) == MMSYSERR_NOERROR) {
            if (waveOutWrite(wo, &hh, sizeof hh) == MMSYSERR_NOERROR) inUse[cur] = true;
            else waveOutUnprepareHeader(wo, &hh, sizeof hh);
        }
        cur = (cur + 1) % kBufs;
        fill = 0;
        if (++submitted == 3) {
            waveOutRestart(wo);
            startClock();
        }
    }
    void onAudio(const char* d, size_t len) {
        while (len && !stop) {
            if (inUse[cur]) {
                while (!stop && !(hdr[cur].dwFlags & WHDR_DONE)) WaitForSingleObject(ev, 50);
                if (stop) return;
                waveOutUnprepareHeader(wo, &hdr[cur], sizeof hdr[cur]);
                inUse[cur] = false;
            }
            size_t take = std::min(len, (size_t)(kBufBytes - fill));
            std::memcpy(mem[cur].data() + fill, d, take);
            fill += (int)take;
            d += take;
            len -= take;
            if (fill == kBufBytes) submit();
        }
    }
    void onVideo(const char* d, size_t len) {
        if (stop) return;
        const size_t frameBytes = (size_t)w * h * 4;
        acc.append(d, len);
        size_t off = 0;
        while (acc.size() - off >= frameBytes && !stop) {
            double due = frameNo / fps, t = from + due;
            frameNo++;
            if (!clockOn) {  // the sound starts the clock; without it (or if it is slow to come) the first frame does
                for (int i = 0; i < 150 && audioOk && !clockOn && !stop; i++) Sleep(10);
                startClock();
            }
            for (;;) {
                double e = elapsed();
                if (stop || e >= due - 0.003) break;
                Sleep((DWORD)std::clamp((due - e) * 1000 - 2, 1.0, 20.0));
            }
            double e = elapsed();
            bool show = e - due < 1.5 / fps || e - lastShown > 0.12;  // a late frame is skipped, unless none was shown lately
            if (show && !stop) {
                HBITMAP b = bitmapFromBgra(acc.data() + off, w, h);
                {
                    std::lock_guard<std::mutex> lk(mu);
                    if (pending) DeleteObject(pending);
                    pending = b;
                    pendingT = t;
                }
                lastShown = e;
                PostMessageW(hwnd, kPlayMsg, 0, 0);
            }
            off += frameBytes;
        }
        acc.erase(0, off);
    }

    void run() {
        timeBeginPeriod(1);
        QueryPerformanceFrequency(&freq);
        deps->acquire(Dep::FFmpeg);
        ProcOpts o;
        o.lowPriority = true;
        auto onErr = [this](const std::string& l, bool isErr) {
            if (!isErr) return;
            std::lock_guard<std::mutex> lk(mu);
            if (err.size() < 300) err += widen(l) + L" ";
        };
        const double half = vidx >= 0 ? 0.5 / fps : 0;
        if (aidx >= 0 && !stop && openWave()) {
            audioOk = true;
            ap.streamStdout([this](const char* d, size_t n) { onAudio(d, n); });
            if (!ap.start(deps->ffmpeg(), {L"-hide_banner", L"-nostdin", L"-v", L"error", L"-ss", fmtFixed(std::max(0.0, from), 4), L"-i", path, L"-map",
                                           L"0:" + std::to_wstring(aidx), L"-vn", L"-sn", L"-dn", L"-ac", L"2", L"-ar", std::to_wstring(kRate), L"-f", L"s16le", L"pipe:1"},
                          o, onErr))
                audioOk = false;
            else if (stop) ap.kill();
        }
        if (vidx >= 0 && !stop) {
            vp.streamStdout([this](const char* d, size_t n) { onVideo(d, n); });
            std::wstring vf = L"scale=" + std::to_wstring(w) + L":" + std::to_wstring(h) + L":flags=bilinear,setsar=1";
            if (vp.start(deps->ffmpeg(), {L"-hide_banner", L"-nostdin", L"-v", L"error", L"-hwaccel", L"auto", L"-ss", fmtFixed(std::max(0.0, from - half), 4), L"-i", path,
                                          L"-map", L"0:" + std::to_wstring(vidx), L"-an", L"-sn", L"-dn", L"-vf", vf, L"-fps_mode", L"cfr", L"-r", fmtFixed(fps, 6),
                                          L"-pix_fmt", L"bgra", L"-f", L"rawvideo", L"pipe:1"},
                         o, onErr)) {
                if (stop) vp.kill();
                vp.wait();
            }
        } else if (audioOk) {
            while (!stop && !ap.waitFor(40)) PostMessageW(hwnd, kPlayTickMsg, 0, 0);
            ap.wait();  // the reader has handed over the last of the sound
        }
        if (audioOk && vidx < 0 && !stop) {  // the sound alone: let what is queued play out
            if (submitted < 3 && !clockOn) waveOutRestart(wo), startClock();
            submit();
            for (;;) {
                bool busy = false;
                for (int i = 0; i < kBufs; i++) busy = busy || (inUse[i] && !(hdr[i].dwFlags & WHDR_DONE));
                if (!busy || stop) break;
                PostMessageW(hwnd, kPlayTickMsg, 0, 0);
                Sleep(40);
            }
        }
        deps->release(Dep::FFmpeg);
        timeEndPeriod(1);
        if (!stop) PostMessageW(hwnd, kPlayEndMsg, id, 0);
    }

    void begin() { ctl = std::thread([this] { run(); }); }
    void halt() {
        stop = true;
        if (ev) SetEvent(ev);
        vp.kill();
        ap.kill();
        if (ctl.joinable()) ctl.join();
        vp.wait();
        ap.wait();
        if (wo) {
            waveOutReset(wo);
            for (int i = 0; i < kBufs; i++)
                if (inUse[i]) waveOutUnprepareHeader(wo, &hdr[i], sizeof hdr[i]);
            waveOutClose(wo);
            wo = nullptr;
        }
        if (ev) CloseHandle(ev);
        ev = nullptr;
        if (pending) DeleteObject(pending);
        pending = nullptr;
    }
    ~Player() { halt(); }
};

enum BtnId { B_Prev, B_Next, B_Lossless, B_Exact, B_Play, B_In, B_Out, B_Split, B_Toggle, B_Undo, B_Clear, B_Close, B_NextClip };

struct Button {
    int id = 0;
    RECT r{};
    std::wstring label;
    bool enabled = true, on = false;
    int icon = -1;
    bool big = false;  // the clip arrows: the big font
};

struct Editor {
    const Theme* theme = nullptr;
    const Fonts* fonts = nullptr;
    int dpi = 96;
    HWND hwnd = nullptr;
    Deps* deps = nullptr;
    KeyCache cache;
    std::unique_ptr<Workers> w;
    std::unique_ptr<Player> player;
    WPARAM lastPlayer = 0;
    std::vector<CutClip>* clips = nullptr;
    int clip = 0;
    bool lastLossless = true;  // a clip with no cut yet starts in the mode used last
    // the clip
    std::wstring name;
    CutList cuts;
    std::vector<CutList> undo;
    double duration = 0, fps = 25, step = 0.04, aspect = 16.0 / 9;
    bool video = false;
    int aidx = -1;
    std::vector<double> keys;
    bool keysReady = false;
    std::wstring keysErr;
    double playhead = 0, v0 = 0, v1 = 1;
    bool playing = false, resumeAfterDrag = false;
    // layout
    int stripH = 0, thumbW = 0;
    RECT titleR{}, counterR{}, nameR{}, boxR{}, picR{}, infoR{}, rulerR{}, stripR{}, barR{}, kfR{}, ovR{}, btnRow{}, modeR{}, hintR{};
    std::vector<Button> buttons;
    // state
    HBITMAP frame = nullptr;
    std::wstring frameErr;
    bool frameLoading = false;
    std::map<long long, HBITMAP> thumbs;
    std::wstring message;
    int hoverBtn = -1, pressBtn = -1, hoverCut = -1, hoverPart = -1;
    enum Drag { None, Scrub, MoveCut, Overview, BarPress } drag = None;
    int dragCut = -1, pressPart = -1, pressX = 0;
    int ghostX = -1;  // the mouse over the ruler or the filmstrip: a thin line and its time, before a click goes there
    bool done = false, tracking = false;
    HBITMAP back = nullptr;  // the paint buffer, kept between paints
    int backW = 0, backH = 0;

    int S(int v) const { return scale(v, dpi); }
    double span() const { return std::max(1e-6, v1 - v0); }
    double maxT() const { return std::max(0.0, duration - (video ? step : 0.001)); }
    double tAt(int x) const { return std::clamp(v0 + (double)(x - barR.left) * span() / std::max(1L, barR.right - barR.left), 0.0, duration); }
    int xAt(double t) const { return barR.left + (int)std::lround((t - v0) / span() * (barR.right - barR.left)); }
    double ovT(int x) const { return std::clamp((double)(x - ovR.left) * duration / std::max(1L, ovR.right - ovR.left), 0.0, duration); }
    int ovX(double t) const { return ovR.left + (int)std::lround(t / std::max(1e-6, duration) * (ovR.right - ovR.left)); }
    bool lossless() const { return cuts.lossless; }
    const CutClip& cur() const { return (*clips)[clip]; }
    bool preview() const { return cur().preview; }
    bool needKeys() const { return lossless() && video && !preview(); }  // lossless cuts with video land on keyframes
    bool lastClip() const { return clip + 1 >= (int)clips->size(); }
    Button& btn(int id) { return buttons[id]; }  // buttons are pushed in BtnId order
    double inPt() const { return cuts.inPoint(duration); }
    double outPt() const { return cuts.outPoint(duration); }
    bool isIn(double t) const { return cuts.active() && inPt() > 0.0005 && std::fabs(t - inPt()) < 1e-6; }
    bool isOut(double t) const { return cuts.active() && outPt() < duration - 0.0005 && std::fabs(t - outPt()) < 1e-6; }

    void inval(const RECT& r) { InvalidateRect(hwnd, &r, FALSE); }
    RECT timelineR() const { return RECT{0, rulerR.top - S(2), clientW(), ovR.bottom + S(2)}; }
    int clientW() const {
        RECT rc;
        GetClientRect(hwnd, &rc);
        return rc.right;
    }
    void changed() {
        refreshButtons();
        inval(timelineR());
        inval(infoR);
        inval(btnRow);
        inval(modeR);
        inval(titleR);
    }

    // ---- clips ----
    void loadClip(int i) {
        stopPlay();
        if (w) w->finish();
        w.reset();
        if (frame) DeleteObject(frame);
        frame = nullptr;
        for (auto& t : thumbs)
            if (t.second) DeleteObject(t.second);
        thumbs.clear();
        undo.clear();
        message.clear();
        frameErr.clear();
        frameLoading = false;
        keys.clear();
        keysErr.clear();
        clip = i;
        CutClip& c = (*clips)[i];
        const StreamInfo* v = c.info.video();
        name = c.title.empty() ? fileName(c.path) : c.title;
        duration = c.info.duration > 0 ? c.info.duration : v ? v->duration : 0;
        cuts = c.cuts;
        if (!cuts.active()) cuts.lossless = lastLossless;
        if (c.modes != CutClip::Both) cuts.lossless = c.modes == CutClip::LosslessOnly;
        cuts.normalize(duration);
        video = v != nullptr;
        fps = v && v->fps > 0 && v->fps < 1000 ? v->fps : 25;
        step = 1.0 / fps;
        aidx = -1;  // the sound played: the default audio track, else the first
        for (auto& st : c.info.streams)
            if (st.isAudio() && st.isDefault) {
                aidx = st.index;
                break;
            }
        for (auto& st : c.info.streams)
            if (aidx < 0 && st.isAudio()) aidx = st.index;
        v0 = 0;
        v1 = std::max(duration, 1e-3);
        playhead = cuts.active() ? inPt() : 0;
        // Picture aspect as shown (sample aspect and rotation applied), fitted in the picture box.
        aspect = 16.0 / 9;
        if (v && v->width > 0 && v->height > 0) {
            double sar = 1;
            int sn = 0, sd = 0;
            if (sscanf(v->sar.c_str(), "%d:%d", &sn, &sd) == 2 && sn > 0 && sd > 0) sar = (double)sn / sd;
            aspect = v->width * sar / v->height;
            if (std::abs(v->rotation) % 180 == 90) aspect = 1 / aspect;
        }
        aspect = std::clamp(aspect, 0.2, 5.0);
        int bw = boxR.right - boxR.left, bh = boxR.bottom - boxR.top;
        int pw = bw, ph = (int)std::lround(bw / aspect);
        if (ph > bh) {
            ph = bh;
            pw = (int)std::lround(bh * aspect);
        }
        pw = std::max(pw, 8);
        ph = std::max(ph, 8);
        picR = RECT{boxR.left + (bw - pw) / 2, boxR.top + (bh - ph) / 2, boxR.left + (bw - pw) / 2 + pw, boxR.top + (bh - ph) / 2 + ph};
        thumbW = video ? std::clamp<int>((int)std::lround((stripH - 2) * aspect) + 2, S(24), S(260)) : 0;
        // Workers for this clip; the next clips' keyframes are read after its own.
        w = std::make_unique<Workers>();
        w->hwnd = hwnd;
        w->deps = deps;
        w->cache = &cache;
        w->path = c.path;
        w->startTime = c.info.startTime;
        if (video) {
            w->vidx = v->index;
            w->picW = std::max(1, (int)(picR.right - picR.left) - 2);
            w->picH = std::max(1, (int)(picR.bottom - picR.top) - 2);
            w->thumbW = std::max(1, thumbW - 2);
            w->thumbH = std::max(1, stripH - 2);
            for (int k = i + 1; k < (int)clips->size() && w->ahead.size() < 2; k++) {
                const StreamInfo* nv = (*clips)[k].info.video();
                if (nv) w->ahead.push_back({(*clips)[k].path, nv->index, (*clips)[k].info.startTime});
            }
            bool cached = false;
            {
                std::lock_guard<std::mutex> lk(cache.mu);
                auto it = cache.keys.find(c.path);
                if (it != cache.keys.end()) {
                    keys = it->second;
                    keysErr = cache.errs[c.path];
                    cached = true;
                }
            }
            keysReady = cached;
            w->begin();
            requestFrame();
            if (cached) {
                snapToKeys();
                requestThumbs();
            }
        } else {
            keysReady = true;
        }
        refreshButtons();
        InvalidateRect(hwnd, nullptr, FALSE);
    }
    // Keeps this clip's cuts in the list (nothing removed: no cut, the mode remembered).
    void commitClip() {
        CutList c = cuts;
        c.normalize(duration);
        if (!c.active()) {
            bool ll = c.lossless;
            c = CutList();
            c.lossless = ll;
        }
        if (cur().modes == CutClip::Both) lastLossless = c.lossless;
        (*clips)[clip].cuts = c;
    }
    bool canLeave() {
        if (cuts.active() && cuts.keep(duration).empty()) {
            message = L"Every part is removed: keep at least one (Ctrl+Z undoes).";
            changed();
            return false;
        }
        return true;
    }
    void goClip(int i) {
        if (i < 0 || i >= (int)clips->size() || i == clip) return;
        if (!canLeave()) return;
        commitClip();
        loadClip(i);
    }
    void nextOrDone() {
        if (lastClip()) close();
        else goClip(clip + 1);
    }
    void close() {
        if (!canLeave()) return;
        stopPlay();
        commitClip();
        done = true;
    }

    // ---- playback ----
    void startPlay() {
        if (playing || duration <= 0 || (!video && aidx < 0)) return;
        if (playhead >= maxT() - step / 2) playhead = cuts.active() ? inPt() : 0;  // at the end: from the In (or the start)
        player = std::make_unique<Player>(++lastPlayer);
        Player& p = *player;
        p.hwnd = hwnd;
        p.deps = deps;
        p.path = (*clips)[clip].path;
        p.vidx = video ? w->vidx : -1;
        p.aidx = aidx;
        p.w = std::max(1, (int)(picR.right - picR.left) - 2);
        p.h = std::max(1, (int)(picR.bottom - picR.top) - 2);
        p.fps = std::min(fps, 60.0);
        p.from = playhead;
        p.begin();
        playing = true;
        frameLoading = false;
        refreshButtons();
        inval(btn(B_Play).r);
        inval(infoR);
    }
    void stopPlay() {
        if (!player) return;
        player->halt();
        player.reset();
        playing = false;
        if (video && fps > 60) requestFrame();  // playback showed fewer frames than the file has
        refreshButtons();
        if (hwnd) {
            inval(btn(B_Play).r);
            inval(infoR);
        }
    }
    void togglePlay() {
        if (playing) stopPlay();
        else startPlay();
    }
    // The playhead moves with the playback: only the strips around the old and new position are repainted.
    void follow(double t) {
        double prev = playhead;
        int pp = std::clamp(cuts.partAt(prev), 0, cuts.parts() - 1), np = std::clamp(cuts.partAt(t), 0, cuts.parts() - 1);
        if (np != pp && !cuts.removed[pp] && cuts.removed[np]) {  // into a removed part: jump to the next kept one, as the output plays
            double next = -1;
            for (auto& r : cuts.keep(duration))
                if (r.first >= t - 1e-6) {
                    next = r.first;
                    break;
                }
            stopPlay();
            if (next >= 0) {
                playhead = next;
                reveal();
                startPlay();
            } else {
                message = L"End of the kept part.";
            }
            changed();
            return;
        }
        playhead = std::clamp(t, 0.0, duration);
        if (playhead > v1 || playhead < v0) {
            double s = span();
            v0 = playhead - s * 0.05;
            v1 = v0 + s;
            viewChanged();
        } else {
            int a = xAt(prev), b = xAt(playhead);
            inval(RECT{std::min(a, b) - S(8), rulerR.top - S(2), std::min(a, b) + S(9), barR.bottom + S(1)});
            inval(RECT{std::max(a, b) - S(8), rulerR.top - S(2), std::max(a, b) + S(9), barR.bottom + S(1)});
        }
        int oa = ovX(prev), ob = ovX(playhead);
        inval(RECT{std::min(oa, ob) - 2, ovR.top - 1, std::max(oa, ob) + 3, ovR.bottom + 1});
        inval(infoR);
    }
    void onPlayFrame() {
        if (!player) return;
        HBITMAP b = nullptr;
        double t = 0;
        {
            std::lock_guard<std::mutex> lk(player->mu);
            b = std::exchange(player->pending, nullptr);
            t = player->pendingT;
        }
        if (!b) return;
        if (frame) DeleteObject(frame);
        frame = b;
        frameErr.clear();
        inval(picR);
        follow(t);
    }
    void onPlayTick() {
        if (player) follow(std::min(player->now(), duration));
    }
    void onPlayEnd(WPARAM id) {
        if (!player || player->id != id) return;
        std::wstring err;
        {
            std::lock_guard<std::mutex> lk(player->mu);
            err = player->err;
        }
        stopPlay();
        if (!err.empty() && !frame) message = L"Playback failed: " + trim(err);
        changed();
    }

    // ---- frames and thumbnails ----
    void requestFrame() {
        if (!video || !w) return;
        {
            std::lock_guard<std::mutex> lk(w->mu);
            w->frameAt = playhead - step / 2;  // the frame shown at the playhead (the first one at or after it, half a frame early)
            w->frameWanted = true;
            w->frameSeq++;
        }
        w->cv.notify_all();
        if (!frameLoading) {
            frameLoading = true;
            inval(infoR);
        }
    }
    struct Slot {
        RECT r;
        long long key;
    };
    std::vector<Slot> slots() const {
        std::vector<Slot> v;
        if (!video || thumbW <= 0 || !keysReady || keys.empty()) return v;
        for (int x = stripR.left; x < stripR.right; x += thumbW) {
            double tc = tAt(std::min<int>(x + thumbW / 2, stripR.right - 1));
            auto it = std::upper_bound(keys.begin(), keys.end(), tc + 1e-6);
            double k = it == keys.begin() ? keys.front() : *(it - 1);
            v.push_back({RECT{x, stripR.top, std::min<int>(x + thumbW, stripR.right), stripR.bottom}, std::llround(k * 1000)});
        }
        return v;
    }
    void requestThumbs() {
        if (!w) return;
        auto sl = slots();
        std::vector<long long> want;
        for (auto& s : sl)
            if (!thumbs.count(s.key) && std::find(want.begin(), want.end(), s.key) == want.end()) want.push_back(s.key);
        if (thumbs.size() > 600) {  // forget the ones out of view
            std::set<long long> keep;
            for (auto& s : sl) keep.insert(s.key);
            std::lock_guard<std::mutex> lk(w->mu);
            for (auto it = thumbs.begin(); it != thumbs.end();) {
                if (keep.count(it->first)) {
                    ++it;
                    continue;
                }
                if (it->second) DeleteObject(it->second);
                w->thumbTried.erase(it->first);
                it = thumbs.erase(it);
            }
        }
        {
            std::lock_guard<std::mutex> lk(w->mu);
            w->thumbWant = std::move(want);
        }
        w->cv.notify_all();
    }

    // ---- view ----
    void clampView() {
        double s = std::clamp(v1 - v0, std::min(duration, std::max(step * 20, 0.2)), duration);
        if (v0 < 0) v0 = 0;
        v1 = v0 + s;
        if (v1 > duration) {
            v1 = duration;
            v0 = std::max(0.0, v1 - s);
        }
    }
    void viewChanged() {
        clampView();
        requestThumbs();
        inval(timelineR());
    }
    void zoom(double factor, double anchor) {
        double frac = (anchor - v0) / span();
        double s = std::clamp(span() * factor, std::min(duration, std::max(step * 20, 0.2)), duration);
        v0 = anchor - frac * s;
        v1 = v0 + s;
        viewChanged();
    }
    void reveal() {
        if (playhead >= v0 && playhead <= v1) return;
        double s = span();
        v0 = playhead - s / 2;
        v1 = v0 + s;
        viewChanged();
    }
    void setPlayhead(double t, bool show = true) {
        if (playing) stopPlay();
        t = std::clamp(t, 0.0, maxT());
        if (video && fps > 0) t = std::min(maxT(), std::round(t * fps) / fps);  // on a frame
        if (std::fabs(t - playhead) < 1e-9 && frame) return;
        playhead = t;
        if (show) reveal();
        requestFrame();
        refreshButtons();
        inval(timelineR());
        inval(infoR);
        inval(btnRow);
    }

    // ---- keyframes ----
    bool atKey(double t) const { return keysReady && !keys.empty() && std::fabs(nearestIn(keys, t) - t) < step / 2; }
    bool keysUsable() const { return keysReady && !keys.empty(); }
    // Where a cut at t lands: the nearest keyframe (lossless with video, once they are read), else the nearest frame.
    double landing(double t) const {
        if (needKeys() && keysUsable()) return nearestIn(keys, t);
        if (video && fps > 0) return std::round(t * fps) / fps;
        return std::round(t * 1000) / 1000;
    }
    void snapToKeys() {
        if (!needKeys() || !keysUsable() || cuts.points.empty()) return;
        auto before = cuts.points;
        cuts.snap(keys, duration);
        cuts.normalize(duration);
        if (cuts.points != before) message = L"Cuts moved to the nearest keyframes (LOSSLESS cuts land on them).";
    }
    // A cut placed before the keyframes are known: it moves to the nearest one when they are.
    void notePending() {
        if (needKeys() && !keysReady) message = L"Still reading the keyframes: the cut moves to the nearest one when they are known.";
        else if (needKeys() && keys.empty()) message = L"No keyframes could be read (" + keysErr + L"): use EXACT for this file.";
    }

    // ---- edits ----
    template <class F>
    void edit(F fn) {
        undo.push_back(cuts);
        if (undo.size() > 200) undo.erase(undo.begin());
        message.clear();
        fn();
        cuts.normalize(duration);
        changed();
    }
    bool hasPointNear(double t) const {
        for (double p : cuts.points)
            if (std::fabs(p - t) < 1e-3) return true;
        return false;
    }
    void landedNote(double t) {
        if (std::fabs(t - playhead) > step / 2) message = L"On the nearest keyframe, " + clockText(t, 3) + L".";
        notePending();
    }
    void split() {
        message.clear();
        double t = landing(playhead);
        if (t <= 1e-3 || t >= duration - 1e-3) {
            message = needKeys() ? L"The nearest keyframe is the start of the file: no cut there." : L"A cut cannot sit at the very start or end.";
            return changed();
        }
        if (hasPointNear(t)) {
            message = L"There is already a cut here.";
            return changed();
        }
        edit([&] { cuts.split(t, duration); });
        landedNote(t);
        changed();
    }
    void setInOut(bool in) {
        message.clear();
        double t = landing(playhead);
        if (!in && video && !needKeys()) t = std::min(duration, t + step);  // EXACT: Out keeps the frame under the playhead
        if (in && t >= duration - 1e-3) {
            message = L"In cannot be at the very end.";
            return changed();
        }
        if (!in && t <= 1e-3) {
            message = L"Out cannot be at the very start.";
            return changed();
        }
        edit([&] {
            if (in) cuts.setIn(t, duration);
            else cuts.setOut(t, duration);
        });
        landedNote(in ? t : std::max(0.0, t - (video && !needKeys() ? step : 0)));
        changed();
    }
    void goInOut(bool in) {
        if (!cuts.active()) return;
        double t = in ? inPt() : outPt();
        if (!in && video) t -= step;  // the last kept frame
        message.clear();
        setPlayhead(t);
    }
    void togglePart(int i) {
        if (i < 0 || i >= cuts.parts()) return;
        edit([&] { cuts.removed[i] = !cuts.removed[i]; });
        if (cuts.active() && cuts.keep(duration).empty()) {
            message = L"Every part is removed: keep at least one.";
            changed();
        }
    }
    void deleteNearest() {
        if (cuts.points.empty()) {
            message = L"There are no cuts to delete.";
            return changed();
        }
        int best = 0;
        for (int i = 1; i < (int)cuts.points.size(); i++)
            if (std::fabs(cuts.points[i] - playhead) < std::fabs(cuts.points[best] - playhead)) best = i;
        edit([&] { cuts.erase(best); });
    }
    void setMode(bool ll) {
        if (ll == cuts.lossless || cur().modes != CutClip::Both) return;
        edit([&] {
            cuts.lossless = ll;
            snapToKeys();
        });
        if (ll) notePending();
        lastLossless = ll;
        changed();
    }
    void undoLast() {
        if (undo.empty()) return;
        cuts = undo.back();
        undo.pop_back();
        message.clear();
        changed();
    }
    void clearAll() {
        if (cuts.points.empty() && !cuts.active()) return;
        edit([&] {
            cuts.points.clear();
            cuts.removed.assign(1, 0);
        });
    }
    void moveCut(int i, double t) {
        int n = (int)cuts.points.size();
        if (i < 0 || i >= n) return;
        double lo = (i > 0 ? cuts.points[i - 1] : 0) + step, hi = (i + 1 < n ? cuts.points[i + 1] : duration) - step;
        if (lo > hi) return;
        t = std::clamp(t, lo, hi);
        if (needKeys() && keysUsable()) {
            auto a = std::lower_bound(keys.begin(), keys.end(), lo - 1e-9), b = std::upper_bound(keys.begin(), keys.end(), hi + 1e-9);
            if (a == b) return;  // no keyframe between the neighbours
            double best = *a;
            for (auto it = a; it != b; ++it)
                if (std::fabs(*it - t) < std::fabs(best - t)) best = *it;
            t = best;
        } else if (video && fps > 0) {
            t = std::clamp(std::round(t * fps) / fps, lo, hi);
        }
        if (std::fabs(cuts.points[i] - t) < 1e-9) return;
        cuts.points[i] = t;
        playhead = std::min(t, maxT());
        requestFrame();
        inval(timelineR());
        inval(infoR);
    }
    void stepFrames(int dir, bool shift, bool ctrl) {
        double t = playhead;
        if (ctrl) {
            if (keysUsable()) {
                if (dir > 0) {
                    auto it = std::upper_bound(keys.begin(), keys.end(), t + step / 2);
                    t = it == keys.end() ? t : *it;
                } else {
                    auto it = std::lower_bound(keys.begin(), keys.end(), t - step / 2);
                    t = it == keys.begin() ? 0 : *(it - 1);
                }
            } else {
                t += dir * 5.0;
            }
        } else if (shift) {
            t += dir * 1.0;
        } else {
            t += dir * (video ? step : 0.1);
        }
        message.clear();
        setPlayhead(t);
    }

    // ---- buttons ----
    void refreshButtons() {
        if (buttons.empty()) return;
        bool removed = cuts.removed.size() > 0 && cuts.removed[std::clamp(cuts.partAt(playhead), 0, cuts.parts() - 1)];
        for (auto& b : buttons) {
            switch (b.id) {
                case B_Prev: b.enabled = clip > 0; break;
                case B_Next: b.enabled = !lastClip(); break;
                case B_Lossless: b.on = cuts.lossless; b.enabled = cur().modes != CutClip::ExactOnly; break;
                case B_Exact: b.on = !cuts.lossless; b.enabled = cur().modes != CutClip::LosslessOnly; break;
                case B_Play:
                    b.icon = playing ? I_Pause : I_Play;
                    b.enabled = video || aidx >= 0;
                    break;
                case B_Toggle: b.label = removed ? L"keep part  Del" : L"remove part  Del"; break;
                case B_Undo: b.enabled = !undo.empty(); break;
                case B_Clear: b.enabled = !cuts.points.empty() || cuts.active(); break;
                case B_NextClip: b.label = lastClip() ? L"done  Enter" : L"next clip  Enter"; break;
                default: break;
            }
        }
    }
    int buttonAt(POINT p) const {
        for (size_t i = 0; i < buttons.size(); i++)
            if (PtInRect(&buttons[i].r, p)) return (int)i;
        return -1;
    }
    int cutAt(POINT p) const {
        if (p.y < stripR.top || p.y > kfR.bottom) return -1;
        int best = -1, bestD = S(7);
        for (int i = 0; i < (int)cuts.points.size(); i++) {
            double t = cuts.points[i];
            if (t < v0 || t > v1) continue;
            int d = std::abs(xAt(t) - p.x);
            if (d <= bestD) best = i, bestD = d;
        }
        return best;
    }
    void run(int id) {
        switch (id) {
            case B_Prev: goClip(clip - 1); break;
            case B_Next: goClip(clip + 1); break;
            case B_Lossless: setMode(true); break;
            case B_Exact: setMode(false); break;
            case B_Play: togglePlay(); break;
            case B_In: setInOut(true); break;
            case B_Out: setInOut(false); break;
            case B_Split: split(); break;
            case B_Toggle: togglePart(cuts.partAt(playhead)); break;
            case B_Undo: undoLast(); break;
            case B_Clear: clearAll(); break;
            case B_Close: close(); break;
            case B_NextClip: nextOrDone(); break;
        }
    }

    std::wstring modeText() const {
        if (preview()) {
            const std::wstring copy = L"  ·  this is a small copy to cut on; the download has full quality";
            if (cur().modes == CutClip::ExactOnly) return L"EXACT  the sound is cut to the sample" + copy;
            return cuts.lossless ? L"LOSSLESS  nothing is re-encoded by the cut; each point moves to the nearest keyframe, up to a few seconds away" + copy
                                 : L"EXACT  cuts land on the frame you pick; the video is encoded (LOSSY)" + copy;
        }
        if (cuts.lossless) {
            std::wstring s = video ? L"LOSSLESS  nothing is re-encoded; cuts land on keyframes (the ticks under the parts)"
                                   : L"LOSSLESS  nothing is re-encoded; cuts land within a few milliseconds";
            if (video && !keysReady) s += L"  ·  reading the keyframes...";
            else if (video && keys.empty()) s += L"  ·  no keyframes could be read: use EXACT";
            return s;
        }
        return L"EXACT  cuts land on any frame; the file is encoded with the Convert options";
    }

    // ---- painting ----
    void button(Painter& p, const Button& b, int index) const {
        bool primary = b.id == B_NextClip;
        bool filled = b.enabled && (b.on || (primary && pressBtn != index) || pressBtn == index);
        bool hot = b.enabled && hoverBtn == index;
        const bool choice = b.id == B_Lossless || b.id == B_Exact;  // the mode not taken is quieter
        if (filled) p.fill(b.r, theme->ink);
        else if (hot) p.fill(b.r, theme->hover);
        p.frame(b.r, filled ? theme->ink : !b.enabled ? theme->rule : hot ? theme->mid : theme->line);
        COLORREF c = filled ? theme->bg : !b.enabled ? theme->dim : choice && !hot ? theme->mid : theme->ink;
        if (b.icon >= 0) p.icon(b.icon, b.r, c, std::min<int>(b.r.bottom - b.r.top, b.r.right - b.r.left) * 5 / 10);
        else p.text(b.r, b.label, c, b.big ? fonts->big : fonts->bold, DT_CENTER);
    }
    void hatch(HDC dc, const RECT& r) const {
        int saved = SaveDC(dc);
        IntersectClipRect(dc, r.left, r.top, r.right, r.bottom);
        HPEN pen = CreatePen(PS_SOLID, 1, theme->line);
        HGDIOBJ old = SelectObject(dc, pen);
        int h = r.bottom - r.top;
        for (int x = r.left - h; x < r.right; x += S(9)) {
            MoveToEx(dc, x, r.bottom, nullptr);
            LineTo(dc, x + h, r.top);
        }
        SelectObject(dc, old);
        DeleteObject(pen);
        RestoreDC(dc, saved);
    }
    // The strip the ghost line and its time cover.
    RECT ghostR(int x) const {
        const int w = fonts->charW * 14;
        const bool left = x + w > rulerR.right;
        return RECT{left ? x - w : x, rulerR.top, left ? x + 1 : x + w, stripR.bottom};
    }
    void setGhost(int x) {
        if (x == ghostX) return;
        if (ghostX >= 0) inval(ghostR(ghostX));
        ghostX = x;
        if (x >= 0) inval(ghostR(x));
    }
    void paintTimeline(Painter& p, HDC dc) {
        // Ruler: labels at a step that leaves room for them.
        double pxPerSec = (barR.right - barR.left) / span();
        int labelW = p.measure(L"00:00:00.0", fonts->mono) + S(18);
        static const double stepsList[] = {0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 14400};
        double st = stepsList[std::size(stepsList) - 1];
        for (double s : stepsList)
            if (s * pxPerSec >= labelW) {
                st = s;
                break;
            }
        int dec = st < 1 ? 1 : 0;
        double minor = st / 5;
        if (minor * pxPerSec >= S(5))
            for (double t = std::ceil(v0 / minor) * minor; t <= v1; t += minor) p.vline(xAt(t), rulerR.bottom - S(4), rulerR.bottom, theme->line);
        for (double t = std::ceil(v0 / st - 1e-9) * st; t <= v1 + 1e-9; t += st) {
            int x = xAt(t);
            p.vline(x, rulerR.top + S(4), rulerR.bottom, theme->mid);
            if (x + labelW - S(14) <= rulerR.right) p.text(RECT{x + S(4), rulerR.top, x + labelW, rulerR.bottom - S(2)}, clockText(t, dec), theme->mid, fonts->mono);
        }
        p.hline(barR.left, barR.right, rulerR.bottom, theme->line);
        // Filmstrip.
        if (stripR.bottom > stripR.top) {
            p.fill(stripR, theme->off);
            for (auto& s : slots()) {
                auto it = thumbs.find(s.key);
                RECT in{s.r.left + 1, s.r.top + 1, s.r.right - 1, s.r.bottom - 1};
                if (it != thumbs.end() && it->second) {
                    int saved = SaveDC(dc);
                    IntersectClipRect(dc, in.left, in.top, in.right, in.bottom);
                    p.bitmap(it->second, RECT{in.left, in.top, in.left + thumbW - 2, in.bottom});
                    RestoreDC(dc, saved);
                }
            }
            if (video && !keysReady) p.text(stripR, L"reading the file...", theme->mid, fonts->normal, DT_CENTER);
            else if (!video) p.text(stripR, L"sound only", theme->mid, fonts->normal, DT_CENTER);
        }
        // Parts: kept ones are solid, removed ones hatched.
        for (int i = 0; i < cuts.parts(); i++) {
            Range r = cuts.part(i, duration);
            int x0 = std::max<int>(xAt(r.first), barR.left), x1 = std::min<int>(xAt(r.second), barR.right);
            if (x1 <= x0) continue;
            RECT pr{x0, barR.top, x1, barR.bottom};
            bool rem = cuts.removed[i] != 0;
            if (rem) {
                p.fill(pr, theme->bg);
                hatch(dc, pr);
            } else {
                p.fill(pr, i == hoverPart ? theme->line : theme->hover);
            }
            p.frame(pr, i == hoverPart ? theme->ink : theme->mid);
            std::wstring label = rem ? L"removed" : clockText(r.second - r.first, r.second - r.first < 60 ? 1 : 0);
            int textW = p.measure(label, fonts->mono);
            if (textW + S(12) < x1 - x0) {
                RECT lr{x0, barR.top, x1, barR.bottom};
                if (rem) {
                    int lw = textW + S(10);
                    RECT box{(x0 + x1 - lw) / 2, barR.top + S(6), (x0 + x1 + lw) / 2, barR.bottom - S(6)};
                    p.fill(box, theme->bg);
                }
                p.text(lr, label, rem ? theme->mid : theme->ink, fonts->mono, DT_CENTER);
            }
        }
        // Keyframes (one tick per pixel column at most).
        if (video && keysReady && !preview()) {
            int last = INT_MIN;
            COLORREF c = cuts.lossless ? theme->mid : theme->line;
            for (auto it = std::lower_bound(keys.begin(), keys.end(), v0); it != keys.end() && *it <= v1; ++it) {
                int x = xAt(*it);
                if (x == last) continue;
                p.vline(x, kfR.top + S(2), kfR.bottom, c);
                last = x;
            }
        }
        // Cuts: In and Out as brackets facing the kept span; splits as a line with a handle to drag.
        for (int i = 0; i < (int)cuts.points.size(); i++) {
            double t = cuts.points[i];
            if (t < v0 || t > v1) continue;
            int x = xAt(t);
            bool hot = i == hoverCut || (drag == MoveCut && i == dragCut);
            bool in = isIn(t), out = isOut(t);
            int thick = hot ? 3 : 2;
            if (in || out) {
                int arm = S(9);
                int xx = in ? x : x - thick;
                p.fill(RECT{xx, stripR.top, xx + thick, kfR.bottom}, theme->ink);
                int ax0 = in ? x : x - arm, ax1 = in ? x + arm : x;
                p.fill(RECT{ax0, stripR.top, ax1, stripR.top + thick}, theme->ink);
                p.fill(RECT{ax0, kfR.bottom - thick, ax1, kfR.bottom}, theme->ink);
                RECT tag{in ? x + S(3) : x - S(3) - p.measure(in ? L"IN" : L"OUT", fonts->bold) - S(8), stripR.top + S(3), 0, stripR.top + S(3) + fonts->textH};
                tag.right = tag.left + p.measure(in ? L"IN" : L"OUT", fonts->bold) + S(8);
                p.fill(tag, theme->ink);
                p.text(tag, in ? L"IN" : L"OUT", theme->bg, fonts->bold, DT_CENTER);
            } else {
                p.vline(x, stripR.top, barR.bottom, theme->ink);
                if (hot) p.vline(x + 1, stripR.top, barR.bottom, theme->ink);
                p.fill(RECT{x - S(5), barR.bottom - S(2), x + S(6), kfR.bottom}, hot ? theme->ink : theme->mid);
            }
        }
        if (ghostX >= 0) {
            const RECT g = ghostR(ghostX);
            const bool left = g.left < ghostX;
            const std::wstring at = clockText(tAt(ghostX), 2);
            const int tw = p.measure(at, fonts->mono) + S(10);
            RECT tag{left ? ghostX - tw : ghostX + 1, rulerR.top, left ? ghostX : ghostX + 1 + tw, rulerR.bottom};
            p.fill(tag, theme->bg);
            p.text(tag, at, theme->ink, fonts->mono, DT_CENTER);
            p.vline(ghostX, rulerR.top, stripR.bottom, theme->mid);
        }
        // Playhead.
        if (playhead >= v0 && playhead <= v1) {
            int x = xAt(playhead);
            p.fill(RECT{x - S(6), rulerR.top, x + S(7), rulerR.top + S(8)}, theme->ink);
            p.fill(RECT{x, rulerR.top, x + 2, barR.bottom}, theme->ink);
        }
        // Overview: the whole file, the kept parts filled, the part in view framed.
        p.frame(ovR, theme->line);
        for (int i = 0; i < cuts.parts(); i++) {
            if (cuts.removed[i]) continue;
            Range r = cuts.part(i, duration);
            p.fill(RECT{ovX(r.first), ovR.top + S(3), std::max(ovX(r.second), ovX(r.first) + 1), ovR.bottom - S(3)}, theme->mid);
        }
        RECT vr{ovX(v0), ovR.top, std::max(ovX(v1), ovX(v0) + S(4)), ovR.bottom};
        p.frame(vr, theme->ink);
        p.vline(ovX(playhead), ovR.top, ovR.bottom, theme->ink);
    }
    void paint(HDC dc, HRGN rgn) {
        RECT rc;
        GetClientRect(hwnd, &rc);
        if (!back || backW != rc.right || backH != rc.bottom) {
            if (back) DeleteObject(back);
            back = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
            backW = rc.right;
            backH = rc.bottom;
        }
        HDC m = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(m, back);
        if (rgn) SelectClipRgn(m, rgn);  // only what changed is drawn (the playback repaints thin strips)
        Painter p(m, *theme, *fonts);
        p.fill(rc, theme->bg);
        // Title: the clip counter between its arrows, then the file.
        int total = (int)clips->size();
        p.text(counterR, std::to_wstring(clip + 1) + L" / " + std::to_wstring(total), theme->ink, fonts->monoBold, DT_CENTER);
        p.text(nameR, p.fit(name, nameR.right - nameR.left, fonts->big), theme->ink, fonts->big);
        // Picture.
        p.fill(boxR, theme->off);
        if (video) {
            p.frame(picR, theme->line);
            RECT in{picR.left + 1, picR.top + 1, picR.right - 1, picR.bottom - 1};
            if (frame) p.bitmap(frame, in);
            else p.text(in, frameLoading ? L"Rendering the frame..." : frameErr, theme->mid, fonts->normal, DT_CENTER);
        } else {
            p.text(boxR, aidx >= 0 ? L"Sound only: Space plays it" : L"", theme->mid, fonts->normal, DT_CENTER);
        }
        // Where the playhead is, the In and Out, what is kept.
        {
            RECT pr = btn(B_Play).r;
            int x = pr.right + S(12);
            x += p.text(RECT{x, infoR.top, infoR.right, infoR.bottom}, clockText(playhead, 3), theme->ink, fonts->monoBold);
            x += p.text(RECT{x, infoR.top, infoR.right, infoR.bottom}, L" / " + clockText(duration, 3), theme->mid, fonts->mono);
            std::wstring where;
            if (cuts.active()) where += L"   IN " + clockText(inPt(), 3) + L"   OUT " + clockText(outPt(), 3);
            int pi = std::clamp(cuts.partAt(playhead), 0, cuts.parts() - 1);
            if (cuts.active() && cuts.removed[pi]) where += L"   ·  removed here";
            if (video && !preview() && atKey(playhead)) where += L"   ·  keyframe";
            if (frameLoading && frame && !playing) where += L"   ·  rendering...";
            std::wstring right = !message.empty() ? message : cuts.active() ? describeCuts(cuts, duration) : L"nothing removed";
            HFONT rf = message.empty() ? fonts->normal : fonts->bold;
            int rw = std::min<int>(p.measure(right, rf), (infoR.right - infoR.left) * 45 / 100);
            p.text(RECT{x, infoR.top, infoR.right - rw - S(16), infoR.bottom}, where, theme->mid, fonts->mono);
            p.text(RECT{infoR.right - rw, infoR.top, infoR.right, infoR.bottom}, p.fit(right, rw, rf), message.empty() ? theme->mid : theme->ink, rf, DT_RIGHT);
        }
        paintTimeline(p, m);
        for (size_t i = 0; i < buttons.size(); i++) button(p, buttons[i], (int)i);
        p.text(modeR, p.fit(modeText(), modeR.right - modeR.left, fonts->normal), theme->mid, fonts->normal);
        p.text(hintR,
               p.fit(L"Space play  ·  Shift+I / O go to In / Out  ·  arrows: frame, Shift 1 s, Ctrl keyframe  ·  click a part to remove it, right-click a cut to delete it  ·  "
                     L"wheel zoom, Z fit  ·  PgUp / PgDn clip",
                     hintR.right - hintR.left, fonts->normal),
               theme->mid, fonts->normal);
        p.frame(rc, theme->line);
        SelectClipRgn(m, nullptr);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, m, 0, 0, SRCCOPY);
        SelectObject(m, old);
        DeleteDC(m);
    }

    // ---- input ----
    void updateHover(POINT pt, bool track = true) {
        int b = drag == None ? buttonAt(pt) : -1;
        int c = drag == None ? cutAt(pt) : -1;
        int part = drag == None && c < 0 && pt.y >= barR.top && pt.y < barR.bottom && pt.x >= barR.left && pt.x < barR.right ? cuts.partAt(tAt(pt.x)) : -1;
        if (b != hoverBtn) {
            if (hoverBtn >= 0) inval(buttons[hoverBtn].r);
            hoverBtn = b;
            if (b >= 0) inval(buttons[b].r);
        }
        const bool ruler = drag == None && b < 0 && c < 0 && pt.y >= rulerR.top && pt.y < stripR.bottom && pt.x >= barR.left && pt.x < barR.right;
        setGhost(ruler && std::abs(pt.x - xAt(playhead)) > S(8) ? pt.x : -1);  // the playhead marks its own place
        if (c != hoverCut || part != hoverPart) {
            hoverCut = c;
            hoverPart = part;
            inval(timelineR());
        }
        if (track && !tracking) {
            TRACKMOUSEEVENT te{sizeof te, TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&te);
            tracking = true;
        }
    }
    void mouseDown(POINT pt) {
        message.clear();
        setGhost(-1);
        int b = buttonAt(pt);
        if (b >= 0) {
            if (!buttons[b].enabled) return;
            pressBtn = b;
            inval(buttons[b].r);
            SetCapture(hwnd);
            return;
        }
        int c = cutAt(pt);
        bool inX = pt.x >= barR.left - S(4) && pt.x <= barR.right + S(4);
        if (c >= 0) {
            resumeAfterDrag = playing;
            stopPlay();
            drag = MoveCut;
            dragCut = c;
            undo.push_back(cuts);
            playhead = std::min(cuts.points[c], maxT());
            requestFrame();
        } else if (inX && pt.y >= rulerR.top && pt.y < stripR.bottom) {
            resumeAfterDrag = playing;
            drag = Scrub;
            setPlayhead(tAt(pt.x), false);
        } else if (inX && pt.y >= barR.top && pt.y < kfR.bottom) {
            drag = BarPress;
            pressX = pt.x;
            pressPart = cuts.partAt(tAt(pt.x));
        } else if (pt.x >= ovR.left && pt.x <= ovR.right && pt.y >= ovR.top - S(3) && pt.y <= ovR.bottom + S(3)) {
            drag = Overview;
            centerOn(ovT(pt.x));
        } else if (PtInRect(&boxR, pt)) {
            togglePlay();  // a click on the picture plays or pauses
            return;
        } else {
            return;
        }
        SetCapture(hwnd);
        inval(timelineR());
        inval(infoR);
    }
    void centerOn(double t) {
        double s = span();
        v0 = t - s / 2;
        v1 = v0 + s;
        viewChanged();
    }
    void mouseMove(POINT pt) {
        switch (drag) {
            case Scrub: setPlayhead(tAt(pt.x), false); break;
            case BarPress:
                if (std::abs(pt.x - pressX) > S(4)) {
                    resumeAfterDrag = playing;
                    drag = Scrub;
                    setPlayhead(tAt(pt.x), false);
                }
                break;
            case MoveCut: moveCut(dragCut, tAt(pt.x)); break;
            case Overview: centerOn(ovT(pt.x)); break;
            case None: updateHover(pt); break;
        }
    }
    void mouseUp(POINT pt) {
        if (pressBtn >= 0) {
            int b = pressBtn;
            pressBtn = -1;
            inval(buttons[b].r);
            ReleaseCapture();
            if (buttonAt(pt) == b) run(buttons[b].id);
            return;
        }
        Drag d = drag;
        drag = None;
        ReleaseCapture();
        if (d == BarPress) togglePart(pressPart);
        if (d == MoveCut) {
            cuts.normalize(duration);
            if (!undo.empty() && undo.back().points == cuts.points) undo.pop_back();
            changed();
        }
        if ((d == Scrub || d == MoveCut) && resumeAfterDrag) startPlay();
        resumeAfterDrag = false;
        refreshButtons();
        inval(timelineR());
        inval(btnRow);
        updateHover(pt);
    }
    void rightUp(POINT pt) {
        int c = cutAt(pt);
        if (c >= 0) edit([&] { cuts.erase(c); });
    }
    // Fractions of a notch count: a touchpad zooms and pans as finely as the fingers move.
    void wheel(POINT pt, double notches, bool shift) {
        setGhost(-1);
        if (shift) {
            double d = -notches * span() * 0.15;
            v0 += d;
            v1 += d;
            viewChanged();
            return;
        }
        double anchor = pt.x >= barR.left && pt.x <= barR.right && pt.y >= rulerR.top && pt.y <= ovR.bottom ? tAt(pt.x) : playhead;
        zoom(std::pow(0.8, notches), anchor);
    }
    void key(WPARAM k) {
        bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
        switch (k) {
            case VK_SPACE: togglePlay(); break;
            case VK_LEFT: stepFrames(-1, shift, ctrl); break;
            case VK_RIGHT: stepFrames(1, shift, ctrl); break;
            case VK_HOME: setPlayhead(0); break;
            case VK_END: setPlayhead(maxT()); break;
            case VK_PRIOR: goClip(clip - 1); break;
            case VK_NEXT: goClip(clip + 1); break;
            case VK_DELETE: togglePart(cuts.partAt(playhead)); break;
            case VK_BACK: deleteNearest(); break;
            case 'Z':
                if (ctrl) undoLast();
                break;
            case VK_ESCAPE: close(); break;
            case VK_RETURN: nextOrDone(); break;
            default: break;
        }
    }

    // Letter shortcuts come as characters (whatever the keyboard layout).
    void character(WPARAM c) {
        if (GetKeyState(VK_CONTROL) < 0) return;
        bool shift = GetKeyState(VK_SHIFT) < 0;
        switch (towlower((wint_t)c)) {
            case 's': split(); break;
            case 'i': shift ? goInOut(true) : setInOut(true); break;
            case 'o': shift ? goInOut(false) : setInOut(false); break;
            case 'k':
                if (playing) stopPlay();
                break;
            case 'l':
                if (!playing) startPlay();
                break;
            case 'x': clearAll(); break;
            case 'z':
                v0 = 0;
                v1 = duration;
                viewChanged();
                break;
            default: break;
        }
    }

    void onFrame() {
        if (!w) return;
        std::lock_guard<std::mutex> lk(w->mu);
        if (!w->frameReady) return;
        w->frameReady = false;
        if (playing) {  // the playback shows its own frames
            if (w->frameBmp) DeleteObject(w->frameBmp);
            w->frameBmp = nullptr;
            frameLoading = false;
            return;
        }
        if (w->frameBmp || !w->frameErr.empty()) {
            if (frame) DeleteObject(frame);
            frame = std::exchange(w->frameBmp, nullptr);
            frameErr = w->frameErr;
        }
        frameLoading = w->frameDoneSeq != w->frameSeq;
        inval(picR);
        inval(infoR);
    }
    void onThumbs() {
        if (!w) return;
        std::vector<std::pair<long long, HBITMAP>> got;
        {
            std::lock_guard<std::mutex> lk(w->mu);
            got.swap(w->thumbDone);
        }
        for (auto& g : got) {
            auto& slot = thumbs[g.first];
            if (slot) DeleteObject(slot);
            slot = g.second;
        }
        inval(stripR);
    }
    void onKeys() {
        if (!w) return;
        {
            std::lock_guard<std::mutex> lk(w->mu);
            if (!w->keysDone) return;  // a late message from the clip before
            keys = w->keys;
            keysErr = w->keysErr;
        }
        keysReady = true;
        snapToKeys();
        requestThumbs();
        changed();
        inval(stripR);
    }
};

LRESULT CALLBACK cutProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Editor* e = (Editor*)GetWindowLongPtrW(h, GWLP_USERDATA);
    auto pt = [&] { return POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; };
    switch (msg) {
        case WM_NCCREATE: SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW*)lp)->lpCreateParams); break;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            HRGN rgn = CreateRectRgn(0, 0, 0, 0);
            bool got = GetUpdateRgn(h, rgn, FALSE) > NULLREGION;
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            if (e) e->paint(dc, got ? rgn : nullptr);
            EndPaint(h, &ps);
            DeleteObject(rgn);
            return 0;
        }
        case WM_NCHITTEST: {  // the title row moves the window
            LRESULT r = DefWindowProcW(h, msg, wp, lp);
            if (!e || r != HTCLIENT) return r;
            POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(h, &p);
            return PtInRect(&e->titleR, p) && e->buttonAt(p) < 0 ? HTCAPTION : r;
        }
        case WM_SETCURSOR:
            if (e && LOWORD(lp) == HTCLIENT) {
                POINT p;
                GetCursorPos(&p);
                ScreenToClient(h, &p);
                LPCWSTR c = e->drag == Editor::MoveCut || e->cutAt(p) >= 0 ? IDC_SIZEWE : e->buttonAt(p) >= 0 || PtInRect(&e->boxR, p) ? IDC_HAND : IDC_ARROW;
                SetCursor(LoadCursor(nullptr, c));
                return TRUE;
            }
            break;
        case WM_MOUSEMOVE:
            if (e) e->mouseMove(pt());
            return 0;
        case WM_MOUSELEAVE:
            if (e && e->drag == Editor::None) {
                e->tracking = false;  // set again by the next move inside
                e->updateHover(POINT{-10000, -10000}, false);
            }
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
            if (e) e->mouseDown(pt());
            return 0;
        case WM_LBUTTONUP:
            if (e) e->mouseUp(pt());
            return 0;
        case WM_RBUTTONUP:
            if (e) e->rightUp(pt());
            return 0;
        case WM_MOUSEWHEEL:
            if (e) {
                POINT p = pt();
                ScreenToClient(h, &p);
                e->wheel(p, GET_WHEEL_DELTA_WPARAM(wp) / (double)WHEEL_DELTA, (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) != 0);
            }
            return 0;
        case WM_MOUSEHWHEEL:
            if (e) e->wheel(pt(), -GET_WHEEL_DELTA_WPARAM(wp) / (double)WHEEL_DELTA, true);
            return 0;
        case WM_KEYDOWN:
            if (e) e->key(wp);
            return 0;
        case WM_CHAR:
            if (e) e->character(wp);
            return 0;
        case WM_CLOSE:
            if (e) e->close();
            return 0;
        case kFrameMsg:
            if (e) e->onFrame();
            return 0;
        case kThumbMsg:
            if (e) e->onThumbs();
            return 0;
        case kKeysMsg:
            if (e) e->onKeys();
            return 0;
        case kPlayMsg:
            if (e) e->onPlayFrame();
            return 0;
        case kPlayTickMsg:
            if (e) e->onPlayTick();
            return 0;
        case kPlayEndMsg:
            if (e) e->onPlayEnd(wp);
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

void runCutEditor(HWND owner, std::vector<CutClip>& clips, int start, Deps& deps, const Theme& theme, const Fonts& fonts, int dpi) {
    if (clips.empty()) return;
    start = std::clamp(start, 0, (int)clips.size() - 1);
    static bool registered = false;
    HINSTANCE inst = (HINSTANCE)GetWindowLongPtrW(owner, GWLP_HINSTANCE);
    if (!registered) {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = cutProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = kCutClass;
        RegisterClassExW(&wc);
        registered = true;
    }
    Editor e;
    e.theme = &theme;
    e.fonts = &fonts;
    e.dpi = dpi;
    e.deps = &deps;
    e.clips = &clips;
    e.lastLossless = clips[start].cuts.lossless;  // a file with no cut yet carries the mode to start with

    // Layout: a fixed 16:9 picture box (every clip fits in it, so the window keeps its size from clip to clip)
    // over a compact timeline.
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi);
    RECT work = mi.rcWork;
    int workW = work.right - work.left, workH = work.bottom - work.top;
    int W = std::min<int>(workW - e.S(24), std::max<int>(e.S(1150), workW * 72 / 100));
    W = std::min<int>(W, e.S(2400));
    int pad = e.S(18);
    e.stripH = e.S(54);
    int titleH = fonts.lineH, infoH = fonts.lineH, rulerH = e.S(20), barH = e.S(34), kfH = e.S(9), ovH = e.S(12), btnH = fonts.lineH,
        lineH = fonts.textH + e.S(4);
    int fixed = pad + titleH + e.S(10) + e.S(8) + infoH + e.S(6) + rulerH + e.stripH + barH + kfH + e.S(8) + ovH + e.S(14) + btnH + e.S(8) + lineH * 2 + pad;
    int boxW = W - 2 * pad;
    int boxH = std::min<int>((int)std::lround(boxW * 9.0 / 16), std::max(e.S(160), workH - e.S(24) - fixed));
    int H = fixed + boxH;
    int y = pad;
    e.titleR = RECT{pad, y, W - pad, y + titleH};
    y += titleH + e.S(10);
    e.boxR = RECT{pad, y, W - pad, y + boxH};
    y += boxH + e.S(8);
    e.infoR = RECT{pad, y, W - pad, y + infoH};
    y += infoH + e.S(6);
    e.rulerR = RECT{pad, y, W - pad, y + rulerH};
    y += rulerH;
    e.stripR = RECT{pad, y, W - pad, y + e.stripH};
    y += e.stripH;
    e.barR = RECT{pad, y, W - pad, y + barH};
    y += barH;
    e.kfR = RECT{pad, y, W - pad, y + kfH};
    y += kfH + e.S(8);
    e.ovR = RECT{pad, y, W - pad, y + ovH};
    y += ovH + e.S(14);
    e.btnRow = RECT{0, y - e.S(2), W, y + btnH + e.S(2)};
    int btnY = y;
    y += btnH + e.S(8);
    e.modeR = RECT{pad, y, W - pad, y + lineH};
    y += lineH;
    e.hintR = RECT{pad, y, W - pad, y + lineH};

    // Buttons, in BtnId order: the clip arrows and the mode at the top; play beside the time; the edits at the
    // bottom left; close and next clip at the bottom right.
    HDC sdc = GetDC(owner);  // measure before the window exists
    auto mw = [&](const std::wstring& s, HFONT f) {
        HGDIOBJ o = SelectObject(sdc, f);
        SIZE sz{};
        GetTextExtentPoint32W(sdc, s.c_str(), (int)s.size(), &sz);
        SelectObject(sdc, o);
        return (int)sz.cx;
    };
    auto bw = [&](const std::wstring& s) { return mw(s, fonts.bold) + e.S(26); };
    int arrow = fonts.lineH + e.S(4);
    int counterW = mw(std::to_wstring(clips.size()) + L" / " + std::to_wstring(clips.size()), fonts.monoBold) + e.S(16);
    e.buttons.push_back({B_Prev, RECT{pad, pad, pad + arrow, pad + titleH}, L"‹", true, false, -1, true});
    e.counterR = RECT{pad + arrow, pad, pad + arrow + counterW, pad + titleH};
    e.buttons.push_back({B_Next, RECT{e.counterR.right, pad, e.counterR.right + arrow, pad + titleH}, L"›", true, false, -1, true});
    int modeW = std::max(bw(L"LOSSLESS"), bw(L"EXACT"));
    e.buttons.push_back({B_Lossless, RECT{W - pad - 2 * modeW, pad, W - pad - modeW, pad + titleH}, L"LOSSLESS"});
    e.buttons.push_back({B_Exact, RECT{W - pad - modeW + 1, pad, W - pad, pad + titleH}, L"EXACT"});
    e.nameR = RECT{e.counterR.right + arrow + e.S(16), pad, W - pad - 2 * modeW - e.S(20), pad + titleH};
    e.buttons.push_back({B_Play, RECT{pad, e.infoR.top, pad + arrow + e.S(8), e.infoR.bottom}, L"play"});
    int x = pad;
    auto add = [&](int id, const std::wstring& label, int width = 0) {
        int wid = width ? width : bw(label);
        e.buttons.push_back({id, RECT{x, btnY, x + wid, btnY + btnH}, label});
        x += wid + e.S(8);
    };
    add(B_In, L"set In  I");
    add(B_Out, L"set Out  O");
    x += e.S(10);
    add(B_Split, L"split  S");
    add(B_Toggle, L"remove part  Del", std::max(bw(L"remove part  Del"), bw(L"keep part  Del")));
    add(B_Undo, L"undo  Ctrl+Z");
    add(B_Clear, L"clear  X");
    int nw = std::max(bw(L"next clip  Enter"), bw(L"done  Enter")), cw = bw(L"close  Esc");
    e.buttons.push_back({B_Close, RECT{W - pad - nw - e.S(8) - cw, btnY, W - pad - nw - e.S(8), btnY + btnH}, L"close  Esc"});
    e.buttons.push_back({B_NextClip, RECT{W - pad - nw, btnY, W - pad, btnY + btnH}, L"next clip  Enter"});
    ReleaseDC(owner, sdc);

    RECT orc;
    GetWindowRect(owner, &orc);
    int wx = std::clamp<int>((orc.left + orc.right - W) / 2, work.left, std::max<int>(work.left, work.right - W));
    int wy = std::clamp<int>((orc.top + orc.bottom - H) / 2, work.top, std::max<int>(work.top, work.bottom - H));
    HWND hw = CreateWindowExW(WS_EX_TOOLWINDOW, kCutClass, L"Cut", WS_POPUP, wx, wy, W, H, owner, nullptr, inst, &e);
    if (!hw) return;
    e.hwnd = hw;
    e.loadClip(start);

    EnableWindow(owner, FALSE);
    ShowWindow(hw, SW_SHOW);
    SetForegroundWindow(hw);
    SetFocus(hw);
    MSG m;
    while (!e.done) {
        BOOL got = GetMessageW(&m, nullptr, 0, 0);
        if (got <= 0) {
            if (!got) PostQuitMessage((int)m.wParam);
            e.stopPlay();
            e.commitClip();
            break;
        }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    e.stopPlay();
    if (e.w) e.w->finish();
    e.w.reset();
    EnableWindow(owner, TRUE);  // before the editor goes: Windows then activates the owner, not another program
    DestroyWindow(hw);
    e.hwnd = nullptr;
    if (e.frame) DeleteObject(e.frame);
    if (e.back) DeleteObject(e.back);
    for (auto& t : e.thumbs)
        if (t.second) DeleteObject(t.second);
    SetForegroundWindow(owner);
}

}  // namespace ea::ui
