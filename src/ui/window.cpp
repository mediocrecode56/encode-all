#include "window.h"

#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>
#include <set>
#include <utility>

#include "../app/runners.h"
#include "../app/shellmenu.h"
#include "../dl/analyze.h"
#include "../core/process.h"
#include "../core/util.h"
#include "../media/hwenc.h"
#include "../version.h"
#include "cutter.h"
#include "menu.h"

namespace ea::ui {

namespace {

const wchar_t* kClass = L"EncodeAllMain";

// OLE drop target: files go to Convert/Remux, links to Download. `over` hears what is held over the window
// (1 files, 2 a link, 0 nothing any more); the shell's helper keeps drawing the dragged picture.
class DropTarget : public IDropTarget {
public:
    DropTarget(HWND hwnd, std::function<void(std::vector<std::wstring>, std::wstring)> fn, std::function<void(int)> over)
        : hwnd_(hwnd), fn_(std::move(fn)), over_(std::move(over)) {
        if (FAILED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper_)))) helper_ = nullptr;
    }
    virtual ~DropTarget() {
        if (helper_) helper_->Release();
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** p) override {
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *p = this;
            AddRef();
            return S_OK;
        }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* d, DWORD, POINTL at, DWORD* eff) override {
        kind_ = accepts(d);
        *eff = kind_ ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        POINT p{at.x, at.y};
        if (helper_) helper_->DragEnter(hwnd_, d, &p, *eff);
        if (kind_) over_(kind_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL at, DWORD* eff) override {
        *eff = kind_ ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        POINT p{at.x, at.y};
        if (helper_) helper_->DragOver(&p, *eff);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        if (helper_) helper_->DragLeave();
        over_(0);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* d, DWORD, POINTL at, DWORD* eff) override {
        *eff = DROPEFFECT_NONE;
        POINT pt{at.x, at.y};
        if (helper_) helper_->Drop(d, &pt, kind_ ? DROPEFFECT_COPY : DROPEFFECT_NONE);
        over_(0);
        std::vector<std::wstring> files;
        std::wstring text;
        FORMATETC fe{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM sm{};
        if (SUCCEEDED(d->GetData(&fe, &sm))) {
            HDROP h = (HDROP)GlobalLock(sm.hGlobal);
            if (h) {
                UINT n = DragQueryFileW(h, 0xFFFFFFFF, nullptr, 0);
                for (UINT i = 0; i < n; i++) {
                    UINT len = DragQueryFileW(h, i, nullptr, 0);
                    std::wstring f(len, L'\0');
                    DragQueryFileW(h, i, f.data(), len + 1);
                    files.push_back(f);
                }
                GlobalUnlock(sm.hGlobal);
            }
            ReleaseStgMedium(&sm);
        } else {
            static CLIPFORMAT urlFmt = (CLIPFORMAT)RegisterClipboardFormatW(L"UniformResourceLocatorW");
            for (CLIPFORMAT cf : {urlFmt, (CLIPFORMAT)CF_UNICODETEXT}) {
                FORMATETC ft{cf, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
                if (SUCCEEDED(d->GetData(&ft, &sm))) {
                    const wchar_t* p = (const wchar_t*)GlobalLock(sm.hGlobal);
                    if (p) text = p;
                    GlobalUnlock(sm.hGlobal);
                    ReleaseStgMedium(&sm);
                    break;
                }
            }
        }
        if (!files.empty() || !text.empty()) {
            *eff = DROPEFFECT_COPY;
            fn_(files, text);
        }
        return S_OK;
    }

private:
    int accepts(IDataObject* d) {
        static CLIPFORMAT urlFmt = (CLIPFORMAT)RegisterClipboardFormatW(L"UniformResourceLocatorW");
        for (CLIPFORMAT cf : {(CLIPFORMAT)CF_HDROP, urlFmt, (CLIPFORMAT)CF_UNICODETEXT}) {
            FORMATETC fe{cf, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
            if (d->QueryGetData(&fe) == S_OK) return cf == CF_HDROP ? 1 : 2;
        }
        return 0;
    }
    HWND hwnd_;
    std::function<void(std::vector<std::wstring>, std::wstring)> fn_;
    std::function<void(int)> over_;
    IDropTargetHelper* helper_ = nullptr;
    ULONG ref_ = 1;
    int kind_ = 0;
};

WNDPROC gEditProc = nullptr;

std::vector<std::wstring> extractUrls(const std::wstring& text) {
    std::vector<std::wstring> out;
    std::set<std::wstring> seen;
    std::wstring cur;
    auto put = [&](const std::wstring& u) {
        if (seen.insert(u).second) out.push_back(u);
    };
    auto flush = [&] {
        std::wstring t = trim(cur);
        cur.clear();
        while (!t.empty() && (t.back() == L',' || t.back() == L';' || t.back() == L')' || t.back() == L'>')) t.pop_back();
        while (!t.empty() && (t.front() == L'<' || t.front() == L'(' || t.front() == L'"')) t.erase(0, 1);
        if (t.empty()) return;
        std::wstring l = lower(t);
        if (startsWith(l, L"http://") || startsWith(l, L"https://")) put(t);
        else if (l.find(L'.') != std::wstring::npos && l.find(L'\\') == std::wstring::npos && l.size() > 4) put(L"https://" + t);
    };
    for (wchar_t c : text) {
        if (c == L'\n' || c == L'\r' || c == L' ' || c == L'\t') flush();
        else cur += c;
    }
    flush();
    return out;
}

}  // namespace

// ---------- creation ----------

bool MainWindow::create(HINSTANCE inst, int show, const std::vector<std::wstring>& args) {
    inst_ = inst;
    settings_ = loadSettings();
    tab_ = settings_.tab;
    presets_ = loadPresets();
    // Startup presets (Convert and Remux): otherwise both start with the options last used.
    for (auto& p : presets_)
        if (!settings_.convertDefault.empty() && p.name == settings_.convertDefault) {
            settings_.convert = p.spec;
            settings_.convertPreset = Preset::Custom;
            settings_.convertPresetName = p.name;
        }
    const json::Value& remuxDef = settings_.remuxPresets[narrow(settings_.remuxDefault)];
    if (!settings_.remuxDefault.empty() && remuxDef.isObj()) {
        settings_.applyRemux(RemuxSpec::fromJson(remuxDef));
        settings_.remuxPresetName = settings_.remuxDefault;
    }
    WNDCLASSEXW wc{sizeof wc};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
    POINT pt{settings_.winX, settings_.winY};
    HMONITOR mon = MonitorFromPoint(pt.x == INT32_MIN ? POINT{0, 0} : pt, MONITOR_DEFAULTTOPRIMARY);
    UINT mdx = 96, mdy = 96;
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    if (HMODULE sh = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
        if (auto f = (GetDpiForMonitorFn)(void*)GetProcAddress(sh, "GetDpiForMonitor")) f(mon, 0, &mdx, &mdy);
    int w = settings_.winW > 0 ? settings_.winW : MulDiv(900, mdx, 96), h = settings_.winH > 0 ? settings_.winH : MulDiv(640, mdx, 96);
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    if (settings_.winX != INT32_MIN) {
        RECT r{settings_.winX, settings_.winY, settings_.winX + w, settings_.winY + h};
        HMONITOR m = MonitorFromRect(&r, MONITOR_DEFAULTTONULL);
        if (m) {
            x = settings_.winX;
            y = settings_.winY;
        }
    }
    theme_.set(settings_.theme == 0 ? systemPrefersDark() : settings_.theme == 1);
    hwnd_ = CreateWindowExW(0, kClass, L"Encode All", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, w, h, nullptr, nullptr, inst, this);
    if (!hwnd_) return false;
    ShowWindow(hwnd_, settings_.winMax ? SW_SHOWMAXIMIZED : show);
    UpdateWindow(hwnd_);
    openArgs(args);
    return true;
}

LRESULT CALLBACK MainWindow::proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    MainWindow* self = (MainWindow*)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (m == WM_NCCREATE) {
        self = (MainWindow*)((CREATESTRUCTW*)l)->lpCreateParams;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)self);
        self->hwnd_ = h;
    }
    if (self) return self->handle(m, w, l);
    return DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK editProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    HWND parent = GetParent(h);
    int id = GetDlgCtrlID(h);
    if (m == WM_KEYDOWN) {
        if (w == VK_RETURN) {
            SendMessageW(parent, WM_COMMAND, MAKEWPARAM(id, EN_ENTER), (LPARAM)h);
            return 0;
        }
        if (w == VK_ESCAPE) {
            SendMessageW(parent, WM_COMMAND, MAKEWPARAM(id, EN_ESCAPE), (LPARAM)h);
            return 0;
        }
        if (w == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            SendMessageW(h, EM_SETSEL, 0, -1);
            return 0;
        }
    }
    if (m == WM_CHAR && (w == VK_RETURN || w == VK_ESCAPE || w == 1 /* ctrl+a */)) return 0;
    // Normalize a multi-link paste for the single-line draft. Only Enter or Add submits it.
    if (m == WM_PASTE && id == 100 + E_URLS && SendMessageW(parent, WM_APP_PASTE, 0, 0)) return 0;
    if (m == WM_KILLFOCUS) SendMessageW(parent, WM_COMMAND, MAKEWPARAM(id, EN_LEFT), (LPARAM)h);
    if (m == WM_CONTEXTMENU) {  // the app's own menu instead of the native edit menu
        SendMessageW(parent, WM_APP_EDITMENU, (WPARAM)h, l);
        return 0;
    }
    return CallWindowProcW(gEditProc, h, m, w, l);
}

void MainWindow::onCreate() {
    dpi_ = GetDpiForWindow(hwnd_);
    fonts_.create(dpi_);
    measureDc_ = CreateCompatibleDC(nullptr);
    applyTheme();
    for (int i = 0; i < E_COUNT; i++) {
        edits_[i] = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, hwnd_, (HMENU)(INT_PTR)(100 + i), inst_, nullptr);
        SendMessageW(edits_[i], WM_SETFONT, (WPARAM)fonts_.normal, FALSE);
        SendMessageW(edits_[i], EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(4), S(4)));
        SendMessageW(edits_[i], EM_LIMITTEXT, i == E_URLS ? 1 << 16 : 512, 0);
        WNDPROC old = (WNDPROC)SetWindowLongPtrW(edits_[i], GWLP_WNDPROC, (LONG_PTR)editProc);
        if (!gEditProc) gEditProc = old;
    }
    SendMessageW(edits_[E_URLS], EM_SETCUEBANNER, TRUE, (LPARAM)L"Paste links, or type one and press Enter");
    RegisterDragDrop(hwnd_, new DropTarget(hwnd_, [this](std::vector<std::wstring> files, std::wstring text) {
        if (!files.empty()) addFiles(files, tab_ == 2 ? 2 : 1);
        else analyzeText(text);
    }, [this](int kind) {
        dropOver_ = kind;
        relayout();
    }));
    thumbs_.setSize(S(112), S(63));  // as buildRow draws them
    thumbs_.start([this] { PostMessageW(hwnd_, WM_APP_THUMB, 0, 0); });
    cleanTmp();
    // Tools, queue and runners.
    caps_ = EncoderCaps::fromJson(settings_.encoderCaps);
    if (!caps_.probed) settings_.encoderCapsFor.clear();  // nothing known yet: look (again)
    deps_.init(dataDir(), [this] { PostMessageW(hwnd_, WM_APP_DEPS, 0, 0); });
    queue_.setRunner(TaskKind::Download, runDownload);
    queue_.setRunner(TaskKind::Convert, runConvert);
    queue_.setRunner(TaskKind::Remux, runRemux);
    queue_.setDiscard(discardDownload);
    queue_.init(&deps_, [this] { return settingsCopy(); }, [this] { return capsCopy(); }, [this] { onQueueNotify(); });
    refreshTasks();
    deps_.startMaintenance(settings_.autoUpdateDeps, false);
    detectEncodersIfNeeded();
    logLine(L"Started Encode All " EA_VERSION_W L"; restoring pending items");
    restorePending();
    if (settings_.explorerMenu) spawn([] { setExplorerMenu(true, exePath()); });  // points it here if the app moved
    // Every start checks (one small request): an update found now is applied at once while nothing runs.
    if (settings_.autoUpdateApp) {
        updateBusy_ = true;
        updateThread_ = std::thread([this] {
            for (int i = 0; i < 40 && !stop_; i++) Sleep(100);  // let the window settle first; quits promptly on close
            if (!stop_) updater_.checkAndStage(stop_);
            updateBusy_ = false;
            PostMessageW(hwnd_, WM_APP_UPDATE, 0, 0);
        });
    }
    SetTimer(hwnd_, T_HEALTHY, 15000, nullptr);
    // Apply the frameless WM_NCCALCSIZE now that the window exists.
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    relayout(true);
}

// Items not started yet survive a normal restart (pending.json): links are read again, playlists keep
// their entries and checks, files are probed again and keep their track choices.
static void saveCuts(json::Value& v, const DlItem& it) {
    if (!it.cuts.active()) return;
    v.set("cuts", it.cuts.toJson());
    v.set("cutLength", it.cutLength);
}

void MainWindow::savePending() {
    json::Value rows = json::Value::array();
    for (const auto& g : groups_) {
        json::Value o = json::Value::object();
        o.set("url", g.url);
        o.set("order", (long long)g.order);
        o.set("title", g.title);
        if (g.playlist) {
            json::Value entries = json::Value::array();
            for (const auto& it : g.items) {
                json::Value v = json::Value::object();
                v.set("index", it.e.index);
                v.set("id", it.e.id);
                v.set("url", it.e.url);
                v.set("title", it.e.title);
                v.set("thumb", it.e.thumb);
                v.set("duration", it.e.duration);
                v.set("checked", it.checked);
                v.set("start", it.from);
                v.set("end", it.to);
                saveCuts(v, it);
                entries.push(std::move(v));
            }
            o.set("entries", std::move(entries));
            if (g.loading) o.set("partial", true);
            if (!g.note.empty()) o.set("note", g.note);
        } else if (!g.items.empty()) {
            o.set("start", g.items[0].from);
            o.set("end", g.items[0].to);
            saveCuts(o, g.items[0]);
        }
        rows.push(std::move(o));
    }
    for (int tab : {1, 2})
        for (const auto& f : files(tab)) {
            json::Value o = json::Value::object();
            o.set("tab", tab);
            o.set("path", f.path);
            o.set("order", (long long)f.order);
            o.set("remux", f.remux.toJson());
            if (f.cuts.active()) o.set("cuts", f.cuts.toJson());
            rows.push(std::move(o));
        }
    if (!writeFileAtomic(joinPath(dataDir(), L"pending.json"), json::dump(rows))) logLine(L"Could not save pending items");
}

void MainWindow::restorePending() {
    json::Value rows;
    std::string raw;
    if (!readFile(joinPath(dataDir(), L"pending.json"), raw) || !json::parse(raw, rows)) return;
    for (auto& o : rows.a) {
        int tab = (int)o["tab"].integer();
        int64_t order = o["order"].integer();
        if (tab == 1 || tab == 2) {
            std::wstring path = o["path"].wstr();
            if (path.empty()) continue;
            FileRow& f = addFile(tab, path);
            f.order = order;
            f.remux = RemuxSpec::fromJson(o["remux"]);
            if (tab == 1) f.cuts = CutList::fromJson(o["cuts"]);
        } else if (o["entries"].isArr()) {
            if (o["entries"].a.empty()) continue;
            DlGroup g;
            g.key = nextKey_++;
            g.order = order;
            g.playlist = true;
            g.busy = false;
            g.url = o["url"].wstr();
            g.title = o["title"].wstr();
            g.note = o["partial"].boolean() ? L"Reading stopped when the app closed; add the link again for the rest." : o["note"].wstr();
            for (auto& v : o["entries"].a)
                g.items.push_back({{(int)v["index"].integer(), v["id"].str(), v["url"].str(), v["title"].str(), v["thumb"].str(), v["duration"].num()},
                                   v["checked"].boolean(), v["start"].wstr(), v["end"].wstr(), CutList::fromJson(v["cuts"]), v["cutLength"].num()});
            groups_.push_back(std::move(g));
        } else if (std::wstring url = o["url"].wstr(); !url.empty()) {
            DlGroup& g = addLink(url);
            g.order = order;
            g.items.resize(1);
            g.items[0].from = o["start"].wstr();
            g.items[0].to = o["end"].wstr();
            g.items[0].cuts = CutList::fromJson(o["cuts"]);
            g.items[0].cutLength = o["cutLength"].num();
        }
    }
}

void MainWindow::onDestroy() {
    stop_ = true;
    savePending();
    RevokeDragDrop(hwnd_);
    WINDOWPLACEMENT wp{sizeof wp};
    GetWindowPlacement(hwnd_, &wp);
    updateSetting([&](Settings& s) {
        s.winX = wp.rcNormalPosition.left;
        s.winY = wp.rcNormalPosition.top;
        s.winW = wp.rcNormalPosition.right - wp.rcNormalPosition.left;
        s.winH = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
        s.winMax = wp.showCmd == SW_SHOWMAXIMIZED;
        s.tab = tab_;
    });
    saveSettingsNow();  // the debounce timer dies with the window
    queue_.shutdown();
    deps_.shutdown();
    thumbs_.stop();
    for (auto& w : workers_)
        if (w.t.joinable()) w.t.join();
    for (auto& p : previews_)
        if (!p.second.path.empty()) DeleteFileW(p.second.path.c_str());
    if (updateThread_.joinable()) updateThread_.join();
    if (backDc_) DeleteDC(backDc_);
    if (measureDc_) DeleteDC(measureDc_);
    fonts_.destroy();
    AppUpdater::markHealthy();  // it started, worked and closed: not a failed start
    PostQuitMessage(0);
}

void MainWindow::applyTheme() {
    bool dark = settings_.theme == 0 ? systemPrefersDark() : settings_.theme == 1;
    theme_.set(dark);
    applyDarkTitle(hwnd_, dark);
    allowDarkMenus(dark);
    for (HWND e : edits_)
        if (e) InvalidateRect(e, nullptr, TRUE);
}

void MainWindow::onDpi(int dpi, const RECT* r) {
    dpi_ = dpi;
    fonts_.create(dpi);
    for (HWND e : edits_) {
        SendMessageW(e, WM_SETFONT, (WPARAM)fonts_.normal, FALSE);
        SendMessageW(e, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(4), S(4)));
    }
    thumbs_.setSize(S(112), S(63));
    if (r) SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
    relayout(true);
}

void MainWindow::onSize() {
    GetClientRect(hwnd_, &client_);
    relayout(true);
    if (IsWindowVisible(hwnd_)) UpdateWindow(hwnd_);  // drawn with the frame while it is being resized, not after it
}

// ---------- settings ----------

Settings MainWindow::settingsCopy() {
    std::lock_guard<std::mutex> lk(settingsMu_);
    return settings_;
}

void MainWindow::updateSetting(const std::function<void(Settings&)>& f) {
    {
        std::lock_guard<std::mutex> lk(settingsMu_);
        f(settings_);
    }
    // Debounced on the UI thread; workers save directly (SetTimer needs the window's thread).
    if (hwnd_ && GetWindowThreadProcessId(hwnd_, nullptr) == GetCurrentThreadId()) SetTimer(hwnd_, T_SAVE, 400, nullptr);
    else saveSettingsNow();
}

void MainWindow::setOption(const std::function<void(Settings&)>& f) {
    updateSetting(f);
    relayout();
}

EncoderCaps MainWindow::capsCopy() {
    std::lock_guard<std::mutex> lk(capsMu_);
    return caps_;
}

bool MainWindow::ask(const std::wstring& title, const std::wstring& text, const std::wstring& yes, const std::wstring& no) {
    return runConfirm(hwnd_, title, text, yes, no, theme_, fonts_, dpi_);
}

void MainWindow::saveSettingsNow() {
    static std::mutex one;  // a worker and the window may save together: the later copy is written last
    std::lock_guard<std::mutex> lk(one);
    saveSettings(settingsCopy());
}

// ---------- items ----------

Item& MainWindow::add(int kind, const RECT& r, const std::wstring& t, unsigned style) {
    items_.emplace_back();
    Item& it = items_.back();
    it.kind = kind;
    it.r = r;
    it.text = t;
    it.style = style;
    if (clipping_) {
        it.clip = clip_;
        it.clipped = true;
    }
    return it;
}

HFONT MainWindow::fontFor(unsigned style) const {
    if (style & S_Big) return fonts_.big;
    if (style & S_Mono) return (style & S_Bold) ? fonts_.monoBold : fonts_.mono;
    return (style & S_Bold) ? fonts_.bold : fonts_.normal;
}

int MainWindow::tw(const std::wstring& s, unsigned style) { return textWidth(measureDc_, fontFor(style), s); }

int MainWindow::text(int x, int y, const std::wstring& s, unsigned style, int maxW) {
    int w = tw(s, style);
    if (maxW != 0 && w > maxW) w = std::max(0, maxW);  // 0 = no limit; a negative room draws nothing
    add(K_Text, RECT{x, y, x + w, y + rowH()}, s, style);
    return x + w;
}

// Controls are drawn as boxes inside the row, with a small vertical inset.
int MainWindow::button(int x, int y, const std::wstring& label, std::function<void()> fn, unsigned style, const std::wstring& tip) {
    int w = tw(label, style) + S(20);
    Item& it = add(K_Button, RECT{x, y + S(3), x + w, y + rowH() - S(3)}, label, style | (style & S_Disabled ? 0u : S_Click));
    it.tip = tip;
    if (!(style & S_Disabled)) it.click = std::move(fn);
    return x + w + S(8);
}

int MainWindow::iconButtonText(int right, int y, const std::wstring& label, int icon, std::function<void()> fn, unsigned style, const std::wstring& tip) {
    int w = S(14) + tw(label, style) + S(10) + iconW() + S(10);
    Item& it = add(K_Button, RECT{right - w, y + S(3), right, y + rowH() - S(3)}, label, style | (style & S_Disabled ? 0u : S_Click));
    it.value = icon + 1;
    it.tip = tip;
    if (!(style & S_Disabled)) it.click = std::move(fn);
    return right - w;
}

int MainWindow::toggle(int x, int y, const std::wstring& label, bool on, std::function<void()> fn, const std::wstring& tip) {
    int w = checkBox() + S(7) + tw(label);
    Item& it = add(K_Check, RECT{x, y, x + w, y + rowH()}, label, S_Click);
    it.value = on ? 1 : 0;
    it.tip = tip;
    it.click = std::move(fn);
    return x + w + S(16);
}

int MainWindow::toggle(int x, int y, const std::wstring& label, bool Settings::*option, const std::wstring& tip) {
    return toggle(x, y, label, view_.*option, [this, option] { setOption([option](Settings& s) { s.*option = !(s.*option); }); }, tip);
}

void MainWindow::line(int left, int right, int& y, const std::wstring& s, unsigned style) {
    add(K_Text, RECT{left, y, right, y + denseH()}, s, style);
    y += denseH();
}

int MainWindow::headButton(int right, int y, const std::wstring& label, std::function<void()> fn, unsigned style, const std::wstring& tip) {
    const int x = right - tw(label) - S(20);
    button(x, y, label, std::move(fn), style, tip);
    return x - S(8);
}

int MainWindow::check(int x, int y, bool on, std::function<void()> fn) {
    Item& it = add(K_Check, RECT{x, y, x + S(22), y + rowH()}, L"", S_Click);
    it.value = on ? 1 : 0;
    it.click = std::move(fn);
    return x + S(22);
}

int MainWindow::choice(int x, int y, const std::wstring& label, const std::wstring& value, std::function<void()> open, std::function<void(int)> wheel,
                       int maxW, unsigned style) {
    bool off = style & S_Disabled;
    if (!label.empty()) x = text(x, y, label, S_Mid) + S(8);
    int w = std::max<int>(tw(value) + S(9) + S(26), S(64));
    if (maxW > 0 && w > maxW) w = std::max<int>(maxW, S(64));
    Item& it = add(K_Box, RECT{x, y + S(3), x + w, y + rowH() - S(3)}, value, (off ? S_Disabled : S_Click) | (style & S_Path));
    if (!off) {
        it.click = std::move(open);
        it.wheel = std::move(wheel);
    }
    return x + w + S(16);
}

int MainWindow::seg(int x, int y, const std::vector<std::wstring>& opts, int sel, std::function<void(int)> fn) {
    int x0 = x;
    for (size_t i = 0; i < opts.size(); i++) {
        int w = tw(opts[i]) + S(22);
        Item& it = add(K_Cell, RECT{x, y + S(3), x + w, y + rowH() - S(3)}, opts[i], ((int)i == sel ? S_Invert : 0u) | S_Click);
        it.click = [fn, i] { fn((int)i); };
        x += w;
        if (i + 1 < opts.size()) add(K_Line, RECT{x, y + S(3), x + 1, y + rowH() - S(3)});
    }
    add(K_Frame, RECT{x0, y + S(3), x, y + rowH() - S(3)});
    return x + S(16);
}

int MainWindow::segW(const std::vector<std::wstring>& opts) {
    int w = S(16);
    for (auto& o : opts) w += tw(o) + S(22);
    return w;
}

void MainWindow::hline(int x0, int x1, int y) { add(K_Line, RECT{x0, y, x1, y + 1}, L"", S_Disabled); }

void MainWindow::region(const RECT& r, std::function<void(int)> wheel) {
    Item& it = add(K_Region, r);
    it.wheel = std::move(wheel);
}

void MainWindow::placeEdit(Edit e, const RECT& r, bool frame) {
    editPlaced_[e] = true;
    editRects_[e] = r;
    if (frame) add(K_Frame, RECT{r.left - 1, r.top - 1, r.right + 1, r.bottom + 1}, L"", GetFocus() == edits_[e] ? S_Selected : 0);
}

// A row's buttons are quiet until the mouse is on them; the one that starts it is in full ink.
int MainWindow::rowIcon(int right, int top, int size, int icon, const std::wstring& tip, std::function<void()> fn) {
    const bool quiet = icon == I_Close || icon == I_Folder || icon == I_Open || icon == I_Cut;
    Item& it = add(K_Icon, RECT{right - size, top, right, top + size}, L"", fn ? S_Click | (quiet ? S_Mid : 0u) : S_Disabled);
    it.value = icon;
    it.tip = tip;
    it.click = std::move(fn);
    return right - size;
}

std::function<void()> MainWindow::list(std::vector<std::wstring> names, int checked, std::function<void(int)> set) {
    return [this, names = std::move(names), checked, set = std::move(set)] {
        const int r = popup(names, checked);
        if (r >= 0) set(r);
    };
}

int MainWindow::popup(const std::vector<std::wstring>& opts, int checked) {
    return popup(opts, checked >= 0 ? std::vector<int>{checked} : std::vector<int>{});
}

int MainWindow::popup(const std::vector<std::wstring>& opts, const std::vector<int>& checked) {
    RECT a;
    if (anchorValid_) {
        a = anchor_;
        MapWindowPoints(hwnd_, nullptr, (POINT*)&a, 2);
    } else {
        POINT p;
        GetCursorPos(&p);
        a = RECT{p.x, p.y, p.x, p.y};
    }
    pressed_ = -1;  // the control that opened the list stays lit while it is open
    listOpen_ = true;
    int r = runMenu(hwnd_, a, opts, checked, theme_, fonts_, dpi_);
    listOpen_ = false;
    POINT p;
    GetCursorPos(&p);
    ScreenToClient(hwnd_, &p);
    setHover(p);
    return r;
}

// A row's menu holds what its icon buttons do, under their names, and copies its link or path.
void MainWindow::rowMenu() {
    if (hoverRow_ < 0 || hoverRow_ >= (int)items_.size()) return;
    const Item row = items_[hoverRow_];
    std::vector<std::wstring> o;
    std::vector<std::function<void()>> fns;
    auto put = [&](const std::wstring& label, std::function<void()> fn) {
        o.push_back(label);
        fns.push_back(std::move(fn));
    };
    int last = -1;  // the button at the right end (remove, cancel) goes last, on its own
    for (int i = (int)items_.size() - 1; i > hoverRow_; i--) {
        const Item& it = items_[i];
        if (it.kind != K_Icon || !it.click || it.tip.empty() || it.r.top < row.r.top || it.r.bottom > row.r.bottom) continue;
        if (last >= 0) put(items_[last].tip, items_[last].click);
        last = i;
    }
    if (last < 0) {  // a row without buttons (History) has a menu of its own
        anchorValid_ = false;
        if (row.click) row.click();
        return;
    }
    if (!row.data.empty()) {
        const bool link = startsWith(lower(row.data), L"http");
        put(link ? L"copy the link" : L"copy the path", [this, text = row.data, link] {
            copyText(text);
            flash(link ? L"link copied" : L"path copied", 2000);
        });
    }
    put(L"-", nullptr);
    put(items_[last].tip, items_[last].click);
    anchorValid_ = false;  // at the mouse
    int r = popup(o, -1);
    if (r >= 0 && fns[r]) fns[r]();
}

// The PRESET dropdown: use a preset, or save the current options as a new one.
void MainWindow::presetMenu(const PresetRow& row, int savedOn) {
    std::vector<std::wstring> o;
    std::vector<int> checks;
    if (!row.builtin.empty()) o.push_back(L"#BUILT-IN");
    const int builtin0 = (int)o.size();
    if (row.builtinOn >= 0) checks.push_back(builtin0 + row.builtinOn);
    o.insert(o.end(), row.builtin.begin(), row.builtin.end());
    o.push_back(L"#SAVED");
    if (row.names.empty()) o.push_back(L"#(none yet: save the current options)");
    const int saved0 = (int)o.size();
    if (savedOn >= 0) checks.push_back(saved0 + savedOn);
    o.insert(o.end(), row.names.begin(), row.names.end());
    o.push_back(L"-");
    o.push_back(L"save current options as a new preset...");
    int r = popup(o, checks);
    if (r < 0) return;
    if (r == (int)o.size() - 1) return savePresetAs(row, L"my preset");
    const bool saved = r >= saved0;
    if (saved) row.use(row.names[r - saved0]);
    else row.useBuiltin(r - builtin0);
    setOption([&](Settings& s) { s.*row.last = saved ? row.names[r - saved0] : L""; });
}

void MainWindow::savePresetAs(const PresetRow& row, const std::wstring& suggested) {
    customValue(suggested, anchor_, [this, row](const std::wstring& name) {
        if (name.empty()) return;
        if (std::find(row.names.begin(), row.names.end(), name) != row.names.end() &&
            !ask(L"Replace the preset \u201c" + name + L"\u201d?", L"A saved preset has this name. Its options are replaced with the current ones.",
                        L"replace", L"cancel"))
            return;
        row.save(name);
        updateSetting([&](Settings& s) { s.*row.last = name; });
        flash(L"preset saved: " + name, 3000);
    });
}

void MainWindow::presetRow(int& y, const RECT& a, PresetRow row) {
    // The preset in use: one whose options are the current ones (the one picked last, if several are),
    // else the one picked last, now edited.
    int savedOn = -1;
    const std::wstring last = view_.*row.last;
    std::wstring active;
    for (int i = 0; i < (int)row.names.size(); i++) {
        if (row.same[i] && (savedOn < 0 || row.names[i] == last)) savedOn = i;
        if (row.names[i] == last) active = last;
    }
    if (savedOn >= 0) active = row.names[savedOn];
    const bool on = !active.empty(), edited = on && savedOn < 0;
    std::wstring box = on ? active + (edited ? L" (edited)" : L"") : row.builtinOn >= 0 ? row.builtin[row.builtinOn] : L"custom";
    int x = fieldLabel(a.left, y, L"PRESET");
    x = choice(x, y, L"", box, [this, row, savedOn] { presetMenu(row, savedOn); }, nullptr, S(260));
    int need = tw(L"save as new") + S(28);
    if (on) {
        for (auto l : {L"save changes", L"rename", L"delete"}) need += tw(l) + S(28);
        need += checkBox() + S(7) + tw(L"at startup") + S(16);
    }
    if (x + need > a.right) {  // narrow window: the actions take the next row, under the dropdown
        y += rowH();
        x = a.left + labelW();
    }
    if (on) {
        x = button(x, y, L"save changes", [this, row, active] {
            row.save(active);
            updateSetting([&](Settings& s) { s.*row.last = active; });
            flash(L"preset updated: " + active, 3000);
        }, edited ? 0u : (unsigned)S_Disabled);
        x = button(x, y, L"rename", [this, row, active] {
            customValue(active, anchor_, [this, row, active](const std::wstring& name) {
                if (name.empty() || name == active) return;
                if (std::find(row.names.begin(), row.names.end(), name) != row.names.end())
                    return flash(L"A preset named \u201c" + name + L"\u201d already exists. Pick another name.");
                row.rename(active, name);
                updateSetting([&](Settings& s) {
                    for (auto option : {row.last, row.startup})
                        if (s.*option == active) s.*option = name;
                });
                flash(L"preset renamed: " + name, 3000);
            });
        });
        x = button(x, y, L"delete", [this, row, active] {
            if (!ask(L"Delete the preset \u201c" + active + L"\u201d?", L"Its saved options are removed. The current options and your files stay as they are.",
                            L"delete", L"cancel"))
                return;
            row.remove(active);
            updateSetting([&](Settings& s) {
                for (auto option : {row.last, row.startup})
                    if (s.*option == active) (s.*option).clear();
            });
            flash(L"preset deleted: " + active, 3000);
        });
    }
    x = button(x, y, L"save as new", [this, row, active] { savePresetAs(row, active.empty() ? L"my preset" : active + L" copy"); });
    if (on) {
        bool startup = view_.*row.startup == active;
        toggle(x, y, L"at startup", startup, [this, option = row.startup, active, startup] { setOption([&](Settings& s) { s.*option = startup ? L"" : active; }); });
    }
    if (customDone_) placeEdit(E_CUSTOM, editRects_[E_CUSTOM]);
    y += rowH();
}

int MainWindow::iconButton(int x, int y, int icon, bool on, std::function<void()> fn, const std::wstring& tip) {
    int s = rowH() - S(4);
    Item& it = add(K_Icon, RECT{x - s, y + S(2), x, y + S(2) + s}, L"", S_Click | (on ? S_Invert : 0));
    it.value = icon;
    it.tip = tip;
    it.click = std::move(fn);
    return x - s;
}

int MainWindow::fieldLabel(int x, int y, const std::wstring& label, unsigned style) {
    add(K_Text, RECT{x, y, x + labelW() - S(8), y + rowH()}, label, style);
    return x + labelW();
}

int MainWindow::fieldW(const std::wstring& caption, const std::wstring& value) {
    int w = std::max<int>(tw(value) + S(35), S(64));
    if (!caption.empty()) w += tw(caption, S_Mid) + S(8);
    return w;
}

void MainWindow::field(int& x, int& y, int left, int right, const std::wstring& caption, const std::wstring& value, std::function<void()> open,
                       std::function<void(int)> wheel, unsigned style) {
    if (x > left && x + fieldW(caption, value) > right) {
        y += rowH();
        x = left;
    }
    x = choice(x, y, caption, value, std::move(open), std::move(wheel), 0, style);
}

void MainWindow::rowNote(int x, int y, int right, const std::wstring& note) {
    if (!note.empty() && right - x > S(140)) text(x, y, note, S_Mid, right - x);
}

int MainWindow::sectionTitle(int x, int y, const std::wstring& title) { return text(x, y, title, S_Bold); }

void MainWindow::emptyState(const RECT& r, int icon, const std::wstring& l1, const std::wstring& l2) {
    int h = rowH() * (l2.empty() ? 1 : 2), room = r.bottom - r.top;
    const int size = S(52), above = size + S(18);
    if (room < h + above + rowH()) icon = -1;  // a short window keeps the words
    if (icon >= 0) h += above;
    int y = r.top + std::max<int>(0, (room - h) / 2);
    if (icon >= 0) {
        int cx = (r.left + r.right) / 2;
        add(K_Icon, RECT{cx - size / 2, y, cx - size / 2 + size, y + size}, L"", S_Disabled | S_Big).value = icon;
        y += above;
    }
    add(K_Text, RECT{r.left, y, r.right, y + rowH()}, l1, S_Center);
    if (!l2.empty()) add(K_Text, RECT{r.left, y + rowH() - S(4), r.right, y + rowH() * 2 - S(4)}, l2, S_Mid | S_Center);
}

// A thin mark at the right edge of v. The thumb it stands for is wider than what is drawn, so it is easy to take.
void MainWindow::scrollbar(const RECT& v, int offset, int content, std::function<void(int)> to) {
    int viewH = v.bottom - v.top;
    if (content <= viewH || viewH <= S(60)) return;
    int th = std::max<int>(S(40), (int)((long long)viewH * viewH / content));
    int ty = v.top + (int)((long long)(viewH - th) * offset / std::max(1, content - viewH));
    Item& it = add(K_Bar, RECT{v.right - S(12), ty, v.right, ty + th}, L"", S_Click);
    it.run = RECT{0, v.top, content - viewH, v.top + viewH - th};
    it.drag = std::move(to);
}

// Icon buttons name themselves in the header's hint line; only that line repaints.
void MainWindow::setHint(const std::wstring& tip) {
    if (tip == hoverTip_) return;
    hoverTip_ = tip;
    if (hintIdx_ >= items_.size()) return;
    applyHint();
    InvalidateRect(hwnd_, &items_[hintIdx_].r, FALSE);
}

// What just happened is in full ink; what a control does is quieter.
void MainWindow::applyHint() {
    if (hintIdx_ >= items_.size()) return;
    Item& it = items_[hintIdx_];
    it.text = hoverTip_.empty() ? hintDefault_ : hoverTip_;
    it.style = S_Right | (hoverTip_.empty() && !flash_.empty() ? 0u : (unsigned)S_Mid);
}

void MainWindow::scrollBy(int& off, int delta, int maxOff) {
    off = std::clamp(off - delta, 0, std::max(0, maxOff));
    relayout();
}

// ---------- layout and paint ----------

void MainWindow::relayout(bool full) {
    // Never nested: setting an edit's text during a build sends EN_CHANGE, whose handler lays out again.
    if (!hwnd_ || !fonts_.normal || building_) return;
    prev_.swap(items_);
    items_.clear();
    hintIdx_ = SIZE_MAX;
    for (bool& p : editPlaced_) p = false;
    building_ = true;
    build();
    building_ = false;
    // Native edits follow the layout.
    HDWP dw = BeginDeferWindowPos(E_COUNT);
    for (int i = 0; i < E_COUNT; i++) {
        HWND e = edits_[i];
        if (!e) continue;
        bool vis = IsWindowVisible(e);
        if (editPlaced_[i]) {
            const RECT& r = editRects_[i];
            RECT cur;
            GetWindowRect(e, &cur);
            MapWindowPoints(nullptr, hwnd_, (POINT*)&cur, 2);
            if (!vis || !EqualRect(&cur, &r))
                dw = DeferWindowPos(dw, e, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        } else if (vis) {
            if (GetFocus() == e) SetFocus(hwnd_);
            dw = DeferWindowPos(dw, e, nullptr, 0, 0, 0, 0, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_HIDEWINDOW);
        }
    }
    EndDeferWindowPos(dw);
    // Hover follows the mouse through structural changes, and so does the hint it shows.
    hover_ = hitTest(mouse_);
    if (pressed_ >= 0) {  // and a press stays on its control when the list changes before the button is let go
        const Item was = pressed_ < (int)prev_.size() ? prev_[pressed_] : Item();
        pressed_ = -1;
        for (int i = 0; i < (int)items_.size() && pressed_ < 0; i++) {
            const Item& it = items_[i];
            if (it.click && it.kind == was.kind && it.tip == was.tip && (it.text == was.text || !was.tip.empty()) && it.data == was.data && (EqualRect(&it.r, &was.r) || i == hover_)) pressed_ = i;
        }
    }
    hoverRow_ = hitTest(mouse_, S_Row);
    hoverTip_ = hover_ >= 0 ? items_[hover_].tip : L"";
    applyHint();
    if (full || prev_.size() != items_.size()) {
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    for (size_t i = 0; i < items_.size(); i++) {
        const Item &a = items_[i], &b = prev_[i];
        if (!EqualRect(&a.r, &b.r) || a.text != b.text || a.style != b.style || a.value != b.value || a.bmp != b.bmp || a.kind != b.kind ||
            a.clipped != b.clipped || (a.clipped && !EqualRect(&a.clip, &b.clip))) {
            InvalidateRect(hwnd_, &a.r, FALSE);
            InvalidateRect(hwnd_, &b.r, FALSE);
        }
    }
}

void MainWindow::onPaint() {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd_, &ps);
    int w = client_.right, h = client_.bottom;
    if (w <= 0 || h <= 0) {
        EndPaint(hwnd_, &ps);
        return;
    }
    if (!backDc_ || backSize_.cx < w || backSize_.cy < h) {  // grows in steps, so a resize does not allocate for every pixel
        if (!backDc_) backDc_ = CreateCompatibleDC(dc);
        const SIZE want{std::max<LONG>(backSize_.cx, (w + 255) & ~255), std::max<LONG>(backSize_.cy, (h + 255) & ~255)};
        Picture next(CreateCompatibleBitmap(dc, want.cx, want.cy));
        if (!next || !backDc_) return (void)EndPaint(hwnd_, &ps);
        SelectObject(backDc_, next.get());
        backBmp_ = std::move(next);
        backSize_ = want;
    }
    HDC m = backDc_;
    SelectClipRgn(m, nullptr);
    IntersectClipRect(m, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right, ps.rcPaint.bottom);
    Painter p(m, theme_, fonts_);
    p.fill(ps.rcPaint, theme_.bg);
    for (size_t i = 0; i < items_.size(); i++) {
        const Item& it = items_[i];
        RECT tmp;
        if (!IntersectRect(&tmp, &it.r, &ps.rcPaint)) continue;
        int saved = 0;
        if (it.clipped) {
            saved = SaveDC(m);
            IntersectClipRect(m, it.clip.left, it.clip.top, it.clip.right, it.clip.bottom);
        }
        bool hov = (int)i == hover_;
        bool press = (int)i == pressed_ && hov;
        const bool off = it.style & S_Disabled;
        COLORREF fg = off ? theme_.dim : (it.style & S_Mid) ? theme_.mid : theme_.ink;
        HFONT f = fontFor(it.style);
        switch (it.kind) {
            case K_Text: {
                if (it.style & S_Row) {
                    if (it.style & S_Selected) {
                        p.fill(it.r, theme_.off);
                        p.fill(RECT{it.r.left, it.r.top, it.r.left + std::max(2, S(3)), it.r.bottom}, theme_.ink);
                    } else if ((int)i == hoverRow_) {
                        p.fill(it.r, press ? theme_.off : theme_.faint);
                    }
                    break;
                }
                if (press) p.fill(it.r, theme_.line);
                else if (hov) p.fill(it.r, theme_.hover);
                if (hov && (it.style & S_Click)) fg = theme_.ink;
                UINT al = (it.style & S_Right) ? DT_RIGHT : (it.style & S_Center) ? DT_CENTER : DT_LEFT;
                p.text(it.r, it.text, fg, f, al | ((it.style & S_Path) ? DT_PATH_ELLIPSIS : 0));
                break;
            }
            case K_Button:
            case K_Cell: {
                // At rest a quiet frame; the mouse lights it, a press inverts it. The choices not taken are in mid ink.
                bool filled = (it.style & S_Invert) || press;
                if (filled) p.fill(it.r, theme_.ink);
                else if (hov) p.fill(it.r, theme_.hover);
                if (it.kind == K_Button) p.frame(it.r, off ? theme_.rule : filled ? theme_.ink : hov ? theme_.mid : theme_.line);
                COLORREF c = filled ? theme_.bg : off ? theme_.dim : it.kind == K_Cell && !hov ? theme_.mid : theme_.ink;
                if (it.kind == K_Button && it.value > 0) {  // value: icon + 1, drawn right of the label
                    int iw = iconW();
                    p.text(RECT{it.r.left + S(14), it.r.top, it.r.right - iw - S(4), it.r.bottom}, it.text, c, f, DT_LEFT);
                    p.icon((int)it.value - 1, RECT{it.r.right - iw - S(10), it.r.top, it.r.right - S(10), it.r.bottom}, c, iw);
                } else {
                    p.text(it.r, it.text, c, f, DT_CENTER);
                }
                break;
            }
            case K_Check: {
                int b = checkBox();
                int top = it.r.top + (it.r.bottom - it.r.top - b) / 2;
                RECT box{it.r.left, top, it.r.left + b, top + b};
                // On: solid, with a tick. Off: an empty outline, and its label steps back.
                const bool on = it.value > 0;
                if (on) {
                    p.fill(box, press ? theme_.mid : theme_.ink);
                    p.icon(I_Check, box, theme_.bg, b - S(6), std::max(1.5f, b / 8.0f));
                } else {
                    if (hov) p.fill(box, press ? theme_.line : theme_.hover);
                    p.frame(box, hov ? theme_.ink : theme_.mid);
                }
                if (!it.text.empty()) p.text(RECT{box.right + S(7), it.r.top, it.r.right, it.r.bottom}, it.text, hov || on ? theme_.ink : theme_.mid, f);
                break;
            }
            case K_Box: {
                bool lit = hov && !off;
                if (lit) p.fill(it.r, theme_.hover);
                p.frame(it.r, off ? theme_.rule : lit ? theme_.mid : theme_.line);
                p.text(RECT{it.r.left + S(9), it.r.top, it.r.right - S(22), it.r.bottom}, it.text, off ? theme_.dim : theme_.ink, f,
                       (it.style & S_Path) ? DT_PATH_ELLIPSIS : DT_LEFT);
                p.icon(I_Chevron, RECT{it.r.right - S(22), it.r.top, it.r.right - S(4), it.r.bottom}, lit ? theme_.ink : off ? theme_.line : theme_.mid, S(14));
                break;
            }
            case K_Icon: {
                bool on = (it.style & S_Invert) || press;
                if (on) p.fill(it.r, theme_.ink);
                else if (hov) p.fill(it.r, theme_.hover);
                COLORREF c = on ? theme_.bg : off ? theme_.line : (it.style & S_Mid) && !hov ? theme_.mid : theme_.ink;
                const int box = it.r.bottom - it.r.top;
                p.icon((int)it.value, it.r, c, (it.style & S_Big) ? box : std::min<int>(S(23), box - S(8)));
                break;
            }
            case K_Chip: {
                p.fill(it.r, theme_.off);
                p.frame(it.r, theme_.rule);
                p.text(it.r, it.text, theme_.mid, fonts_.monoBold, DT_CENTER);
                break;
            }
            case K_Bar: {
                const bool lit = hov || bar_.on;
                p.fill(RECT{it.r.right - (lit ? S(8) : S(4)), it.r.top, it.r.right, it.r.bottom}, lit ? theme_.mid : theme_.line);
                break;
            }
            case K_WinBtn: {
                // Weekly's chrome: inverted on hover, thin glyphs.
                COLORREF c = active_ ? theme_.ink : theme_.mid;
                if (hov || press) {
                    p.fill(it.r, theme_.ink);
                    c = theme_.bg;
                }
                const int glyph[] = {I_Min, I_Max, I_WinClose, I_Restore};
                p.icon(glyph[std::clamp((int)it.value, 0, 3)], it.r, c, S(13));
                break;
            }
            case K_Fill: p.fill(it.r, (it.style & S_Invert) ? theme_.bg : theme_.faint); break;
            case K_Line: p.fill(it.r, off ? theme_.rule : theme_.line); break;
            case K_Frame: p.frame(it.r, (it.style & S_Selected) ? theme_.mid : theme_.line); break;
            case K_Progress: {
                // A list row's hairline progress; S_Disabled while it is paused or waits.
                p.fill(it.r, theme_.rule);
                RECT fill = it.r;
                fill.right = it.r.left + (int)std::lround((it.r.right - it.r.left) * std::clamp(it.value, 0.0, 1.0));
                if (fill.right > fill.left) p.fill(fill, off ? theme_.mid : theme_.ink);
                break;
            }
            case K_Thumb:
                if (it.bmp) p.bitmap(it.bmp, it.r);
                else {
                    p.fill(it.r, theme_.off);
                    p.icon(I_Play, it.r, theme_.line, S(23));
                }
                break;
            default: break;
        }
        if (saved) RestoreDC(m, saved);
    }
    if (dim_) p.veil(ps.rcPaint, theme_.bg, 55);  // the dialog in front has the attention
    BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left, ps.rcPaint.bottom - ps.rcPaint.top, m, ps.rcPaint.left,
           ps.rcPaint.top, SRCCOPY);
    EndPaint(hwnd_, &ps);
}

// ---------- events ----------

void MainWindow::refreshTasks() {
    tasks_ = queue_.snapshot();
    if (std::none_of(tasks_.begin(), tasks_.end(), [this](const TaskView& t) { return t.id == selTask_; })) selTask_ = 0;
}

void MainWindow::refreshQueue() {
    lastRefresh_ = GetTickCount64();
    queuePosted_ = false;  // before the copy: a change made after it posts again
    refreshTasks();
    clearFinishedPlaylists();
    relayout();
    applyUpdateIfIdle();
}

int MainWindow::hitTest(POINT p, unsigned style) const {
    for (int i = (int)items_.size() - 1; i >= 0; i--) {
        const Item& it = items_[i];
        if ((it.style & style) && PtInRect(&it.r, p) && (!it.clipped || PtInRect(&it.clip, p))) return i;
    }
    return -1;
}

void MainWindow::setHover(POINT p) {
    mouse_ = p;
    const int h = hitTest(p), row = hitTest(p, S_Row);
    auto repaint = [&](int i) {
        if (i < 0 || i >= (int)items_.size()) return;
        RECT r = items_[i].r;
        if (!items_[i].clipped || IntersectRect(&r, &r, &items_[i].clip)) InvalidateRect(hwnd_, &r, FALSE);
    };
    if (row != hoverRow_) {
        repaint(hoverRow_);
        repaint(row);
        hoverRow_ = row;
    }
    if (h == hover_) return;
    repaint(hover_);
    repaint(h);
    hover_ = h;
    SetCursor(cursor());
    setHint(h >= 0 ? items_[h].tip : L"");
}

// The hand is for controls; rows, the scroll thumb and the window buttons keep the arrow, as in Windows.
HCURSOR MainWindow::cursor() const {
    const bool hand = hover_ >= 0 && hover_ < (int)items_.size() && !bar_.on && !(items_[hover_].style & S_Row) && items_[hover_].kind != K_Bar &&
                      items_[hover_].kind != K_WinBtn;
    return LoadCursor(nullptr, hand ? IDC_HAND : IDC_ARROW);
}

bool MainWindow::scrollRegion(int pixels) {
    for (auto& it : items_)
        if (it.kind == K_Region && it.wheel) {
            auto fn = it.wheel;
            fn(pixels);
            return true;
        }
    return false;
}

bool MainWindow::editFocused() const {
    HWND f = GetFocus();
    for (HWND e : edits_)
        if (e && f == e) return true;
    return false;
}

// A verified update waits only while the queue has work: once nothing runs, waits or is paused, and no tool
// is being installed or updated, the new version starts in place of this one (pending rows and the queue are
// saved on the way out).
void MainWindow::applyUpdateIfIdle() {
    if (updateApplying_ || !updater_.state().staged || queue_.busy() || deps_.maintaining()) return;
    // Never under an open dialog (the cut editor holds work not in the list yet), nor with files on their way in.
    if (!IsWindowEnabled(hwnd_) || !openNext_.empty()) return;
    updateApplying_ = true;
    logLine(L"restarting into the downloaded update");
    if (AppUpdater::relaunch()) DestroyWindow(hwnd_);
}

void MainWindow::onQueueNotify() {
    if (!queuePosted_.exchange(true)) PostMessageW(hwnd_, WM_APP_QUEUE, 0, 0);
}

bool MainWindow::preTranslate(MSG& m) {
    if (m.message != WM_KEYDOWN && m.message != WM_SYSKEYDOWN) return false;
    if (m.hwnd != hwnd_ && GetParent(m.hwnd) != hwnd_) return false;
    bool ctrl = GetKeyState(VK_CONTROL) & 0x8000;
    WPARAM k = m.wParam;
    if (ctrl && k >= '1' && k <= '3') return setTab((int)(k - '1')), true;
    if (ctrl && k == VK_TAB) return setTab((tab_ + (GetKeyState(VK_SHIFT) < 0 ? 2 : 1)) % 3), true;
    if (ctrl && k == 'O') return pickFiles(tab_ == 2 ? 2 : 1), true;
    if (ctrl && k == 'L') return toggleOverlay(Overlay::Log), true;
    if (ctrl && k == VK_OEM_COMMA) return toggleOverlay(Overlay::Settings), true;
    if (ctrl && k == VK_RETURN) return startAll(tab_), true;
    if (k == VK_F5 && selTask_) return queue_.retry(selTask_), true;
    if (k == VK_ESCAPE && overlay_ != Overlay::None && !editFocused()) return setOverlay(Overlay::None), true;
    if (editFocused()) return false;
    if (ctrl && k == 'V' && tab_ == 0) {
        if (overlay_ != Overlay::None) setOverlay(Overlay::None);  // the box must be on screen to take the focus
        SetFocus(edits_[E_URLS]);
        SendMessageW(edits_[E_URLS], WM_PASTE, 0, 0);
        return true;
    }
    if (overlay_ != Overlay::None) {  // the log, the history and the settings scroll with the keys
        int page = 0;
        for (auto& it : items_)
            if (it.kind == K_Region) page = std::max<int>(rowH(), it.r.bottom - it.r.top - rowH());
        const int whole = 1 << 28;
        const int by = k == VK_UP ? rowH() : k == VK_DOWN ? -rowH() : k == VK_PRIOR ? page : k == VK_NEXT ? -page : k == VK_HOME ? whole : k == VK_END ? -whole : 0;
        return by && scrollRegion(by);
    }
    if (ctrl && k == 'K' && tab_ != 2) {  // the cut editor, from the selected row (or the first one)
        RowId first;
        for (auto& r : collectRows(tab_))
            if (cuttable(r) && (first.empty() || r.id == sel_[tab_])) first = r.id;
        if (!first.empty()) cutRow(first);
        return true;
    }
    auto show = [this](const RowId& id) {
        select(tab_, id);
        reveal_ = !id.empty();
        relayout();
        return true;
    };
    // The list: arrows select, Space starts, pauses or resumes, Delete removes (or cancels a running task).
    if ((k == VK_UP || k == VK_DOWN || k == VK_PRIOR || k == VK_NEXT) && !rowIds_.empty()) {
        const bool up = k == VK_UP || k == VK_PRIOR;
        const int by = k == VK_UP || k == VK_DOWN ? 1 : std::max<int>(1, (listView_.bottom - listView_.top) / itemH() - 1);
        int i = 0;
        for (; i < (int)rowIds_.size(); i++)
            if (rowIds_[i] == sel_[tab_]) break;
        if (i == (int)rowIds_.size()) i = up ? (int)rowIds_.size() : -1;
        return show(rowIds_[std::clamp(i + (up ? -by : by), 0, (int)rowIds_.size() - 1)]);
    }
    if ((k == VK_HOME || k == VK_END) && !rowIds_.empty()) return show(k == VK_HOME ? rowIds_.front() : rowIds_.back());
    if ((k == VK_SPACE || k == VK_DELETE || k == VK_RETURN) && !sel_[tab_].empty()) {
        for (auto& r : collectRows(tab_)) {
            if (!(r.id == sel_[tab_])) continue;
            if (k == VK_DELETE) {
                // The next row takes the selection, so a list can be cleaned up key by key.
                const bool stays = r.type == ListRow::Task && (r.task->state == TaskState::Running || r.task->state == TaskState::Paused);
                std::vector<RowId> around = rowIds_;  // the rows below, then those above from the bottom up
                auto at = std::find(around.begin(), around.end(), r.id);
                std::reverse(around.begin(), at);
                if (at != around.end()) std::rotate(around.begin(), at + 1, around.end());
                const RowId gone = r.id;
                removeRow(r);
                if (!stays) {
                    RowId next;  // a playlist takes its entries with it: only a row still listed counts
                    for (auto& id : around)
                        if (!(id == gone) && std::find(rowIds_.begin(), rowIds_.end(), id) != rowIds_.end()) {
                            next = id;
                            break;
                        }
                    show(next);
                }
            } else if (k == VK_RETURN) {
                rowAction(r);
            } else if (r.type == ListRow::Task) {
                if (r.task->state == TaskState::Paused) queue_.resume(r.task->id);
                else if (r.task->state == TaskState::Running || r.task->state == TaskState::Waiting) queue_.pause(r.task->id);
                else if (r.task->state == TaskState::Failed || r.task->state == TaskState::Canceled) queue_.retry(r.task->id);
            } else {
                startRow(r);
            }
            break;
        }
        return true;
    }
    return false;
}

// Runs an item's action; a list it opens goes under it.
void MainWindow::click(int item) {
    auto fn = items_[item].click;
    anchor_ = items_[item].r;
    anchorValid_ = true;
    if (fn) fn();
    anchorValid_ = false;
}

LRESULT MainWindow::handle(UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_CREATE: onCreate(); AddClipboardFormatListener(hwnd_); PostMessageW(hwnd_, WM_CLIPBOARDUPDATE, 0, 0); return 0;
        case WM_CLIPBOARDUPDATE:
            // Auto-paste: a YouTube link copied elsewhere waits in the empty link box for Enter (never added by
            // itself); the app's own copies (copy link, copy path) are left alone. Read a moment later: the other
            // app may still be writing, and its copy fails while the clipboard is open here.
            if (settingsCopy().autoPaste && GetClipboardOwner() != hwnd_) SetTimer(hwnd_, T_CLIP, 200, nullptr);
            return 0;
        case WM_DESTROY: RemoveClipboardFormatListener(hwnd_); onDestroy(); return 0;
        case WM_CLOSE: {
            int running = queue_.running();
            if (running > 0) {
                std::wstring msg = running == 1 ? L"1 task is running. It comes back waiting on the next start: "
                                                : std::to_wstring(running) + L" tasks are running. They come back waiting on the next start: ";
                msg += L"downloads resume where they stopped, conversions start again.";
                if (!ask(L"Quit Encode All?", msg, L"quit", L"keep working")) return 0;
            }
            DestroyWindow(hwnd_);
            return 0;
        }
        case WM_ENDSESSION:  // Windows shuts down or signs out: save and stop the tools as on a normal close
            if (w) DestroyWindow(hwnd_);
            return 0;
        case WM_NCCALCSIZE:
            if (w) {
                // No caption or frame (Weekly-style). Maximised windows overhang the monitor by the frame, so trim it.
                if (IsZoomed(hwnd_)) {
                    auto* p = (NCCALCSIZE_PARAMS*)l;
                    int f = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi_) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi_);
                    p->rgrc[0].left += f;
                    p->rgrc[0].right -= f;
                    p->rgrc[0].top += f;
                    p->rgrc[0].bottom -= f;
                }
                return 0;
            }
            break;
        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            ScreenToClient(hwnd_, &pt);
            RECT r;
            GetClientRect(hwnd_, &r);
            if (!IsZoomed(hwnd_)) {
                int e = S(5);
                bool left = pt.x < e, right = pt.x >= r.right - e, top = pt.y < e, bottom = pt.y >= r.bottom - e;
                if (top) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
                if (bottom) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
                if (left) return HTLEFT;
                if (right) return HTRIGHT;
            }
            if (pt.y < barH()) {
                int hit = hitTest(pt);
                if (hit < 0) return HTCAPTION;
                // Windows 11 opens its snap layouts over what says it is the maximise button.
                if (items_[hit].kind == K_WinBtn && (items_[hit].value == 1 || items_[hit].value == 3)) return HTMAXBUTTON;
            }
            return HTCLIENT;
        }
        case WM_NCMOUSEMOVE:
            if (w == HTMAXBUTTON) {  // outside the client area for Windows: hover and clicks arrive here
                POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
                ScreenToClient(hwnd_, &p);
                setHover(p);
                TRACKMOUSEEVENT te{sizeof te, TME_LEAVE | TME_NONCLIENT, hwnd_, 0};
                TrackMouseEvent(&te);
                return 0;
            }
            break;
        case WM_NCMOUSELEAVE:
            maxPressed_ = false;
            [[fallthrough]];
        case WM_MOUSELEAVE: {
            if (listOpen_) return 0;
            POINT p;
            GetCursorPos(&p);
            const LRESULT at = WindowFromPoint(p) == hwnd_ ? SendMessageW(hwnd_, WM_NCHITTEST, 0, MAKELPARAM(p.x, p.y)) : HTNOWHERE;
            if (at != HTMAXBUTTON && !(m == WM_NCMOUSELEAVE && at == HTCLIENT)) setHover(POINT{-1, -1});
            return 0;
        }
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
            if (w == HTMAXBUTTON) {
                maxPressed_ = true;
                return 0;
            }
            break;
        case WM_NCLBUTTONUP:
            if (w == HTMAXBUTTON) {
                if (std::exchange(maxPressed_, false)) PostMessageW(hwnd_, WM_SYSCOMMAND, IsZoomed(hwnd_) ? SC_RESTORE : SC_MAXIMIZE, 0);
                return 0;
            }
            break;
        case WM_ACTIVATE:
            active_ = LOWORD(w) != WA_INACTIVE;
            relayout();
            if (hintIdx_ < items_.size()) {  // the title bar goes quiet with the window
                RECT bar{0, 0, client_.right, barH()};
                InvalidateRect(hwnd_, &bar, FALSE);
            }
            // Windows gives the focus to the window itself: a box being typed in gets it back.
            if (!active_) back_ = editFocused() && GetFocus() != edits_[E_CUSTOM] ? GetFocus() : nullptr;
            else if (back_ && !HIWORD(w) && IsWindowVisible(back_)) return SetFocus(back_), 0;
            break;
        case WM_ENABLE:
            dim_ = !w;
            InvalidateRect(hwnd_, nullptr, FALSE);
            for (HWND e : edits_)
                if (e) InvalidateRect(e, nullptr, TRUE);
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: onPaint(); return 0;
        case WM_SIZE: onSize(); return 0;
        case WM_NCACTIVATE: return DefWindowProcW(hwnd_, m, w, -1);  // no default caption repaint over our bar
        case WM_GETMINMAXINFO: {
            auto mm = (MINMAXINFO*)l;
            mm->ptMinTrackSize = {S(940), S(640)};
            return 0;
        }
        case WM_DPICHANGED: onDpi(HIWORD(w), (RECT*)l); return 0;
        case WM_SETTINGCHANGE:
            if (l && settings_.theme == 0 && wcscmp((const wchar_t*)l, L"ImmersiveColorSet") == 0) {
                applyTheme();
                relayout(true);
            }
            return 0;
        case WM_CTLCOLOREDIT: {
            HDC dc = (HDC)w;
            SetTextColor(dc, dim_ ? theme_.dim : theme_.ink);
            SetBkColor(dc, theme_.bg);
            return (LRESULT)theme_.bgBrush;
        }
        case WM_MOUSEMOVE: {
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            if (bar_.on) {
                mouse_ = p;
                const int travel = std::max<int>(1, bar_.run.bottom - bar_.run.top);
                bar_.to((int)std::clamp<long long>(std::llround((double)(p.y - bar_.grab - bar_.run.top) * bar_.run.right / travel), 0, bar_.run.right));
                relayout();
                UpdateWindow(hwnd_);  // the list keeps up with the hand
                return 0;
            }
            setHover(p);
            TRACKMOUSEEVENT te{sizeof te, TME_LEAVE, hwnd_, 0};
            TrackMouseEvent(&te);
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(l) == HTCLIENT && (HWND)w == hwnd_) {
                SetCursor(cursor());
                return TRUE;
            }
            break;
        case WM_CAPTURECHANGED:
            if (std::exchange(bar_.on, false)) InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_RBUTTONUP:
            if (customDone_) commitCustom(false);
            setHover(POINT{GET_X_LPARAM(l), GET_Y_LPARAM(l)});
            rowMenu();
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            // Hit-test at the click itself: touch, pen and automation clicks come without a hover.
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            setHover(p);
            SetFocus(hwnd_);
            if (customDone_) commitCustom(false);
            if (hover_ >= 0 && items_[hover_].kind == K_Bar) {
                bar_ = {true, (int)(p.y - items_[hover_].r.top), items_[hover_].run, items_[hover_].drag};
                InvalidateRect(hwnd_, &items_[hover_].r, FALSE);
                SetCapture(hwnd_);
                return 0;
            }
            if (hover_ >= 0 && items_[hover_].kind == K_Box) {  // a list opens on the press: hold, move and let go also picks
                UpdateWindow(hwnd_);
                click(hover_);
                return 0;
            }
            if (m == WM_LBUTTONDBLCLK && hover_ >= 0 && items_[hover_].dbl) {  // the first click already ran
                auto fn = items_[hover_].dbl;
                pressed_ = -1;
                fn();
                return 0;
            }
            pressed_ = hover_ < (int)items_.size() ? hover_ : -1;
            if (pressed_ >= 0) {
                InvalidateRect(hwnd_, &items_[pressed_].r, FALSE);
                SetCapture(hwnd_);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (bar_.on) {
                ReleaseCapture();  // ends the drag
                return 0;
            }
            int p = pressed_;
            pressed_ = -1;
            ReleaseCapture();
            POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            if (p >= 0 && p < (int)items_.size() && hitTest(pt) == p) {
                InvalidateRect(hwnd_, &items_[p].r, FALSE);
                click(p);
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            ScreenToClient(hwnd_, &p);
            for (int i = (int)items_.size() - 1; i >= 0; i--) {
                const Item& it = items_[i];
                if (it.kind != K_Region && it.wheel && PtInRect(&it.r, p) && (!it.clipped || PtInRect(&it.clip, p))) {
                    auto fn = it.wheel;
                    if (int n = travel_.steps(GET_WHEEL_DELTA_WPARAM(w))) fn(n);
                    return 0;
                }
            }
            // Anywhere else it scrolls the list, to the pixel: a touchpad moves it as finely as the fingers do.
            if (int n = travel_.steps(GET_WHEEL_DELTA_WPARAM(w) * wheelPixels(rowH()))) scrollRegion(n);
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(w) - 100;
            int code = HIWORD(w);
            if (id < 0 || id >= E_COUNT) break;
            if (code == EN_ENTER) {
                if (id == E_URLS) analyzeUrls();
                else if (id == E_CUSTOM) commitCustom(true);
                else SetFocus(hwnd_);
            } else if (code == EN_ESCAPE) {
                if (id == E_CUSTOM) commitCustom(false);
                else SetFocus(hwnd_);
            } else if (code == EN_LEFT) {
                if (id == E_CUSTOM && customDone_) commitCustom(true);
            } else if (code == EN_SETFOCUS || code == EN_KILLFOCUS) {
                PostMessageW(hwnd_, WM_APP_LAYOUT, 0, 0);  // its frame; posted, because a layout can move the focus itself
            } else if (code == EN_CHANGE && id == E_URLS) {
                const bool typed = GetWindowTextLengthW(edits_[E_URLS]) > 0;
                if (typed != std::exchange(linkTyped_, typed)) relayout();
            } else if (code == EN_CHANGE && id == E_RANGE) {
                if (DlGroup* g = group(rangeKey_)) applyRanges(*g, editText(E_RANGE));
                relayout();
            } else if (code == EN_CHANGE && (id == E_SEGA || id == E_SEGB)) {
                DlGroup* g = group(sel_[0].key);
                if (DlItem* it = g ? g->item(sel_[0].sub) : nullptr) (id == E_SEGA ? it->from : it->to) = trim(editText((Edit)id));
                relayout();
            }
            return 0;
        }
        case WM_TIMER:
            KillTimer(hwnd_, w);  // every timer runs once
            if (w == T_QUEUE) refreshQueue();
            else if (w == T_FLASH) flash_.clear(), relayout();
            else if (w == T_HEALTHY) AppUpdater::markHealthy();
            else if (w == T_SAVE) saveSettingsNow();
            else if (w == T_PENDING) savePending();
            else if (w == T_CLIP) {
                if (settingsCopy().autoPaste && !GetWindowTextLengthW(edits_[E_URLS]) && pasteLinks(true)) {  // Enter adds it
                    if (!active_) back_ = edits_[E_URLS];
                    else if (!editFocused() && IsWindowVisible(edits_[E_URLS])) SetFocus(edits_[E_URLS]);
                }
            } else if (w == T_OPEN) openArgs(std::exchange(openNext_, {})), applyUpdateIfIdle();
            return 0;
        case WM_APP_QUEUE: {
            // At most ~8 refreshes a second however chatty the processes are (no other message comes until the refresh).
            ULONGLONG since = GetTickCount64() - lastRefresh_;
            if (since < 120) SetTimer(hwnd_, T_QUEUE, (UINT)(120 - since), nullptr);
            else refreshQueue();
            return 0;
        }
        case WM_APP_DEPS:
            detectEncodersIfNeeded();
            queue_.kick();
            relayout();
            applyUpdateIfIdle();
            return 0;
        case WM_APP_RESULT: applyResults(); return 0;
        case WM_APP_THUMB:
        case WM_APP_LAYOUT: relayout(); return 0;
        case WM_APP_UPDATE: relayout(); applyUpdateIfIdle(); return 0;
        case WM_APP_CAPS: plans_[1].clear(); detectEncodersIfNeeded(); relayout(); return 0;
        case WM_APP_EDITMENU: editMenu((HWND)w, l); return 0;
        case WM_APP_PASTE: return pasteLinks() ? 1 : 0;
        case WM_APP_OPEN: cutRow(std::exchange(cutNext_, {})); return 0;
        case WM_COPYDATA: {
            auto cd = (COPYDATASTRUCT*)l;
            if (updateApplying_) return FALSE;  // closing: the sender finds the new window
            if (cd->dwData == 0xEA01 && cd->lpData) {
                std::wstring s((const wchar_t*)cd->lpData, cd->cbData / sizeof(wchar_t));
                std::vector<std::wstring> args;
                for (auto& part : splitLines(replaceAll(s, std::wstring(1, L'\0'), L"\n"))) args.push_back(part);
                // Explorer's menu starts one process per selected file: gather them, then list them in one step.
                openNext_.insert(openNext_.end(), args.begin(), args.end());
                SetTimer(hwnd_, T_OPEN, 200, nullptr);
            }
            return TRUE;
        }
    }
    return DefWindowProcW(hwnd_, m, w, l);
}

// ---------- actions ----------

void MainWindow::openArgs(const std::vector<std::wstring>& args) {
    std::vector<std::wstring> files;
    std::wstring urls;
    for (auto& a : args) {
        if (a.empty() || a[0] == L'-') continue;
        if (fileExists(a) || dirExists(a)) files.push_back(a);
        else urls += a + L"\r\n";
    }
    if (!files.empty()) addFiles(files, 1);
    if (!urls.empty()) analyzeText(urls);
}

void MainWindow::setTab(int t) {
    tab_ = std::clamp(t, 0, 2);
    setOverlay(Overlay::None);
}

void MainWindow::setOverlay(Overlay o) {
    if (o != overlay_) {
        overlay_ = o;
        if (o == Overlay::History) readHistory();
        if (o == Overlay::Log) logScroll_ = 0, logLines_ = 0;
    }
    relayout(true);
}

void MainWindow::readHistory() {
    history_ = loadHistory(500);
    historyFile_.assign(history_.size(), 0);
    historyScroll_ = 0;
}

void MainWindow::toggleOverlay(Overlay o) { setOverlay(overlay_ == o ? Overlay::None : o); }

void MainWindow::flash(const std::wstring& msg, UINT ms) {
    flash_ = msg;
    SetTimer(hwnd_, T_FLASH, ms, nullptr);
    relayout();
}

void MainWindow::select(int tab, const RowId& id) {
    sel_[tab] = id;
    selTask_ = id.task;
    if (tab != 0) return;
    // The segment boxes edit the selected link (or playlist entry).
    DlGroup* g = group(id.key);
    if (DlItem* it = g ? g->item(id.sub) : nullptr) {
        SetWindowTextW(edits_[E_SEGA], it->from.c_str());
        SetWindowTextW(edits_[E_SEGB], it->to.c_str());
    }
}

DlGroup* MainWindow::group(uint64_t key) {
    for (auto& g : groups_)
        if (g.key == key) return &g;
    return nullptr;
}

FileRow* MainWindow::file(int tab, uint64_t key) {
    for (auto& f : files(tab))
        if (f.key == key) return &f;
    return nullptr;
}

int64_t MainWindow::newOrder() {
    // Milliseconds since 1970 (exact in a JSON number), never repeated, so newer items sort first.
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    int64_t ms = (int64_t)((((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000 - 11644473600000ULL);
    lastOrder_ = std::max(ms, lastOrder_ + 1);
    return lastOrder_;
}

void MainWindow::removeGroup(uint64_t key) {
    auto it = std::find_if(groups_.begin(), groups_.end(), [&](const DlGroup& g) { return g.key == key; });
    if (it == groups_.end()) return;
    *it->cancel = true;  // a playlist still being read stops
    groups_.erase(it);
    picks_.erase(key);
    pendingChanged();
}

void MainWindow::removeFile(int tab, uint64_t key) {
    auto& list = files(tab);
    list.erase(std::remove_if(list.begin(), list.end(), [&](const FileRow& f) { return f.key == key; }), list.end());
    plans_[tab].erase(key);
    pendingChanged();
}

void MainWindow::removeRow(const ListRow& r) {
    if (r.type == ListRow::Task) {
        const TaskView& t = *r.task;
        if (t.state == TaskState::Running || t.state == TaskState::Paused) queue_.cancel(t.id);
        else queue_.remove(t.id);
        return;
    }
    if (tab_ != 0) {
        removeFile(tab_, r.id.key);
    } else if (DlGroup* g = group(r.id.key)) {
        if (r.type == ListRow::Pending && g->playlist && r.entry >= 0 && r.entry < (int)g->items.size() && g->items.size() > 1) {
            g->items.erase(g->items.begin() + r.entry);
            pendingChanged();
            syncRange(g->key);
        } else {
            removeGroup(g->key);
        }
        dropPreviews();
    }
    if (sel_[tab_] == r.id) sel_[tab_] = RowId{};
    relayout(true);
}

void MainWindow::openUrl(const std::wstring& url) {
    std::wstring l = lower(url);
    if (startsWith(l, L"https://") || startsWith(l, L"http://")) shell(url);
}

void MainWindow::openPath(const std::wstring& path) {
    if (fileExists(path)) shell(path);
    else flash(L"File not found: " + path, 4000);
}

void MainWindow::spawn(std::function<void()> fn) {
    for (auto it = workers_.begin(); it != workers_.end();) {
        if (*it->done) {
            it->t.join();
            it = workers_.erase(it);
        } else {
            ++it;
        }
    }
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread t([fn = std::move(fn), done] {
        fn();
        *done = true;
    });
    workers_.push_back({std::move(t), done});
}

void MainWindow::enqueue(Lane& lane, std::function<void()> read) {
    lane.waiting.push_back(std::move(read));
    pump(lane);
}

void MainWindow::pump(Lane& lane) {
    while (lane.active < Lane::kSlots && !lane.waiting.empty() && !stop_) {
        auto read = std::move(lane.waiting.front());
        lane.waiting.pop_front();
        lane.active++;
        spawn(std::move(read));
    }
}

void MainWindow::post(WorkResult&& r) {
    {
        std::lock_guard<std::mutex> lk(resMu_);
        results_.push_back(std::move(r));
    }
    PostMessageW(hwnd_, WM_APP_RESULT, 0, 0);
}

void MainWindow::editMenu(HWND e, LPARAM at) {
    POINT p{GET_X_LPARAM(at), GET_Y_LPARAM(at)};
    if (p.x == -1 && p.y == -1) {  // from the keyboard: under the box
        RECT r;
        GetWindowRect(e, &r);
        p = {r.left + S(8), r.bottom};
    }
    DWORD a = 0, b = 0;
    SendMessageW(e, EM_GETSEL, (WPARAM)&a, (LPARAM)&b);
    SetFocus(e);
    std::vector<std::wstring> items = {L"cut", L"copy", L"paste", L"-", L"select all"};
    int r = runMenu(hwnd_, RECT{p.x, p.y, p.x, p.y}, items, -1, theme_, fonts_, dpi_);
    if (r == 0 && a != b) SendMessageW(e, WM_CUT, 0, 0);
    else if (r == 1 && a != b) SendMessageW(e, WM_COPY, 0, 0);
    else if (r == 2) SendMessageW(e, WM_PASTE, 0, 0);
    else if (r == 4) SendMessageW(e, EM_SETSEL, 0, -1);
}

void MainWindow::copyText(const std::wstring& t) {
    if (!OpenClipboard(hwnd_)) return;
    EmptyClipboard();
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (t.size() + 1) * sizeof(wchar_t));
    if (g) {
        memcpy(GlobalLock(g), t.c_str(), (t.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(g);
        SetClipboardData(CF_UNICODETEXT, g);
    }
    CloseClipboard();
}

void MainWindow::shell(const std::wstring& what, const std::wstring& args) {
    ShellExecuteW(hwnd_, nullptr, what.c_str(), args.empty() ? nullptr : args.c_str(), nullptr, SW_SHOWNORMAL);
}

void MainWindow::openFolder(const std::wstring& path) {
    if (fileExists(path)) shell(L"explorer.exe", L"/select," + quoteArg(path));
    else if (dirExists(path)) shell(path);
    else if (dirExists(dirName(path))) shell(dirName(path));
}

void MainWindow::pickFiles(int tab) {
    std::wstring spec;
    for (auto e : mediaExtensions()) spec += (spec.empty() ? L"*" : L";*") + std::wstring(e);
    auto files = openFiles(L"Media files", spec.c_str(), true);
    if (!files.empty()) addFiles(files, tab);
}

// The shell's file dialog (the one system dialog the app keeps: it is the file system, not a control).
static std::vector<std::wstring> fileDialog(HWND owner, DWORD options, const std::wstring& folder, std::initializer_list<COMDLG_FILTERSPEC> types) {
    std::vector<std::wstring> files;
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return files;
    DWORD o;
    d->GetOptions(&o);
    d->SetOptions(o | options | FOS_FORCEFILESYSTEM);
    if (types.size()) d->SetFileTypes((UINT)types.size(), types.begin());
    IShellItem* it = nullptr;
    if (!folder.empty() && SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&it)))) {
        d->SetFolder(it);
        it->Release();
    }
    IShellItemArray* arr = nullptr;
    if (SUCCEEDED(d->Show(owner)) && SUCCEEDED(d->GetResults(&arr))) {
        DWORD n = 0;
        arr->GetCount(&n);
        for (DWORD i = 0; i < n; i++) {
            if (FAILED(arr->GetItemAt(i, &it))) continue;
            PWSTR p = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) files.push_back(p);
            CoTaskMemFree(p);
            it->Release();
        }
        arr->Release();
    }
    d->Release();
    return files;
}

std::wstring MainWindow::pickFolder(const std::wstring& initial) {
    auto picked = fileDialog(hwnd_, FOS_PICKFOLDERS, initial, {});
    return picked.empty() ? L"" : picked[0];
}

std::vector<std::wstring> MainWindow::openFiles(const wchar_t* typeName, const wchar_t* spec, bool multi) {
    return fileDialog(hwnd_, FOS_FILEMUSTEXIST | (multi ? (DWORD)FOS_ALLOWMULTISELECT : 0u), L"", {{typeName, spec}, {L"All files", L"*.*"}});
}

void MainWindow::addFiles(const std::vector<std::wstring>& in, int tab) {
    std::vector<std::wstring> found;
    for (auto& f : in) {
        if (dirExists(f)) {
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(joinPath(f, L"*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && mediaExtension(fd.cFileName)) found.push_back(joinPath(f, fd.cFileName));
                while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        } else if (fileExists(f)) {
            found.push_back(f);
        }
    }
    if (found.empty()) {
        flash(L"No media files there", 3000);
        return;
    }
    tab_ = tab;
    overlay_ = Overlay::None;
    std::set<std::wstring> listed;
    for (auto& f : files(tab)) listed.insert(lower(f.path));
    int added = 0;
    for (auto& f : found)
        if (listed.insert(lower(f)).second) addFile(tab, f), added++;
    if (!added) {  // say so, and show the first of them
        for (auto& f : files(tab))
            if (lower(f.path) == lower(found[0])) select(tab, RowId{0, f.key, 0});
        reveal_ = true;
        flash(found.size() == 1 ? L"This file is already in the list" : L"These files are already in the list", 3000);
        return;
    }
    listScroll_[tab] = 0;  // newest first: show what was just added
    relayout(true);
}

FileRow& MainWindow::addFile(int tab, const std::wstring& path) {
    FileRow row;
    row.key = nextKey_++;
    row.order = newOrder();
    row.path = path;
    enqueue(fileLane_, [this, key = row.key, path] { readFileInfo(key, path); });
    files(tab).push_back(std::move(row));
    pendingChanged();
    return files(tab).back();
}

void MainWindow::readFileInfo(uint64_t key, const std::wstring& path) {
    WorkResult r;
    r.type = WorkResult::File;
    r.key = key;
    r.slot = &fileLane_;
    if (!fileExists(path)) {
        r.error = L"Source file not found";
    } else if (!deps_.waitReady(Dep::FFmpeg, stop_)) {
        if (stop_) return;
        r.error = deps_.whyMissing(Dep::FFmpeg);
    } else {
        Hold hold(deps_, {Dep::FFmpeg});
        if (!probeFile(deps_.ffprobe(), path, r.media, &stop_)) r.error = r.media.error;
    }
    post(std::move(r));
}

std::vector<std::wstring> MainWindow::linksIn(const std::wstring& text) {
    std::vector<std::wstring> links = extractUrls(text), out;
    const bool alone = settingsCopy().autoClear;
    for (auto& u : links) {
        if (alone) u = withoutPlaylist(u);
        if (std::find(out.begin(), out.end(), u) == out.end()) out.push_back(std::move(u));
    }
    return out;
}

void MainWindow::analyzeUrls() {
    std::wstring t = editText(E_URLS);
    if (extractUrls(t).empty()) {
        if (!trim(t).empty()) flash(L"That is not a link", 3000);
        return;
    }
    SetWindowTextW(edits_[E_URLS], L"");
    analyzeText(t);
}

bool MainWindow::pasteLinks(bool youtubeOnly) {
    std::wstring t;
    if (!OpenClipboard(hwnd_)) return false;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* p = (const wchar_t*)GlobalLock(h)) t = p;
        GlobalUnlock(h);
    }
    CloseClipboard();
    // A lone word is typed text, not a link: let it paste.
    std::wstring l = lower(trim(t));
    auto urls = linksIn(t);
    if (urls.empty() || (!startsWith(l, L"http") && l.find(L'/') == std::wstring::npos && l.find(L'\n') == std::wstring::npos)) return false;
    // The links go into the box on one line, for a look before Enter adds them.
    std::wstring draft;
    for (const auto& url : urls) {
        if (youtubeOnly && !isYouTubeUrl(url)) continue;
        draft += (draft.empty() ? L"" : L" ") + url;
    }
    if (draft.empty()) return false;
    if (youtubeOnly) return SetWindowTextW(edits_[E_URLS], draft.c_str()), true;
    // Beside what the box already holds, never glued to it.
    const std::wstring now = editText(E_URLS);
    DWORD a = 0, b = 0;
    SendMessageW(edits_[E_URLS], EM_GETSEL, (WPARAM)&a, (LPARAM)&b);
    if (a > 0 && a <= now.size() && !iswspace(now[a - 1])) draft.insert(0, L" ");
    if (b < now.size() && !iswspace(now[b])) draft += L" ";
    SendMessageW(edits_[E_URLS], EM_REPLACESEL, TRUE, (LPARAM)draft.c_str());
    return true;
}

void MainWindow::analyzeText(const std::wstring& text) {
    auto urls = linksIn(text);
    if (urls.empty()) return;
    std::set<std::wstring> listed;
    for (auto& g : groups_) listed.insert(g.url);
    int added = 0;
    for (auto& u : urls)
        if (listed.insert(u).second) addLink(u), added++;
    tab_ = 0;
    overlay_ = Overlay::None;
    if (!added) {
        for (auto& g : groups_)
            if (g.url == urls[0]) {
                select(0, RowId{0, g.key, g.playlist ? -1 : 0});
                break;
            }
        reveal_ = true;
        flash(urls.size() == 1 ? L"This link is already in the list" : L"These links are already in the list", 3000);
        return;
    }
    listScroll_[0] = 0;
    relayout(true);
}

DlGroup& MainWindow::addLink(const std::wstring& url) {
    DlGroup g;
    g.key = nextKey_++;
    g.order = newOrder();
    g.url = g.title = url;
    enqueue(linkLane_, [this, key = g.key, url, cancel = g.cancel] { readLink(key, url, cancel); });
    groups_.push_back(std::move(g));
    pendingChanged();
    return groups_.back();
}

void MainWindow::readLink(uint64_t key, const std::wstring& url, const CancelFlag& cancel) {
    auto stopped = [&] { return stop_ || *cancel; };
    WorkResult r;
    r.type = WorkResult::Link;
    r.key = key;
    r.slot = &linkLane_;
    for (Dep d : {Dep::YtDlp, Dep::Deno}) {
        if (stopped()) return post(std::move(r));  // removed while it waited
        if (deps_.waitReady(d, stop_)) continue;
        if (stop_) return;
        r.error = deps_.whyMissing(d);
        r.hint = L"retry it in Settings, then add the link again";
        return post(std::move(r));
    }
    Settings s = settingsCopy();
    DlOptions auth;
    auth.cookiesBrowser = s.cookiesBrowser;
    auth.cookiesFile = s.cookiesFile;
    Hold hold(deps_, {Dep::YtDlp, Dep::Deno});
    // Entries go to the list batch by batch as yt-dlp pages through the playlist. The first batch gives the
    // slot back: a long playlist never holds up the other links.
    AnalyzeResult a = analyzeLink(deps_.ytdlp(), buildInfoArgs(url, true, deps_.deno(), &auth), ytdlpOpts(), stopped,
                                  [&](const std::string& title, std::vector<YtEntry>&& batch) {
                                      WorkResult b;
                                      b.type = WorkResult::Entries;
                                      b.key = key;
                                      b.slot = std::exchange(r.slot, nullptr);
                                      b.title = widen(title);
                                      b.entries = std::move(batch);
                                      post(std::move(b));
                                  });
    hold.drop();
    if (stop_) return;
    if (a.canceled) {
        r.playlist = true;
        r.note = L"Reading stopped at " + std::to_wstring(a.entries) + L" entries.";
    } else if (!a.started || !a.error.empty()) {
        r.error = a.error;
        r.hint = a.hint;
    } else if (a.video) {
        r.info = std::move(a.info);
        r.infoFile = joinPath(tmpDir(), L"info-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(key) + L".json");
        if (!writeFileAtomic(r.infoFile, a.infoJson)) r.infoFile.clear();  // the download reads the link again
    } else {
        r.playlist = true;
        r.title = widen(a.playlistTitle);
        r.note = a.note;
    }
    post(std::move(r));
}

void MainWindow::applyResults() {
    std::vector<WorkResult> rs;
    {
        std::lock_guard<std::mutex> lk(resMu_);
        rs.swap(results_);
    }
    if (rs.empty()) return;  // an earlier message already took these
    bool light = true;  // only progress came in
    for (auto& r : rs) {
        if (r.slot) {
            r.slot->active--;
            pump(*r.slot);
        }
        if (r.type == WorkResult::Progress || r.type == WorkResult::Preview) {
            auto p = previews_.find(r.url);
            if (p == previews_.end() || p->second.cancel != r.cancel) {  // stopped, or its link is gone
                if (!r.path.empty()) DeleteFileW(r.path.c_str());
                continue;
            }
            CutPreview& v = p->second;
            if (r.type == WorkResult::Progress) {
                v.percent = r.percent;
                continue;
            }
            v.state = r.error.empty() ? CutPreview::Ready : CutPreview::Failed;
            v.error = r.error;
            v.path = r.path;
            v.info = std::move(r.media);
            DlGroup* g = group(cutNext_.key);
            DlItem* it = g ? g->item(cutNext_.sub) : nullptr;
            if (!it || g->itemUrl(*it) != r.url) continue;
            if (v.state == CutPreview::Failed) {
                cutNext_ = {};
                flash(L"Cannot open this video in the cut editor: " + v.error, 8000);
            } else if (tab_ == 0 && overlay_ == Overlay::None && IsWindowEnabled(hwnd_) && !IsIconic(hwnd_)) {
                PostMessageW(hwnd_, WM_APP_OPEN, 0, 0);  // after this layout
            } else {
                cutNext_ = {};
                flash(L"Ready to cut: " + (it->e.title.empty() ? g->title : widen(it->e.title)), 8000);
            }
            continue;
        }
        light = false;
        if (r.type == WorkResult::File) {
            for (int tab : {1, 2})
                if (FileRow* f = file(tab, r.key)) {
                    f->busy = false;
                    f->error = r.error;
                    f->info = std::move(r.media);
                    break;
                }
            continue;
        }
        DlGroup* g = group(r.key);
        if (!g) continue;
        if (r.type == WorkResult::Entries) {
            if (!g->playlist) {
                g->playlist = g->loading = true;
                g->busy = false;
                g->title = r.title.empty() ? g->url : r.title;
                g->items.clear();
            }
            // New entries follow the checks: checked while every entry so far is.
            bool on = g->checkedCount() == (int)g->items.size();
            for (auto& e : r.entries) g->items.push_back({std::move(e), on, L"", L"", {}, 0});
            if (GetFocus() != edits_[E_RANGE]) syncRange(g->key);  // never under the caret of a range being typed
        } else if (g->loading) {  // the end of a playlist whose entries are in: whatever went wrong later is a note
            g->loading = false;
            g->note = !r.error.empty() ? r.error : r.note;
            if (g->items.empty()) removeGroup(g->key);
        } else {
            g->busy = false;
            g->error = !r.error.empty() ? r.error : r.playlist ? L"The playlist has no available entries." : L"";
            g->hint = r.hint;
            if (!g->error.empty()) continue;
            g->info = std::move(r.info);
            g->title = widen(g->info.title);
            g->infoFile = r.infoFile;
            g->items.resize(1);
        }
    }
    if (!light) pendingChanged();
    relayout(!light);
}

// ---------- starting ----------

bool MainWindow::confirmPlaylist(const DlGroup& g) {
    int count = g.checkedCount(), shown = 0;
    if (!count) return false;
    std::wstring sample;
    for (auto& it : g.items)
        if (it.checked && shown++ < 3) sample += L"\n" + widen(it.e.title).substr(0, 90);
    auto what = count < (int)g.items.size() ? L"Playlist selection: " : g.loading ? L"Every entry read so far: " : L"Entire playlist: ";
    std::wstring more = g.loading ? L"\nThe playlist is still being read; later entries stay in the list." : L"";
    if (settingsCopy().autoClear && count < (int)g.items.size()) more += L"\nThe unchecked entries leave the list (auto-clear).";
    return ask(L"Download playlist?", what + std::to_wstring(count) + (count == 1 ? L" video\n" : L" videos\n") + g.title.substr(0, 90) + L"\n" + sample + more,
                      L"download", L"cancel");
}

void MainWindow::takeItems(uint64_t key, size_t count, int only, const Settings& s, std::vector<NewTask>& out) {
    DlGroup* g = group(key);
    if (!g || !g->ready()) return;
    std::vector<DlItem> rest;
    for (size_t i = 0; i < g->items.size(); i++) {
        DlItem& it = g->items[i];
        if (only >= 0 ? it.e.index != only : i >= count || !it.checked) {
            // Auto-clear: starting a playlist takes the entries left unchecked out of the list too.
            if (only >= 0 || i >= count || !s.autoClear) rest.push_back(std::move(it));
            continue;
        }
        json::Value spec = makeDownloadSpec(s, g->playlist ? widen(it.e.url) : g->url, g->infoFile, it.from, it.to);
        spec.set("followDownloadSettings", true);
        spec.set("order", (long long)g->order);
        if (g->playlist) spec.set("orderSub", it.e.index);
        spec.set("thumb", g->playlist ? it.e.thumb : g->info.thumb);
        if (it.cuts.active()) spec.set("cuts", it.cuts.toJson());
        out.push_back({TaskKind::Download, g->playlist ? widen(it.e.title) : g->title, std::move(spec)});
    }
    g->items = std::move(rest);
    pendingChanged();
    if (g->items.empty() && !g->loading) removeGroup(key);
    else syncRange(key);
    dropPreviews();
}

// Auto-clear: once nothing of a playlist waits, runs or is paused, its finished videos leave the list (the
// files and the history stay). Failed ones stay to be tried again.
void MainWindow::clearFinishedPlaylists() {
    if (!settingsCopy().autoClear) return;
    struct Ended {
        std::vector<uint64_t> ids;
        int done = 0;
    };
    std::map<int64_t, Ended> ended;
    std::set<int64_t> open;
    for (auto& g : groups_)
        if (g.playlist) open.insert(g.order);  // entries not started yet
    for (auto& t : tasks_) {
        if (t.kind != TaskKind::Download || t.sub <= 0) continue;
        if (t.state == TaskState::Done || t.state == TaskState::Canceled) {
            ended[t.order].ids.push_back(t.id);
            ended[t.order].done += t.state == TaskState::Done;
        } else if (t.state != TaskState::Failed) open.insert(t.order);
    }
    std::vector<uint64_t> ids;
    int done = 0;
    for (auto& [order, e] : ended) {
        if (open.count(order) || !e.done) continue;  // one that was only canceled stays
        ids.insert(ids.end(), e.ids.begin(), e.ids.end());
        done += e.done;
    }
    if (ids.empty()) return;
    queue_.clearFinished(ids);
    refreshTasks();
    flash(L"Playlist finished: " + std::to_wstring(done) + (done == 1 ? L" video" : L" videos") + L" cleared from the list (see History)", 8000);
}

const Plan& MainWindow::plan(int tab, const FileRow& f) {
    auto [it, inserted] = plans_[tab].try_emplace(f.key);
    if (inserted) {
        if (tab == 2) {
            it->second = planRemux(f.info, view_.remuxSpec(f.remux));
        } else if (f.cuts.active() && f.cuts.lossless) {
            it->second = planLosslessCut(f.info, f.cuts);  // every stream copied: the Convert options do not apply
        } else {
            ConvertSpec spec = view_.convert;
            spec.accel = view_.convertEncoder();
            it->second = planConvert(f.info, spec, capsCopy(), f.cuts.active() ? &f.cuts : nullptr);
        }
    }
    return it->second;
}

void MainWindow::previewFile(const RowId& id) {
    if (tab_ != 1 || !deps_.ready(Dep::FFmpeg)) return;
    FileRow* f = file(1, id.key);
    if (!f) return;
    const VideoPreview v = plan(1, *f).preview;
    if (v.sourceIndex < 0) return;
    const auto path = f->path;
    const StreamInfo* source = f->info.video();
    const double duration = source && source->duration > 0 ? source->duration : f->info.duration;
    const std::wstring title = fileName(path) + L" · first video track\nFraming and filters shown; compression and HDR display may differ.";
    auto render = [this, v, path, duration](const std::atomic<bool>& cancel) -> RenderFrame::result_type {
        static std::mt19937 rng(std::random_device{}());
        const double at = duration > 0 ? duration * std::uniform_real_distribution<double>(0.15, 0.75)(rng) : 0;
        std::wstring filters = v.filters;
        if (!filters.empty()) filters += L",";
        filters += L"scale=" + std::to_wstring(v.width) + L":" + std::to_wstring(v.height) + L":flags=lanczos,setsar=1";
        auto grab = [&](double t) {
            return runCapture(deps_.ffmpeg(), {L"-hide_banner", L"-nostdin", L"-v", L"error", L"-ss", fmtFixed(t, 3), L"-i", path,
                                               L"-map", L"0:" + std::to_wstring(v.sourceIndex), L"-vf", filters,
                                               L"-frames:v", L"1", L"-c:v", L"rawvideo", L"-threads:v", L"1", L"-pix_fmt", L"bgra", L"-f", L"rawvideo", L"pipe:1"},
                              {.lowPriority = true}, 25000, &cancel);
        };
        Hold hold(deps_, {Dep::FFmpeg});
        Capture c = grab(at);
        if (!cancel && c.code == 0 && c.out.empty() && at > 0) c = grab(0);  // a short video track may end before the container duration
        if (cancel) return {};
        if (c.code != 0 || c.out.size() != (size_t)v.width * v.height * 4)
            return {nullptr, c.timedOut ? L"Preview timed out." : !c.startError.empty() ? c.startError : !c.err.empty() ? widen(trim(c.err).substr(0, 220)) : L"No frame could be decoded."};
        Picture picture = bitmapFromBgra(c.out.data(), v.width, v.height);
        const wchar_t* error = picture ? L"" : L"Could not allocate the preview image.";
        return {std::move(picture), error};
    };
    runPreview(hwnd_, title, v.width, v.height, render, theme_, fonts_, dpi_);
}

std::wstring DlGroup::itemUrl(const DlItem& it) const { return playlist ? widen(it.e.url) : url; }

bool MainWindow::cuttable(const ListRow& r) {
    if (r.type != ListRow::Pending || tab_ == 2) return false;
    if (tab_ == 0) return groups_[r.idx].ready();
    const FileRow& f = conv_[r.idx];
    return !f.busy && f.info.ok && f.info.duration > 0;
}

void MainWindow::setCuts(int tab, const RowId& id, const CutList& cuts, double length) {
    if (tab == 1) {
        if (FileRow* f = file(1, id.key)) f->cuts = cuts;
        plans_[1].erase(id.key);
    } else if (DlGroup* g = group(id.key)) {
        if (DlItem* it = g->item(id.sub)) {
            it->cuts = cuts;
            it->cutLength = length;
            if (cuts.active()) it->from.clear(), it->to.clear();  // the cut replaces a segment
        }
        select(0, sel_[0]);  // the segment boxes
    }
}

// Opened on one row, the editor steps through every row that can be cut, in list order, and their cuts (and
// so their plans) change as the user goes. On Download those are the links whose small copy is here.
void MainWindow::cutRow(const RowId& id) {
    if (id.empty() || tab_ == 2) return;
    if (!deps_.ready(Dep::FFmpeg)) {
        flash(L"FFmpeg is still being installed", 3000);
        return;
    }
    const Settings s = settingsCopy();
    const int tab = tab_;  // files from Explorer can change it while the editor is open
    std::vector<CutClip> clips;
    int start = -1;
    for (auto& r : collectRows(tab_)) {
        if (!cuttable(r)) continue;
        CutClip c;
        c.key = r.id.key;
        c.sub = r.id.sub;
        if (tab_ == 1) {
            const FileRow& f = conv_[r.idx];
            c.path = f.path;
            c.info = f.info;
            c.cuts = f.cuts;
        } else {
            const DlGroup& g = groups_[r.idx];
            const DlItem& it = g.items[std::max(r.entry, 0)];
            auto p = previews_.find(g.itemUrl(it));
            if (p == previews_.end() || p->second.state != CutPreview::Ready || !fileExists(p->second.path)) {
                if (r.id == id) return cutPreview(id);
                continue;
            }
            c.path = p->second.path;
            c.info = p->second.info;
            c.cuts = it.cuts;
            // An output that encodes the video anyway starts on EXACT: a frame-exact cut costs nothing more there.
            if (!c.cuts.active()) c.cuts.lossless = !g.playlist && !picked(g).needsConvert;
            c.title = g.playlist ? widen(it.e.title) : g.title;
            c.preview = true;
            c.modes = !dlOutIsAudio(s.dlOut) && s.dlOut != DlOut::Original ? CutClip::Both : s.dlOut == DlOut::Original || s.dlOut == DlOut::AudioOriginal ? CutClip::LosslessOnly : CutClip::ExactOnly;
        }
        if (r.id == id) start = (int)clips.size();
        clips.push_back(std::move(c));
    }
    if (start < 0) return;
    std::vector<std::string> before;
    for (auto& c : clips) before.push_back(json::dump(c.cuts.toJson()));
    runCutEditor(hwnd_, clips, start, deps_, theme_, fonts_, dpi_);
    // The list may have changed while the editor was open: each row is looked up again.
    bool any = false;
    for (size_t i = 0; i < clips.size(); i++) {
        if (json::dump(clips[i].cuts.toJson()) == before[i]) continue;
        setCuts(tab, RowId{0, clips[i].key, clips[i].sub}, clips[i].cuts, clips[i].info.duration);
        any = true;
    }
    if (any) savePending();
    relayout();
    PostMessageW(hwnd_, WM_APP_UPDATE, 0, 0);  // an update that came in meanwhile waited for the editor
}

void MainWindow::cutPreview(const RowId& id) {
    DlGroup* g = group(id.key);
    DlItem* it = g ? g->item(id.sub) : nullptr;
    if (!it) return;
    const std::wstring url = g->itemUrl(*it);
    auto [p, fresh] = previews_.try_emplace(url);
    if (!fresh && p->second.state == CutPreview::Loading) {  // a second click stops it
        *p->second.cancel = true;
        previews_.erase(p);
        cutNext_ = {};
        return relayout();
    }
    p->second = CutPreview();
    cutNext_ = id;
    enqueue(previewLane_, [this, url, info = g->playlist ? std::wstring() : g->infoFile, duration = g->playlist ? it->e.duration : g->info.duration,
                           cancel = p->second.cancel] { readPreview(url, info, duration, cancel); });
    relayout();
}

void MainWindow::readPreview(const std::wstring& url, const std::wstring& infoFile, double duration, const CancelFlag& cancel) {
    auto stopped = [&] { return stop_ || *cancel; };
    WorkResult r;
    r.type = WorkResult::Preview;
    r.url = url;
    r.cancel = cancel;
    r.slot = &previewLane_;
    for (Dep d : {Dep::YtDlp, Dep::Deno, Dep::FFmpeg}) {
        if (stopped()) return post(std::move(r));
        if (deps_.waitReady(d, stop_)) continue;
        if (stop_) return;
        r.error = deps_.whyMissing(d);
        return post(std::move(r));
    }
    Hold hold(deps_, {Dep::YtDlp, Dep::Deno, Dep::FFmpeg});
    const Settings s = settingsCopy();
    static std::atomic<int> number{0};
    DlOptions o;
    o.url = url;
    if (infoIsFresh(infoFile)) o.infoJsonPath = infoFile;
    o.outDir = tmpDir();
    o.outStem = L"cut-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++number);
    o.pathFile = joinPath(o.outDir, o.outStem + L".txt");
    o.ffmpegDir = deps_.ffmpegDir();
    o.deno = deps_.deno();
    o.cookiesBrowser = s.cookiesBrowser;
    o.cookiesFile = s.cookiesFile;
    o.fragments = s.fragments;
    ProcOpts po = ytdlpOpts();
    po.pathPrepend = {deps_.ffmpegDir(), dirName(deps_.deno())};
    std::mutex mu;
    std::string errors, first;  // the first format is the picture, nearly all of the bytes
    ULONGLONG told = 0;
    Process p;
    bool ok = p.start(deps_.ytdlp(), buildPreviewArgs(o, duration), po, [&](const std::string& line, bool) {
        DlProgress d;
        std::lock_guard<std::mutex> lk(mu);
        if (!parseProgressLine(line, d)) {
            if (errors.size() < 65536) errors += line + "\n";
            return;
        }
        if (!d.isDownload || d.total <= 0) return;
        if (first.empty()) first = d.formatId;
        if (d.formatId != first || GetTickCount64() - told < 250) return;
        told = GetTickCount64();
        WorkResult w;
        w.type = WorkResult::Progress;
        w.url = url;
        w.cancel = cancel;
        w.percent = (int)std::clamp(d.done * 100 / d.total, 0.0, 100.0);
        post(std::move(w));
    }, &r.error);
    if (ok) {
        while (!p.waitFor(100))
            if (stopped()) p.kill();
        int code = p.wait();
        std::string text;
        std::wstring hint;
        if (!stopped() && code != 0) {
            std::lock_guard<std::mutex> lk(mu);
            classifyError(errors, r.error, hint);
            if (r.error.empty()) r.error = L"yt-dlp could not download it";
        } else if (!stopped() && readFile(o.pathFile, text)) {
            for (auto& l : split(text, '\n'))
                if (!trim(l).empty()) r.path = widen(trim(l));
            if (!probeFile(deps_.ffprobe(), r.path, r.media, &stop_)) r.error = r.media.error;
            else if (r.media.duration <= 0) r.error = L"its length is unknown";
        } else if (!stopped()) {
            r.error = L"yt-dlp left no file";
        }
    }
    hold.drop();
    if (stopped() || !r.error.empty()) {  // whatever it left
        for (auto& n : filesStartingWith(o.outDir, o.outStem + L".")) DeleteFileW(joinPath(o.outDir, n).c_str());
        r.path.clear();
    }
    DeleteFileW(o.pathFile.c_str());
    if (!stop_) post(std::move(r));
}

void MainWindow::dropPreviews() {
    if (previews_.empty()) return;
    std::set<std::wstring> listed;
    for (auto& g : groups_)
        for (auto& it : g.items) listed.insert(g.itemUrl(it));
    for (auto p = previews_.begin(); p != previews_.end();) {
        if (listed.count(p->first)) {
            ++p;
            continue;
        }
        *p->second.cancel = true;
        if (!p->second.path.empty()) DeleteFileW(p->second.path.c_str());
        p = previews_.erase(p);
    }
}

bool MainWindow::fileReady(int tab, const FileRow& f) { return !f.busy && f.info.ok && plan(tab, f).ok; }

void MainWindow::clearTrackChoices() {
    for (auto& f : remux_) f.remux.actions.clear();
    plans_[2].clear();
}

NewTask MainWindow::fileTask(int tab, const FileRow& f, const Settings& s) {
    json::Value spec = json::Value::object();
    spec.set("input", f.path);
    spec.set("order", (long long)f.order);
    if (tab == 2) {
        spec.set("outDir", s.remuxDir);
        spec.set("remux", s.remuxSpec(f.remux).toJson());
        return {TaskKind::Remux, fileName(f.path), std::move(spec)};
    }
    spec.set("outDir", s.convertDir);
    spec.set("convert", s.convert.toJson());
    if (f.cuts.active()) spec.set("cuts", f.cuts.toJson());
    return {TaskKind::Convert, fileName(f.path), std::move(spec)};
}

// One item: a link, a playlist entry, a whole playlist (its checked entries) or a file. The started
// item becomes a task in the same place and keeps the selection.
void MainWindow::startRow(const ListRow& r) {
    if (r.type == ListRow::Task) return;
    Settings s = settingsCopy();
    std::vector<NewTask> tasks;
    const uint64_t key = r.id.key;
    if (tab_ == 0) {
        DlGroup* g = group(key);
        if (!g || !g->ready()) return;
        size_t count = g->items.size();
        if (r.type == ListRow::Head && !confirmPlaylist(*g)) return;
        takeItems(key, count, r.type == ListRow::Head ? -1 : r.sub, s, tasks);
    } else {
        FileRow* f = file(tab_, key);
        if (!f || !fileReady(tab_, *f)) return;
        tasks.push_back(fileTask(tab_, *f, s));
        removeFile(tab_, key);
    }
    uint64_t id = queue_.add(std::move(tasks));
    if (id && sel_[tab_] == r.id && r.type != ListRow::Head) select(tab_, RowId{id, 0, 0});
    refreshTasks();
    relayout(true);
}

// Double click and Enter: start what waits, retry what failed, play what is finished. Running tasks
// are left alone (Space pauses them).
void MainWindow::rowAction(const ListRow& r) {
    if (r.type != ListRow::Task) return startRow(r);
    const TaskView& t = *r.task;
    if (t.state == TaskState::Done && !t.output.empty()) openPath(t.output);
    else if (t.state == TaskState::Failed || t.state == TaskState::Canceled) queue_.retry(t.id);
}

void MainWindow::startAll(int tab) {
    Settings s = settingsCopy();
    std::vector<NewTask> tasks;
    if (tab == 0) {
        // Every question first (entries may still arrive meanwhile, and stay), then everything starts at once.
        std::vector<std::pair<uint64_t, size_t>> go;
        for (size_t i = 0; i < groups_.size(); i++) {
            const DlGroup& g = groups_[i];
            std::pair<uint64_t, size_t> all{g.key, g.items.size()};
            if (g.ready() && (!g.playlist || confirmPlaylist(g))) go.push_back(all);
        }
        for (auto& k : go) takeItems(k.first, k.second, -1, s, tasks);
    } else {
        std::vector<FileRow> rest;
        for (auto& f : files(tab)) {
            if (!fileReady(tab, f)) {
                rest.push_back(std::move(f));
                continue;
            }
            tasks.push_back(fileTask(tab, f, s));
            plans_[tab].erase(f.key);
        }
        files(tab) = std::move(rest);
        pendingChanged();
    }
    int n = (int)tasks.size();
    if (!n) return;
    queue_.add(std::move(tasks));
    const wchar_t* what[3][2] = {{L" download", L" downloads"}, {L" conversion", L" conversions"}, {L" remux", L" remuxes"}};
    flash(std::to_wstring(n) + what[tab][n == 1 ? 0 : 1] + L" started");
    refreshTasks();
    relayout(true);
}

void MainWindow::clearList(int tab) {
    if (!ask(L"Clear this list?",
                    L"Remove every item in this list and cancel its unfinished tasks. Finished files and the download history stay.",
                    L"clear all", L"keep items"))
        return;
    if (tab == 0) {
        for (auto& g : groups_) *g.cancel = true;
        groups_.clear();
        picks_.clear();
        dropPreviews();
    } else {
        files(tab).clear();
        plans_[tab].clear();
    }
    pendingChanged();
    queue_.removeAll((TaskKind)tab);
    sel_[tab] = {};
    listScroll_[tab] = 0;
    refreshTasks();
    relayout(true);
}

void MainWindow::retryFailed(int tab) {
    if (int n = queue_.retryFailed((TaskKind)tab)) flash(std::to_wstring(n) + (n == 1 ? L" task" : L" tasks") + L" retried");
}

void MainWindow::customValue(const std::wstring& initial, const RECT& at, std::function<void(const std::wstring&)> done) {
    customDone_ = std::move(done);
    RECT r = at;
    if (r.right - r.left < S(160)) r.right = r.left + S(160);
    editRects_[E_CUSTOM] = r;
    SetWindowTextW(edits_[E_CUSTOM], initial.c_str());
    relayout();
    SetFocus(edits_[E_CUSTOM]);
    SendMessageW(edits_[E_CUSTOM], EM_SETSEL, 0, -1);
}

void MainWindow::commitCustom(bool ok) {
    auto fn = std::move(customDone_);
    customDone_ = nullptr;
    if (!fn) return;
    std::wstring t = editText(E_CUSTOM);
    if (GetFocus() == edits_[E_CUSTOM]) SetFocus(hwnd_);
    if (ok) fn(trim(t));
    relayout(true);
}

std::wstring MainWindow::editText(Edit e) const {
    int n = GetWindowTextLengthW(edits_[e]);
    std::wstring t(n, L'\0');
    GetWindowTextW(edits_[e], t.data(), n + 1);
    return t;
}

void MainWindow::repairTools(bool rebuild) {
    if (deps_.repairing()) return;
    if (rebuild && !ask(L"Rebuild managed tools?",
        L"Download and test fresh copies of yt-dlp, FFmpeg, FFprobe and Deno. This replaces the current tools and can replace their rollback copies. Running tasks finish with the tools they started with. Your settings, media, history and queue stay unchanged.",
        L"rebuild tools", L"cancel")) return;
    std::vector<std::wstring> errors;
    for (auto it = tasks_.rbegin(); it != tasks_.rend() && errors.size() < 36; ++it) {
        if (it->state != TaskState::Failed) continue;
        errors.push_back(it->error + L" " + it->hint);
        auto log = queue_.taskLog(it->id);
        for (auto ln = log.rbegin(); ln != log.rend() && ln - log.rbegin() < 3; ++ln) errors.push_back(*ln);
    }
    for (auto& g : groups_)
        if (!g.error.empty() && errors.size() < 40) errors.push_back(g.error + L" " + g.hint);
    if (!deps_.startRepair(rebuild, std::move(errors), settingsCopy())) {
        flash(L"Tool maintenance is already running. Try again when it finishes.");
        return;
    }
    relayout();
}

void MainWindow::detectEncodersIfNeeded() {
    if (capsRunning_ || !deps_.ready(Dep::FFmpeg)) return;
    // One look per FFmpeg build, found or not ("check again" and a start without a result forget it).
    if (settingsCopy().encoderCapsFor == deps_.ffmpegHash() + "|" + kCapsVersion) return;
    capsRunning_ = true;
    spawn([this] {
        Hold hold(deps_, {Dep::FFmpeg});
        std::string hash = deps_.ffmpegHash() + "|" + kCapsVersion;
        EncoderCaps c = detectEncoders(deps_.ffmpeg(), &stop_);
        hold.drop();
        if (stop_) return;
        {
            std::lock_guard<std::mutex> lk(capsMu_);
            caps_ = c;
        }
        updateSetting([&](Settings& s) {
            s.encoderCaps = c.toJson();
            s.encoderCapsFor = hash;
        });
        capsRunning_ = false;
        PostMessageW(hwnd_, WM_APP_CAPS, 0, 0);
    });
}

}  // namespace ea::ui
