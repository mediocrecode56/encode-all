// Layout of every section. Each build function appends items for one area of the window.
// Shared grammar: a bold section title, then rows with a fixed label column (mid ink, upper case)
// and the controls to its right; lists scroll with a thin position mark; empty lists say what to do.
#include "window.h"

#include "menu.h"

#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>

#include "../app/runners.h"
#include "../core/util.h"
#include "../version.h"

namespace ea::ui {

namespace {

double downloadBytes(const Selection& s, const DlGroup& g) {
    double duration = g.info.duration, start = 0, end = duration;
    if (duration <= 0) return s.outputBytes;
    if (!g.segA.empty() && !g.segA[0].empty() && !parseTime(g.segA[0], start)) return 0;
    if (!g.segB.empty() && !g.segB[0].empty() && !parseTime(g.segB[0], end)) return 0;
    return s.outputBytes * std::clamp((std::min(end, duration) - start) / duration, 0., 1.);
}

const std::vector<std::wstring> kTargets = {L"H.265 MP4", L"H.264 MP4", L"H.265 MOV", L"H.264 MOV", L"DNxHR LB MOV", L"DNxHR SQ MOV", L"DNxHR HQ MOV",
                                            L"DNxHR HQX MOV", L"DNxHR 444 MOV", L"copy video MP4", L"copy video MOV", L"FLAC", L"MP3", L"WAV"};

int targetIndex(const ConvertSpec& s) {
    if (s.audio == AudioTarget::FLAC) return 11;
    if (s.audio == AudioTarget::MP3) return 12;
    if (s.audio == AudioTarget::WAV) return 13;
    bool mov = s.container == Container::MOV;
    switch (s.vcodec) {
        case VCodec::H265: return mov ? 2 : 0;
        case VCodec::H264: return mov ? 3 : 1;
        case VCodec::DNxHR_LB: return 4;
        case VCodec::DNxHR_SQ: return 5;
        case VCodec::DNxHR_HQ: return 6;
        case VCodec::DNxHR_HQX: return 7;
        case VCodec::DNxHR_444: return 8;
        case VCodec::Copy: return mov ? 10 : 9;
    }
    return 0;
}

void setTarget(ConvertSpec& s, int i) {
    s.audio = AudioTarget::None;
    s.container = Container::MP4;
    switch (i) {
        case 0: s.vcodec = VCodec::H265; break;
        case 1: s.vcodec = VCodec::H264; break;
        case 2: s.vcodec = VCodec::H265; s.container = Container::MOV; break;
        case 3: s.vcodec = VCodec::H264; s.container = Container::MOV; break;
        case 4: s.vcodec = VCodec::DNxHR_LB; s.container = Container::MOV; break;
        case 5: s.vcodec = VCodec::DNxHR_SQ; s.container = Container::MOV; break;
        case 6: s.vcodec = VCodec::DNxHR_HQ; s.container = Container::MOV; break;
        case 7: s.vcodec = VCodec::DNxHR_HQX; s.container = Container::MOV; break;
        case 8: s.vcodec = VCodec::DNxHR_444; s.container = Container::MOV; break;
        case 9: s.vcodec = VCodec::Copy; break;
        case 10: s.vcodec = VCodec::Copy; s.container = Container::MOV; break;
        case 11: s.audio = AudioTarget::FLAC; break;
        case 12: s.audio = AudioTarget::MP3; break;
        case 13: s.audio = AudioTarget::WAV; break;
    }
    if (s.rate == RateMode::Lossless && isDnxhr(s.vcodec)) s.rate = RateMode::Quality;
    if (s.container == Container::MP4 && s.acodec == ACodec::PCM) s.acodec = ACodec::Copy;  // MP4 holds no PCM; copy, AAC where it must
}

// The SIZE dropdown's value: "source", "1080p", "1920x1080" or "1280w".
std::wstring sizeText(const ConvertSpec& s) {
    if (s.width && s.height) return std::to_wstring(s.width) + L"x" + std::to_wstring(s.height);
    if (s.height) return std::to_wstring(s.height) + L"p";
    if (s.width) return std::to_wstring(s.width) + L"w";
    return L"source";
}

std::wstring audioText(const ConvertSpec& s) {
    switch (s.acodec) {
        case ACodec::Copy: return L"copy";
        case ACodec::AAC: return L"AAC " + std::to_wstring(s.aacKbps) + L"k";
        case ACodec::PCM: return s.pcmBits == 16 ? L"PCM 16-bit" : s.pcmBits == 24 ? L"PCM 24-bit" : L"PCM exact";
    }
    return L"";
}

// "h264_nvenc" -> "NVENC", "libx265" -> "x265".
std::wstring encoderLabel(const std::string& enc) {
    if (contains(enc, "nvenc")) return L"NVENC";
    if (contains(enc, "qsv")) return L"Quick Sync";
    if (contains(enc, "amf")) return L"AMF";
    if (enc == "libx264") return L"x264";
    if (enc == "libx265") return L"x265";
    return widen(enc);
}

// What a download will fetch with the current options.
DlPrefs dlPrefs(const Settings& s) {
    DlPrefs p;
    p.out = s.dlOut;
    p.preferH264 = (s.dlOut == DlOut::MP4 || s.dlOut == DlOut::MOV) && !s.dlHevc;
    p.crf = s.dlCrf;
    p.hevc = s.dlHevc;
    p.channels = s.dlOut == DlOut::Original || s.dlOut == DlOut::AudioOriginal ? 0 : s.dlChannels;
    return p;
}

const int kChannelValues[] = {0, 2, 1};  // the CHANNELS list: source, stereo, mono
const char* const kPixFmts[] = {"", "yuv420p", "yuv420p10le", "yuv422p", "yuv422p10le", "yuv444p", "yuv444p10le"};  // the PIXELS list

// "C:\clip.mkv" -> "MKV" (the tag a file shows where a download shows its thumbnail).
std::wstring extTag(const std::wstring& path) {
    std::wstring e = extension(path);
    if (!e.empty() && e[0] == L'.') e.erase(0, 1);
    for (auto& c : e) c = (wchar_t)towupper(c);
    return e.size() > 5 ? e.substr(0, 5) : e;
}
const wchar_t* classTag(QualityClass c) { return c == QualityClass::Copy ? L"COPY" : c == QualityClass::Lossless ? L"LOSSLESS" : L"LOSSY"; }

}  // namespace

// Checked playlist entries as "1-3,7", by their playlist numbers (what the rows show), so the text
// stays right after entries are started or removed.
std::wstring rangesText(const DlGroup& g) {
    std::wstring r;
    int n = (int)std::min(g.entries.size(), g.checked.size());
    for (int i = 0; i < n; i++) {
        if (!g.checked[i]) continue;
        int j = i;
        while (j + 1 < n && g.checked[j + 1] && g.entries[j + 1].index == g.entries[j].index + 1) j++;
        r += (r.empty() ? L"" : L",") + std::to_wstring(g.entries[i].index) + (j > i ? L"-" + std::to_wstring(g.entries[j].index) : L"");
        i = j;
    }
    return r;
}

// The range box's text back to checks; false (nothing changed) while it does not parse.
bool applyRanges(DlGroup& g, const std::wstring& text) {
    int maxIndex = 0;
    for (auto& e : g.entries) maxIndex = std::max(maxIndex, e.index);
    std::vector<int> idx;
    if (!g.playlist || !parseRanges(text, maxIndex, idx)) return false;
    std::vector<char> want(maxIndex + 1, 0);
    for (int i : idx) want[i] = 1;
    for (size_t e = 0; e < g.entries.size() && e < g.checked.size(); e++) g.checked[e] = g.entries[e].index > 0 && want[g.entries[e].index];
    return true;
}

std::wstring MainWindow::sourceLayouts(int tab) {
    std::vector<std::wstring> found;
    auto put = [&](const std::wstring& l) {
        if (std::find(found.begin(), found.end(), l) == found.end()) found.push_back(l);
    };
    const RowId& sel = sel_[tab];
    DlPrefs prefs = dlPrefs(view_);
    // The selected item first; when it says nothing (none selected, a task, still reading), every pending item.
    for (int pass = 0; pass < 2 && found.empty(); pass++) {
        auto wanted = [&](uint64_t key) { return pass == 1 || (!sel.task && sel.key == key); };
        if (tab == 0) {
            for (auto& g : groups_) {
                if (!wanted(g.key) || g.busy || !g.error.empty() || g.playlist) continue;
                Selection sl = selectFormats(g.info, prefs);
                if (sl.ok && sl.a.channels > 0) put(channelsLabel(sl.a.channels));
            }
        } else {
            for (auto& f : tab == 2 ? remux_ : conv_) {
                if (!wanted(f.key) || !f.info.ok) continue;
                for (auto& st : f.info.streams)
                    if (st.isAudio() && st.channels > 0) put(channelsLabel(st.channels, st.layout));
            }
        }
    }
    if (found.size() > 3) return L"mixed";
    std::wstring r;
    for (auto& l : found) r += (r.empty() ? L"" : L", ") + l;
    return r;
}

void MainWindow::channelsField(int& x, int& y, int left, int right, int cur, const std::wstring& sources, bool enabled, std::function<void(int)> set) {
    std::wstring src = sources.empty() ? L"" : L" (" + sources + L")";
    std::wstring to = channelsChoiceName(cur);
    std::wstring value = cur == 0 ? L"source" + src : sources.empty() || sources == to ? to : sources + L" \u2192 " + to;
    int ci = cur == 2 ? 1 : cur == 1 ? 2 : 0;
    field(x, y, left, right, L"CHANNELS", value, [this, src, ci, set] {
        int r = popup({L"source" + src + L", as it is", L"stereo", L"mono"}, ci);
        if (r >= 0 && r < 3) set(kChannelValues[r]);
    }, [ci, set](int n) { set(kChannelValues[std::clamp(ci - n, 0, 2)]); }, enabled ? 0 : S_Disabled);
    items_.back().tip = L"audio channels: the source as it is, or every track as stereo or mono";
}

void MainWindow::build() {
    int pad = S(20);
    RECT area{pad, 0, client_.right - pad, client_.bottom - S(14)};
    if (area.right - area.left < S(200)) return;
    buildHeader(area);
    switch (overlay_) {
        case Overlay::Log: buildLog(area); break;
        case Overlay::Settings: buildSettings(area); break;
        case Overlay::History: buildHistory(area); break;
        default: buildSection(area);
    }
}

void MainWindow::buildHeader(RECT& a) {
    int rh = rowH(), bh = barH();
    int y = (bh - rh) / 2;  // bar content is centred vertically
    // Window buttons: full bar height, flush with the top-right corner.
    int bw = S(46);
    int wx = client_.right;
    for (int k = 2; k >= 0; k--) {
        wx -= bw;
        Item& wb = add(K_WinBtn, RECT{wx, 0, wx + bw, bh}, L"", S_Click);
        wb.value = k == 1 && IsZoomed(hwnd_) ? 3 : k;  // 0 minimise, 1 maximise, 2 close, 3 restore
        wb.click = [this, k] {
            if (k == 0) PostMessageW(hwnd_, WM_SYSCOMMAND, SC_MINIMIZE, 0);
            else if (k == 1) PostMessageW(hwnd_, WM_SYSCOMMAND, IsZoomed(hwnd_) ? SC_RESTORE : SC_MAXIMIZE, 0);
            else PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        };
    }
    int x = text(a.left, y, L"ENCODE ALL", S_Big);
    text(x + S(10), y, L"v" EA_VERSION_W, S_Mid);
    // Right side, laid out right to left: an update ready to apply.
    int rx = wx - S(16);
    UpdateState us = updater_.state();
    if (us.staged) {
        std::wstring label = L"restart to update " + us.stagedVersion;
        int w = tw(label, S_Bold) + S(24);
        rx -= w;
        Item& it = add(K_Button, RECT{rx, y + S(3), rx + w, y + rh - S(3)}, label, S_Bold | S_Click);
        it.click = [this] {
            if (queue_.running() > 0) {
                flash(L"Finish or pause running tasks first; the update also applies on the next start.", 5000);
                return;
            }
            if (AppUpdater::relaunch()) DestroyWindow(hwnd_);
        };
    }
    hline(0, client_.right, bh - 1);
    // Sections on the left (with how many of their tasks are active), views as icons on the far right.
    int active[3] = {};
    for (auto& t : tasks_)
        if (t.state == TaskState::Running || t.state == TaskState::Waiting || t.state == TaskState::Paused) active[(int)t.kind]++;
    y = bh + S(10);
    x = a.left;
    const wchar_t* names[] = {L"DOWNLOAD", L"CONVERT", L"REMUX"};
    for (int i = 0; i < 3; i++) {
        std::wstring label = names[i];
        if (active[i]) label += L"  " + std::to_wstring(active[i]);
        int w = tw(label, S_Bold) + S(36);
        bool on = overlay_ == Overlay::None && tab_ == i;
        Item& it = add(K_Cell, RECT{x, y, x + w, y + rh}, label, S_Bold | S_Click | (on ? S_Invert : 0));
        it.click = [this, i] { setTab(i); };
        if (active[i]) it.tip = std::to_wstring(active[i]) + (active[i] == 1 ? L" task" : L" tasks") + L" running, waiting or paused";
        x += w + S(2);
    }
    auto toggleView = [this](Overlay o) { setOverlay(overlay_ == o ? Overlay::None : o); };
    int ix = a.right;
    ix = iconButton(ix, y, I_Settings, overlay_ == Overlay::Settings, [toggleView] { toggleView(Overlay::Settings); }) - S(4);
    items_.back().tip = L"settings (Ctrl+,)";
    ix = iconButton(ix, y, I_Log, overlay_ == Overlay::Log, [toggleView] { toggleView(Overlay::Log); }) - S(4);
    items_.back().tip = L"log (Ctrl+L)";
    ix = iconButton(ix, y, I_History, overlay_ == Overlay::History, [toggleView] { toggleView(Overlay::History); });
    items_.back().tip = L"download history";
    // One hint line: what the hovered control does, else the last notice or update error.
    hintDefault_ = !flash_.empty() ? flash_ : us.error;
    hintIdx_ = items_.size();
    add(K_Text, RECT{x + S(16), y, ix - S(16), y + rh}, hintDefault_, S_Mid | S_Right);
    y += rh + S(10);
    hline(a.left, a.right, y);
    a.top = y + S(16);
}

// ---------- sections ----------
// Every section works the same way: a bar at the top takes links or files, the options below it apply
// to what you start, and the list holds every item, before and after it starts. Each row opens its
// link or file, shows its folder and starts (or pauses, resumes, retries) on its own; "download all"
// ("convert all", "remux all") at the top right starts every item that is ready. A click on a row shows its details under it.

void MainWindow::syncRange(uint64_t key) {
    if (key != rangeKey_) return;
    for (auto& g : groups_)
        if (g.key == key) SetWindowTextW(edits_[E_RANGE], rangesText(g).c_str());
}

std::vector<ListRow> MainWindow::collectRows(int tab) {
    std::vector<ListRow> rows;
    for (auto& t : tasks_) {
        if ((int)t.kind != tab) continue;
        ListRow r;
        r.type = ListRow::Task;
        r.task = &t;
        r.order = t.order ? t.order : (int64_t)t.id;  // tasks from before 1.0.3 sort below everything new
        r.sub = t.sub;
        r.id.task = t.id;
        rows.push_back(r);
    }
    if (tab == 0) {
        for (int gi = 0; gi < (int)groups_.size(); gi++) {
            DlGroup& g = groups_[gi];
            ListRow r;
            r.idx = gi;
            r.order = g.order;
            r.id.key = g.key;
            if (g.playlist && !g.busy && g.error.empty()) {
                r.type = ListRow::Head;
                r.sub = r.id.sub = -1;
                rows.push_back(r);
                r.type = ListRow::Pending;
                for (int e = 0; e < (int)g.entries.size(); e++) {
                    r.entry = e;
                    r.sub = r.id.sub = std::max(1, g.entries[e].index);
                    rows.push_back(r);
                }
            } else {
                rows.push_back(r);
            }
        }
    } else {
        auto& list = tab == 2 ? remux_ : conv_;
        for (int i = 0; i < (int)list.size(); i++) {
            ListRow r;
            r.idx = i;
            r.order = list[i].order;
            r.id.key = list[i].key;
            rows.push_back(r);
        }
    }
    // Newest first; a playlist's entries in playlist order under its head, started or not.
    std::stable_sort(rows.begin(), rows.end(), [](const ListRow& a, const ListRow& b) { return a.order != b.order ? a.order > b.order : a.sub < b.sub; });
    return rows;
}

void MainWindow::withRow(const RowId& id, const std::function<void(const ListRow&)>& fn) {
    // Actions look their row up again when they run: the list may have changed since it was drawn.
    for (auto& r : collectRows(tab_))
        if (r.id == id) {
            fn(r);
            return;
        }
}

void MainWindow::buildSection(RECT a) {
    int rh = rowH();
    int y = a.top;
    view_ = settingsCopy();
    if (tab_ == 1) {
        std::string key = json::dump(view_.convert.toJson()) + ":" + std::to_string((int)view_.encoder);
        if (key != convertPlanKey_) {
            convertPlanKey_ = std::move(key);
            convertPlans_.clear();
        }
    }
    // The bar: links on Download, files on Convert and Remux.
    int bh = rh + S(18);
    RECT bar{a.left, y, a.right, y + bh};
    int ic = S(42);  // the leading icon's column
    if (tab_ == 0) {
        int pw = tw(L"add links") + S(36);
        Item& pa = add(K_Cell, RECT{bar.right - pw, bar.top + 1, bar.right - 1, bar.bottom - 1}, L"add links", S_Click);
        pa.tip = L"add the links in the field (Enter)";
        pa.click = [this] { analyzeUrls(); };
        add(K_Line, RECT{bar.right - pw - 1, bar.top + S(10), bar.right - pw, bar.bottom - S(10)});
        Item& li = add(K_Icon, RECT{bar.left, bar.top, bar.left + ic, bar.bottom}, L"", S_Mid);
        li.value = I_Link;
        int eh = fonts_.textH + S(4);
        int ey = bar.top + (bh - eh) / 2;
        placeEdit(E_URLS, RECT{bar.left + ic, ey, bar.right - pw - S(12), ey + eh}, false);
    } else {
        Item& b = add(K_Text, bar, L"", S_Click);
        b.click = [this] { pickFiles(tab_); };
        b.tip = L"add files (Ctrl+O)";
        Item& pi = add(K_Icon, RECT{bar.left, bar.top, bar.left + ic, bar.bottom}, L"", 0);
        pi.value = I_Plus;
        int ty = bar.top + (bh - rh) / 2;
        text(bar.left + ic, ty, L"Drop files or click to add", S_Mid, bar.right - bar.left - ic - S(16));
    }
    add(K_Frame, bar);
    y = bar.bottom + S(14);
    if (tab_ == 0) buildDownloadOptions(y, a);
    else if (tab_ == 1) buildConvertOptions(y, a);
    else buildRemuxOptions(y, a);
    y += S(8);
    hline(a.left, a.right, y);
    y += S(10);

    // The list head: what is in the list, then the bulk actions at the top right.
    std::vector<ListRow> rows = collectRows(tab_);
    rowIds_.clear();
    for (auto& r : rows) rowIds_.push_back(r.id);
    int ready = 0, run = 0, wait = 0, paused = 0, failed = 0, done = 0, reading = 0, taskFailed = 0;
    double est = 0;
    int estimated = 0, unknown = 0;
    bool approximate = false, capped = false;
    RowId previewRow;
    DlPrefs prefs = dlPrefs(view_);
    for (auto& r : rows) {
        if (r.type == ListRow::Task) {
            switch (r.task->state) {
                case TaskState::Running: run++; break;
                case TaskState::Waiting: wait++; break;
                case TaskState::Paused: paused++; break;
                case TaskState::Failed: failed++, taskFailed++; break;
                default: done++;
            }
        } else if (r.type == ListRow::Pending && tab_ == 0) {
            DlGroup& g = groups_[r.idx];
            if (g.busy) reading++;
            else if (!g.error.empty()) failed++;
            else if (!g.playlist) {
                ready++;
                Selection sl = selectFormats(g.info, prefs);
                if (sl.ok) est += downloadBytes(sl, g);
            } else if (g.checked[r.entry]) {
                ready++;
            }
        } else if (r.type == ListRow::Pending) {
            const FileRow& f = (tab_ == 2 ? remux_ : conv_)[r.idx];
            if (f.busy) reading++;
            else if (tab_ == 1 && f.info.ok) {
                const Plan& p = convertPlan(f);
                if (p.ok) {
                    ++ready;
                    if (p.estBytes > 0) {
                        est += p.estBytes;
                        ++estimated;
                        approximate |= p.estVariable;
                        capped |= p.estCapped;
                    } else ++unknown;
                    if (p.preview.sourceIndex >= 0 && (previewRow.empty() || r.id == sel_[1])) previewRow = r.id;
                } else ++failed;
            } else if (fileReady(tab_, f, view_)) ready++;
            else if (!f.error.empty()) failed++;
        }
    }
    int x = sectionTitle(a.left, y, tab_ == 0 ? L"LINKS" : L"FILES") + S(16);
    std::wstring sum;
    auto part = [&](int n, const std::wstring& what) {
        if (n) sum += (sum.empty() ? L"" : L"  \u00b7  ") + std::to_wstring(n) + L" " + what;
    };
    part(reading, L"reading");
    part(ready, L"ready");
    if (tab_ == 0 && est > 0) sum += L" (~" + fmtBytes(est) + L")";
    part(run, L"running");
    part(wait, L"waiting");
    part(paused, L"paused");
    part(failed, L"failed");
    part(done, L"finished");
    std::wstring go = tab_ == 0 ? L"download all" : tab_ == 1 ? L"convert all" : L"remux all";
    if (ready) go += L"  " + std::to_wstring(ready);
    int rx = iconButtonText(a.right, y, go, tab_ == 0 ? I_Download : I_Go, [this] { startAll(tab_); }, S_Bold | (ready ? S_Invert : S_Disabled));
    items_.back().tip = tab_ == 0 ? L"download every link that is ready (Ctrl+Enter)" : L"start every file that is ready (Ctrl+Enter)";
    rx -= S(10);
    auto rb = [&](const std::wstring& l, const std::wstring& tip, std::function<void()> fn) {
        rx -= tw(l) + S(20);
        button(rx, y, l, std::move(fn));
        items_.back().tip = tip;
        rx -= S(10);
    };
    int kind = tab_;
    if (taskFailed) rb(L"retry failed", L"start every failed task here again", [this, kind] { retryFailed(kind); });
    if (paused) rb(L"resume all", L"resume every paused task here", [this, kind] { queue_.resumeAll(kind); });
    else if (run || wait) rb(L"pause all", L"pause every running and waiting task here", [this, kind] { queue_.pauseAll(kind); });
    if (done) rb(L"clear finished", L"remove finished and canceled tasks from the list (the files stay)", [this, kind] { queue_.clearFinished(kind); });
    if (!rows.empty()) rb(L"clear all", L"remove everything from this list (asks first; files stay)", [this, kind] { clearList(kind); });
    text(x, y, sum, S_Mid, rx - x - S(12));
    y += rh + S(6);

    RECT list{a.left, y, a.right, a.bottom};
    if (tab_ == 1) {
        list.bottom -= rh + S(6);
        hline(a.left, a.right, list.bottom);
        int fy = list.bottom + S(3);
        int lx = text(a.left, fy, L"ESTIMATED OUTPUT", S_Bold) + S(14);
        int right = a.right;
        int hx = a.right - tw(L"preview") - S(32);
        if (!previewRow.empty()) {
            button(hx, bar.top + (bh - rh) / 2, L"preview", [this, previewRow] { previewFile(previewRow); }, S_Bold);
            items_.back().tip = L"preview the selected video (or the newest ready video) with the filters above";
        }
        std::wstring label = estimated ? L"~" + fmtBytes(est) + (capped ? L" at cap" : L"") + (approximate ? L" · content-dependent" : L"") : L"—";
        if (unknown) label += L" · " + std::to_wstring(unknown) + L" unknown";
        if (estimated > 1 || (estimated && unknown)) label += L" · " + std::to_wstring(estimated) + L" estimated";
        text(lx, fy, label, S_Mono | S_Mid, right - lx - S(8));
    }
    listView_ = list;
    hline(a.left, a.right, list.top);
    if (rows.empty()) {
        if (tab_ == 0) emptyState(list, L"Paste or drop links", L"Ctrl+V pastes, Enter adds them, Ctrl+Enter downloads everything ready.");
        else emptyState(list, L"Drop files or folders here", L"or click the bar above (Ctrl+O). Ctrl+Enter starts everything ready.");
        return;
    }
    // The playlist that holds the range box: the chosen one if it is still here, else the first.
    if (tab_ == 0) {
        bool found = false;
        uint64_t first = 0;
        for (auto& g : groups_)
            if (g.playlist && !g.busy && g.error.empty()) {
                found = found || g.key == rangeKey_;
                if (!first) first = g.key;
            }
        if (!found && first) {
            rangeKey_ = first;
            for (auto& g : groups_)
                if (g.key == first) SetWindowTextW(edits_[E_RANGE], rangesText(g).c_str());
        }
    }
    int rowRight = a.right - S(10);  // room for the scroll mark
    int viewH = list.bottom - list.top - 1;
    size_t mark = items_.size();
    // Rows outside the view are skipped (only their height counts), except the selected one, whose
    // details decide its height.
    auto pass = [&](int scroll, int& selTop, int& selBottom) {
        for (Edit e : {E_SEGA, E_SEGB, E_RANGE}) editPlaced_[e] = false;
        beginClip(RECT{list.left, list.top + 1, list.right, list.bottom});
        int ry = list.top + 1 - scroll;
        selTop = selBottom = INT32_MIN;
        for (auto& r : rows) {
            bool sel = r.id == sel_[tab_];
            int h = r.type == ListRow::Head ? rh + S(22) : itemH();
            if (sel || (ry + h > list.top && ry < list.bottom)) h = buildRow(r, list.left, rowRight, ry, sel);
            if (sel) {
                selTop = ry - list.top - 1 + scroll;
                selBottom = selTop + h;
            }
            ry += h;
        }
        endClip();
        return ry + scroll - list.top - 1;
    };
    int selTop, selBottom;
    int total = pass(listScroll_[tab_], selTop, selBottom);
    int scroll = std::clamp(listScroll_[tab_], 0, std::max(0, total - viewH));
    if (reveal_ && selTop != INT32_MIN) {
        if (selBottom > scroll + viewH) scroll = selBottom - viewH;
        if (selTop < scroll) scroll = selTop;
        scroll = std::clamp(scroll, 0, std::max(0, total - viewH));
    }
    reveal_ = false;
    if (scroll != listScroll_[tab_]) {
        items_.resize(mark);
        listScroll_[tab_] = scroll;
        total = pass(scroll, selTop, selBottom);
    }
    region(list, [this, total, viewH](int n) { scrollBy(listScroll_[tab_], n * rowH() * 3, total - viewH); });
    scrollbar(RECT{list.left, list.top + 1, list.right, list.bottom}, scroll, total);
}

void MainWindow::buildDownloadOptions(int& y, const RECT& a) {
    const Settings& s = view_;
    int rh = rowH();
    // Video and audio-only outputs are two separate rows so an audio-only choice is unmistakable;
    // the label of the active row is in full ink.
    bool audio = dlOutIsAudio(s.dlOut);
    int x = fieldLabel(a.left, y, L"VIDEO", audio ? S_Mid : 0);
    x = seg(x, y, {L"MP4", L"MOV", L"Original (lossless copy)"}, audio ? -1 : (int)s.dlOut, [this](int i) {
        updateSetting([i](Settings& st) { st.dlOut = (DlOut)i; });
        relayout();
    });
    if (s.dlOut == DlOut::MP4 || s.dlOut == DlOut::MOV) {
        x = seg(x, y, {L"H.264", L"H.265"}, s.dlHevc ? 1 : 0, [this](int i) {
            updateSetting([i](Settings& st) { st.dlHevc = i == 1; });
            relayout();
        });
        x = text(x, y, L"QUALITY", S_Mid) + S(10);
        int qi = s.dlCrf <= 12 ? 0 : s.dlCrf <= 14 ? 1 : 2;
        x = seg(x, y, {L"extreme", L"high", L"normal"}, qi, [this](int i) {
            const int crf[] = {12, 14, 16};
            updateSetting([&](Settings& st) { st.dlCrf = crf[i]; });
            relayout();
        });
    }
    y += rh;
    x = fieldLabel(a.left, y, L"AUDIO ONLY", audio ? 0 : S_Mid);
    seg(x, y, {L"MP3 320", L"WAV", L"Original"}, audio ? (int)s.dlOut - (int)DlOut::AudioMP3 : -1, [this](int i) {
        updateSetting([i](Settings& st) { st.dlOut = (DlOut)((int)DlOut::AudioMP3 + i); });
        relayout();
    });
    y += rh;
    // SOUND: the channels of MP4, MOV, MP3 and WAV outputs; Original keeps the audio as it comes.
    x = fieldLabel(a.left, y, L"SOUND");
    bool original = s.dlOut == DlOut::Original || s.dlOut == DlOut::AudioOriginal;
    int ch = original ? 0 : s.dlChannels;
    channelsField(x, y, a.left + labelW(), a.right, ch, sourceLayouts(0), !original, [this](int v) {
        updateSetting([v](Settings& st) { st.dlChannels = v; });
        relayout();
    });
    rowNote(x, y, a.right, original ? L"Original keeps the audio as it comes"
                           : ch ? (s.dlOut == DlOut::MOV ? L"audio with other channels becomes exact PCM" : L"audio with other channels is converted")
                           : s.dlOut == DlOut::AudioMP3 ? L"MP3 holds stereo at most" : L"channels kept as they are");
    y += rh;
    x = fieldLabel(a.left, y, L"SAVE TO");
    int pathMax = std::max<int>(S(200), (a.right - x) * 2 / 5);
    x = choice(x, y, L"", s.dlDir, [this] {
        int r = popup({L"open folder", L"choose folder..."}, -1);
        if (r == 0) openFolder(settingsCopy().dlDir);
        else if (r == 1) {
            std::wstring d = pickFolder(settingsCopy().dlDir);
            if (!d.empty()) updateSetting([&](Settings& st) { st.dlDir = d; });
        }
        relayout();
    }, nullptr, pathMax);
    int togglesW = 0;
    for (auto* l : {L"metadata", L"chapters", L"thumbnail", L"subtitles"}) togglesW += checkBox() + S(7) + tw(l) + S(16);
    if (x + togglesW > a.right) {
        y += rh;
        x = a.left + labelW();
    }
    x = toggle(x, y, L"metadata", s.metadata, [this] { updateSetting([](Settings& st) { st.metadata = !st.metadata; }); relayout(); });
    x = toggle(x, y, L"chapters", s.chapters, [this] { updateSetting([](Settings& st) { st.chapters = !st.chapters; }); relayout(); });
    x = toggle(x, y, L"thumbnail", s.thumbnail, [this] { updateSetting([](Settings& st) { st.thumbnail = !st.thumbnail; }); relayout(); });
    toggle(x, y, L"subtitles", s.subs, [this] { updateSetting([](Settings& st) { st.subs = !st.subs; }); relayout(); });
    y += rh;
}

void MainWindow::buildConvertOptions(int& y, const RECT& a) {
    const Settings& s = view_;
    const ConvertSpec& cs = s.convert;
    int rh = rowH();
    auto change = [this](const std::function<void(ConvertSpec&)>& f) {
        updateSetting([&](Settings& st) {
            f(st.convert);
            st.convertPreset = Preset::Custom;
        });
        relayout();
    };
    // PRESET: the built-in presets and the saved ones in one dropdown; the saved preset in use has its
    // own buttons beside it (save changes, rename, delete, at startup), and any options save as a new one.
    int x = fieldLabel(a.left, y, L"PRESET");
    std::vector<std::wstring> saved;
    int savedOn = -1;
    std::string now = json::dump(cs.toJson());
    for (auto& p : presets_) {
        if (json::dump(p.spec.toJson()) == now && (savedOn < 0 || p.name == s.convertPresetName)) savedOn = (int)saved.size();
        saved.push_back(p.name);
    }
    std::wstring active = savedOn >= 0 ? saved[savedOn]
                          : std::find(saved.begin(), saved.end(), s.convertPresetName) != saved.end() ? s.convertPresetName : L"";
    bool edited = !active.empty() && savedOn < 0;
    const std::vector<std::wstring> builtin = {L"lossless", L"max quality", L"balanced", L"compact"};
    int builtinOn = s.convertPreset == Preset::Custom ? -1 : (int)s.convertPreset;
    std::wstring box = savedOn >= 0 ? saved[savedOn] : edited ? active + L" (edited)" : builtinOn >= 0 ? builtin[builtinOn] : L"custom";
    PresetRow row;
    row.names = saved;
    row.active = active;
    row.edited = edited;
    row.startup = s.convertDefault;
    row.save = [this](const std::wstring& name) {
        ConvertSpec cur = settingsCopy().convert;
        auto it = std::find_if(presets_.begin(), presets_.end(), [&](const CustomPreset& p) { return p.name == name; });
        if (it != presets_.end()) it->spec = cur;
        else presets_.push_back({name, cur});
        savePresets(presets_);
        updateSetting([&](Settings& st) { st.convertPresetName = name; });
        relayout();
    };
    row.rename = [this](const std::wstring& from, const std::wstring& to) {
        for (auto& p : presets_)
            if (p.name == from) p.name = to;
        savePresets(presets_);
        updateSetting([&](Settings& st) {
            if (st.convertDefault == from) st.convertDefault = to;
            if (st.convertPresetName == from) st.convertPresetName = to;
        });
        relayout();
    };
    row.remove = [this](const std::wstring& name) {
        presets_.erase(std::remove_if(presets_.begin(), presets_.end(), [&](const CustomPreset& p) { return p.name == name; }), presets_.end());
        savePresets(presets_);
        updateSetting([&](Settings& st) {
            if (st.convertDefault == name) st.convertDefault.clear();
            if (st.convertPresetName == name) st.convertPresetName.clear();
        });
    };
    row.setStartup = [this](const std::wstring& name) { updateSetting([&](Settings& st) { st.convertDefault = name; }); };
    x = choice(x, y, L"", box, [this, builtin, builtinOn, saved, savedOn, row] {
        PresetPick pk = presetMenu(builtin, builtinOn, saved, savedOn);
        switch (pk.act) {
            case PresetPick::Builtin:
                updateSetting([&](Settings& st) {
                    applyPreset(st.convert, (Preset)pk.index);
                    st.convertPreset = (Preset)pk.index;
                    st.convertPresetName.clear();
                });
                break;
            case PresetPick::Use: {
                ConvertSpec sp = presets_[pk.index].spec;
                std::wstring name = presets_[pk.index].name;
                updateSetting([&](Settings& st) {
                    st.convert = sp;
                    st.convertPreset = Preset::Custom;
                    st.convertPresetName = name;
                });
                break;
            }
            case PresetPick::Save:
                customValue(L"my preset", anchor_, [this, row](const std::wstring& name) {
                    if (name.empty()) return;
                    if (std::find(row.names.begin(), row.names.end(), name) != row.names.end() &&
                        !runConfirm(hwnd_, L"Replace the preset \u201c" + name + L"\u201d?", L"A saved preset has this name. Its options are replaced with the current ones.",
                                    L"replace", L"cancel", theme_, fonts_, dpi_))
                        return;
                    row.save(name);
                    flash(L"preset saved: " + name, 3000);
                });
                return;
            default: return;
        }
        relayout();
    }, nullptr, S(260));
    presetActions(x, y, a, row);
    if (customDone_) placeEdit(E_CUSTOM, editRects_[E_CUSTOM]);
    y += rh;
    // TARGET: everything about the output in one row, the same dropdown control throughout; it wraps
    // to the control column on narrow windows. The encoder is automatic (Settings can pin one).
    EncoderCaps caps;
    {
        std::lock_guard<std::mutex> lk(capsMu_);
        caps = caps_;
    }
    bool audioTarget = cs.audio != AudioTarget::None;
    bool encodesVideo = !audioTarget && cs.vcodec != VCodec::Copy;
    int ti = targetIndex(cs);
    int left = a.left + labelW();
    x = fieldLabel(a.left, y, L"TARGET");
    field(x, y, left, a.right, L"", kTargets[ti], [this, ti] {
        // Grouped: video, intermediate, copy, audio only.
        std::vector<std::wstring> o;
        std::vector<int> map;
        const std::pair<int, const wchar_t*> groups[] = {{0, L"#VIDEO"}, {4, L"#INTERMEDIATE (DNxHR)"}, {9, L"#COPY VIDEO"}, {11, L"#AUDIO ONLY"}};
        for (int i = 0; i < (int)kTargets.size(); i++) {
            for (auto& g : groups)
                if (g.first == i) {
                    o.push_back(g.second);
                    map.push_back(-1);
                }
            o.push_back(kTargets[i]);
            map.push_back(i);
        }
        int checked = (int)(std::find(map.begin(), map.end(), ti) - map.begin());
        int r = popup(o, checked);
        if (r < 0 || map[r] < 0) return;
        int t = map[r];
        updateSetting([t](Settings& st) {
            setTarget(st.convert, t);
            st.convertPreset = Preset::Custom;
        });
        relayout();
    }, [this, ti](int n) {
        int r = std::clamp(ti - n, 0, (int)kTargets.size() - 1);
        updateSetting([r](Settings& st) {
            setTarget(st.convert, r);
            st.convertPreset = Preset::Custom;
        });
        relayout();
    });
    if (encodesVideo && !isDnxhr(cs.vcodec)) {
        bool bitrate = cs.rate == RateMode::Bitrate;
        field(x, y, left, a.right, L"CRF", bitrate ? L"off" : cs.rate == RateMode::Lossless ? L"lossless" : std::to_wstring(cs.quality), [this, change] {
            RECT at = anchor_;
            ConvertSpec cur = settingsCopy().convert;
            const int q[] = {16, 18, 20, 22, 24, 26, 28, 30};
            std::vector<std::wstring> o = {L"lossless"};
            int checked = cur.rate == RateMode::Lossless ? 0 : -1;
            for (int v : q) {
                if (cur.rate == RateMode::Quality && cur.quality == v) checked = (int)o.size();
                o.push_back(L"CRF " + std::to_wstring(v));
            }
            o.push_back(L"custom CRF...");
            int r = popup(o, checked);
            if (r == 0) change([](ConvertSpec& c) { c.rate = RateMode::Lossless; });
            else if (r > 0 && r <= (int)std::size(q)) change([&](ConvertSpec& c) { c.rate = RateMode::Quality; c.quality = q[r - 1]; });
            else if (r == (int)o.size() - 1) customValue(std::to_wstring(cur.quality), at, [this, change](const std::wstring& v) {
                wchar_t* end = nullptr;
                long q2 = wcstol(v.c_str(), &end, 10);
                if (end != v.c_str() && !*end && q2 >= 0 && q2 <= 51) change([&](ConvertSpec& c) { c.rate = RateMode::Quality; c.quality = (int)q2; });
                else flash(L"Enter a whole CRF between 0 and 51.");
            });
        });
        field(x, y, left, a.right, L"MBPS", !bitrate ? L"off" : (cs.maxBitrate ? L"max " : L"avg ") + fmtFixed(cs.mbps, 2), [this, change] {
            RECT at = anchor_;
            ConvertSpec cur = settingsCopy().convert;
            const double rates[] = {4, 8, 12, 20, 35, 50};
            std::vector<std::wstring> o;
            int checked = -1;
            for (bool capped : {false, true}) {
                o.push_back(capped ? L"#MAXIMUM BITRATE (VBR CAP)" : L"#AVERAGE BITRATE (TARGET)");
                for (double rate : rates) {
                    if (cur.rate == RateMode::Bitrate && cur.maxBitrate == capped && cur.mbps == rate) checked = (int)o.size();
                    o.push_back(fmtFixed(rate, 0) + L" Mb/s");
                }
                o.push_back(L"custom Mb/s...");
            }
            int r = popup(o, checked), block = (int)std::size(rates) + 2;
            if (r < 0) return;
            bool capped = r >= block;
            auto setRate = [change, capped](double d) { change([&](ConvertSpec& c) { c.rate = RateMode::Bitrate; c.maxBitrate = capped; c.mbps = d; }); };
            int i = r % block - 1;
            if (i >= 0 && i < (int)std::size(rates)) setRate(rates[i]);
            else if (i == (int)std::size(rates)) customValue(fmtFixed(cur.mbps, 2), at, [this, setRate](const std::wstring& v) {
                wchar_t* end = nullptr;
                double d = wcstod(v.c_str(), &end);
                if (end != v.c_str() && !*end && d >= 0.1 && d <= 2000) setRate(d);
                else flash(L"Enter a bitrate between 0.10 and 2000 Mb/s.");
            });
        });
        field(x, y, left, a.right, L"SPEED", widen(cs.speed), [this, change] {
            std::vector<std::wstring> o = {L"ultrafast", L"superfast", L"veryfast", L"faster", L"fast", L"medium", L"slow", L"slower", L"veryslow"};
            int cur = 5;
            for (size_t i = 0; i < o.size(); i++)
                if (narrow(o[i]) == settingsCopy().convert.speed) cur = (int)i;
            int r = popup(o, cur);
            if (r >= 0) change([&](ConvertSpec& c) { c.speed = narrow(o[r]); });
        });
    }
    if (!audioTarget) {
        field(x, y, left, a.right, L"AUDIO", audioText(cs), [this, change] {
            ConvertSpec cur = settingsCopy().convert;
            const wchar_t* mov = cur.container == Container::MP4 ? L" (switches to MOV)" : L"";
            std::vector<std::wstring> o = {L"copy (bit-for-bit)", L"-", L"AAC 128k", L"AAC 160k", L"AAC 192k", L"AAC 256k", L"AAC 320k", L"-",
                                           std::wstring(L"PCM exact (lossless)") + mov, std::wstring(L"PCM 16-bit") + mov, std::wstring(L"PCM 24-bit") + mov};
            const int k[] = {128, 160, 192, 256, 320};
            int checked = cur.acodec == ACodec::Copy ? 0 : cur.acodec == ACodec::PCM ? (cur.pcmBits == 16 ? 9 : cur.pcmBits == 24 ? 10 : 8) : -1;
            for (int i = 0; i < 5; i++)
                if (cur.acodec == ACodec::AAC && cur.aacKbps == k[i]) checked = 2 + i;
            int r = popup(o, checked);
            if (r == 0) change([](ConvertSpec& c) { c.acodec = ACodec::Copy; });
            else if (r >= 2 && r <= 6) change([&](ConvertSpec& c) { c.acodec = ACodec::AAC; c.aacKbps = k[r - 2]; });
            else if (r >= 8) {
                bool toMov = cur.container == Container::MP4;
                change([&](ConvertSpec& c) {
                    c.acodec = ACodec::PCM;
                    c.pcmBits = r == 8 ? 0 : r == 9 ? 16 : 24;
                    if (toMov) c.container = Container::MOV;  // PCM in MP4 plays wrongly in most players
                });
                if (toMov) flash(L"PCM audio goes in MOV: MP4 players do not play PCM reliably. Target set to MOV.");
            }
        });
        if (isDnxhr(cs.vcodec)) rowNote(x, y, a.right, L"fixed rate per profile, visually lossless");
        else if (cs.vcodec == VCodec::Copy) rowNote(x, y, a.right, L"video copied bit-for-bit");
    } else {
        if (cs.audio == AudioTarget::FLAC)
            field(x, y, left, a.right, L"LEVEL", std::to_wstring(cs.flacLevel), [this, change] {
                std::vector<std::wstring> o;
                for (int i = 0; i <= 12; i++) o.push_back(std::to_wstring(i) + (i == 0 ? L" (fastest)" : i == 8 ? L" (default)" : i == 12 ? L" (smallest)" : L""));
                int r = popup(o, settingsCopy().convert.flacLevel);
                if (r >= 0) change([r](ConvertSpec& c) { c.flacLevel = r; });
            }, [change](int n) { change([n](ConvertSpec& c) { c.flacLevel = std::clamp(c.flacLevel + n, 0, 12); }); });
        if (cs.audio == AudioTarget::MP3)
            field(x, y, left, a.right, L"BITRATE", cs.mp3Vbr ? L"VBR V" + std::to_wstring(cs.mp3Quality) : L"CBR " + std::to_wstring(cs.mp3Kbps) + L"k", [this, change] {
                std::vector<std::wstring> o = {L"#CONSTANT", L"CBR 320k (maximum)", L"CBR 256k", L"CBR 192k", L"CBR 128k",
                                               L"#VARIABLE", L"VBR V0 (~245k)", L"VBR V2 (~190k)", L"VBR V4 (~165k)"};
                const int k[] = {320, 256, 192, 128};
                const int v[] = {0, 2, 4};
                ConvertSpec cur = settingsCopy().convert;
                int checked = -1;
                for (int i = 0; i < 4; i++)
                    if (!cur.mp3Vbr && cur.mp3Kbps == k[i]) checked = 1 + i;
                for (int i = 0; i < 3; i++)
                    if (cur.mp3Vbr && cur.mp3Quality == v[i]) checked = 6 + i;
                int r = popup(o, checked);
                if (r >= 1 && r <= 4) change([&](ConvertSpec& c) { c.mp3Vbr = false; c.mp3Kbps = k[r - 1]; });
                else if (r >= 6) change([&](ConvertSpec& c) { c.mp3Vbr = true; c.mp3Quality = v[r - 6]; });
            });
        if (cs.audio != AudioTarget::MP3)
            field(x, y, left, a.right, L"BITS", cs.bitDepth ? std::to_wstring(cs.bitDepth) + (cs.bitDepth == 32 ? L" float" : L"") : L"source (exact)", [this, change] {
                ConvertSpec cur = settingsCopy().convert;
                std::vector<std::wstring> o = {L"source (exact)", L"16", L"24"};
                if (cur.audio == AudioTarget::WAV) o.push_back(L"32 float");
                const int b[] = {0, 16, 24, 32};
                int checked = -1;
                for (int i = 0; i < (int)o.size(); i++)
                    if (cur.bitDepth == b[i]) checked = i;
                int r = popup(o, checked);
                if (r >= 0) change([&](ConvertSpec& c) { c.bitDepth = b[r]; });
            });
    }
    y += rh;
    // PICTURE and SOUND: one dropdown per kind of change, each on "source" or "off" until it is set.
    // PICTURE shows only when the video is encoded; SOUND changes re-encode the audio they touch.
    // A dropdown over a fixed list of values: the box shows the short name, the wheel steps through them.
    auto pick = [&](const std::wstring& cap, const std::vector<std::wstring>& names, const std::vector<int>& vals, int cur,
                    std::function<void(ConvertSpec&, int)> set, unsigned style = 0) {
        int ci = -1;
        for (size_t i = 0; i < vals.size(); i++)
            if (vals[i] == cur) ci = (int)i;
        field(x, y, left, a.right, cap, ci >= 0 ? names[ci] : std::to_wstring(cur), [this, names, vals, ci, set, change] {
            int r = popup(names, ci);
            if (r >= 0 && r < (int)vals.size()) change([&](ConvertSpec& c) { set(c, vals[r]); });
        }, [ci, vals, set, change](int n) {
            int r = std::clamp((ci < 0 ? 0 : ci) - n, 0, (int)vals.size() - 1);
            change([&](ConvertSpec& c) { set(c, vals[r]); });
        }, style);
    };
    // "clear" at the end of a row puts that row's filters back to source / off.
    auto clearButton = [&](std::function<void(ConvertSpec&)> reset) {
        if (x + tw(L"clear") + S(20) > a.right) {
            y += rh;
            x = left;
        }
        button(x, y, L"clear", [change, reset] { change(reset); });
        items_.back().tip = L"back to source / off";
    };
    // PICTURE keeps its two lines for every target (greyed when the video is not encoded), so the list
    // below does not jump when the target changes.
    {
        unsigned pst = encodesVideo ? 0 : S_Disabled;
        x = fieldLabel(a.left, y, L"PICTURE", encodesVideo ? S_Mid : S_Mid | S_Disabled);
        field(x, y, left, a.right, L"RESOLUTION", sizeText(cs), [this, change] {
            RECT at = anchor_;
            ConvertSpec cur = settingsCopy().convert;
            struct Size { int w, h; };
            const Size sizes[] = {{640,360}, {854,480}, {1280,720}, {1920,1080}, {2560,1440}, {3840,2160}, {7680,4320}};
            std::vector<std::wstring> options;
            std::vector<Size> dims;
            auto addSize = [&](std::wstring label, Size size = {-1, -1}) { options.push_back(std::move(label)); dims.push_back(size); };
            addSize(L"source", {0, 0});
            for (int orientation = 0; orientation < 3; ++orientation) {
                addSize(orientation == 0 ? L"#HORIZONTAL (LANDSCAPE)" : orientation == 1 ? L"#VERTICAL (PORTRAIT)" : L"#SOURCE ASPECT");
                for (auto [w, h] : sizes) {
                    if (orientation == 1) std::swap(w, h);
                    if (orientation == 2) addSize(std::to_wstring(h) + L"p height", {0, h});
                    else addSize(std::to_wstring(w) + L"x" + std::to_wstring(h), {w, h});
                }
            }
            addSize(L"custom WxH...");
            int checked = (int)options.size() - 1;
            for (int i = 0; i < (int)dims.size(); ++i)
                if (dims[i].w == cur.width && dims[i].h == cur.height) checked = i;
            int r = popup(options, checked);
            if (r < 0) return;
            if (r != (int)options.size() - 1) change([&](ConvertSpec& c) { c.width = dims[r].w; c.height = dims[r].h; });
            else customValue(cur.width && cur.height ? sizeText(cur) : L"1920x1080", at, [this, change](const std::wstring& v) {
                int w = 0, h = 0, end = 0;
                if (swscanf(v.c_str(), L"%6d%*[xX]%6d%n", &w, &h, &end) == 2 && (size_t)end == v.size() && w >= 16 && h >= 16 && w <= 16384 && h <= 16384)
                    change([&](ConvertSpec& c) { c.width = w; c.height = h; });
                else flash(L"Enter a resolution such as 1080x1920 (each side 16 to 16384).");
            });
        }, nullptr, pst);
        if (cs.width && cs.height) {
            const wchar_t* names[] = {L"fit", L"fill", L"stretch", L"centered"};
            field(x, y, left, a.right, L"FRAMING", names[(int)cs.framing], [this, change] {
                int r = popup({L"fit (whole frame, add bars)", L"fill (crop to fill the canvas)", L"stretch (change proportions)", L"centered (no zoom, crop or pad)"}, (int)settingsCopy().convert.framing);
                if (r >= 0) change([&](ConvertSpec& c) { c.framing = (Framing)r; });
            }, nullptr, pst);
        }
        field(x, y, left, a.right, L"FRAME RATE", cs.fps > 0 ? fmtFps(cs.fps) : L"source", [this, change] {
            RECT at = anchor_;
            std::vector<std::wstring> o = {L"source", L"23.976", L"24", L"25", L"29.97", L"30", L"48", L"50", L"59.94", L"60", L"120", L"-", L"custom..."};
            const double fps[] = {0, 24000.0 / 1001, 24, 25, 30000.0 / 1001, 30, 48, 50, 60000.0 / 1001, 60, 120};
            double cur = settingsCopy().convert.fps;
            int checked = cur > 0 ? 12 : 0;
            for (int i = 0; i < 11; i++)
                if (std::fabs(cur - fps[i]) < 0.001) checked = i;
            int r = popup(o, checked);
            if (r >= 0 && r <= 10) change([&](ConvertSpec& c) { c.fps = fps[r]; });
            else if (r == 12)
                customValue(cur > 0 ? fmtFps(cur) : L"30", at, [this, change](const std::wstring& v) {
                    double d = _wtof(v.c_str());
                    if (d >= 1 && d <= 240) change([&](ConvertSpec& c) { c.fps = d; });
                    else flash(L"Enter a frame rate between 1 and 240.");
                });
        }, nullptr, pst);
        // The rarer picture options fold away; the button says how many of them are on while folded.
        int hidden = !cs.pixFmt.empty() + (cs.deinterlace > 0) + (cs.rotate > 0) + (cs.denoise > 0) + (cs.sharpen > 0);
        std::wstring more = morePicture_ ? L"fewer options" : hidden ? L"more options (" + std::to_wstring(hidden) + L" on)" : L"more options";
        if (x + tw(more) + S(24) > a.right) {
            x = left;
            y += rh;
        }
        x = button(x, y, more, [this] {
            morePicture_ = !morePicture_;
            relayout();
        }, hidden && !morePicture_ ? S_Bold : 0);
        items_.back().tip = L"pixel format, deinterlace, rotate, denoise and sharpen";
        if (morePicture_) {
            y += rh;
            x = left;
            if (!isDnxhr(cs.vcodec)) {
                std::vector<std::wstring> pn = {L"source", L"8-bit 4:2:0", L"10-bit 4:2:0", L"8-bit 4:2:2", L"10-bit 4:2:2", L"8-bit 4:4:4", L"10-bit 4:4:4"};
                int pi = -1;
                for (int i = 0; i < 7; i++)
                    if (cs.pixFmt == kPixFmts[i]) pi = i;
                field(x, y, left, a.right, L"PIXELS", pi >= 0 ? pn[pi] : widen(cs.pixFmt), [this, change, pn, pi] {
                    int r = popup(pn, pi);
                    if (r >= 0) change([&](ConvertSpec& c) { c.pixFmt = kPixFmts[r]; });
                }, nullptr, pst);
            }
            pick(L"DEINTERLACE", {L"off", L"auto (interlaced frames)", L"every frame", L"double rate (every field)"}, {0, 1, 2, 3}, cs.deinterlace,
                 [](ConvertSpec& c, int v) { c.deinterlace = v; }, pst);
            pick(L"ROTATE", {L"none", L"90° clockwise", L"90° counter-clockwise", L"180°", L"mirror (left-right)", L"flip (upside down)"}, {0, 1, 2, 3, 4, 5},
                 cs.rotate, [](ConvertSpec& c, int v) { c.rotate = v; }, pst);
            pick(L"DENOISE", {L"off", L"light", L"medium", L"strong"}, {0, 1, 2, 3}, cs.denoise, [](ConvertSpec& c, int v) { c.denoise = v; }, pst);
            pick(L"SHARPEN", {L"off", L"light", L"medium"}, {0, 1, 2}, cs.sharpen, [](ConvertSpec& c, int v) { c.sharpen = v; }, pst);
        }
        if (encodesVideo && cs.hasVideoFilters())
            clearButton([](ConvertSpec& c) {
                c.width = c.height = 0;
                c.framing = Framing::Fit;
                c.fps = 0;
                c.pixFmt.clear();
                c.deinterlace = c.rotate = c.denoise = c.sharpen = 0;
            });
        else if (!encodesVideo)
            rowNote(x, y, a.right, audioTarget ? L"audio only: no picture" : L"video copied: the picture stays as it is");
        y += rh;
    }
    // SOUND: channels first (as on Download and Remux), then loudness and, for audio files, the sample rate.
    x = fieldLabel(a.left, y, L"SOUND");
    channelsField(x, y, left, a.right, cs.channels, sourceLayouts(1), true, [change](int v) { change([v](ConvertSpec& c) { c.channels = v; }); });
    pick(L"LOUDNESS", {L"off", L"-23 LUFS (broadcast)", L"-16 LUFS (podcast)", L"-14 LUFS (streaming)"}, {0, 1, 2, 3}, cs.loudness,
         [](ConvertSpec& c, int v) { c.loudness = v; });
    if (audioTarget) {
        std::vector<std::wstring> rn = {L"source", L"44100 Hz", L"48000 Hz"};
        std::vector<int> rv = {0, 44100, 48000};
        if (cs.audio != AudioTarget::MP3) {
            rn.insert(rn.end(), {L"88200 Hz", L"96000 Hz", L"192000 Hz"});
            rv.insert(rv.end(), {88200, 96000, 192000});
        }
        pick(L"SAMPLE RATE", rn, rv, cs.sampleRate, [](ConvertSpec& c, int v) { c.sampleRate = v; });
    }
    if (cs.channels || cs.loudness || (audioTarget && cs.sampleRate))
        clearButton([](ConvertSpec& c) { c.loudness = c.channels = c.sampleRate = 0; });
    else if (!audioTarget && cs.acodec == ACodec::Copy) rowNote(x, y, a.right, L"a change here re-encodes the tracks it touches");
    else if (cs.audio == AudioTarget::MP3) rowNote(x, y, a.right, L"MP3 holds stereo at most");
    y += rh;
    // SAVE TO, with the stream options on the same row (as on Download), and the encoder at the right.
    x = fieldLabel(a.left, y, L"SAVE TO");
    x = choice(x, y, L"", s.convertDir.empty() ? L"next to the source" : s.convertDir, [this] {
        int r = popup({L"next to the source", L"choose folder..."}, settingsCopy().convertDir.empty() ? 0 : 1);
        if (r == 0) updateSetting([](Settings& st) { st.convertDir.clear(); });
        else if (r == 1) {
            std::wstring d = pickFolder(settingsCopy().convertDir);
            if (!d.empty()) updateSetting([&](Settings& st) { st.convertDir = d; });
        }
        relayout();
    }, nullptr, (a.right - x) / 3);
    if (!audioTarget) {
        x = toggle(x, y, L"subtitles", cs.keepSubs, [change] { change([](ConvertSpec& c) { c.keepSubs = !c.keepSubs; }); });
    }
    if (encodesVideo && !isDnxhr(cs.vcodec)) {
        // CPU ONLY: x264/x265 instead of the graphics encoder: slower, but the smallest file for a given
        // quality (and two-pass at a target bitrate). It is the app-wide Encoding setting, shown here.
        bool cpu = s.encoder == Accel::Software;
        x = toggle(x, y, L"CPU only", cpu, [this, cpu] {
            updateSetting([cpu](Settings& st) { st.encoder = cpu ? Accel::Auto : Accel::Software; });
            flash(cpu ? L"Encoder: automatic (the fastest available, usually the graphics card)"
                      : L"Encoder: CPU only (x264 / x265): slower, smaller files at the same quality",
                  3000);
            relayout();
        });
    }
    if (encodesVideo) {
        std::string enc = pickEncoder(cs.vcodec, s.encoder, cs.rate, caps);
        std::wstring ev = encoderLabel(enc) + (s.encoder == Accel::Auto ? L" (fastest here)" : s.encoder == Accel::Software ? L" (CPU only)" : L" (set in Settings)");
        if (!caps.probed && capsRunning_) ev = encoderLabel(enc) + L" (looking for graphics encoders...)";
        int capW = tw(L"ENCODER", S_Mid) + S(10), ew = tw(ev);
        int ex = a.right - ew;
        if (ex - capW > x) {
            text(ex - capW, y, L"ENCODER", S_Mid);
            Item& ei = add(K_Text, RECT{ex, y, a.right, y + rh}, ev, S_Click);
            ei.tip = L"choose the encoder in Settings";
            ei.click = [this] {
                settingsScroll_ = 0;
                setOverlay(Overlay::Settings);
            };
        }
    }
    y += rh;
}

void MainWindow::buildRemuxOptions(int& y, const RECT& a) {
    const Settings& s = view_;
    int rh = rowH();
    // PRESET: saved Remux options (container, audio, channels), with the same buttons as on Convert.
    {
        int px = fieldLabel(a.left, y, L"PRESET");
        std::vector<std::wstring> saved;
        int savedOn = -1;
        std::string now = json::dump(s.remuxSpec({}).toJson());
        for (auto& kv : s.remuxPresets.o) {
            if (json::dump(kv.second) == now && (savedOn < 0 || widen(kv.first) == s.remuxPresetName)) savedOn = (int)saved.size();
            saved.push_back(widen(kv.first));
        }
        std::wstring active = savedOn >= 0 ? saved[savedOn]
                              : std::find(saved.begin(), saved.end(), s.remuxPresetName) != saved.end() ? s.remuxPresetName : L"";
        bool edited = !active.empty() && savedOn < 0;
        std::wstring box = savedOn >= 0 ? saved[savedOn] : edited ? active + L" (edited)" : L"custom";
        PresetRow row;
        row.names = saved;
        row.active = active;
        row.edited = edited;
        row.startup = s.remuxDefault;
        row.save = [this](const std::wstring& name) {
            updateSetting([&](Settings& st) {
                st.remuxPresets.set(narrow(name), st.remuxSpec({}).toJson());
                st.remuxPresetName = name;
            });
            relayout();
        };
        row.rename = [this](const std::wstring& from, const std::wstring& to) {
            updateSetting([&](Settings& st) {
                for (auto& kv : st.remuxPresets.o)
                    if (kv.first == narrow(from)) kv.first = narrow(to);
                if (st.remuxDefault == from) st.remuxDefault = to;
                if (st.remuxPresetName == from) st.remuxPresetName = to;
            });
            relayout();
        };
        row.remove = [this](const std::wstring& name) {
            updateSetting([&](Settings& st) {
                auto& o = st.remuxPresets.o;
                o.erase(std::remove_if(o.begin(), o.end(), [&](const auto& kv) { return kv.first == narrow(name); }), o.end());
                if (st.remuxDefault == name) st.remuxDefault.clear();
                if (st.remuxPresetName == name) st.remuxPresetName.clear();
            });
        };
        row.setStartup = [this](const std::wstring& name) { updateSetting([&](Settings& st) { st.remuxDefault = name; }); };
        px = choice(px, y, L"", box, [this, saved, savedOn, row] {
            PresetPick pk = presetMenu({}, -1, saved, savedOn);
            switch (pk.act) {
                case PresetPick::Use: {
                    std::wstring name = saved[pk.index];
                    updateSetting([&](Settings& st) {
                        st.applyRemux(RemuxSpec::fromJson(st.remuxPresets[narrow(name)]));
                        st.remuxPresetName = name;
                    });
                    for (auto& f : remux_) f.remux.actions.clear();  // track defaults follow the container and audio mode
                    break;
                }
                case PresetPick::Save:
                    customValue(L"my preset", anchor_, [this, row](const std::wstring& name) {
                        if (name.empty()) return;
                        if (std::find(row.names.begin(), row.names.end(), name) != row.names.end() &&
                            !runConfirm(hwnd_, L"Replace the preset \u201c" + name + L"\u201d?", L"A saved preset has this name. Its options are replaced with the current ones.",
                                        L"replace", L"cancel", theme_, fonts_, dpi_))
                            return;
                        row.save(name);
                        flash(L"preset saved: " + name, 3000);
                    });
                    return;
                default: return;
            }
            relayout();
        }, nullptr, S(260));
        presetActions(px, y, a, row);
        if (customDone_) placeEdit(E_CUSTOM, editRects_[E_CUSTOM]);
        y += rh;
    }
    // One row, as on Convert: container, then audio kept as it is or decoded to linear PCM
    // (exact by default; a fixed depth is optional).
    int x = fieldLabel(a.left, y, L"CONTAINER");
    x = seg(x, y, {L"MP4", L"MOV"}, s.remuxContainer == Container::MOV ? 1 : 0, [this](int i) {
        bool dropPcm = i == 0 && settingsCopy().remuxAudio == RemuxAudio::PCM;
        updateSetting([i, dropPcm](Settings& st) {
            st.remuxContainer = i == 0 ? Container::MP4 : Container::MOV;
            if (dropPcm) st.remuxAudio = RemuxAudio::Original;  // MP4 players do not play PCM reliably
        });
        if (dropPcm) flash(L"MP4 does not carry PCM reliably: audio set to Original (AAC where MP4 cannot copy).");
        for (auto& f : remux_) f.remux.actions.clear();  // defaults depend on the container
        relayout();
    });
    x = text(x, y, L"AUDIO", S_Mid) + S(10);
    x = seg(x, y, {L"Original", L"Linear PCM", L"AAC"}, (int)s.remuxAudio, [this](int i) {
        bool toMov = i == (int)RemuxAudio::PCM && settingsCopy().remuxContainer == Container::MP4;
        updateSetting([i, toMov](Settings& st) {
            st.remuxAudio = (RemuxAudio)i;
            if (toMov) st.remuxContainer = Container::MOV;  // PCM in MP4 plays wrongly in most players
        });
        if (toMov) {
            flash(L"Linear PCM goes in MOV: MP4 players do not play PCM reliably.");
            for (auto& f : remux_) f.remux.actions.clear();
        }
        for (auto& f : remux_)  // audio tracks follow the new mode; other choices stay
            for (auto it = f.remux.actions.begin(); it != f.remux.actions.end();) {
                bool audioTrack = false;
                for (auto& st : f.info.streams) audioTrack = audioTrack || (st.index == it->first && st.isAudio());
                it = audioTrack ? f.remux.actions.erase(it) : std::next(it);
            }
        relayout();
    });
    std::wstring note = s.remuxAudio == RemuxAudio::PCM   ? L"every audio track is decoded to PCM"
                        : s.remuxAudio == RemuxAudio::AAC ? L"AAC tracks are kept; other audio becomes AAC (lossy)"
                        : s.remuxContainer == Container::MP4 ? L"audio copied bit-for-bit; AAC only where MP4 cannot hold a track"
                                                          : L"audio copied bit-for-bit; exact PCM only where MOV cannot hold a track";
    if (s.remuxAudio == RemuxAudio::PCM) {
        field(x, y, a.left + labelW(), a.right, L"DEPTH", std::wstring(pcmBitsName(s.remuxPcmBits)) + (s.remuxPcmBits == 0 ? L" (lossless)" : L""), [this] {
            std::vector<std::wstring> o = {L"exact (lossless: source depth, float for lossy sources)", L"16-bit", L"24-bit", L"32-bit float"};
            const int b[] = {0, 16, 24, 32};
            int cur = settingsCopy().remuxPcmBits, checked = 0;
            for (int i = 0; i < 4; i++)
                if (cur == b[i]) checked = i;
            int r = popup(o, checked);
            if (r >= 0) updateSetting([&](Settings& st) { st.remuxPcmBits = b[r]; });
            relayout();
        });
    } else if (s.remuxAudio == RemuxAudio::AAC) {
        static const int kq[] = {128, 192, 256, 320};
        auto setQ = [this](int q) {
            updateSetting([q](Settings& st) { st.remuxAacKbps = q; });
            relayout();
        };
        int qi = 2;
        for (int i = 0; i < 4; i++)
            if (s.remuxAacKbps == kq[i]) qi = i;
        field(x, y, a.left + labelW(), a.right, L"QUALITY", std::to_wstring(s.remuxAacKbps) + L"k", [this, qi, setQ] {
            int r = popup({L"128k (compact)", L"192k (good)", L"256k (high)", L"320k (maximum)"}, qi);
            if (r >= 0 && r < 4) setQ(kq[r]);
        }, [qi, setQ](int n) { setQ(kq[std::clamp(qi - n, 0, 3)]); });
    }
    rowNote(x, y, a.right, note);
    y += rh;
    // SOUND: the channels of every audio track (a track set to COPY in its details stays bit-for-bit).
    x = fieldLabel(a.left, y, L"SOUND");
    channelsField(x, y, a.left + labelW(), a.right, s.remuxChannels, sourceLayouts(2), true, [this](int v) {
        updateSetting([v](Settings& st) { st.remuxChannels = v; });
        relayout();
    });
    const wchar_t* becomes = s.remuxAudio == RemuxAudio::PCM ? L"exact PCM"
                             : s.remuxAudio == RemuxAudio::AAC || s.remuxContainer == Container::MP4 ? L"AAC" : L"exact PCM";
    rowNote(x, y, a.right, s.remuxChannels ? std::wstring(L"tracks that change become ") + becomes + L"; COPY on a track keeps it" : L"channels kept as they are");
    y += rh;
    x = fieldLabel(a.left, y, L"SAVE TO");
    choice(x, y, L"", s.remuxDir.empty() ? L"next to the source" : s.remuxDir, [this] {
        int r = popup({L"next to the source", L"choose folder..."}, settingsCopy().remuxDir.empty() ? 0 : 1);
        if (r == 0) updateSetting([](Settings& st) { st.remuxDir.clear(); });
        else if (r == 1) {
            std::wstring d = pickFolder(settingsCopy().remuxDir);
            if (!d.empty()) updateSetting([&](Settings& st) { st.remuxDir = d; });
        }
        relayout();
    }, nullptr, (a.right - x) / 2);
    y += rh;
}

// ---------- list rows ----------

int MainWindow::buildRow(const ListRow& r, int left, int right, int y, bool selected) {
    int rh = rowH();
    int is = S(40), gap = S(6);
    RowId id = r.id;
    auto act = [this, id](void (MainWindow::*fn)(const ListRow&)) {
        return [this, id, fn] { withRow(id, [this, fn](const ListRow& x) { (this->*fn)(x); }); };
    };

    if (r.type == ListRow::Head) {  // a playlist: its entries follow
        DlGroup& g = groups_[r.idx];
        int h = rh + S(22);
        Item& bg = add(K_Text, RECT{left, y, right, y + h - 1}, L"", S_Click | (selected ? S_Selected : 0));
        bg.click = [this, id] {
            select(0, sel_[0] == id ? RowId{} : id);
            relayout();
        };
        bg.dbl = act(&MainWindow::startRow);
        int nSel = 0;
        for (char c : g.checked) nSel += c;
        int iy = y + (h - is) / 2;
        int ix = right - S(4);
        ix = rowIcon(ix, iy, is, I_Close, L"remove the playlist (started entries stay)", act(&MainWindow::removeRow)) - gap;
        ix = rowIcon(ix, iy, is, I_Folder, L"open the download folder", [this] { openFolder(settingsCopy().dlDir); }) - gap;
        ix = rowIcon(ix, iy, is, I_Open, L"open the playlist page", [this, u = g.url] { openUrl(u); }) - gap;
        ix = rowIcon(ix, iy, is, I_Download, nSel ? L"download the checked entries" : L"", nSel ? std::function<void()>(act(&MainWindow::startRow)) : nullptr);
        int ty = y + (h - rh) / 2;
        int x = text(left + S(8), ty, L"PLAYLIST", S_Bold) + S(14);
        uint64_t key = g.key;
        x = button(x, ty, L"all", [this, key] {
            for (auto& gg : groups_)
                if (gg.key == key) std::fill(gg.checked.begin(), gg.checked.end(), 1);
            syncRange(key);
            relayout();
        });
        x = button(x, ty, L"none", [this, key] {
            for (auto& gg : groups_)
                if (gg.key == key) std::fill(gg.checked.begin(), gg.checked.end(), 0);
            syncRange(key);
            relayout();
        });
        x = text(x + S(4), ty, L"RANGE", S_Mid) + S(10);
        int cw = fonts_.charW * 13;
        RECT er{x, ty + S(5), x + cw, ty + rh - S(5)};
        if (key == rangeKey_ && er.top >= listView_.top && er.bottom <= listView_.bottom) {
            placeEdit(E_RANGE, er);
        } else {
            Item& it = add(K_Text, RECT{x, ty, x + cw, ty + rh}, rangesText(g), S_Mid | S_Click);
            it.tip = L"type a range such as 1-5,8";
            it.click = [this, key] {
                rangeKey_ = key;  // the one range box moves to this playlist and shows its own selection
                for (auto& gg : groups_)
                    if (gg.key == key) SetWindowTextW(edits_[E_RANGE], rangesText(gg).c_str());
                relayout(true);
            };
        }
        x += cw + S(14);
        if (g.loading) {
            x = button(x, ty, L"stop reading", [this, key] {
                for (auto& gg : groups_)
                    if (gg.key == key) *gg.cancel = true;
            });
            items_.back().tip = L"keep the entries read so far and stop reading the playlist";
            x += S(4);
        }
        std::wstring state = g.loading ? L"  \u00b7  reading\u2026" : g.note.empty() ? L"" : L"  \u00b7  " + g.note;
        text(x, ty, std::to_wstring(nSel) + L"/" + std::to_wstring(g.entries.size()) + L"  " + g.title + state, S_Mid, ix - x - S(10));
        hline(left, right, y + h - 1);
        return h;
    }

    // A row: background (selects it), a thumbnail or extension tag, two lines, status and actions.
    std::wstring title, sub, status, chip, openTip, folderTip, closeTip = L"remove";
    unsigned titleSt = S_Bold, subSt = S_Mid | S_Mono, statusSt = S_Mid | S_Mono;
    std::string thumb;
    double prog = -2;  // -2: no bar
    int primaryIcon = -1;
    std::wstring primaryTip;
    std::function<void()> primary, open, folder;
    bool checkbox = false, checked = false;
    std::function<void()> onCheck;
    std::function<void()> cutFn;  // Convert: the cut editor for this file
    std::wstring cutTip;
    auto segText = [](const std::wstring& a, const std::wstring& b) {
        if (a.empty() && b.empty()) return std::wstring();
        return L"  \u00b7  segment " + (a.empty() ? L"0" : a) + L" - " + (b.empty() ? L"end" : b);
    };
    if (r.type == ListRow::Task) {
        const TaskView& t = *r.task;
        uint64_t tid = t.id;
        title = t.title;
        thumb = t.thumb;
        std::wstring pct = t.progress >= 0 ? std::to_wstring((int)(t.progress * 100)) + L"%" : L"";
        switch (t.state) {
            case TaskState::Running:
                status = pct;
                if (!t.speed.empty()) status += (status.empty() ? L"" : L"  ") + t.speed;
                if (t.eta >= 0) status += (status.empty() ? L"" : L"  ") + fmtDuration(t.eta);
                if (status.empty()) status = L"running";
                statusSt = S_Mono;
                sub = t.stage;
                prog = t.progress;
                primaryIcon = I_Pause;
                primaryTip = L"pause (Space)";
                primary = [this, tid] { queue_.pause(tid); };
                break;
            case TaskState::Waiting:
                status = L"waiting";
                sub = t.stage.empty() || t.stage == L"starting" ? L"starts when a slot is free (Settings: parallel tasks)" : t.stage;
                if (t.progress >= 0) prog = t.progress;
                primaryIcon = I_Pause;
                primaryTip = L"hold it (Space)";
                primary = [this, tid] { queue_.pause(tid); };
                break;
            case TaskState::Paused:
                status = L"paused" + (pct.empty() ? L"" : L" " + pct);
                sub = t.stage.empty() ? L"paused" : t.stage;
                if (t.progress >= 0) prog = t.progress;
                primaryIcon = I_Play;
                primaryTip = L"resume (Space)";
                primary = [this, tid] { queue_.resume(tid); };
                break;
            case TaskState::Failed:
            case TaskState::Canceled:
                status = t.state == TaskState::Failed ? L"failed" : L"canceled";
                statusSt = t.state == TaskState::Failed ? S_Bold | S_Mono : S_Mid | S_Mono;
                sub = t.state == TaskState::Failed ? t.error + (t.hint.empty() ? L"" : L"  \u2192 " + t.hint) : L"canceled";
                primaryIcon = I_Retry;
                primaryTip = L"try again (F5)";
                primary = [this, tid] { queue_.retry(tid); };
                break;
            case TaskState::Done:
                status = classTag(t.cls);
                statusSt = S_Mono | (t.cls == QualityClass::Lossy ? S_Bold : S_Mid);
                sub = t.result.empty() ? fileName(t.output) : t.result;
                if (size_t v = sub.find(L"verified:"); v != std::wstring::npos && v > 0) sub = sub.substr(v);  // results from 1.0.4 and earlier
                break;
        }
        bool active = t.state == TaskState::Running || t.state == TaskState::Paused;
        closeTip = active ? L"cancel" : L"remove from the list (the file stays)";
        std::wstring out = t.output, src = t.source;
        bool doneOut = t.state == TaskState::Done && !out.empty();
        if (tab_ == 0) {
            openTip = L"open the link";
            open = [this, src] { openUrl(src); };
        } else {
            openTip = doneOut ? L"play the result" : L"play the source";
            open = [this, p = doneOut ? out : src] { openPath(p); };
            chip = extTag(doneOut ? out : src);
        }
        if (tab_ == 0 && thumb.empty()) chip = extTag(out).empty() ? L"LINK" : extTag(out);  // tasks from before 1.0.3 kept no thumbnail
        std::wstring dir = doneOut ? out : !t.outDir.empty() ? t.outDir : tab_ == 0 ? view_.dlDir : src;
        folderTip = doneOut ? L"show the result in its folder" : L"open the output folder";
        folder = [this, dir] { openFolder(dir); };
    } else if (tab_ == 0) {
        DlGroup& g = groups_[r.idx];
        std::wstring url = g.url;
        if (g.busy) {
            title = url;
            titleSt = 0;
            sub = L"reading the link...";
        } else if (!g.error.empty()) {
            title = url;
            titleSt = 0;
            sub = g.error + (g.hint.empty() ? L"" : L"  \u2192 " + g.hint);
            subSt = S_Bold;
            status = L"failed";
            statusSt = S_Bold | S_Mono;
            primaryIcon = I_Retry;
            primaryTip = L"read the link again";
            int gi = r.idx;
            primary = [this, gi, url] {
                removeGroup(gi);
                analyzeText(url);
            };
        } else if (!g.playlist) {
            title = g.title;
            thumb = g.info.thumb;
            Selection sl = selectFormats(g.info, dlPrefs(view_));
            sub = fmtDuration(g.info.duration) + L"  \u00b7  " + (sl.ok ? sl.brief : L"! " + sl.error) + segText(g.segA[0], g.segB[0]);
            double bytes = downloadBytes(sl, g);
            status = sl.ok && bytes > 0 ? L"~" + fmtBytes(bytes) : L"size unknown";
            primaryIcon = I_Download;
            primaryTip = L"download (Space)";
            primary = act(&MainWindow::startRow);
        } else {
            const YtEntry& e = g.entries[r.entry];
            url = widen(e.url);
            title = widen(e.title);
            thumb = e.thumb;
            checkbox = true;
            checked = g.checked[r.entry] != 0;
            uint64_t key = g.key;
            int ei = r.entry;
            onCheck = [this, key, ei] {
                for (auto& gg : groups_)
                    if (gg.key == key && ei < (int)gg.checked.size()) gg.checked[ei] = !gg.checked[ei];
                syncRange(key);
                relayout();
            };
            if (!checked) titleSt = 0;
            sub = std::to_wstring(e.index) + L".  " + fmtDuration(e.duration) + segText(g.segA[r.entry], g.segB[r.entry]);
            status = checked ? L"ready" : L"skipped";
            primaryIcon = I_Download;
            primaryTip = L"download this entry now";
            primary = act(&MainWindow::startRow);
        }
        openTip = L"open the link";
        open = [this, url] { openUrl(url); };
        folderTip = L"open the download folder";
        folder = [this] { openFolder(settingsCopy().dlDir); };
    } else {
        const FileRow& f = (tab_ == 2 ? remux_ : conv_)[r.idx];
        title = fileName(f.path);
        chip = extTag(f.path);
        bool ready = fileReady(tab_, f, view_);
        if (f.busy) {
            sub = L"reading the file...";
        } else if (!f.error.empty()) {
            sub = L"! " + f.error;
            subSt = S_Bold;
            status = L"cannot read";
            statusSt = S_Bold | S_Mono;
        } else {
            sub = briefMedia(f.info);
            if (tab_ == 1 && f.cuts.active())
                sub += L"  \u00b7  CUT " + describeCuts(f.cuts, f.info.duration) + (f.cuts.lossless ? L", lossless" : L", exact");
            status = ready ? L"ready" : tab_ == 1 ? L"cannot convert" : L"see tracks";
            if (!ready && tab_ == 1) {
                const Plan& pl = convertPlan(f);
                if (!pl.ok && !pl.error.empty()) {
                    sub += L"  ·  ! " + pl.error;
                    subSt = S_Bold;
                }
            }
        }
        if (ready) {
            primaryIcon = I_Go;
            primaryTip = tab_ == 1 ? L"convert this file (Space)" : L"remux this file (Space)";
            primary = act(&MainWindow::startRow);
        }
        if (tab_ == 1 && !f.busy && f.info.ok && f.info.duration > 0) {
            RowId rid = r.id;
            cutTip = f.cuts.active() ? L"edit the cut of this file (In, Out, parts removed; then the next files)"
                                     : L"cut this file: play it, set In and Out, then go on to the next file";
            cutFn = [this, rid] { cutFile(rid); };
        }
        std::wstring p = f.path;
        openTip = L"play the file";
        open = [this, p] { openPath(p); };
        folderTip = L"show the file in its folder";
        folder = [this, p] { openFolder(p); };
    }

    int h = itemH();
    size_t bgIdx = items_.size();
    Item& bg = add(K_Text, RECT{left, y, right, y + h - 1}, L"", S_Click | (selected ? S_Selected : 0));
    bg.click = [this, id] {
        select(tab_, sel_[tab_] == id ? RowId{} : id);  // a second click folds the details away
        relayout();
    };
    bg.dbl = [this, id] {
        select(tab_, id);
        withRow(id, [this](const ListRow& x) { rowAction(x); });
        relayout();
    };
    // The header's hint line says what the keyboard and a double click do here.
    if (r.type != ListRow::Task) bg.tip = primary ? L"click for details; double-click or Enter starts it" : L"click for details";
    else if (r.task->state == TaskState::Done) bg.tip = L"click for details; double-click or Enter plays the result";
    else if (r.task->state == TaskState::Failed || r.task->state == TaskState::Canceled) bg.tip = L"click for details; double-click or Enter retries";
    else bg.tip = L"click for details; Space pauses or resumes";
    int iy = y + (h - is) / 2;
    int ix = right - S(4);
    ix = rowIcon(ix, iy, is, I_Close, closeTip, act(&MainWindow::removeRow)) - gap;
    ix = rowIcon(ix, iy, is, I_Folder, folderTip, folder) - gap;
    ix = rowIcon(ix, iy, is, I_Open, openTip, open) - gap;
    if (cutFn) ix = rowIcon(ix, iy, is, I_Cut, cutTip, cutFn) - gap;
    else if (tab_ == 1) ix -= is + gap;  // the column stays even where there is nothing to cut
    if (primaryIcon >= 0) rowIcon(ix, iy, is, primaryIcon, primaryTip, primary);
    ix -= is;  // the column stays even when there is nothing to start
    int textRight = ix - S(24);
    int x = left + S(8) + (r.sub > 0 ? S(24) : 0);  // playlist entries sit under their head
    if (checkbox) {
        check(x, y + (h - rh) / 2, checked, onCheck);
        items_.back().tip = checked ? L"skip this entry in download all" : L"include this entry in download all";
    }
    if (r.sub > 0) x += S(28);
    int vw = S(112), vh = S(63);
    RECT vis{x, y + (h - vh) / 2, x + vw, y + (h - vh) / 2 + vh};
    if (tab_ == 0 && (!thumb.empty() || r.type != ListRow::Task)) {
        Item& th = add(K_Thumb, vis);
        th.bmp = thumb.compare(0, 8, "https://") == 0 || thumb.compare(0, 7, "http://") == 0 ? thumbs_.get(thumb) : nullptr;
    } else {
        HBITMAP local = nullptr;
        if (tab_ != 0 && vis.bottom > listView_.top && vis.top < listView_.bottom) {
            const auto& path = r.type == ListRow::Task ? r.task->source : (tab_ == 2 ? remux_ : conv_)[r.idx].path;
            local = thumbs_.get("local:" + narrow(path));
        }
        if (local) add(K_Thumb, vis).bmp = local;
        else add(K_Chip, vis, chip.empty() ? L"?" : chip);
    }
    int tx = vis.right + S(18);
    int line1 = y + (h - rh * 2) / 2;
    int sw = status.empty() ? 0 : tw(status, statusSt);
    add(K_Text, RECT{textRight - sw, line1, textRight, line1 + rh}, status, statusSt);
    text(tx, line1, title, titleSt, textRight - sw - S(20) - tx);
    add(K_Text, RECT{tx, line1 + rh, textRight, line1 + rh * 2}, sub, subSt);
    if (prog > -2) {
        Item& b = add(K_Progress, RECT{tx, y + h - S(10), textRight, y + h - S(10) + std::max(2, S(3))}, L"", S_Mid);
        b.value = prog;
    }
    if (selected) h += buildRowDetail(r, tx, right - S(8), y + h);
    items_[bgIdx].r.bottom = y + h - 1;
    hline(left, right, y + h - 1);
    return h;
}

// The selected row's details: what will happen (plan, tracks, segment) before it starts, what
// happened (result, error, output, log) after.
int MainWindow::buildRowDetail(const ListRow& r, int left, int right, int y0) {
    int rh = rowH(), dh = denseH();
    int y = y0;
    auto inView = [&](const RECT& e) { return e.top >= listView_.top && e.bottom <= listView_.bottom; };
    if (r.type == ListRow::Task) {
        const TaskView& t = *r.task;
        if (t.state == TaskState::Failed) {  // the whole error (the row shows only its start)
            add(K_Text, RECT{left, y, right, y + dh}, t.error, S_Bold | S_Mono);
            y += dh;
            if (!t.hint.empty()) {
                add(K_Text, RECT{left, y, right, y + dh}, t.hint, S_Mono);
                y += dh;
            }
        }
        if (!t.source.empty()) {
            add(K_Text, RECT{left, y, right, y + dh}, (t.kind == TaskKind::Download ? L"from  " : L"source  ") + t.source, S_Mid | S_Mono);
            y += dh;
        }
        if (!t.output.empty()) {
            add(K_Text, RECT{left, y, right, y + dh}, L"to  " + t.output, S_Mid | S_Mono);
            y += dh;
        }
        y += S(4);
        int x = button(left, y, L"log", [this, tid = t.id] {
            selTask_ = tid;
            logApp_ = false;
            setOverlay(Overlay::Log);
        });
        if (t.state == TaskState::Done && !t.output.empty()) {
            std::wstring out = t.output;
            x = button(x, y, L"play", [this, out] { openPath(out); });
            if (t.kind != TaskKind::Remux) x = button(x, y, L"convert", [this, out] { addFiles({out}, 1); });
            button(x, y, L"remux", [this, out] { addFiles({out}, 2); });
        } else if (t.kind == TaskKind::Download && !t.source.empty()) {
            button(x, y, L"copy link", [this, src = t.source] {
                copyText(src);
                flash(L"link copied", 2000);
            });
        }
        return y + rh + S(8) - y0;
    }
    if (tab_ == 0) {
        DlGroup& g = groups_[r.idx];
        if (g.busy) return 0;
        if (!g.error.empty()) {
            add(K_Text, RECT{left, y, right, y + dh}, g.error, S_Bold | S_Mono);
            y += dh;
            if (!g.hint.empty()) {
                add(K_Text, RECT{left, y, right, y + dh}, g.hint, S_Mid | S_Mono);
                y += dh;
            }
            return y + S(8) - y0;
        }
        // A segment of this video (or entry); empty boxes download the whole thing.
        int cw = fonts_.charW * 11;
        int x = text(left, y, L"SEGMENT  from", S_Mid) + S(10);
        RECT ea{x, y + S(5), x + cw, y + rh - S(5)};
        if (inView(ea)) placeEdit(E_SEGA, ea);
        x += cw + S(14);
        x = text(x, y, L"to", S_Mid) + S(10);
        RECT eb{x, y + S(5), x + cw, y + rh - S(5)};
        if (inView(eb)) placeEdit(E_SEGB, eb);
        x += cw + S(14);
        text(x, y, L"m:ss or seconds; empty = the whole video", S_Mid, right - x);
        y += rh;
        std::wstring url = g.playlist ? widen(g.entries[r.entry].url) : g.url;
        add(K_Text, RECT{left, y, right, y + dh}, url, S_Mid | S_Mono);
        y += dh;
        if (!g.playlist && !g.info.uploader.empty()) {
            add(K_Text, RECT{left, y, right, y + dh}, L"by " + widen(g.info.uploader), S_Mid | S_Mono);
            y += dh;
        }
        return y + S(8) - y0;
    }
    auto& list = tab_ == 2 ? remux_ : conv_;
    FileRow& f = list[r.idx];
    add(K_Text, RECT{left, y, right, y + dh}, f.path, S_Mid | S_Mono);
    y += dh + S(4);
    if (!f.info.ok) return y + S(4) - y0;
    const Settings& s = view_;
    RECT area{left, y, right, y};
    uint64_t key = f.key;
    if (tab_ == 1) {
        const Plan& p = convertPlan(f);
        const bool cut = f.cuts.active();
        if (f.info.duration > 0) {  // the cut editor
            RowId rid = r.id;
            int xx = button(left, y, cut ? L"edit cut" : L"cut", [this, rid] { cutFile(rid); }, S_Bold);
            items_.back().tip = L"open the cut editor: play the file, set In and Out, then go on to the next file";
            if (cut) {
                xx = button(xx, y, L"remove cut", [this, key] {
                    for (auto& ff : conv_)
                        if (ff.key == key) ff.cuts = CutList();
                    convertPlans_.erase(key);
                    savePending();
                    relayout();
                });
                text(xx + S(6), y, describeCuts(f.cuts, f.info.duration) + (f.cuts.lossless ? L"  \u00b7  LOSSLESS: on keyframes, every stream copied" : L"  \u00b7  EXACT: re-encoded with the options above"),
                     S_Mid, right - xx - S(6));
            } else {
                text(xx + S(6), y, L"play it, set In and Out or remove parts (losslessly on keyframes, or frame-exact); Ctrl+K", S_Mid, right - xx - S(6));
            }
            y += rh;
        }
        Advice adv = cut || !p.ok ? Advice() : adviseConvert(f.info, s.convert);  // a failed plan says why itself
        if (adv.mode != Advice::Convert && !adv.text.empty()) {
            int xx = text(left, y, adv.text, S_Bold, right - left - S(170));
            button(xx + S(14), y, L"send to remux", [this, key] {
                for (size_t i = 0; i < conv_.size(); i++) {
                    if (conv_[i].key != key) continue;
                    FileRow f2 = conv_[i];
                    f2.cuts = CutList();  // remux keeps the whole file
                    convertPlans_.erase(key);
                    conv_.erase(conv_.begin() + i);
                    f2.key = nextKey_++;
                    remux_.push_back(f2);
                    sel_[2] = RowId{0, f2.key, 0};
                    setTab(2);
                    return;
                }
            });
            y += rh;
        } else if (!adv.text.empty()) {
            text(left, y, adv.text, S_Mid, right - left);
            y += rh;
        }
        buildPlan(area, p, y);
        y += S(6);
        text(left, y, L"SOURCE  " + describeMedia(f.info), S_Bold, right - left);
        y += rh;
        for (auto& st : f.info.streams) {
            add(K_Text, RECT{left + S(16), y, right, y + dh}, describeStream(st), S_Mid | S_Mono);
            y += dh;
        }
        return y + S(10) - y0;
    }
    // Remux: container advice, then every track with what happens to it.
    RemuxSpec rs = s.remuxSpec(f.remux);
    ContainerAdvice adv = adviseContainer(s.remuxContainer, f.info);
    if (adv.best != s.remuxContainer) {
        std::wstring t = std::wstring(containerName(s.remuxContainer)) + L" cannot keep " + std::to_wstring(adv.convertible + adv.impossible) +
                         L" track(s) bit-for-bit. " + containerName(adv.best) + L" keeps every track with no compromise.";
        int xx = text(left, y, t, S_Bold, right - left - S(130));
        Container best = adv.best;
        button(xx + S(14), y, std::wstring(L"use ") + containerName(best), [this, best] {
            updateSetting([best](Settings& st) { st.remuxContainer = best; });
            for (auto& ff : remux_) ff.remux.actions.clear();
            relayout();
        });
        y += rh;
    } else if (adv.convertible + adv.impossible == 0) {
        text(left, y, std::wstring(L"Every track fits ") + containerName(s.remuxContainer) + L" bit-for-bit.", S_Mid, right - left);
        y += rh;
    } else {
        text(left, y, L"Neither MP4 nor MOV holds every track as it is: the list shows what happens to each.", S_Mid, right - left);
        y += rh;
    }
    int boxW = S(220);
    for (auto& st : f.info.streams) {
        int to = 0;
        TrackAction act = remuxTrack(rs, st, &to);
        auto allowed = allowedActions(s.remuxContainer, st);
        int sid = st.index;
        int ax = right - boxW;
        text(left, y, describeStream(st), (act == TrackAction::Exclude ? S_Mid : 0) | S_Mono, ax - left - S(16));
        if (st.type == "data") {
            add(K_Text, RECT{ax + S(9), y, right, y + rh}, st.codec == "bin_data" && f.info.chapters ? L"chapter track" : L"not carried", S_Mid);
            y += rh;
            continue;
        }
        std::wstring mix = to ? std::wstring(L" ") + channelsChoiceName(to) : L"";
        int aacK = aacKbpsFor(s.remuxAacKbps, std::min(8, to ? to : st.channels));
        std::wstring label = trackActionName(act);
        if (act == TrackAction::ToPCM) label = std::wstring(L"PCM ") + pcmBitsName(s.remuxPcmBits) + mix;
        if (act == TrackAction::ToAAC) label = L"AAC " + std::to_wstring(aacK) + L"k" + mix;
        if (fitStream(s.remuxContainer, st) == Fit::No && act == TrackAction::Exclude) label = L"EXCLUDED (cannot fit)";
        Item& ch = add(K_Box, RECT{ax, y + S(3), right, y + rh - S(3)}, label, S_Click | (act == TrackAction::Copy ? 0 : S_Bold));
        int pcmBits = s.remuxPcmBits;
        ch.click = [this, key, sid, allowed, act, pcmBits, aacK, mix] {
            std::vector<std::wstring> o;
            int cur = -1;
            for (size_t i = 0; i < allowed.size(); i++) {
                std::wstring n = trackActionName(allowed[i]);
                if (allowed[i] == TrackAction::Copy) n += L" (bit-for-bit)";
                if (allowed[i] == TrackAction::ToPCM)
                    n = std::wstring(L"PCM ") + pcmBitsName(pcmBits) + mix + (!mix.empty() ? L" (channels mixed)" : pcmBits == 0 || pcmBits == 32 ? L" (lossless decode)" : L" (rounded)");
                if (allowed[i] == TrackAction::ToAAC) n = L"AAC " + std::to_wstring(aacK) + L"k" + mix + L" (lossy)";
                if (allowed[i] == TrackAction::ToText) n += L" (mov_text, styling lost)";
                if (allowed[i] == act) cur = (int)i;
                o.push_back(n);
            }
            int r2 = popup(o, cur);
            if (r2 >= 0)
                for (auto& ff : remux_)
                    if (ff.key == key) ff.remux.actions[sid] = allowed[r2];
            relayout();
        };
        y += rh;
    }
    Plan p = planRemux(f.info, rs);
    y += S(6);
    buildPlan(area, p, y);
    return y + S(10) - y0;
}

void MainWindow::buildPlan(RECT& area, const Plan& p, int& y) {
    int rh = rowH();
    int left = area.left, right = area.right;
    if (!p.ok) {
        text(left, y, L"! " + p.error, S_Bold, right - left);
        y += rh;
        return;
    }
    int x = text(left, y, className(p.cls), S_Bold, right - left - S(200));
    text(x + S(16), y, L"size " + p.estText, S_Mid, right - x - S(16));
    y += rh;
    int dh = denseH();
    for (auto& l : p.lines) {
        add(K_Text, RECT{left + S(16), y, right, y + dh}, l, S_Mono);
        y += dh;
    }
    y += S(4);
    for (auto& w : p.warnings) {
        add(K_Text, RECT{left + S(16), y, right, y + dh}, L"! " + w, S_Bold);
        y += dh;
    }
}


// ---------- views: log, history, settings ----------
// Each view has the same head: a bold title with its summary, actions on the right, and a close icon.

void MainWindow::buildLog(RECT a) {
    int rh = rowH();
    int y = a.top;
    int x = sectionTitle(a.left, y, L"LOG") + S(16);
    std::wstring taskTitle;
    for (auto& t : tasks_)
        if (t.id == selTask_) taskTitle = t.title;
    bool app = logApp_ || !selTask_;
    x = seg(x, y, {L"selected task", L"application"}, app ? 1 : 0, [this](int i) {
        logApp_ = i == 1;
        logScroll_ = 0;
        relayout(true);
    });
    std::vector<std::wstring> lines = app ? recentLog(2000) : queue_.taskLog(selTask_);
    int rx = iconButton(a.right, y, I_Close, false, [this] { setOverlay(Overlay::None); }) - S(12);
    auto rb = [&](const std::wstring& l, std::function<void()> fn, unsigned st = 0) {
        rx -= tw(l) + S(20);
        button(rx, y, l, std::move(fn), st);
        rx -= S(8);
    };
    rb(L"open log file", [this] { ShellExecuteW(hwnd_, nullptr, joinPath(dataDir(), L"encodeall.log").c_str(), nullptr, nullptr, SW_SHOWNORMAL); });
    rb(L"copy", [this, lines] {
        std::wstring all;
        for (auto& l : lines) all += l + L"\r\n";
        copyText(all);
        flash(L"log copied", 2000);
    }, lines.empty() ? S_Disabled : 0);
    std::wstring sub = app ? L"downloads, conversions, remuxes and tool updates" : taskTitle;
    text(x + S(4), y, sub, S_Mid, rx - x - S(12));
    y += rh + S(8);
    // The lines sit on a quiet panel; times are dimmed, commands dimmed, failures bold.
    RECT panel{a.left, y, a.right, a.bottom};
    add(K_Fill, panel);
    int dh = denseH();
    RECT list{panel.left + S(12), panel.top + S(8), panel.right - S(12), panel.bottom - S(8)};
    int visible = std::max<int>(1, (list.bottom - list.top) / dh);
    int maxOff = std::max<int>(0, (int)lines.size() - visible);
    logScroll_ = std::clamp(logScroll_, 0, maxOff);
    region(panel, [this, maxOff](int n) {
        logScroll_ = std::clamp(logScroll_ + n * 3, 0, maxOff);
        relayout();
    });
    if (lines.empty()) {
        emptyState(panel, app ? L"Nothing logged yet" : L"No output yet", app ? L"Finished and failed tasks and tool updates are listed here." : L"The tool's output appears here while the task runs.");
        return;
    }
    beginClip(list);
    int tsW = tw(L"0000-00-00 00:00:00", S_Mono) + S(16);
    int start = std::max<int>(0, (int)lines.size() - visible - logScroll_);
    int yy = list.top;
    for (int i = start; i < (int)lines.size() && yy < list.bottom; i++) {
        const std::wstring& l = lines[i];
        bool err = l.find(L"ERROR") != std::wstring::npos || startsWith(l, L"! ") || startsWith(l, L"failed") || l.find(L"failed:") != std::wstring::npos;
        // App lines start with "YYYY-MM-DD HH:MM:SS  ".
        bool stamped = l.size() > 21 && l[4] == L'-' && l[7] == L'-' && l[10] == L' ' && l[13] == L':';
        int lx = list.left;
        std::wstring msg = l;
        if (stamped) {
            add(K_Text, RECT{lx, yy, lx + tsW, yy + dh}, l.substr(0, 19), S_Mono | S_Mid);
            lx += tsW;
            msg = trim(l.substr(19));
        }
        unsigned st = S_Mono | (err ? S_Bold : (startsWith(msg, L">") ? S_Mid : 0));
        add(K_Text, RECT{lx, yy, list.right - S(6), yy + dh}, msg, st);
        yy += dh;
    }
    endClip();
    scrollbar(RECT{list.left, list.top, panel.right - S(4), list.bottom}, (maxOff - logScroll_) * dh, (int)lines.size() * dh);
}

void MainWindow::buildHistory(RECT a) {
    int rh = rowH();
    int y = a.top;
    int x = sectionTitle(a.left, y, L"HISTORY") + S(16);
    int rx = iconButton(a.right, y, I_Close, false, [this] { setOverlay(Overlay::None); }) - S(12);
    auto rb = [&](const std::wstring& l, std::function<void()> fn, unsigned st = 0) {
        rx -= tw(l) + S(20);
        button(rx, y, l, std::move(fn), st);
        rx -= S(8);
    };
    rb(L"open downloads folder", [this] { openFolder(settingsCopy().dlDir); });
    rb(L"clear history", [this] {
        if (!runConfirm(hwnd_, L"Clear the download history?", L"Forget every entry in this list. The downloaded files stay where they are.",
                        L"clear history", L"keep it", theme_, fonts_, dpi_))
            return;
        if (!clearHistory()) flash(L"Could not clear the history file");
        history_ = loadHistory(500);
        historyScroll_ = 0;
        relayout(true);
    }, history_.empty() ? S_Disabled : 0);
    items_.back().tip = L"forget every entry (the files stay)";
    text(x, y, history_.empty() ? L"" : std::to_wstring(history_.size()) + (history_.size() == 1 ? L" download" : L" downloads") + L", newest first. Click one for its actions.", S_Mid, rx - x - S(12));
    y += rh + S(8);
    if (history_.empty()) {
        emptyState(RECT{a.left, y, a.right, a.bottom}, L"No downloads yet", L"Finished downloads are listed here with their files.");
        return;
    }
    // Column heads.
    int whenW = tw(L"0000-00-00 00:00", S_Mono) + S(24);
    int colTitle = a.left + S(8) + whenW;
    int colFile = colTitle + (a.right - colTitle) * 2 / 5;
    add(K_Text, RECT{a.left + S(8), y, colTitle, y + rh}, L"WHEN", S_Mid);
    add(K_Text, RECT{colTitle, y, colFile, y + rh}, L"TITLE", S_Mid);
    add(K_Text, RECT{colFile, y, a.right, y + rh}, L"FILE", S_Mid);
    y += rh;
    hline(a.left, a.right, y - S(2));
    RECT list{a.left, y, a.right, a.bottom};
    int visible = std::max<int>(1, (list.bottom - list.top) / rh);
    int maxOff = std::max<int>(0, (int)history_.size() - visible);
    historyScroll_ = std::clamp(historyScroll_, 0, maxOff);
    region(list, [this, maxOff](int n) {
        historyScroll_ = std::clamp(historyScroll_ - n * 3, 0, maxOff);
        relayout();
    });
    int rowRight = a.right - S(8);
    for (int i = historyScroll_; i < (int)history_.size() && y + rh <= list.bottom; i++) {
        auto& h = history_[i];
        Item& it = add(K_Text, RECT{a.left, y, rowRight, y + rh}, L"", S_Click);
        it.tip = h.url;
        it.click = [this, h] {
            int action = popup({L"play", L"show in folder", L"-", L"copy file path", L"copy source link", L"-", L"download it again"}, -1);
            if (action == 0) openPath(h.path);
            else if (action == 1) openFolder(h.path);
            else if (action == 3) copyText(h.path);
            else if (action == 4) copyText(h.url);
            else if (action == 6) {
                setTab(0);
                SetWindowTextW(edits_[E_URLS], h.url.c_str());
                SetFocus(edits_[E_URLS]);
            }
        };
        bool there = fileExists(h.path);
        add(K_Text, RECT{a.left + S(8), y, colTitle - S(8), y + rh}, h.when.substr(0, 16), S_Mono | S_Mid);
        add(K_Text, RECT{colTitle, y, colFile - S(16), y + rh}, h.title, there ? 0 : S_Mid);
        add(K_Text, RECT{colFile, y, rowRight - S(8), y + rh}, there ? h.path : L"moved or deleted:  " + h.path, S_Mid);
        y += rh;
    }
    scrollbar(list, historyScroll_ * rh, (int)history_.size() * rh);
}

void MainWindow::buildSettings(RECT a) {
    int rh = rowH();
    Settings s = settingsCopy();
    int y = a.top;
    sectionTitle(a.left, y, L"SETTINGS");
    text(a.left + tw(L"SETTINGS", S_Bold) + S(16), y, L"saved as you change them", S_Mid);
    iconButton(a.right, y, I_Close, false, [this] { setOverlay(Overlay::None); });
    y += rh + S(4);
    RECT view{a.left, y, a.right, a.bottom};
    // Two columns: what the setting is, and its control. Kept to a readable width on wide windows.
    int colL = a.left + S(4);
    int colC = a.left + std::min<int>(S(250), (a.right - a.left) / 3);
    int maxR = std::min<int>(a.right - S(12), colC + S(900));
    int y0 = view.top - settingsScroll_;
    y = y0;
    beginClip(view);
    bool first = true;
    auto section = [&](const std::wstring& t) {
        y += first ? S(4) : S(18);
        first = false;
        text(colL, y, t, S_Bold);
        y += rh;
        hline(colL, maxR, y - S(4));
        y += S(4);
    };
    auto row = [&](const std::wstring& label) {
        if (!label.empty()) add(K_Text, RECT{colL + S(8), y, colC - S(16), y + rh}, label, 0);
        return colC;
    };
    auto note = [&](const std::wstring& t) {
        add(K_Text, RECT{colC, y - S(4), maxR, y - S(4) + denseH()}, t, S_Mid);
        y += denseH();
    };
    auto upd = [this](const std::function<void(Settings&)>& f) {
        updateSetting(f);
        queue_.kick();
        relayout();
    };
    auto num = [&](const std::wstring& label, int v, int lo, int hi, std::function<void(Settings&, int)> set) {
        int x = row(label);
        choice(x, y, L"", std::to_wstring(v), [this, lo, hi, v, upd, set] {
            std::vector<std::wstring> o;
            for (int i = lo; i <= hi; i++) o.push_back(std::to_wstring(i));
            int r = popup(o, v - lo);
            if (r >= 0) upd([&](Settings& st) { set(st, lo + r); });
        }, [upd, v, lo, hi, set](int n) { upd([&](Settings& st) { set(st, std::clamp(v + n, lo, hi)); }); });
        y += rh;
    };

    section(L"TOOLS");
    {
        bool repairing = deps_.repairing();
        int x = row(L"Diagnostics");
        x = button(x, y, repairing ? L"repairing…" : L"auto repair", [this] { repairTools(false); }, repairing ? S_Disabled : 0);
        x = button(x, y, L"rebuild tools…", [this] { repairTools(true); }, repairing ? S_Disabled : 0);
        if (!deps_.repairReport().empty()) button(x, y, L"repair report", [this] {
            logApp_ = true;
            logScroll_ = 0;
            setOverlay(Overlay::Log);
        });
        y += rh;
        for (int i = 0; i < kDeps; i++) {
            Dep d = (Dep)i;
            DepView v = deps_.view(d);
            int left = row(d == Dep::FFmpeg ? L"FFmpeg / FFprobe" : depName(d));
            std::wstring label = !v.present ? L"not installed" : v.version.empty() ? L"installed (version unknown)" : v.version;
            if (!v.status.empty()) label += L" · " + v.status;
            bool problem = !v.present || !v.error.empty() || !v.health.empty() || v.staged;
            if (problem) label = L"! " + (!v.health.empty() ? v.health : !v.error.empty() ? v.error : label);
            int right = maxR;
            if (v.hasPrevious) {
                right -= tw(L"roll back") + S(24);
                button(right, y, L"roll back", [this, d] {
                    spawn([this, d] {
                        std::wstring result;
                        if (!deps_.rollback(d, result)) logLine(std::wstring(depName(d)) + L" rollback: " + result);
                        PostMessageW(hwnd_, WM_APP_DEPS, 0, 0);
                    });
                }, v.busy || repairing ? S_Disabled : 0);
            }
            right -= tw(L"check") + S(24);
            button(right, y, L"check", [this] { deps_.startMaintenance(true, true); }, v.busy || repairing ? S_Disabled : 0);
            Item& warning = add(K_Text, RECT{left, y, right - S(8), y + rh}, label, S_Mono | (problem ? S_Bold | S_Click : 0));
            if (problem) {
                warning.tip = L"show the problem and how to fix it";
                warning.click = [this, d] {
                    DepView st = deps_.view(d);
                    std::wstring details = st.health;
                    if (!st.error.empty()) details += (details.empty() ? L"" : L"\n") + st.error;
                    if (details.empty()) details = st.staged ? L"A newer verified build is ready; it activates when the running jobs release this tool."
                        : d == Dep::FFmpeg ? L"FFmpeg or FFprobe is missing." : std::wstring(depName(d)) + L" is missing.";
                    details += L"\n\nTool location: " + st.path;
                    details += L"\n\nRun Auto Repair to check the installation and fetch a verified replacement when needed. If the download fails, check your connection and retry.";
                    if (runConfirm(hwnd_, depName(d), details, L"auto repair", L"close", theme_, fonts_, dpi_)) repairTools(false);
                };
            }
            y += rh;
        }
    }

    EncoderCaps caps;
    {
        std::lock_guard<std::mutex> lk(capsMu_);
        caps = caps_;
    }
    section(L"ENCODING");
    {
        int x = row(L"Encoder");
        std::string fastest = pickEncoder(VCodec::H264, Accel::Auto, RateMode::Quality, caps);
        std::wstring v = s.encoder == Accel::Auto ? L"automatic: fastest available (" + encoderLabel(fastest) + L")"
                         : s.encoder == Accel::Software ? L"software (x264 / x265)" : accelName(s.encoder);
        choice(x, y, L"", v, [this, caps, upd] {
            const char* hw[] = {"", "", "h264_nvenc", "h264_qsv", "h264_amf"};
            std::vector<std::wstring> o = {L"automatic: fastest available", L"software (x264 / x265)", L"NVENC (NVIDIA)", L"Quick Sync (Intel)", L"AMF (AMD)"};
            for (int i = 2; i < 5; i++)
                if (caps.probed && !caps.has(hw[i]) && !caps.has(std::string(hw[i]).replace(0, 4, "hevc"))) o[i] += L"  (not found here)";
            int r = popup(o, (int)settingsCopy().encoder);
            if (r >= 0) upd([r](Settings& st) { st.encoder = (Accel)r; });
        });
        y += rh;
        note(L"For every conversion and MP4/MOV download. Automatic: graphics card first, then software.");
        x = row(L"Graphics encoders");
        std::wstring e;
        if (caps.probed) {
            auto has = [&](const char* a2, const char* b2) { return caps.has(a2) || caps.has(b2); };
            e = std::wstring(L"NVENC ") + (has("h264_nvenc", "hevc_nvenc") ? L"yes" : L"no") + L"     Quick Sync " + (has("h264_qsv", "hevc_qsv") ? L"yes" : L"no") +
                L"     AMF " + (has("h264_amf", "hevc_amf") ? L"yes" : L"no");
        } else {
            e = capsRunning_ ? L"looking for graphics encoders..." : L"not checked yet";
        }
        x = text(x, y, e, S_Mono) + S(16);
        button(x, y, L"check again", [this] {
            updateSetting([](Settings& st) { st.encoderCapsFor.clear(); });
            {
                std::lock_guard<std::mutex> lk(capsMu_);
                caps_.probed = false;
            }
            detectEncodersIfNeeded();
            relayout();
        }, capsRunning_ ? S_Disabled : 0);
        y += rh;
        x = row(L"Priority");
        toggle(x, y, L"run encoders at low priority (the PC stays responsive)", s.lowPriority, [upd] { upd([](Settings& st) { st.lowPriority = !st.lowPriority; }); });
        y += rh;
    }
    section(L"TASKS");
    num(L"Parallel downloads", s.maxDownloads, 1, 8, [](Settings& st, int v) { st.maxDownloads = v; });
    num(L"Parallel conversions", s.maxEncodes, 1, 4, [](Settings& st, int v) { st.maxEncodes = v; });
    num(L"Parallel remuxes", s.maxRemux, 1, 8, [](Settings& st, int v) { st.maxRemux = v; });
    section(L"DOWNLOADS");
    {
        int x = row(L"Fragments per download");
        choice(x, y, L"", std::to_wstring(s.fragments), [this, upd] {
            std::vector<std::wstring> o = {L"1", L"4", L"8", L"16", L"32"};
            const int v[] = {1, 4, 8, 16, 32};
            int cur = settingsCopy().fragments, checked = -1;
            for (int i = 0; i < 5; i++)
                if (cur == v[i]) checked = i;
            int r = popup(o, checked);
            if (r >= 0) upd([&](Settings& st) { st.fragments = v[r]; });
        });
        y += rh;
        x = row(L"Sign-in cookies");
        std::wstring ck = s.cookiesFile.empty() ? (s.cookiesBrowser.empty() ? L"none" : s.cookiesBrowser) : L"file: " + fileName(s.cookiesFile);
        choice(x, y, L"", ck, [this, upd] {
            std::vector<std::wstring> o = {L"none", L"edge", L"chrome", L"firefox", L"brave", L"opera", L"vivaldi", L"chromium", L"-", L"cookies.txt file..."};
            Settings cur = settingsCopy();
            int checked = cur.cookiesFile.empty() && cur.cookiesBrowser.empty() ? 0 : !cur.cookiesFile.empty() ? 9 : -1;
            for (int i = 1; i <= 7; i++)
                if (cur.cookiesFile.empty() && cur.cookiesBrowser == o[i]) checked = i;
            int r = popup(o, checked);
            if (r == 0) upd([](Settings& st) { st.cookiesBrowser.clear(); st.cookiesFile.clear(); });
            else if (r >= 1 && r <= 7) upd([&](Settings& st) { st.cookiesBrowser = o[r]; st.cookiesFile.clear(); });
            else if (r == 9) {
                auto f = openFiles(L"cookies.txt", L"*.txt", false);
                if (!f.empty()) upd([&](Settings& st) { st.cookiesFile = f[0]; st.cookiesBrowser.clear(); });
            }
        });
        y += rh;
        note(L"Lets yt-dlp use a browser's sign-in for private, members-only or age-restricted videos.");
        x = row(L"Original download");
        toggle(x, y, L"keep it next to the converted file (MP4, MOV, MP3, WAV)", s.keepAudioSource, [upd] { upd([](Settings& st) { st.keepAudioSource = !st.keepAudioSource; }); });
        y += rh;
    }
    section(L"APPEARANCE");
    {
        int x = row(L"Theme");
        seg(x, y, {L"follow Windows", L"dark", L"light"}, s.theme, [this](int i) {
            updateSetting([i](Settings& st) { st.theme = i; });
            applyTheme();
            relayout(true);
        });
        y += rh;
    }
    section(L"UPDATES");
    {
        UpdateState us = updater_.state();
        int x = row(L"Encode All");
        x = text(x, y, L"v" EA_VERSION_W, S_Mono) + S(16);
        bool checking = us.checking || updateBusy_;
        x = button(x, y, L"check now", [this] {
            if (updateBusy_) return;  // never join a running check on the UI thread
            if (updateThread_.joinable()) updateThread_.join();
            updateBusy_ = true;
            updateThread_ = std::thread([this] {
                updater_.checkAndStage(stop_);
                updateBusy_ = false;
                PostMessageW(hwnd_, WM_APP_UPDATE, 0, 0);
            });
            relayout();
        }, checking ? S_Disabled : 0);
        text(x + S(4), y, checking ? L"checking..." : us.error.empty() ? us.status : us.error, us.error.empty() ? S_Mid : S_Bold, maxR - x);
        y += rh;
        x = row(L"Automatic updates");
        toggle(x, y, L"update Encode All (applies on the next start)", s.autoUpdateApp, [upd] { upd([](Settings& st) { st.autoUpdateApp = !st.autoUpdateApp; }); });
        y += rh;
        toggle(row(L""), y, L"update yt-dlp, FFmpeg and Deno (never while they are working)", s.autoUpdateDeps, [upd] { upd([](Settings& st) { st.autoUpdateDeps = !st.autoUpdateDeps; }); });
        y += rh;
        toggle(row(L""), y, L"try the yt-dlp nightly build after an extraction failure", s.nightlyFallback, [upd] { upd([](Settings& st) { st.nightlyFallback = !st.nightlyFallback; }); });
        y += rh;
    }
    section(L"DATA");
    {
        int x = row(L"Data folder");
        std::wstring dd = dataDir() + (isPortable() ? L"  (portable)" : L"");
        int w = std::min<int>(tw(dd, S_Mono), maxR - x - S(80));
        add(K_Text, RECT{x, y, x + w, y + rh}, dd, S_Mono | S_Mid);
        button(x + w + S(12), y, L"open", [this] { openFolder(dataDir()); });
        y += rh;
        x = row(L"Licences");
        text(x, y, L"yt-dlp: Unlicense.  FFmpeg: GPLv3.  Deno: MIT.  Encode All: MIT.  Details in THIRD_PARTY.md.", S_Mid, maxR - x);
        y += rh + S(8);
    }
    endClip();
    int contentH = y - y0;
    int maxOff = std::max<int>(0, contentH - (view.bottom - view.top));
    settingsScroll_ = std::clamp(settingsScroll_, 0, maxOff);
    scrollbar(view, settingsScroll_, contentH);
    // The region goes first in hit order for wheel only (items above take clicks).
    Item r;
    r.kind = K_Region;
    r.r = view;
    r.wheel = [this, maxOff](int n) { scrollBy(settingsScroll_, n * rowH() * 3, maxOff); };
    items_.insert(items_.begin(), r);
}

}  // namespace ea::ui
