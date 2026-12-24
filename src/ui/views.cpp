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
#include "../app/shellmenu.h"
#include "../core/util.h"
#include "../version.h"

namespace ea::ui {

namespace {

double downloadBytes(const Selection& s, const DlGroup& g) {
    double duration = g.info.duration, start = 0, end = duration;
    if (duration <= 0) return s.outputBytes;
    const DlItem& it = g.items[0];
    if (!it.from.empty() && !parseTime(it.from, start)) return 0;
    if (!it.to.empty() && !parseTime(it.to, end)) return 0;
    if (it.cuts.active()) return s.outputBytes * std::clamp(it.cuts.kept(duration) / duration, 0., 1.);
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
    const auto& it = g.items;
    for (size_t i = 0; i < it.size(); i++) {
        if (!it[i].checked) continue;
        size_t j = i;
        while (j + 1 < it.size() && it[j + 1].checked && it[j + 1].e.index == it[j].e.index + 1) j++;
        r += (r.empty() ? L"" : L",") + std::to_wstring(it[i].e.index) + (j > i ? L"-" + std::to_wstring(it[j].e.index) : L"");
        i = j;
    }
    return r;
}

// The range box's text back to checks; false (nothing changed) while it does not parse.
bool applyRanges(DlGroup& g, const std::wstring& text) {
    int maxIndex = 0;
    for (auto& it : g.items) maxIndex = std::max(maxIndex, it.e.index);
    std::vector<int> idx;
    if (!g.playlist || !parseRanges(text, maxIndex, idx)) return false;
    std::vector<char> want(maxIndex + 1, 0);
    for (int i : idx) want[i] = 1;
    for (auto& it : g.items) it.checked = want[it.e.index] != 0;
    return true;
}

std::wstring MainWindow::sourceLayouts(int tab) {
    std::vector<std::wstring> found;
    auto put = [&](const std::wstring& l) {
        if (std::find(found.begin(), found.end(), l) == found.end()) found.push_back(l);
    };
    const RowId& sel = sel_[tab];
    // The selected item first; when it says nothing (none selected, a task, still reading), every pending item.
    for (int pass = 0; pass < 2 && found.empty(); pass++) {
        auto wanted = [&](uint64_t key) { return pass == 1 || (!sel.task && sel.key == key); };
        if (tab == 0) {
            for (auto& g : groups_) {
                if (!wanted(g.key) || !g.ready() || g.playlist) continue;
                const Selection& sl = picked(g);
                if (sl.ok && sl.a.channels > 0) put(channelsLabel(sl.a.channels));
            }
        } else {
            for (auto& f : files(tab)) {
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

const Selection& MainWindow::picked(const DlGroup& g) {
    auto [it, inserted] = picks_.try_emplace(g.key);
    if (inserted) it->second = selectFormats(g.info, dlPrefs(view_));
    return it->second;
}

int MainWindow::saveToField(int x, int y, int maxW, std::wstring Settings::*dir) {
    const std::wstring now = view_.*dir;
    return choice(x, y, L"", now.empty() ? L"next to the source" : now, [this, dir, now] {
        int r = popup({L"next to the source", L"choose folder..."}, now.empty() ? 0 : 1);
        std::wstring d = r == 1 ? pickFolder(now) : L"";
        if (r == 0 || !d.empty()) updateSetting([&](Settings& st) { st.*dir = d; });
        relayout();
    }, nullptr, maxW, S_Path);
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
    if (dropOver_) {  // something is held over the window: say where it lands
        RECT z = overlay_ == Overlay::None ? listView_ : area;
        const bool files = dropOver_ == 1;
        add(K_Fill, z, L"", S_Invert);
        add(K_Frame, z, L"", S_Selected);
        emptyState(z, files ? I_Plus : I_Link, files ? (tab_ == 2 ? L"Drop to add to Remux" : L"Drop to add to Convert") : L"Drop to add to Download",
                   files ? L"Files, or a folder for the media in it" : L"");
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
    int x = text(a.left, y, L"ENCODE ALL", active_ ? S_Big : S_Big | S_Mid);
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
                flash(L"Tasks are in progress: the update applies by itself once they end.", 5000);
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
    DlGroup* g = key == rangeKey_ ? group(key) : nullptr;
    if (g) SetWindowTextW(edits_[E_RANGE], rangesText(*g).c_str());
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
            if (g.playlist && g.ready()) {
                r.type = ListRow::Head;
                r.sub = r.id.sub = -1;
                rows.push_back(r);
                r.type = ListRow::Pending;
                for (int e = 0; e < (int)g.items.size(); e++) {
                    r.entry = e;
                    r.sub = r.id.sub = g.items[e].e.index;
                    rows.push_back(r);
                }
            } else {
                rows.push_back(r);
            }
        }
    } else {
        auto& list = files(tab);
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
    // Plans and format choices last until the options they were made with change.
    std::string options = tab_ == 0   ? std::to_string((int)view_.dlOut) + ":" + std::to_string(view_.dlCrf) + ":" + std::to_string(view_.dlHevc) + ":" + std::to_string(view_.dlChannels)
                          : tab_ == 1 ? json::dump(view_.convert.toJson()) + ":" + std::to_string((int)view_.convertEncoder())
                                      : json::dump(view_.remuxSpec({}).toJson());
    if (options != plansFor_[tab_]) {
        plansFor_[tab_] = std::move(options);
        plans_[tab_].clear();
        if (tab_ == 0) picks_.clear();
    }
    // The bar: links on Download, files on Convert and Remux.
    int bh = rh + S(18);
    RECT bar{a.left, y, a.right, y + bh};
    int ic = S(42);  // the leading icon's column
    if (tab_ == 0) {
        int pw = tw(L"add links") + S(36);
        Item& pa = add(K_Cell, RECT{bar.right - pw, bar.top + 1, bar.right - 1, bar.bottom - 1}, L"add links", linkTyped_ ? S_Click | S_Bold : S_Disabled);
        pa.tip = L"add the links in the field (Enter)";
        pa.click = [this] { analyzeUrls(); };
        add(K_Line, RECT{bar.right - pw - 1, bar.top + S(10), bar.right - pw, bar.bottom - S(10)});
        Item& li = add(K_Icon, RECT{bar.left, bar.top, bar.left + ic, bar.bottom}, L"", S_Mid);
        li.value = I_Link;
        int eh = fonts_.textH + S(4);
        int ey = bar.top + (bh - fonts_.textH) / 2;  // the box draws its line at the top: level with "add links"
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
    add(K_Frame, bar, L"", tab_ == 0 && GetFocus() == edits_[E_URLS] ? S_Selected : 0);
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
    int ready = 0, run = 0, wait = 0, paused = 0, failed = 0, done = 0, reading = 0, taskFailed = 0, cannot = 0;
    double est = 0;
    int estimated = 0, unknown = 0;
    bool approximate = false, capped = false;
    RowId previewRow;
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
                const Selection& sl = picked(g);
                if (sl.ok) est += downloadBytes(sl, g);
            } else if (g.items[r.entry].checked) {
                ready++;
            }
        } else if (r.type == ListRow::Pending) {
            const FileRow& f = files(tab_)[r.idx];
            if (f.busy) reading++;
            else if (tab_ == 1 && f.info.ok) {
                const Plan& p = plan(1, f);
                if (p.ok) {
                    ++ready;
                    if (p.estBytes > 0) {
                        est += p.estBytes;
                        ++estimated;
                        approximate |= p.estVariable;
                        capped |= p.estCapped;
                    } else ++unknown;
                    if (p.preview.sourceIndex >= 0 && (previewRow.empty() || r.id == sel_[1])) previewRow = r.id;
                } else ++cannot;
            } else if (fileReady(tab_, f)) ready++;
            else if (!f.error.empty()) failed++;
        }
    }
    int x = sectionTitle(a.left, y, tab_ == 0 ? L"LINKS" : L"FILES") + S(16);
    if (tab_ == 0) {
        x = toggle(x, y, L"auto-clear playlists", view_.autoClear, [this] {
            updateSetting([](Settings& st) { st.autoClear = !st.autoClear; });
            clearFinishedPlaylists();
            relayout();
        });
        items_.back().tip = view_.autoClear ? L"on: a playlist leaves the list once it is downloaded, with the entries left unchecked (files and History stay)"
                                            : L"off: finished videos and unchecked entries stay in the list";
    }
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
    part(cannot, L"cannot convert");
    part(failed, L"failed");
    part(done, L"finished");
    std::wstring go = tab_ == 0 ? L"download all" : tab_ == 1 ? L"convert all" : L"remux all";
    if (ready) go += L"  " + std::to_wstring(ready);
    int rx = iconButtonText(a.right, y, go, tab_ == 0 ? I_Download : I_Go, [this] { startAll(tab_); }, S_Bold | (ready ? S_Invert : S_Disabled));
    items_.back().tip = tab_ == 0 ? L"download every link that is ready (Ctrl+Enter)" : L"start every file that is ready (Ctrl+Enter)";
    rx -= S(10);
    struct Action {
        std::wstring label, tip;
        std::function<void()> fn;
    };
    std::vector<Action> actions;
    auto rb = [&](const std::wstring& l, const std::wstring& tip, std::function<void()> fn) { actions.push_back({l, tip, std::move(fn)}); };
    TaskKind kind = (TaskKind)tab_;
    if (taskFailed) rb(L"retry failed", L"start every failed task here again", [this] { retryFailed(tab_); });
    if (paused) rb(L"resume all", L"resume every paused task here", [this, kind] { queue_.resumeAll(kind); });
    else if (run || wait) rb(L"pause all", L"pause every running and waiting task here", [this, kind] { queue_.pauseAll(kind); });
    if (done) rb(L"clear finished", L"remove finished and canceled tasks from the list (the files stay)", [this, kind] { queue_.clearFinished(kind); });
    if (!rows.empty()) rb(L"clear all", L"remove everything from this list (asks first; files stay)", [this] { clearList(tab_); });
    int need = std::min<int>(tw(sum, S_Mid), S(260)) + S(12);
    for (auto& b : actions) need += tw(b.label) + S(30);
    if (actions.size() > 1 && need > rx - x) {  // a narrow window folds them into one list, so the summary keeps its place
        std::vector<std::wstring> labels;
        for (auto& b : actions) labels.push_back(b.label);
        rx = iconButtonText(rx, y, L"list", I_Chevron, [this, labels, actions] {
            int r = popup(labels, -1);
            if (r >= 0) actions[r].fn();
        }) - S(10);
        items_.back().tip = L"pause, resume, retry or clear what is in the list";
    } else {
        for (auto& b : actions) {
            rx -= tw(b.label) + S(20);
            button(rx, y, b.label, b.fn);
            items_.back().tip = b.tip;
            rx -= S(10);
        }
    }
    text(x, y, sum, S_Mid, rx - x - S(12));
    y += rh + S(6);

    RECT list{a.left, y, a.right, a.bottom};
    if (tab_ == 1) {
        list.bottom -= rh + S(6);
        hline(a.left, a.right, list.bottom);
        int fy = list.bottom + S(3);
        int lx = text(a.left, fy, L"ESTIMATED OUTPUT", S_Bold) + S(14);
        int right = a.right;
        int hx = bar.right - S(12) - tw(L"preview", S_Bold) - S(20);  // inside the bar's frame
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
        if (tab_ == 0) emptyState(list, I_Link, L"Paste or drop links", L"Ctrl+V pastes, Enter adds them, Ctrl+Enter downloads everything ready.");
        else emptyState(list, I_Plus, L"Drop files or folders here", L"or click the bar above (Ctrl+O). Ctrl+Enter starts everything ready.");
        return;
    }
    // The playlist that holds the range box: the chosen one if it is still here, else the first.
    if (tab_ == 0) {
        bool found = false;
        uint64_t first = 0;
        for (auto& g : groups_)
            if (g.playlist && g.ready()) {
                found = found || g.key == rangeKey_;
                if (!first) first = g.key;
            }
        if (!found && first) {
            rangeKey_ = first;
            syncRange(first);
        }
    }
    int rowRight = a.right - S(12);  // room for the scroll thumb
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
    region(list, [this, total, viewH](int n) { scrollBy(listScroll_[tab_], n, total - viewH); });
    scrollbar(RECT{list.left, list.top + 1, list.right, list.bottom}, scroll, total, [this](int to) {
        listScroll_[tab_] = to;
        relayout();
    });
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
        const std::vector<std::wstring> codecs = {L"H.264", L"H.265"}, levels = {L"extreme", L"high", L"normal"};
        if (x + segW(codecs) + tw(L"QUALITY", S_Mid) + S(10) + segW(levels) - S(16) > a.right) {  // narrow window
            y += rh;
            x = a.left + labelW();
        }
        x = seg(x, y, codecs, s.dlHevc ? 1 : 0, [this](int i) {
            updateSetting([i](Settings& st) { st.dlHevc = i == 1; });
            relayout();
        });
        x = text(x, y, L"QUALITY", S_Mid) + S(10);
        int qi = s.dlCrf <= 12 ? 0 : s.dlCrf <= 14 ? 1 : 2;
        x = seg(x, y, levels, qi, [this](int i) {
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
    }, nullptr, pathMax, S_Path);
    const bool encodes = s.dlOut == DlOut::MP4 || s.dlOut == DlOut::MOV;
    int togglesW = 0;
    for (auto* l : {L"metadata", L"chapters", L"thumbnail", L"subtitles", L"CPU only"})
        if (encodes || l != std::wstring(L"CPU only")) togglesW += checkBox() + S(7) + tw(l) + S(16);
    if (x + togglesW > a.right) {
        y += rh;
        x = a.left + labelW();
    }
    x = toggle(x, y, L"metadata", s.metadata, [this] { updateSetting([](Settings& st) { st.metadata = !st.metadata; }); relayout(); });
    x = toggle(x, y, L"chapters", s.chapters, [this] { updateSetting([](Settings& st) { st.chapters = !st.chapters; }); relayout(); });
    x = toggle(x, y, L"thumbnail", s.thumbnail, [this] { updateSetting([](Settings& st) { st.thumbnail = !st.thumbnail; }); relayout(); });
    x = toggle(x, y, L"subtitles", s.subs, [this] { updateSetting([](Settings& st) { st.subs = !st.subs; }); relayout(); });
    if (encodes) cpuToggle(x, y, a.right, &Settings::dlCpu, s.dlHevc ? VCodec::H265 : VCodec::H264, RateMode::Quality);
    y += rh;
}

int MainWindow::cpuToggle(int x, int y, int right, bool Settings::*cpu, VCodec codec, RateMode rate) {
    const bool on = view_.*cpu;
    if (!isDnxhr(codec)) {
        x = toggle(x, y, L"CPU only", on, [this, cpu] {
            updateSetting([cpu](Settings& st) { st.*cpu = !(st.*cpu); });
            relayout();
        });
        items_.back().tip = on ? L"on, for this section only: x264 / x265 on the processor, much slower, with smaller files"
                               : L"off: the graphics card encodes, many times faster (this section only)";
    }
    EncoderCaps caps;
    {
        std::lock_guard<std::mutex> lk(capsMu_);
        caps = caps_;
    }
    std::string enc = pickEncoder(codec, on ? Accel::Software : view_.gpu, rate, caps);
    std::wstring ev = encoderLabel(enc) + (!caps.probed && capsRunning_ ? L" (looking for graphics encoders...)" : isHwEncoder(enc) ? L" (graphics card)" : L" (processor)");
    int capW = tw(L"ENCODER", S_Mid) + S(10), ex = right - tw(ev);
    if (ex - capW > x) {
        text(ex - capW, y, L"ENCODER", S_Mid);
        Item& ei = add(K_Text, RECT{ex, y, right, y + rowH()}, ev, S_Click);
        ei.tip = L"choose the graphics encoder in Settings";
        ei.click = [this] {
            settingsScroll_ = 0;
            setOverlay(Overlay::Settings);
        };
    }
    return x;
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
    PresetRow row;
    row.builtin = {L"lossless", L"max quality", L"balanced", L"compact"};
    row.builtinOn = s.convertPreset == Preset::Custom ? -1 : (int)s.convertPreset;
    std::string now = json::dump(cs.toJson());
    for (auto& p : presets_) {
        row.names.push_back(p.name);
        row.same.push_back(json::dump(p.spec.toJson()) == now);
    }
    row.last = s.convertPresetName;
    row.startup = s.convertDefault;
    row.useBuiltin = [this](int i) {
        updateSetting([i](Settings& st) {
            applyPreset(st.convert, (Preset)i);
            st.convertPreset = (Preset)i;
            st.convertPresetName.clear();
        });
    };
    row.use = [this](const std::wstring& name) {
        for (auto& p : presets_)
            if (p.name == name) updateSetting([&](Settings& st) {
                st.convert = p.spec;
                st.convertPreset = Preset::Custom;
                st.convertPresetName = name;
            });
    };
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
    presetRow(y, a, std::move(row));
    // TARGET: everything about the output in one row, the same dropdown control throughout; it wraps
    // to the control column on narrow windows. The encoder is automatic (Settings can pin one).
    bool audioTarget = cs.audio != AudioTarget::None;
    bool encodesVideo = !audioTarget && cs.vcodec != VCodec::Copy;
    int ti = targetIndex(cs);
    int left = a.left + labelW();
    int x = fieldLabel(a.left, y, L"TARGET");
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
        x = fieldLabel(a.left, y, L"PICTURE", encodesVideo ? S_Mid : S_Disabled);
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
    x = saveToField(x, y, (a.right - x) / 3, &Settings::convertDir);
    if (!audioTarget) {
        x = toggle(x, y, L"subtitles", cs.keepSubs, [change] { change([](ConvertSpec& c) { c.keepSubs = !c.keepSubs; }); });
    }
    if (encodesVideo) cpuToggle(x, y, a.right, &Settings::convertCpu, cs.vcodec, cs.rate);
    y += rh;
}

void MainWindow::buildRemuxOptions(int& y, const RECT& a) {
    const Settings& s = view_;
    int rh = rowH();
    // PRESET: saved Remux options (container, audio, channels), with the same buttons as on Convert.
    PresetRow row;
    std::string now = json::dump(s.remuxSpec({}).toJson());
    for (auto& kv : s.remuxPresets.o) {
        row.names.push_back(widen(kv.first));
        row.same.push_back(json::dump(kv.second) == now);
    }
    row.last = s.remuxPresetName;
    row.startup = s.remuxDefault;
    row.use = [this](const std::wstring& name) {
        updateSetting([&](Settings& st) {
            st.applyRemux(RemuxSpec::fromJson(st.remuxPresets[narrow(name)]));
            st.remuxPresetName = name;
        });
        clearTrackChoices();  // the defaults follow the container and audio mode
    };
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
    presetRow(y, a, std::move(row));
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
        clearTrackChoices();  // the defaults depend on the container
        relayout();
    });
    const std::vector<std::wstring> audioModes = {L"Original", L"Linear PCM", L"AAC"};
    if (x + tw(L"AUDIO", S_Mid) + S(10) + segW(audioModes) - S(16) > a.right) {  // narrow window
        y += rh;
        x = a.left + labelW();
    }
    x = text(x, y, L"AUDIO", S_Mid) + S(10);
    x = seg(x, y, audioModes, (int)s.remuxAudio, [this](int i) {
        bool toMov = i == (int)RemuxAudio::PCM && settingsCopy().remuxContainer == Container::MP4;
        updateSetting([i, toMov](Settings& st) {
            st.remuxAudio = (RemuxAudio)i;
            if (toMov) st.remuxContainer = Container::MOV;  // PCM in MP4 plays wrongly in most players
        });
        if (toMov) {
            flash(L"Linear PCM goes in MOV: MP4 players do not play PCM reliably.");
            clearTrackChoices();
        }
        plans_[2].clear();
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
    saveToField(x, y, (a.right - x) / 2, &Settings::remuxDir);
    y += rh;
}

// ---------- list rows ----------

// "CUT to 01:23, lossless" on a row.
static std::wstring cutLabel(const CutList& c, double length, bool lossless) {
    return L"  \u00b7  CUT to " + fmtDuration(c.kept(length)) + (lossless ? L", lossless" : L", exact");
}

// An EXACT cut encodes the video that the output would have copied: the row says so.
std::wstring MainWindow::cutBrief(const std::wstring& brief, const CutList& c, const Settings& s) {
    const size_t at = brief.find(s.dlOut == DlOut::MP4 ? L"\u2192 MP4 " : L"\u2192 MOV ");
    if (!c.active() || cutLossless(s, c) || dlOutIsAudio(s.dlOut) || at == std::wstring::npos) return brief;
    const std::wstring to = brief.substr(at + 6);
    if (startsWith(to, L"H.26")) return brief;
    return brief.substr(0, at + 6) + (s.dlHevc ? L"H.265" : L"H.264") + (to == L"copy" ? L"" : L" + " + to);
}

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
        Item& bg = add(K_Text, RECT{left, y, right, y + h - 1}, L"", S_Row | S_Click | (selected ? S_Selected : 0));
        bg.data = g.url;
        bg.click = [this, id] {
            select(0, sel_[0] == id ? RowId{} : id);
            relayout();
        };
        bg.dbl = act(&MainWindow::startRow);
        int nSel = g.checkedCount();
        int iy = y + (h - is) / 2;
        int ix = right - S(4);
        ix = rowIcon(ix, iy, is, I_Close, L"remove the playlist (started entries stay)", act(&MainWindow::removeRow)) - gap;
        ix = rowIcon(ix, iy, is, I_Folder, L"open the download folder", [this] { openFolder(settingsCopy().dlDir); }) - gap;
        ix = rowIcon(ix, iy, is, I_Open, L"open the playlist page", [this, u = g.url] { openUrl(u); }) - gap;
        ix = rowIcon(ix, iy, is, I_Download, nSel ? L"download the checked entries" : L"", nSel ? std::function<void()>(act(&MainWindow::startRow)) : nullptr);
        int ty = y + (h - rh) / 2;
        int x = text(left + S(8), ty, L"PLAYLIST", S_Bold) + S(14);
        uint64_t key = g.key;
        auto checkAll = [this, key](bool on) {
            if (DlGroup* gg = group(key))
                for (auto& it : gg->items) it.checked = on;
            syncRange(key);
            relayout();
        };
        x = button(x, ty, L"all", [checkAll] { checkAll(true); });
        x = button(x, ty, L"none", [checkAll] { checkAll(false); });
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
                syncRange(key);
                relayout(true);
            };
        }
        x += cw + S(14);
        if (g.loading) {
            x = button(x, ty, L"stop reading", [this, key] {
                if (DlGroup* gg = group(key)) *gg->cancel = true;
            });
            items_.back().tip = L"keep the entries read so far and stop reading the playlist";
            x += S(4);
        }
        std::wstring state = g.loading ? L"  \u00b7  reading\u2026" : g.note.empty() ? L"" : L"  \u00b7  " + g.note;
        text(x, ty, std::to_wstring(nSel) + L"/" + std::to_wstring(g.items.size()) + L"  " + g.title + state, S_Mid, ix - x - S(10));
        hline(left, right, y + h - 1);
        return h;
    }

    // A row: background (selects it), a thumbnail or extension tag, two lines, status and actions.
    std::wstring title, sub, status, chip, openTip, folderTip, closeTip = L"remove";
    unsigned titleSt = S_Bold, subSt = S_Mid | S_Mono, statusSt = S_Mid | S_Mono;
    std::string thumb;
    double prog = -2;  // -2: no bar
    bool quiet = false;  // the bar of a task that does not move
    std::wstring link;   // what the row's menu copies: its link or path
    int primaryIcon = -1;
    std::wstring primaryTip;
    std::function<void()> primary, open, folder;
    bool checkbox = false, checked = false;
    std::function<void()> onCheck;
    std::function<void()> cutFn;  // the cut editor for this file or link
    std::wstring cutTip;
    auto cutText = [&](const DlItem& it, double duration) {  // the cut or the segment of a link, or its preview on the way
        const auto p = previews_.empty() ? previews_.end() : previews_.find(groups_[r.idx].itemUrl(it));
        if (p != previews_.end() && p->second.state == CutPreview::Loading)
            return L"  \u00b7  getting the video for the cut editor" + (p->second.percent >= 0 ? L" " + std::to_wstring(p->second.percent) + L"%" : L"\u2026");
        if (it.cuts.active())
            return cutLabel(it.cuts, it.cutLength > 0 ? it.cutLength : duration, cutLossless(view_, it.cuts));
        if (it.from.empty() && it.to.empty()) return std::wstring();
        return L"  \u00b7  segment " + (it.from.empty() ? L"0" : it.from) + L" - " + (it.to.empty() ? L"end" : it.to);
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
                sub = t.stage.empty() || t.stage == L"starting" ? L"starts when a slot is free; paused tasks keep theirs (Settings: parallel tasks)" : t.stage;
                if (t.progress >= 0) prog = t.progress;
                quiet = true;
                primaryIcon = I_Pause;
                primaryTip = L"hold it (Space)";
                primary = [this, tid] { queue_.pause(tid); };
                break;
            case TaskState::Paused:
                status = L"paused" + (pct.empty() ? L"" : L" " + pct);
                sub = t.stage.empty() ? L"paused" : t.stage;
                if (t.progress >= 0) prog = t.progress;
                quiet = true;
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
        closeTip = active ? L"cancel" : t.state == TaskState::Done || tab_ != 0 ? L"remove from the list (files stay)" : L"remove from the list and delete the unfinished download";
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
        link = tab_ == 0 ? src : doneOut ? out : src;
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
            primary = [this, key = g.key, url] {
                removeGroup(key);
                addLink(url);
                relayout(true);
            };
        } else if (!g.playlist) {
            title = g.title;
            thumb = g.info.thumb;
            const Selection& sl = picked(g);
            sub = fmtDuration(g.info.duration) + L"  \u00b7  " + (sl.ok ? cutBrief(sl.brief, g.items[0].cuts, view_) : L"! " + sl.error) + cutText(g.items[0], g.info.duration);
            double bytes = downloadBytes(sl, g);
            status = sl.ok && bytes > 0 ? L"~" + fmtBytes(bytes) : L"size unknown";
            primaryIcon = I_Download;
            primaryTip = L"download (Space)";
            primary = act(&MainWindow::startRow);
        } else {
            const DlItem& it = g.items[r.entry];
            const YtEntry& e = it.e;
            url = widen(e.url);
            title = widen(e.title);
            thumb = e.thumb;
            checkbox = true;
            checked = it.checked;
            onCheck = [this, id] {
                DlGroup* gg = group(id.key);
                if (DlItem* i = gg ? gg->item(id.sub) : nullptr) i->checked = !i->checked;
                syncRange(id.key);
                relayout();
            };
            if (!checked) titleSt = 0;
            sub = std::to_wstring(e.index) + L".  " + fmtDuration(e.duration) + cutText(it, e.duration);
            status = checked ? L"ready" : L"skipped";
            primaryIcon = I_Download;
            primaryTip = L"download this entry now";
            primary = act(&MainWindow::startRow);
        }
        if (cuttable(r)) {
            const DlItem& it = g.items[std::max(r.entry, 0)];
            auto p = previews_.find(g.itemUrl(it));
            cutTip = p != previews_.end() && p->second.state == CutPreview::Loading ? L"stop getting the video for the cut editor"
                     : it.cuts.active() ? L"edit the cut (Ctrl+K)" : L"cut it before downloading (Ctrl+K)";
            cutFn = [this, id] { cutRow(id); };
        }
        link = url;
        openTip = L"open the link";
        open = [this, url] { openUrl(url); };
        folderTip = L"open the download folder";
        folder = [this] { openFolder(settingsCopy().dlDir); };
    } else {
        const FileRow& f = files(tab_)[r.idx];
        title = fileName(f.path);
        chip = extTag(f.path);
        bool ready = fileReady(tab_, f);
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
                sub += cutLabel(f.cuts, f.info.duration, f.cuts.lossless);
            status = ready ? L"ready" : tab_ == 1 ? L"cannot convert" : L"see tracks";
            if (!ready && tab_ == 1) {
                const Plan& pl = plan(1, f);
                if (!pl.ok && !pl.error.empty()) {
                    sub = L"! " + pl.error;  // the details name the streams
                    subSt = 0;
                }
            }
        }
        if (ready) {
            primaryIcon = I_Go;
            primaryTip = tab_ == 1 ? L"convert this file (Space)" : L"remux this file (Space)";
            primary = act(&MainWindow::startRow);
        }
        if (cuttable(r)) {
            cutTip = f.cuts.active() ? L"edit the cut (Ctrl+K)" : L"cut this file (Ctrl+K)";
            cutFn = [this, id] { cutRow(id); };
        }
        std::wstring p = link = f.path;
        openTip = L"play the file";
        open = [this, p] { openPath(p); };
        folderTip = L"show the file in its folder";
        folder = [this, p] { openFolder(p); };
    }

    int h = itemH();
    size_t bgIdx = items_.size();
    Item& bg = add(K_Text, RECT{left, y, right, y + h - 1}, L"", S_Row | S_Click | (selected ? S_Selected : 0));
    bg.data = link;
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
    if (r.type != ListRow::Task) bg.tip = primary ? L"click for details, right-click for actions; double-click or Enter starts it" : L"click for details, right-click for actions";
    else if (r.task->state == TaskState::Done) bg.tip = L"click for details; double-click or Enter plays the result";
    else if (r.task->state == TaskState::Failed || r.task->state == TaskState::Canceled) bg.tip = L"click for details; double-click or Enter retries";
    else bg.tip = L"click for details; Space pauses or resumes";
    int iy = y + (h - is) / 2;
    int ix = right - S(4);
    ix = rowIcon(ix, iy, is, I_Close, closeTip, act(&MainWindow::removeRow)) - gap;
    ix = rowIcon(ix, iy, is, I_Folder, folderTip, folder) - gap;
    ix = rowIcon(ix, iy, is, I_Open, openTip, open) - gap;
    if (cutFn) ix = rowIcon(ix, iy, is, I_Cut, cutTip, cutFn) - gap;
    else if (tab_ != 2) ix -= is + gap;  // the column stays even where there is nothing to cut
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
            const auto& path = r.type == ListRow::Task ? r.task->source : files(tab_)[r.idx].path;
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
        Item& b = add(K_Progress, RECT{tx, y + h - S(10), textRight, y + h - S(10) + std::max(2, S(3))}, L"", quiet ? S_Disabled : 0);
        b.value = prog;
    }
    if (selected) h += buildRowDetail(r, tx, right - S(8), y + h);
    items_[bgIdx].r.bottom = y + h - 1;
    hline(left, right, y + h - 1);
    return h;
}

void MainWindow::cutLine(int left, int right, int y, const RowId& id, const CutList& cuts, double length, bool lossless) {
    int x = button(left, y, cuts.active() ? L"edit cut" : L"cut", [this, id] { cutRow(id); }, S_Bold);
    items_.back().tip = L"open the cut editor: play it, set In and Out, then go on to the next one (Ctrl+K)";
    if (!cuts.active()) {
        text(x + S(6), y, L"play it, set In and Out or remove parts; Ctrl+K", S_Mid, right - x - S(6));
        return;
    }
    x = button(x, y, L"remove cut", [this, id] {
        setCuts(tab_, id, CutList(), 0);
        savePending();
        relayout();
    });
    text(x + S(6), y, describeCuts(cuts, length) + (lossless ? L"  \u00b7  LOSSLESS: on keyframes, nothing re-encoded by the cut" : L"  \u00b7  EXACT: on the frame, encoded with the options above"), S_Mid,
         right - x - S(6));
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
            add(K_Text, RECT{left, y, right, y + dh}, (t.kind == TaskKind::Download ? L"from  " : L"source  ") + t.source,
                S_Mid | S_Mono | (t.kind == TaskKind::Download ? 0u : (unsigned)S_Path));
            y += dh;
        }
        if (!t.output.empty()) {
            add(K_Text, RECT{left, y, right, y + dh}, L"to  " + t.output, S_Mid | S_Mono | S_Path);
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
        const DlItem& it = g.items[std::max(r.entry, 0)];
        const bool cut = it.cuts.active();
        cutLine(left, right, y, r.id, it.cuts, it.cutLength, cutLossless(view_, it.cuts));
        y += rh;
        if (!cut) {
            // Or a segment typed as times: only that part is downloaded (quicker for a long video). Empty boxes
            // download the whole thing.
            int cw = fonts_.charW * 11;
            int x = text(left, y, L"or download only from", S_Mid) + S(10);
            RECT ea{x, y + S(5), x + cw, y + rh - S(5)};
            if (inView(ea)) placeEdit(E_SEGA, ea);
            x += cw + S(14);
            x = text(x, y, L"to", S_Mid) + S(10);
            RECT eb{x, y + S(5), x + cw, y + rh - S(5)};
            if (inView(eb)) placeEdit(E_SEGB, eb);
            x += cw + S(14);
            text(x, y, L"m:ss or seconds; empty = the whole video", S_Mid, right - x);
            y += rh;
        }
        std::wstring url = g.playlist ? widen(g.items[r.entry].e.url) : g.url;
        add(K_Text, RECT{left, y, right, y + dh}, url, S_Mid | S_Mono);
        y += dh;
        if (!g.playlist && !g.info.uploader.empty()) {
            add(K_Text, RECT{left, y, right, y + dh}, L"by " + widen(g.info.uploader), S_Mid | S_Mono);
            y += dh;
        }
        return y + S(8) - y0;
    }
    const FileRow& f = files(tab_)[r.idx];
    add(K_Text, RECT{left, y, right, y + dh}, f.path, S_Mid | S_Mono | S_Path);
    y += dh + S(4);
    if (!f.info.ok) return y + S(4) - y0;
    const Settings& s = view_;
    RECT area{left, y, right, y};
    uint64_t key = f.key;
    if (tab_ == 1) {
        const Plan& p = plan(1, f);
        const bool cut = f.cuts.active();
        if (f.info.duration > 0) {  // the cut editor
            cutLine(left, right, y, r.id, f.cuts, f.info.duration, f.cuts.lossless);
            y += rh;
        }
        Advice adv = cut || !p.ok ? Advice() : adviseConvert(f.info, s.convert);  // a failed plan says why itself
        if (adv.mode != Advice::Convert && !adv.text.empty()) {
            int xx = text(left, y, adv.text, S_Bold, right - left - S(170));
            button(xx + S(14), y, L"send to remux", [this, key] {
                FileRow* ff = file(1, key);
                if (!ff) return;
                FileRow moved = std::move(*ff);
                removeFile(1, key);
                moved.cuts = CutList();  // remux keeps the whole file
                sel_[2] = RowId{0, key, 0};
                remux_.push_back(std::move(moved));
                setTab(2);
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
            clearTrackChoices();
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
            FileRow* ff = r2 >= 0 ? file(2, key) : nullptr;
            if (ff) {
                ff->remux.actions[sid] = allowed[r2];
                plans_[2].erase(key);
            }
            relayout();
        };
        y += rh;
    }
    y += S(6);
    buildPlan(area, plan(2, f), y);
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
        logLines_ = 0;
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
    rb(L"copy", [this, app] {
        std::wstring all;
        for (auto& l : app ? recentLog(2000) : queue_.taskLog(selTask_)) all += l + L"\r\n";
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
    const int viewH = list.bottom - list.top, total = (int)lines.size() * dh, maxOff = std::max<int>(0, total - viewH);
    // At its end the log follows what comes in; scrolled up, the lines being read stay where they are.
    if (logScroll_ > 0 && logLines_ && lines.size() > logLines_) logScroll_ += (int)(lines.size() - logLines_) * dh;
    logLines_ = lines.size();
    logScroll_ = std::clamp(logScroll_, 0, maxOff);
    region(panel, [this, maxOff](int n) {
        logScroll_ = std::clamp(logScroll_ + n, 0, maxOff);
        relayout();
    });
    if (lines.empty()) {
        emptyState(panel, I_Log, app ? L"Nothing logged yet" : L"No output yet", app ? L"Finished and failed tasks and tool updates are listed here." : L"The tool's output appears here while the task runs.");
        return;
    }
    beginClip(list);
    int tsW = tw(L"0000-00-00 00:00:00", S_Mono) + S(16);
    const int top = maxOff - logScroll_;  // pixels above the view
    int yy = list.top - top % dh;
    for (int i = top / dh; i < (int)lines.size() && yy < list.bottom; i++) {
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
    scrollbar(RECT{list.left, list.top, panel.right - S(4), list.bottom}, top, total, [this, maxOff](int to) {
        logScroll_ = maxOff - to;
        relayout();
    });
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
        historyFile_.assign(history_.size(), 0);
        historyScroll_ = 0;
        relayout(true);
    }, history_.empty() ? S_Disabled : 0);
    items_.back().tip = L"forget every entry (the files stay)";
    text(x, y, history_.empty() ? L"" : std::to_wstring(history_.size()) + (history_.size() == 1 ? L" download" : L" downloads") + L", newest first. Click one for its actions.", S_Mid, rx - x - S(12));
    y += rh + S(8);
    if (history_.empty()) {
        emptyState(RECT{a.left, y, a.right, a.bottom}, I_History, L"No downloads yet", L"Finished downloads are listed here with their files.");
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
    const int viewH = list.bottom - list.top, total = (int)history_.size() * rh, maxOff = std::max<int>(0, total - viewH);
    historyScroll_ = std::clamp(historyScroll_, 0, maxOff);
    region(list, [this, maxOff](int n) { scrollBy(historyScroll_, n, maxOff); });
    beginClip(list);
    int rowRight = a.right - S(12);
    y -= historyScroll_ % rh;
    for (int i = historyScroll_ / rh; i < (int)history_.size() && y < list.bottom; i++) {
        auto& h = history_[i];
        Item& it = add(K_Text, RECT{a.left, y, rowRight, y + rh}, L"", S_Row | S_Click);
        it.tip = h.url;
        it.dbl = [this, h] { openPath(h.path); };
        it.click = [this, h] {
            anchorValid_ = false;  // the list opens at the mouse, not under the whole row
            int action = popup({L"play", L"show in folder", L"-", L"copy file path", L"copy source link", L"-", L"download it again"}, -1);
            if (action == 0) openPath(h.path);
            else if (action == 1) openFolder(h.path);
            else if (action == 3) copyText(h.path), flash(L"path copied", 2000);
            else if (action == 4) copyText(h.url), flash(L"link copied", 2000);
            else if (action == 6) {
                setTab(0);
                SetWindowTextW(edits_[E_URLS], h.url.c_str());
                SetFocus(edits_[E_URLS]);
            }
        };
        if (!historyFile_[i]) historyFile_[i] = fileExists(h.path) ? 1 : 2;  // once per visit: the file may be on a slow drive
        bool there = historyFile_[i] == 1;
        add(K_Text, RECT{a.left + S(8), y, colTitle - S(8), y + rh}, h.when.substr(0, 16), S_Mono | S_Mid);
        add(K_Text, RECT{colTitle, y, colFile - S(16), y + rh}, h.title, there ? 0 : S_Mid);
        add(K_Text, RECT{colFile, y, rowRight - S(8), y + rh}, there ? h.path : L"moved or deleted:  " + h.path, S_Mid | S_Path);
        y += rh;
    }
    endClip();
    scrollbar(list, historyScroll_, total, [this](int to) {
        historyScroll_ = to;
        relayout();
    });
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
    int colL = a.left;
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
        if (!label.empty()) add(K_Text, RECT{colL, y, colC - S(16), y + rh}, label, S_Mid);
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
        });  // no wheel: this page scrolls, and a number under the mouse must not change on the way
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
        int x = row(L"Graphics encoder");
        std::string fastest = pickEncoder(VCodec::H264, Accel::Auto, RateMode::Quality, caps);
        std::wstring v = s.gpu == Accel::Auto ? L"automatic: fastest available (" + encoderLabel(fastest) + L")" : accelName(s.gpu);
        choice(x, y, L"", v, [this, caps, upd] {
            const Accel accel[] = {Accel::Auto, Accel::NVENC, Accel::QSV, Accel::AMF};
            const char* hw[] = {"", "h264_nvenc", "h264_qsv", "h264_amf"};
            std::vector<std::wstring> o = {L"automatic: fastest available", L"NVENC (NVIDIA)", L"Quick Sync (Intel)", L"AMF (AMD)"};
            for (int i = 1; i < 4; i++)
                if (caps.probed && !caps.has(hw[i]) && !caps.has(std::string(hw[i]).replace(0, 4, "hevc"))) o[i] += L"  (not found here)";
            int r = popup(o, (int)(std::find(accel, accel + 4, settingsCopy().gpu) - accel));
            if (r >= 0) upd([a2 = accel[r]](Settings& st) { st.gpu = a2; });
        });
        y += rh;
        note(L"Download and Convert each have their own CPU only switch; this is what they use while it is off.");
        x = row(L"Found on this PC");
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
    section(L"WINDOWS");
    {
        int x = row(L"Theme");
        seg(x, y, {L"follow Windows", L"dark", L"light"}, s.theme, [this](int i) {
            updateSetting([i](Settings& st) { st.theme = i; });
            applyTheme();
            relayout(true);
        });
        y += rh;
        x = row(L"Right-click menu");
        toggle(x, y, L"\"Convert with Encode All\" on media files in Explorer", s.explorerMenu, [this, upd, on = !s.explorerMenu] {
            upd([on](Settings& st) { st.explorerMenu = on; });
            spawn([on] { setExplorerMenu(on, exePath()); });
        });
        y += rh;
        note(L"Select one or more files, right-click (Windows 11: Show more options), and they open in Convert.");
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
        toggle(x, y, L"update Encode All (applies once nothing is running)", s.autoUpdateApp, [upd] { upd([](Settings& st) { st.autoUpdateApp = !st.autoUpdateApp; }); });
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
        add(K_Text, RECT{x, y, x + w, y + rh}, dd, S_Mono | S_Mid | S_Path);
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
    scrollbar(view, settingsScroll_, contentH, [this](int to) {
        settingsScroll_ = to;
        relayout();
    });
    // The region goes first in hit order for wheel only (items above take clicks).
    Item r;
    r.kind = K_Region;
    r.r = view;
    r.wheel = [this, maxOff](int n) { scrollBy(settingsScroll_, n, maxOff); };
    items_.insert(items_.begin(), r);
    if (hintIdx_ != SIZE_MAX) hintIdx_++;  // the header's hint line moved up by one
}

}  // namespace ea::ui
