#include "cutter.h"

#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdio>
#include <condition_variable>
#include <cstring>
#include <cwctype>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include "../core/process.h"
#include "../core/util.h"

namespace ea::ui {

namespace {

const wchar_t* kCutClass = L"EncodeAllCut";
constexpr UINT kFrameMsg = WM_APP + 11, kThumbMsg = WM_APP + 12, kKeysMsg = WM_APP + 13;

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

HBITMAP toBitmap(const std::string& bgra, int w, int h) {
    if (w <= 0 || h <= 0 || bgra.size() != (size_t)w * h * 4) return nullptr;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    void* bits = nullptr;
    HBITMAP b = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (b) std::memcpy(bits, bgra.data(), bgra.size());
    return b;
}

// Frames, thumbnails and keyframes come from FFmpeg on worker threads; the latest request wins.
struct Workers {
    std::mutex mu;
    std::condition_variable cv;
    std::atomic<bool> stop{false};
    HWND hwnd = nullptr;
    Deps* deps = nullptr;
    std::wstring path;
    int vidx = -1;
    double startTime = 0;
    int picW = 0, picH = 0, thumbW = 0, thumbH = 0;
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
        HBITMAP b = toBitmap(c.out, w, h);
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

    void keyLoop() {
        ProcOpts opts;
        opts.lowPriority = true;
        deps->acquire(Dep::FFmpeg);
        Capture c = runCapture(deps->ffprobe(), {L"-v", L"error", L"-select_streams", std::to_wstring(vidx), L"-show_entries", L"packet=pts_time,flags", L"-of",
                                                 L"csv=p=0", path}, opts, 900000, &stop);
        deps->release(Dep::FFmpeg);
        if (stop) return;
        {
            std::lock_guard<std::mutex> lk(mu);
            keys = parseKeyframes(c.out, startTime);
            if (c.code != 0 || keys.empty())
                keysErr = c.timedOut ? L"Reading the keyframes took too long." : !c.err.empty() ? widen(trim(c.err).substr(0, 160)) : L"No keyframes were found.";
        }
        PostMessageW(hwnd, kKeysMsg, 0, 0);
    }

    void finish() {
        {
            std::lock_guard<std::mutex> lk(mu);
            stop = true;
        }
        cv.notify_all();
        for (auto& t : threads)
            if (t.joinable()) t.join();
        if (frameBmp) DeleteObject(frameBmp);
        for (auto& d : thumbDone)
            if (d.second) DeleteObject(d.second);
    }
};

enum BtnId { B_Lossless, B_Exact, B_Split, B_Toggle, B_TrimStart, B_TrimEnd, B_Delete, B_Undo, B_Clear, B_Cancel, B_Apply };

struct Button {
    int id = 0;
    RECT r{};
    std::wstring label;
    bool enabled = true, on = false;
};

struct Editor {
    const Theme* theme = nullptr;
    const Fonts* fonts = nullptr;
    int dpi = 96;
    HWND hwnd = nullptr;
    Workers* w = nullptr;
    std::wstring name;
    CutList cuts;
    std::vector<CutList> undo;
    double duration = 0, fps = 25, step = 0.04;
    bool video = false;
    std::vector<double> keys;
    bool keysReady = false;
    std::wstring keysErr;
    double playhead = 0, v0 = 0, v1 = 1;
    // layout
    int pad = 0, stripH = 0, thumbW = 0;
    RECT titleR{}, explainR{}, picR{}, infoR{}, rulerR{}, stripR{}, barR{}, kfR{}, ovR{}, btnRow{}, hintR{};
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
    bool done = false, applied = false, tracking = false;

    int S(int v) const { return scale(v, dpi); }
    double span() const { return std::max(1e-6, v1 - v0); }
    double maxT() const { return std::max(0.0, duration - (video ? step : 0.001)); }
    double tAt(int x) const { return std::clamp(v0 + (double)(x - barR.left) * span() / std::max(1L, barR.right - barR.left), 0.0, duration); }
    int xAt(double t) const { return barR.left + (int)std::lround((t - v0) / span() * (barR.right - barR.left)); }
    double ovT(int x) const { return std::clamp((double)(x - ovR.left) * duration / std::max(1L, ovR.right - ovR.left), 0.0, duration); }
    int ovX(double t) const { return ovR.left + (int)std::lround(t / std::max(1e-6, duration) * (ovR.right - ovR.left)); }
    bool lossless() const { return cuts.lossless; }
    bool needKeys() const { return lossless() && video; }  // lossless cuts with video land on keyframes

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
        inval(explainR);
        RECT mode{buttons[B_Lossless].r.left - S(2), buttons[B_Lossless].r.top - S(2), buttons[B_Exact].r.right + S(2), buttons[B_Exact].r.bottom + S(2)};
        inval(mode);
    }

    // ---- frames and thumbnails ----
    void requestFrame() {
        if (!video) return;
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
    bool atKey(double t) const {
        return keysReady && !keys.empty() && std::fabs(nearestIn(keys, t) - t) < step / 2;
    }
    // Where a cut at t lands: the nearest keyframe (lossless with video), else the nearest frame. NaN: nowhere yet.
    double landing(double t) {
        if (needKeys()) {
            if (!keysReady) {
                message = L"Still finding the keyframes...";
                return NAN;
            }
            if (keys.empty()) {
                message = L"No keyframes could be read (" + keysErr + L"). Use EXACT to cut this file.";
                return NAN;
            }
            return nearestIn(keys, t);
        }
        if (video && fps > 0) return std::round(t * fps) / fps;
        return std::round(t * 1000) / 1000;
    }
    void snapToKeys() {
        if (!needKeys() || !keysReady || keys.empty() || cuts.points.empty()) return;
        auto before = cuts.points;
        cuts.snap(keys, duration);
        cuts.normalize(duration);
        if (cuts.points != before) message = L"Cuts moved to the nearest keyframes (LOSSLESS cuts only land on them).";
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
    bool splitAt(double t) {  // inside an edit
        if (t <= 1e-3 || t >= duration - 1e-3) {
            message = needKeys() ? L"The nearest keyframe is the start of the file: no cut there." : L"A cut cannot sit at the very start or end.";
            return false;
        }
        if (!hasPointNear(t)) cuts.split(t, duration);
        return true;
    }
    void split() {
        message.clear();
        double t = landing(playhead);
        if (std::isnan(t)) return changed();
        if (hasPointNear(t)) {
            message = L"There is already a cut here.";
            return changed();
        }
        edit([&] { splitAt(t); });
        if (std::fabs(t - playhead) > step / 2) {
            setPlayhead(t);
            message = L"Cut on the nearest keyframe, " + clockText(t, 3) + L".";
            changed();
        }
    }
    void togglePart(int i) {
        if (i < 0 || i >= cuts.parts()) return;
        edit([&] { cuts.removed[i] = !cuts.removed[i]; });
        if (cuts.active() && cuts.keep(duration).empty()) {
            message = L"Every part is removed: keep at least one.";
            changed();
        }
    }
    void trim(bool start) {
        message.clear();
        double t = landing(playhead);
        if (std::isnan(t)) return changed();
        edit([&] {
            if (!splitAt(t)) return;
            for (int i = 0; i < cuts.parts(); i++) {
                Range r = cuts.part(i, duration);
                if (start ? r.second <= t + 1e-6 : r.first >= t - 1e-6) cuts.removed[i] = 1;
            }
        });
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
        if (ll == cuts.lossless) return;
        edit([&] {
            cuts.lossless = ll;
            snapToKeys();
        });
        inval(explainR);
    }
    void undoLast() {
        if (undo.empty()) return;
        cuts = undo.back();
        undo.pop_back();
        message.clear();
        changed();
    }
    bool canApply(std::wstring* why = nullptr) const {
        if (cuts.active() && cuts.keep(duration).empty()) {
            if (why) *why = L"Every part is removed: keep at least one.";
            return false;
        }
        if (needKeys() && !cuts.points.empty() && (!keysReady || keys.empty())) {
            if (why) *why = keysReady ? L"No keyframes could be read: use EXACT." : L"Still finding the keyframes...";
            return false;
        }
        return true;
    }
    void apply() {
        std::wstring why;
        if (!canApply(&why)) {
            message = why;
            return changed();
        }
        applied = done = true;
    }
    void moveCut(int i, double t) {
        int n = (int)cuts.points.size();
        if (i < 0 || i >= n) return;
        double lo = (i > 0 ? cuts.points[i - 1] : 0) + step, hi = (i + 1 < n ? cuts.points[i + 1] : duration) - step;
        if (lo > hi) return;
        t = std::clamp(t, lo, hi);
        if (needKeys()) {
            if (!keysReady || keys.empty()) return;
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
        playhead = t;
        requestFrame();
        inval(timelineR());
        inval(infoR);
    }
    void stepFrames(int dir, bool shift, bool ctrl) {
        double t = playhead;
        if (ctrl) {
            if (keysReady && !keys.empty()) {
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

    // ---- layout ----
    int measure(const std::wstring& s, HFONT f) const {
        HDC dc = GetDC(hwnd);
        HGDIOBJ old = SelectObject(dc, f);
        SIZE sz{};
        GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
        SelectObject(dc, old);
        ReleaseDC(hwnd, dc);
        return sz.cx;
    }
    void refreshButtons() {
        bool removed = cuts.removed.size() > 0 && cuts.removed[std::clamp(cuts.partAt(playhead), 0, cuts.parts() - 1)];
        for (auto& b : buttons) {
            switch (b.id) {
                case B_Lossless: b.on = cuts.lossless; break;
                case B_Exact: b.on = !cuts.lossless; break;
                case B_Toggle: b.label = removed ? L"keep part  Del" : L"remove part  Del"; break;
                case B_Delete: b.enabled = !cuts.points.empty(); break;
                case B_Undo: b.enabled = !undo.empty(); break;
                case B_Clear: b.enabled = !cuts.points.empty() || cuts.active(); break;
                case B_Apply: b.enabled = canApply(); break;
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
            case B_Lossless: setMode(true); break;
            case B_Exact: setMode(false); break;
            case B_Split: split(); break;
            case B_Toggle: togglePart(cuts.partAt(playhead)); break;
            case B_TrimStart: trim(true); break;
            case B_TrimEnd: trim(false); break;
            case B_Delete: deleteNearest(); break;
            case B_Undo: undoLast(); break;
            case B_Clear:
                edit([&] {
                    cuts.points.clear();
                    cuts.removed.assign(1, 0);
                });
                break;
            case B_Cancel: done = true; break;
            case B_Apply: apply(); break;
        }
    }

    std::wstring explain() const {
        if (cuts.lossless) {
            std::wstring s = video ? L"LOSSLESS  Cuts land on keyframes (the ticks under the parts) and every stream is copied bit-for-bit: nothing is re-encoded, and the Convert options do not apply."
                                   : L"LOSSLESS  Every stream is copied bit-for-bit, cut on its own packets (a few milliseconds apart): the Convert options do not apply.";
            if (video && !keysReady) s += L"  Finding the keyframes...";
            else if (video && keys.empty()) s += L"  No keyframes could be read: use EXACT.";
            return s;
        }
        return L"EXACT  Cuts land on any frame. The video and audio are encoded with the Convert options (LOSSY unless they are lossless); subtitles and "
               L"chapters are left out.";
    }

    // ---- painting ----
    void button(Painter& p, const Button& b, int index) const {
        bool primary = b.id == B_Apply;
        bool filled = b.enabled && (b.on || (primary && pressBtn != index) || pressBtn == index);
        bool hot = b.enabled && hoverBtn == index;
        if (filled) p.fill(b.r, theme->ink);
        else if (hot) p.fill(b.r, theme->hover);
        p.frame(b.r, filled || hot ? theme->ink : theme->mid);
        p.text(b.r, b.label, filled ? theme->bg : b.enabled ? theme->ink : theme->mid, fonts->bold, DT_CENTER);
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
            if (!keysReady) p.text(stripR, L"reading the file...", theme->mid, fonts->normal, DT_CENTER);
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
                    RECT box{(x0 + x1 - lw) / 2, barR.top + S(8), (x0 + x1 + lw) / 2, barR.bottom - S(8)};
                    p.fill(box, theme->bg);
                }
                p.text(lr, label, rem ? theme->mid : theme->ink, fonts->mono, DT_CENTER);
            }
        }
        // Keyframes (one tick per pixel column at most).
        if (video && keysReady) {
            int last = INT_MIN;
            COLORREF c = cuts.lossless ? theme->mid : theme->line;
            for (auto it = std::lower_bound(keys.begin(), keys.end(), v0); it != keys.end() && *it <= v1; ++it) {
                int x = xAt(*it);
                if (x == last) continue;
                p.vline(x, kfR.top + S(2), kfR.bottom, c);
                last = x;
            }
        }
        // Cuts: a line through the strip and the parts, with a handle to drag.
        for (int i = 0; i < (int)cuts.points.size(); i++) {
            double t = cuts.points[i];
            if (t < v0 || t > v1) continue;
            int x = xAt(t);
            bool hot = i == hoverCut || (drag == MoveCut && i == dragCut);
            p.vline(x, stripR.top, barR.bottom, theme->ink);
            if (hot) p.vline(x + 1, stripR.top, barR.bottom, theme->ink);
            p.fill(RECT{x - S(5), barR.bottom - S(2), x + S(6), kfR.bottom}, hot ? theme->ink : theme->mid);
        }
        // Playhead.
        if (playhead >= v0 && playhead <= v1) {
            int x = xAt(playhead);
            p.fill(RECT{x - S(6), rulerR.top, x + S(7), rulerR.top + S(8)}, theme->ink);
            p.fill(RECT{x, rulerR.top, x + 2, barR.bottom}, theme->ink);
        }
        // Overview: the whole file, the part in view framed.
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
    void paint(HDC dc) {
        RECT rc;
        GetClientRect(hwnd, &rc);
        HDC m = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ old = SelectObject(m, bmp);
        Painter p(m, *theme, *fonts);
        p.fill(rc, theme->bg);
        p.text(RECT{titleR.left, titleR.top, buttons[B_Lossless].r.left - S(20), titleR.bottom}, p.fit(L"Cut  ·  " + name, buttons[B_Lossless].r.left - S(20) - titleR.left, fonts->big),
               theme->ink, fonts->big);
        {
            HGDIOBJ of = SelectObject(m, fonts->normal);
            SetTextColor(m, theme->mid);
            std::wstring e = explain();
            RECT er = explainR;
            DrawTextW(m, e.c_str(), (int)e.size(), &er, DT_WORDBREAK | DT_NOPREFIX);
            SelectObject(m, of);
        }
        if (video) {
            p.fill(picR, theme->off);
            p.frame(picR, theme->line);
            RECT in{picR.left + 1, picR.top + 1, picR.right - 1, picR.bottom - 1};
            if (frame) p.bitmap(frame, in);
            else p.text(in, frameLoading ? L"Rendering the frame..." : frameErr, theme->mid, fonts->normal, DT_CENTER);
        }
        // Where the playhead is.
        {
            int x = p.text(infoR, clockText(playhead, 3), theme->ink, fonts->monoBold);
            x = infoR.left + x;
            x += p.text(RECT{x, infoR.top, infoR.right, infoR.bottom}, L"  /  " + clockText(duration, 3), theme->mid, fonts->mono);
            std::wstring where;
            int pi = std::clamp(cuts.partAt(playhead), 0, cuts.parts() - 1);
            if (cuts.parts() > 1) where += L"  ·  part " + std::to_wstring(pi + 1) + L" of " + std::to_wstring(cuts.parts()) + (cuts.removed[pi] ? L", removed" : L", kept");
            else where += cuts.removed[0] ? L"  ·  removed" : L"";
            if (video && atKey(playhead)) where += L"  ·  keyframe";
            if (frameLoading && frame) where += L"  ·  rendering...";
            std::wstring right = !message.empty() ? message : cuts.active() ? describeCuts(cuts, duration) : L"nothing removed yet";
            int rw = std::min<int>(p.measure(right, message.empty() ? fonts->normal : fonts->bold), (infoR.right - infoR.left) / 2);
            p.text(RECT{x, infoR.top, infoR.right - rw - S(16), infoR.bottom}, where, theme->mid, fonts->normal);
            p.text(RECT{infoR.right - rw, infoR.top, infoR.right, infoR.bottom}, p.fit(right, rw, message.empty() ? fonts->normal : fonts->bold),
                   message.empty() ? theme->mid : theme->ink, message.empty() ? fonts->normal : fonts->bold, DT_RIGHT);
        }
        paintTimeline(p, m);
        for (size_t i = 0; i < buttons.size(); i++) button(p, buttons[i], (int)i);
        {
            HGDIOBJ of = SelectObject(m, fonts->normal);
            SetTextColor(m, theme->mid);
            std::wstring h = L"Left/Right a frame  ·  Shift 1 s  ·  Ctrl a keyframe  ·  Home/End  ·  wheel zooms, Shift+wheel scrolls, Z fits  "
                             L"·  drag a cut to move it, right-click deletes it  ·  click a part to remove or keep it";
            RECT hr = hintR;
            DrawTextW(m, h.c_str(), (int)h.size(), &hr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            SelectObject(m, of);
        }
        p.frame(rc, theme->mid);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, m, 0, 0, SRCCOPY);
        SelectObject(m, old);
        DeleteObject(bmp);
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
            drag = MoveCut;
            dragCut = c;
            undo.push_back(cuts);
            playhead = cuts.points[c];
            requestFrame();
        } else if (inX && pt.y >= rulerR.top && pt.y < stripR.bottom) {
            drag = Scrub;
            setPlayhead(tAt(pt.x), false);
        } else if (inX && pt.y >= barR.top && pt.y < kfR.bottom) {
            drag = BarPress;
            pressX = pt.x;
            pressPart = cuts.partAt(tAt(pt.x));
        } else if (pt.x >= ovR.left && pt.x <= ovR.right && pt.y >= ovR.top - S(3) && pt.y <= ovR.bottom + S(3)) {
            drag = Overview;
            centerOn(ovT(pt.x));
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
        refreshButtons();
        inval(timelineR());
        inval(btnRow);
        updateHover(pt);
    }
    void rightUp(POINT pt) {
        int c = cutAt(pt);
        if (c >= 0) edit([&] { cuts.erase(c); });
    }
    void wheel(POINT pt, int notches, bool shift) {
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
            case VK_LEFT: stepFrames(-1, shift, ctrl); break;
            case VK_RIGHT: stepFrames(1, shift, ctrl); break;
            case VK_HOME: setPlayhead(0); break;
            case VK_END: setPlayhead(maxT()); break;
            case VK_DELETE: togglePart(cuts.partAt(playhead)); break;
            case VK_BACK: deleteNearest(); break;
            case 'Z':
                if (ctrl) undoLast();
                break;
            case VK_ESCAPE: done = true; break;
            case VK_RETURN: apply(); break;
            default: break;
        }
    }

    // Letter shortcuts come as characters (whatever the keyboard layout).
    void character(WPARAM c) {
        if (GetKeyState(VK_CONTROL) < 0) return;
        switch (towlower((wint_t)c)) {
            case 's': split(); break;
            case 'i': trim(true); break;
            case 'o': trim(false); break;
            case 'z':
                v0 = 0;
                v1 = duration;
                viewChanged();
                break;
            default: break;
        }
    }

    void onFrame() {
        std::lock_guard<std::mutex> lk(w->mu);
        if (!w->frameReady) return;
        w->frameReady = false;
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
        {
            std::lock_guard<std::mutex> lk(w->mu);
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
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            if (e) e->paint(dc);
            EndPaint(h, &ps);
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
                LPCWSTR c = e->drag == Editor::MoveCut || e->cutAt(p) >= 0 ? IDC_SIZEWE : e->buttonAt(p) >= 0 ? IDC_HAND : IDC_ARROW;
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
                int notches = GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
                if (!notches) notches = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1 : -1;
                e->wheel(p, notches, (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) != 0);
            }
            return 0;
        case WM_KEYDOWN:
            if (e) e->key(wp);
            return 0;
        case WM_CHAR:
            if (e) e->character(wp);
            return 0;
        case WM_CLOSE:
            if (e) e->done = true;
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
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

bool runCutEditor(HWND owner, const std::wstring& path, const MediaInfo& info, CutList& cuts, Deps& deps, const Theme& theme, const Fonts& fonts, int dpi) {
    const StreamInfo* v = info.video();
    double duration = info.duration > 0 ? info.duration : v ? v->duration : 0;
    if (duration <= 0) return false;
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
    Workers w;
    e.theme = &theme;
    e.fonts = &fonts;
    e.dpi = dpi;
    e.w = &w;
    e.name = fileName(path);
    e.cuts = cuts;
    e.duration = duration;
    e.cuts.normalize(duration);
    e.video = v != nullptr;
    if (v && v->fps > 0 && v->fps < 1000) e.fps = v->fps;
    e.step = 1.0 / e.fps;
    e.v0 = 0;
    e.v1 = duration;
    e.playhead = e.cuts.points.empty() ? 0 : e.cuts.points.front();

    // Picture aspect as shown (sample aspect and rotation applied).
    double aspect = 16.0 / 9;
    if (v && v->width > 0 && v->height > 0) {
        double sar = 1;
        int sn = 0, sd = 0;
        if (sscanf(v->sar.c_str(), "%d:%d", &sn, &sd) == 2 && sn > 0 && sd > 0) sar = (double)sn / sd;
        aspect = v->width * sar / v->height;
        if (std::abs(v->rotation) % 180 == 90) aspect = 1 / aspect;
    }
    aspect = std::clamp(aspect, 0.2, 5.0);

    // Layout: the window fills most of the screen; the picture takes what the timeline leaves.
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi);
    RECT work = mi.rcWork;
    int workW = work.right - work.left, workH = work.bottom - work.top;
    int W = std::min<int>(workW - e.S(24), std::max<int>(e.S(1250), workW * 85 / 100));
    W = std::min<int>(W, e.S(2600));
    int pad = e.S(20);
    e.pad = pad;
    e.stripH = e.video ? e.S(66) : 0;
    int titleH = fonts.lineH + e.S(4), explainH = fonts.textH * 2 + e.S(6), infoH = fonts.lineH, rulerH = e.S(22), barH = e.S(40), kfH = e.S(10), ovH = e.S(14),
        btnH = fonts.lineH, hintH = fonts.textH + e.S(4);
    int fixed = pad + titleH + e.S(4) + explainH + e.S(10) + e.S(8) + infoH + e.S(8) + rulerH + e.stripH + barH + kfH + e.S(10) + ovH + e.S(18) + btnH + e.S(10) +
                hintH + pad;
    int picW = 0, picH = 0;
    if (e.video) {
        int maxH = std::max(e.S(120), workH - e.S(24) - fixed);
        picW = W - 2 * pad;
        picH = (int)std::lround(picW / aspect);
        if (picH > maxH) {
            picH = maxH;
            picW = (int)std::lround(picH * aspect);
        }
    }
    int H = fixed + (e.video ? picH : -e.S(8));
    int y = pad;
    e.titleR = RECT{pad, y, W - pad, y + titleH};
    y += titleH + e.S(4);
    e.explainR = RECT{pad, y, W - pad, y + explainH};
    y += explainH + e.S(10);
    if (e.video) {
        e.picR = RECT{(W - picW) / 2, y, (W + picW) / 2, y + picH};
        y += picH + e.S(8);
    }
    e.infoR = RECT{pad, y, W - pad, y + infoH};
    y += infoH + e.S(8);
    e.rulerR = RECT{pad, y, W - pad, y + rulerH};
    y += rulerH;
    e.stripR = RECT{pad, y, W - pad, y + e.stripH};
    y += e.stripH;
    e.barR = RECT{pad, y, W - pad, y + barH};
    y += barH;
    e.kfR = RECT{pad, y, W - pad, y + kfH};
    y += kfH + e.S(10);
    e.ovR = RECT{pad, y, W - pad, y + ovH};
    y += ovH + e.S(18);
    e.btnRow = RECT{0, y - e.S(2), W, y + btnH + e.S(2)};
    int btnY = y;
    y += btnH + e.S(10);
    e.hintR = RECT{pad, y, W - pad, y + hintH};
    e.thumbW = e.video ? std::clamp<int>((int)std::lround((e.stripH - 2) * aspect) + 2, e.S(24), e.S(260)) : 0;

    // Buttons: the mode at the top right; the edits at the bottom left; cancel and apply at the bottom right.
    HDC sdc = GetDC(owner);  // measure before the window exists
    auto mw = [&](const std::wstring& s) {
        HGDIOBJ o = SelectObject(sdc, fonts.bold);
        SIZE sz{};
        GetTextExtentPoint32W(sdc, s.c_str(), (int)s.size(), &sz);
        SelectObject(sdc, o);
        return (int)sz.cx + e.S(26);
    };
    int modeW = std::max(mw(L"LOSSLESS"), mw(L"EXACT"));
    e.buttons.push_back({B_Lossless, RECT{W - pad - 2 * modeW, pad, W - pad - modeW, pad + fonts.lineH}, L"LOSSLESS"});
    e.buttons.push_back({B_Exact, RECT{W - pad - modeW + 1, pad, W - pad, pad + fonts.lineH}, L"EXACT"});
    int x = pad;
    auto add = [&](int id, const std::wstring& label, int width = 0) {
        int bwid = width ? width : mw(label);
        e.buttons.push_back({id, RECT{x, btnY, x + bwid, btnY + btnH}, label});
        x += bwid + e.S(8);
    };
    add(B_Split, L"split  S");
    add(B_Toggle, L"remove part  Del", std::max(mw(L"remove part  Del"), mw(L"keep part  Del")));
    add(B_TrimStart, L"trim start  I");
    add(B_TrimEnd, L"trim end  O");
    add(B_Delete, L"delete cut  Backspace");
    add(B_Undo, L"undo  Ctrl+Z");
    add(B_Clear, L"clear");
    int aw = mw(L"apply  Enter"), cw = mw(L"cancel  Esc");
    e.buttons.push_back({B_Cancel, RECT{W - pad - aw - e.S(8) - cw, btnY, W - pad - aw - e.S(8), btnY + btnH}, L"cancel  Esc"});
    e.buttons.push_back({B_Apply, RECT{W - pad - aw, btnY, W - pad, btnY + btnH}, L"apply  Enter"});
    ReleaseDC(owner, sdc);

    RECT orc;
    GetWindowRect(owner, &orc);
    int wx = std::clamp<int>((orc.left + orc.right - W) / 2, work.left, std::max<int>(work.left, work.right - W));
    int wy = std::clamp<int>((orc.top + orc.bottom - H) / 2, work.top, std::max<int>(work.top, work.bottom - H));
    HWND hw = CreateWindowExW(WS_EX_TOOLWINDOW, kCutClass, (L"Cut " + e.name).c_str(), WS_POPUP, wx, wy, W, H, owner, nullptr, inst, &e);
    if (!hw) return false;
    e.hwnd = hw;
    e.refreshButtons();

    w.hwnd = hw;
    w.deps = &deps;
    w.path = path;
    w.startTime = info.startTime;
    if (e.video) {
        w.vidx = v->index;
        w.picW = std::max(1, picW - 2);
        w.picH = std::max(1, picH - 2);
        w.thumbW = std::max(1, e.thumbW - 2);
        w.thumbH = std::max(1, e.stripH - 2);
        w.threads.emplace_back([&w] { w.frameLoop(); });
        w.threads.emplace_back([&w] { w.thumbLoop(); });
        w.threads.emplace_back([&w] { w.keyLoop(); });
        e.requestFrame();
    } else {
        e.keysReady = true;
    }

    EnableWindow(owner, FALSE);
    ShowWindow(hw, SW_SHOW);
    SetForegroundWindow(hw);
    SetFocus(hw);
    MSG m;
    while (!e.done) {
        BOOL got = GetMessageW(&m, nullptr, 0, 0);
        if (got <= 0) {
            if (!got) PostQuitMessage((int)m.wParam);
            break;
        }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    w.finish();
    DestroyWindow(hw);
    if (e.frame) DeleteObject(e.frame);
    for (auto& t : e.thumbs)
        if (t.second) DeleteObject(t.second);
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    if (!e.applied) return false;
    e.cuts.normalize(duration);
    if (!e.cuts.active()) {  // nothing removed: no cut at all
        bool ll = e.cuts.lossless;
        e.cuts = CutList();
        e.cuts.lossless = ll;
    }
    cuts = e.cuts;
    return true;
}

}  // namespace ea::ui
