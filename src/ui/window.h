// The main window. Everything is drawn as a flat list of items rebuilt on change; a diff of the
// old and new lists decides which rectangles repaint. Text entry uses a few native EDIT controls.
#pragma once
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../app/appupdate.h"
#include "../app/deps.h"
#include "../app/queue.h"
#include "../app/settings.h"
#include "../dl/ytdlp.h"
#include "../media/cut.h"
#include "../media/encode.h"
#include "../media/probe.h"
#include "gfx.h"
#include "thumbs.h"

namespace ea::ui {

enum : UINT { WM_APP_QUEUE = WM_APP + 1, WM_APP_DEPS, WM_APP_RESULT, WM_APP_THUMB, WM_APP_UPDATE, WM_APP_CAPS, WM_APP_EDITMENU, WM_APP_PASTE, WM_APP_OPEN, WM_APP_LAYOUT };

// S_Row: a list row's background; it stays lit while the mouse is over anything in the row. S_Path: loses its middle, not its end.
constexpr unsigned S_Bold = 1, S_Mid = 2, S_Invert = 4, S_Disabled = 8, S_Click = 16, S_Right = 32, S_Selected = 64, S_Big = 128, S_Center = 256,
                   S_Mono = 512, S_Row = 1024, S_Path = 2048;
constexpr UINT_PTR T_QUEUE = 1, T_FLASH = 2, T_HEALTHY = 3, T_SAVE = 4, T_OPEN = 5, T_CLIP = 6, T_PENDING = 7;
constexpr WORD EN_ENTER = 0x7001, EN_ESCAPE = 0x7002, EN_LEFT = 0x7004;  // what an edit box tells the window (WM_COMMAND codes)
enum Kind { K_Text, K_Fill, K_Line, K_Progress, K_Thumb, K_Region, K_Frame, K_Button, K_Check, K_Box, K_Cell, K_WinBtn, K_Icon, K_Bar, K_Chip };
// K_Icon: a square icon button (value = Icon, S_Invert when its view is open; without S_Click a plain glyph, S_Big fills its box).
// K_Bar: the scroll thumb; it is dragged. K_Chip: a framed tag (a file's extension where a download shows its thumbnail).
// K_Line: a divider inside a control, or with S_Disabled a fainter separator. K_Frame: S_Selected while its text box has the focus.

struct Item {
    RECT r{};
    int kind = K_Text;
    unsigned style = 0;
    std::wstring text;
    std::function<void()> click, dbl;  // dbl: a double click (list rows: their main action)
    std::function<void(int)> wheel;  // K_Region: pixels up; other controls: steps
    std::function<void(int)> drag;   // K_Bar: the new scroll offset
    RECT run{};                      // K_Bar: where the thumb's top travels (top, bottom) and the largest offset (right)
    std::wstring tip;  // shown in the header's hint while the mouse is over the item (icon buttons)
    std::wstring data;  // S_Row: the link or path its menu copies
    HBITMAP bmp = nullptr;
    double value = 0;
    RECT clip{};
    bool clipped = false;
};

enum Edit { E_URLS, E_RANGE, E_SEGA, E_SEGB, E_CUSTOM, E_COUNT };
enum class Overlay { None, Log, Settings, History };

// A video of a link: what to download of it.
struct DlItem {
    YtEntry e;  // empty for a single video (DlGroup::info has it), so its index is 0
    bool checked = true;
    std::wstring from, to;  // the segment; empty: the whole video
    CutList cuts;           // the cut editor's parts to remove (then there is no segment)
    double cutLength = 0;   // the length of the video they were made on
};

using CancelFlag = std::shared_ptr<std::atomic<bool>>;

// The small copy of a link's video that the cut editor plays, fetched when its scissors are first clicked.
struct CutPreview {
    enum State { Loading, Ready, Failed } state = Loading;
    int percent = -1;
    std::wstring path, error;
    MediaInfo info;
    CancelFlag cancel = std::make_shared<std::atomic<bool>>(false);
};

struct DlGroup {
    uint64_t key = 0;
    int64_t order = 0;  // list position (newest first), carried into the tasks it starts
    std::wstring url;
    bool busy = true, playlist = false;
    bool loading = false;  // a playlist whose entries are still arriving
    CancelFlag cancel = std::make_shared<std::atomic<bool>>(false);  // stops its reading
    std::wstring error, hint, title;
    std::wstring note;  // a playlist read only in part: why
    YtInfo info;
    std::wstring infoFile;
    std::vector<DlItem> items;  // one for a single video, a playlist's entries otherwise
    bool ready() const { return !busy && error.empty(); }
    DlItem* item(int index) {
        for (auto& it : items)
            if (it.e.index == index) return &it;
        return nullptr;
    }
    std::wstring itemUrl(const DlItem& it) const;
    int checkedCount() const { return (int)std::count_if(items.begin(), items.end(), [](const DlItem& it) { return it.checked; }); }
};
std::wstring rangesText(const DlGroup& g);                 // checked entries by playlist number: "1-3,7"
bool applyRanges(DlGroup& g, const std::wstring& text);  // the range box back to checks

struct FileRow {
    uint64_t key = 0;
    int64_t order = 0;
    std::wstring path;
    MediaInfo info;
    bool busy = true;
    std::wstring error;
    RemuxSpec remux;
    CutList cuts;  // Convert: the parts to remove (the cut editor)
};

// One row of a section's list: an item not started yet (a link, a playlist entry, a file) or a task.
// Pending rows are keyed by their item (key, sub: -1 playlist head, 0 single, else the entry's playlist
// index); started ones by task id. A started item keeps its order, so it stays where it was.
struct RowId {
    uint64_t task = 0, key = 0;
    int sub = 0;
    bool empty() const { return !task && !key; }
    bool operator==(const RowId& o) const { return task == o.task && key == o.key && sub == o.sub; }
};

struct ListRow {
    enum Type { Pending, Head, Task } type = Pending;
    int idx = -1;    // group or file index (pending)
    int entry = -1;  // playlist entry position (pending), -1 single
    const TaskView* task = nullptr;
    int64_t order = 0;
    int sub = 0;
    RowId id;
};

// Links and files are read a few at a time; the rest wait here, on the UI thread, without a thread each.
struct Lane {
    static constexpr int kSlots = 4;
    int active = 0;
    std::deque<std::function<void()>> waiting;
};

// What a worker hands to the window.
struct WorkResult {
    // Entries: some of a playlist's, more may follow. Progress and Preview: a link's cut preview.
    enum Type { Nothing, Link, Entries, File, Progress, Preview } type = Nothing;
    uint64_t key = 0;
    Lane* slot = nullptr;  // the reading slot this gives back
    YtInfo info;
    bool playlist = false;
    std::wstring title;
    std::vector<YtEntry> entries;
    std::wstring infoFile, error, hint, note;
    MediaInfo media;
    std::wstring url, path;  // the preview's link and file
    int percent = -1;
    CancelFlag cancel;  // tells a preview from an earlier one of the same link
};

class MainWindow {
public:
    bool create(HINSTANCE inst, int show, const std::vector<std::wstring>& args);
    HWND hwnd() const { return hwnd_; }
    bool preTranslate(MSG& m);
    void openArgs(const std::vector<std::wstring>& args);

private:
    static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l);
    LRESULT handle(UINT m, WPARAM w, LPARAM l);
    void onCreate();
    void onDestroy();
    void applyUpdateIfIdle();
    void savePending();
    void pendingChanged() { SetTimer(hwnd_, T_PENDING, 1000, nullptr); }  // saved soon: a crash must not bring back what left the list
    void restorePending();
    void onPaint();
    void onSize();
    void onDpi(int dpi, const RECT* suggested);
    void applyTheme();

    // layout
    void relayout(bool full = false);
    void build();
    void buildHeader(RECT& area);
    void buildSection(RECT area);  // input bar, options, list head and the list of the current tab
    void buildDownloadOptions(int& y, const RECT& a);
    void buildConvertOptions(int& y, const RECT& a);
    void buildRemuxOptions(int& y, const RECT& a);
    int buildRow(const ListRow& r, int left, int right, int y, bool selected);  // returns its height
    int buildRowDetail(const ListRow& r, int left, int right, int y);         // the selected row's extra lines
    std::vector<ListRow> collectRows(int tab);
    void withRow(const RowId& id, const std::function<void(const ListRow&)>& fn);  // runs fn on the row if it is still listed
    void buildLog(RECT area);
    void buildSettings(RECT area);
    void buildHistory(RECT area);
    void buildPlan(RECT& area, const Plan& p, int& y);

    // item helpers
    Item& add(int kind, const RECT& r, const std::wstring& text = L"", unsigned style = 0);
    int tw(const std::wstring& s, unsigned style = 0);
    int S(int v) const { return scale(v, dpi_); }
    int text(int x, int y, const std::wstring& s, unsigned style = 0, int maxW = 0);
    int button(int x, int y, const std::wstring& label, std::function<void()> fn, unsigned style = 0, const std::wstring& tip = L"");
    int toggle(int x, int y, const std::wstring& label, bool on, std::function<void()> fn, const std::wstring& tip = L"");
    int toggle(int x, int y, const std::wstring& label, bool Settings::*option, const std::wstring& tip = L"");  // switches one of the settings
    // A labelled button with an icon right of the label, laid out right to left; returns its left edge.
    int iconButtonText(int right, int y, const std::wstring& label, int icon, std::function<void()> fn, unsigned style = 0, const std::wstring& tip = L"");
    int iconW() const { return S(19); }  // the glyph in a labelled button
    int check(int x, int y, bool on, std::function<void()> fn);  // a box without a label (list rows)
    HFONT fontFor(unsigned style) const;
    // A dropdown box; S_Disabled draws it greyed and inert (it keeps its place, so the layout does not jump).
    int choice(int x, int y, const std::wstring& label, const std::wstring& value, std::function<void()> open, std::function<void(int)> wheel = nullptr,
               int maxW = 0, unsigned style = 0);
    int seg(int x, int y, const std::vector<std::wstring>& opts, int sel, std::function<void(int)> fn);
    int iconButton(int x, int y, int icon, bool on, std::function<void()> fn, const std::wstring& tip = L"");  // returns the left edge (laid out right to left)
    int fieldLabel(int x, int y, const std::wstring& label, unsigned style = S_Mid);  // fixed label column; returns the control x
    int labelW() const { return S(130); }
    int checkBox() const { return S(20); }  // a checkbox square; toggles measure their width with it
    void scrollbar(const RECT& view, int offset, int content, std::function<void(int)> to);
    int sectionTitle(int x, int y, const std::wstring& title);  // bold title; returns its right edge
    void emptyState(const RECT& r, int icon, const std::wstring& line1, const std::wstring& line2 = L"");
    int segW(const std::vector<std::wstring>& opts);  // the width seg() takes, with the space after it
    void line(int left, int right, int& y, const std::wstring& s, unsigned style);  // a line of the dense text in details, plans and logs
    int headButton(int right, int y, const std::wstring& label, std::function<void()> fn, unsigned style = 0, const std::wstring& tip = L"");  // of a view's head, right to left
    void hline(int x0, int x1, int y);
    void region(const RECT& r, std::function<void(int)> wheel);  // a scroll area: the wheel arrives in pixels
    void placeEdit(Edit e, const RECT& r, bool frame = true);
    int rowIcon(int right, int top, int size, int icon, const std::wstring& tip, std::function<void()> fn);  // right to left; returns the left edge
    void beginClip(const RECT& r) { clip_ = r; clipping_ = true; }
    void endClip() { clipping_ = false; }
    // field: an inline caption and a dropdown, flowing left to right and wrapping to the control column.
    void field(int& x, int& y, int left, int right, const std::wstring& caption, const std::wstring& value, std::function<void()> open,
               std::function<void(int)> wheel = nullptr, unsigned style = 0);
    // The CHANNELS dropdown of every section: "source (5.1)" names what the items hold and keeps it; stereo and mono convert.
    void channelsField(int& x, int& y, int left, int right, int cur, const std::wstring& sources, bool enabled, std::function<void(int)> set);
    std::wstring sourceLayouts(int tab);  // the audio layouts of the selected item, else of every pending item: "5.1", "stereo, mono"
    // The SAVE TO dropdown of Convert and Remux: beside the source, or a folder.
    int saveToField(int x, int y, int maxW, std::wstring Settings::*dir);
    // A short mid-ink note at the end of an options row, when there is room for it.
    void rowNote(int x, int y, int right, const std::wstring& note);
    int fieldW(const std::wstring& caption, const std::wstring& value);
    // Opens a dropdown of `names` and hands the one picked to `set`.
    std::function<void()> list(std::vector<std::wstring> names, int checked, std::function<void(int)> set);
    int popup(const std::vector<std::wstring>& items, int checked);  // the app's own dropdown, under the clicked control
    int popup(const std::vector<std::wstring>& items, const std::vector<int>& checked);  // sectioned: one check per section
    // The PRESET row of Convert (built-in and saved presets) and Remux (saved ones): the dropdown, then buttons
    // for the saved preset in use (save changes, rename, delete, at startup) and "save as new".
    struct PresetRow {
        std::vector<std::wstring> builtin;
        int builtinOn = -1;
        std::vector<std::wstring> names;  // every saved preset
        std::vector<bool> same;           // whose options are the current ones
        std::wstring Settings::*last;     // the saved preset picked last
        std::wstring Settings::*startup;  // the preset the app starts with ("" = the options last used)
        std::function<void(int)> useBuiltin;
        std::function<void(const std::wstring&)> use, save, remove;  // save: create or overwrite with the current options
        std::function<void(const std::wstring&, const std::wstring&)> rename;
    };
    void presetRow(int& y, const RECT& a, PresetRow row);
    void presetMenu(const PresetRow& row, int savedOn);
    void savePresetAs(const PresetRow& row, const std::wstring& suggested);  // asks for the name under the clicked control
    int rowH() const { return fonts_.lineH; }
    int barH() const { return S(40); }  // the top bar: drag area, title, window buttons (Weekly-style chrome)
    int itemH() const { return rowH() * 2 + S(30); }  // a list row: two lines beside its thumbnail, with room above and below
    int denseH() const { return fonts_.denseH; }

    // actions
    void setTab(int t);
    void setOverlay(Overlay o);
    void toggleOverlay(Overlay o);
    void readHistory();
    void flash(const std::wstring& msg, UINT ms = 4000);
    void select(int tab, const RowId& id);  // also loads the segment boxes of a pending download
    // Pending items by key, nullptr once they are gone. Look them up again after anything modal.
    DlGroup* group(uint64_t key);
    FileRow* file(int tab, uint64_t key);
    std::vector<FileRow>& files(int tab) { return tab == 2 ? remux_ : conv_; }
    void removeRow(const ListRow& r);
    void removeGroup(uint64_t key);
    void removeFile(int tab, uint64_t key);
    void syncRange(uint64_t key);  // the range box follows checks changed elsewhere
    void startRow(const ListRow& r);  // starts one item (a playlist head starts its checked entries)
    void rowAction(const ListRow& r);  // double click or Enter on a row
    void startAll(int tab);
    void retryFailed(int tab);
    void clearList(int tab);  // asks, then removes every item and task of the section
    bool confirmPlaylist(const DlGroup& g);
    // Turns a link's checked items among its first `count` (or only the one with that index) into tasks, and takes them from the list.
    void takeItems(uint64_t key, size_t count, int only, const Settings& s, std::vector<NewTask>& out);
    NewTask fileTask(int tab, const FileRow& f, const Settings& s);
    bool fileReady(int tab, const FileRow& f);
    // What the current options do with an item, worked out once until the options or the item change.
    const Plan& plan(int tab, const FileRow& f);
    const Selection& picked(const DlGroup& g);
    void clearTrackChoices();  // Remux: every track back to what the options say
    void previewFile(const RowId& id);
    // The cut editor on a Convert file or a Download link, with every other one that can be cut a page away.
    void cutRow(const RowId& id);
    bool cuttable(const ListRow& r);
    void cutPreview(const RowId& id);  // Download: fetches the small copy first (again: stops fetching)
    void readPreview(const std::wstring& url, const std::wstring& infoFile, double duration, const CancelFlag& cancel);  // on a worker
    void dropPreviews();  // of links that are gone
    void setCuts(int tab, const RowId& id, const CutList& cuts, double length);
    // LOSSLESS or EXACT, whichever the output makes of a download's cut.
    static bool cutLossless(const Settings& s, const CutList& c) { return s.dlOut == DlOut::Original || s.dlOut == DlOut::AudioOriginal || (!dlOutIsAudio(s.dlOut) && c.lossless); }
    static std::wstring cutBrief(const std::wstring& brief, const CutList& c, const Settings& s);
    // The cut line in a row's details: edit, remove, and what it keeps.
    void cutLine(int left, int right, int y, const RowId& id, const CutList& cuts, double length, bool lossless);
    // CPU ONLY for one section, and the encoder it gives at the right end of the row when it fits.
    int cpuToggle(int x, int y, int right, bool Settings::*cpu, VCodec codec, RateMode rate);
    void clearFinishedPlaylists();
    void repairTools(bool rebuild);
    int64_t newOrder();
    void openUrl(const std::wstring& url);
    void openPath(const std::wstring& path);
    void spawn(std::function<void()> fn);  // a worker thread; finished ones are joined as new ones start
    void enqueue(Lane& lane, std::function<void()> read);  // `read` runs on a worker once the lane has a slot, and posts it back
    void pump(Lane& lane);
    void post(WorkResult&& r);  // from a worker
    void readLink(uint64_t key, const std::wstring& url, const CancelFlag& cancel);                          // on a worker
    void readFileInfo(uint64_t key, const std::wstring& path);                                               // on a worker
    void editMenu(HWND edit, LPARAM at);
    std::vector<std::wstring> linksIn(const std::wstring& text);  // without the playlist of a video link while auto-clear is on
    void analyzeUrls();                     // the link box: Enter
    void analyzeText(const std::wstring& t);  // pasted, dropped or passed on the command line
    bool pasteLinks(bool youtubeOnly = false);                      // Ctrl+V into the link box: true when the clipboard held links
    DlGroup& addLink(const std::wstring& url);            // one row, read in the background (no layout)
    FileRow& addFile(int tab, const std::wstring& path);
    void addFiles(const std::vector<std::wstring>& files, int tab);
    void pickFiles(int tab);
    std::vector<std::wstring> openFiles(const wchar_t* typeName, const wchar_t* spec, bool multi);
    // An inline text box over the clicked control (at least 160 px wide); Enter or leaving it commits, Esc cancels.
    void customValue(const std::wstring& initial, const RECT& at, std::function<void(const std::wstring&)> done);
    void commitCustom(bool ok);
    std::wstring editText(Edit e) const;
    std::wstring pickFolder(const std::wstring& initial);
    void saveSettingsNow();
    Settings settingsCopy();
    void updateSetting(const std::function<void(Settings&)>& f);
    void setOption(const std::function<void(Settings&)>& f);  // the same, and the layout that shows it
    EncoderCaps capsCopy();
    bool ask(const std::wstring& title, const std::wstring& text, const std::wstring& yes, const std::wstring& no);
    void onQueueNotify();
    void applyResults();
    void detectEncodersIfNeeded();
    void shell(const std::wstring& what, const std::wstring& args = L"");  // opens it as Explorer does
    void openFolder(const std::wstring& path);
    void copyText(const std::wstring& t);
    bool editFocused() const;
    int hitTest(POINT p, unsigned style = S_Click) const;  // S_Row: the list row there, whatever is drawn on it
    void click(int item);
    void setHover(POINT p);         // the mouse is there: repaints what lights up or goes out
    HCURSOR cursor() const;
    void rowMenu();                 // right click: the row's own buttons, by name
    bool scrollRegion(int pixels);  // the current view's scroll area, from the keyboard or a wheel beside it
    void applyHint();
    void refreshTasks();
    void refreshQueue();  // tasks changed: read them and lay out
    void scrollBy(int& offset, int delta, int maxOffset);

    HWND hwnd_ = nullptr;
    HINSTANCE inst_ = nullptr;
    HWND edits_[E_COUNT] = {};
    RECT editRects_[E_COUNT] = {};
    bool editPlaced_[E_COUNT] = {};
    int dpi_ = 96;
    Theme theme_;
    Fonts fonts_;
    HDC measureDc_ = nullptr;
    Picture backBmp_;
    HDC backDc_ = nullptr;
    SIZE backSize_{};
    std::vector<Item> items_, prev_;
    RECT clip_{};
    bool clipping_ = false;
    int hover_ = -1, hoverRow_ = -1, pressed_ = -1;
    bool listOpen_ = false;  // a list or menu is open: what it belongs to stays lit
    struct {
        bool on = false;
        int grab = 0;  // where on the thumb it was taken
        RECT run{};
        std::function<void(int)> to;
    } bar_;                  // the scroll thumb being dragged
    bool active_ = true;     // the window in front: its title is in full ink
    HWND back_ = nullptr;    // the text box that takes the focus when the window comes back to the front
    bool dim_ = false;       // a dialog is open over the window
    bool maxPressed_ = false;
    bool linkTyped_ = false;  // the link box holds something
    int dropOver_ = 0;       // what is being dragged over the window: 1 files, 2 a link
    WheelTravel travel_;
    POINT mouse_{-1, -1};
    RECT anchor_{};  // the control whose click is running (client coordinates), for dropdown placement
    bool anchorValid_ = false;
    RECT client_{};

    // state
    Settings settings_;
    std::mutex settingsMu_;
    Deps deps_;
    Queue queue_;
    AppUpdater updater_;
    EncoderCaps caps_;
    std::mutex capsMu_;
    std::atomic<bool> capsRunning_{false};
    Thumbs thumbs_;
    int tab_ = 0;
    Overlay overlay_ = Overlay::None;
    std::vector<DlGroup> groups_;
    std::vector<FileRow> conv_, remux_;
    RowId sel_[3];
    int listScroll_[3] = {};
    bool morePicture_ = false;
    bool reveal_ = false;            // scroll the selected row into view on the next layout
    std::vector<RowId> rowIds_;      // the current tab's rows in order (keyboard)
    uint64_t rangeKey_ = 0;          // the playlist whose head holds the range box
    std::vector<CustomPreset> presets_;
    std::vector<TaskView> tasks_;
    uint64_t selTask_ = 0;           // the selected row's task (log view)
    int64_t lastOrder_ = 0;
    std::wstring hoverTip_, hintDefault_;  // the header's hint: the hovered item's tip, else the last notice
    size_t hintIdx_ = SIZE_MAX;
    void setHint(const std::wstring& tip);
    std::string plansFor_[3];                // the options the plans below were made with, per tab
    std::map<uint64_t, Plan> plans_[3];      // Convert and Remux files by key
    std::map<uint64_t, Selection> picks_;    // single links by key
    Settings view_;     // the settings the current layout was built from
    RECT listView_{};   // the visible list (edits inside it are placed only when wholly visible)
    int logScroll_ = 0, settingsScroll_ = 0;  // pixels; the log counts from its end
    size_t logLines_ = 0;                     // lines at the last layout: new ones do not move what is being read
    bool logApp_ = false;
    int historyScroll_ = 0;
    std::vector<HistoryItem> history_;
    std::vector<char> historyFile_;  // is each entry's file still there: 0 not looked yet, 1 yes, 2 no
    std::wstring flash_;  // one-line notice in the header
    std::function<void(const std::wstring&)> customDone_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> queuePosted_{false};
    Lane linkLane_, fileLane_, previewLane_;
    std::map<std::wstring, CutPreview> previews_;  // by link
    RowId cutNext_;                                 // the row whose editor opens when its preview is here
    std::vector<std::wstring> openNext_;            // files and links from other launches, gathered for a moment
    std::mutex resMu_;
    std::vector<WorkResult> results_;
    struct Worker {
        std::thread t;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::vector<Worker> workers_;
    std::thread updateThread_;
    std::atomic<bool> updateBusy_{false};
    bool updateApplying_ = false;
    uint64_t nextKey_ = 1;
    ULONGLONG lastRefresh_ = 0;  // refreshQueue, at most ~8 times a second
    bool building_ = false;      // inside build(): relayout() is ignored
};

}  // namespace ea::ui
