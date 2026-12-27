// Theme, fonts, DPI and a tiny GDI painter. Monochrome by design (see BIBLE.md).
#pragma once
#include <windows.h>

#include <functional>
#include <memory>
#include <string>
#include <type_traits>

namespace ea::ui {

struct Theme {
    bool dark = true;
    // From the background up: faint (a hovered row), off (panels, the selected row), hover (a hovered control),
    // rule (separators), line (control frames), dim (disabled text), mid (labels, secondary text), ink.
    COLORREF bg, faint, off, hover, rule, line, dim, mid, ink;
    HBRUSH bgBrush = nullptr;
    void set(bool darkMode);
};

bool systemPrefersDark();
void applyDarkTitle(HWND h, bool dark);
void allowDarkMenus(bool dark);  // uxtheme preferred app mode, so native scroll bars and dialogs follow the theme

struct FreeBitmap {
    void operator()(HBITMAP b) const { DeleteObject(b); }
};
using Picture = std::unique_ptr<std::remove_pointer_t<HBITMAP>, FreeBitmap>;  // a bitmap that frees itself
Picture bitmapFromBgra(const void* pixels, int w, int h);  // a copy of packed 32-bit rows, top first; empty without memory
int textWidth(HDC dc, HFONT font, const std::wstring& s);
int wheelPixels(int line);  // how far one notch of the wheel scrolls, by the Windows setting, for lines of that height

// Line icons in the ink colour (no bitmaps, no colours).
// Anti-aliased (GDI+); the window glyphs (I_Min and after) keep whole-pixel strokes so they stay sharp.
enum Icon { I_History, I_Log, I_Settings, I_Close, I_Check, I_Chevron, I_Play, I_Pause, I_Retry, I_Folder, I_Open, I_Link, I_Plus,
            I_Download, I_Go, I_Cut, I_Min, I_Max, I_Restore, I_WinClose };

// Wheel travel kept between messages: touchpads and high-resolution wheels send fractions of a notch.
struct WheelTravel {
    int rest = 0;
    int steps(int delta, int unit = WHEEL_DELTA) {
        if ((delta > 0) != (rest > 0)) rest = 0;
        rest += delta;
        int n = rest / unit;
        rest -= n * unit;
        return n;
    }
};

struct Fonts {
    // Segoe UI for labels and controls; Consolas for technical lines (streams, plans, logs, numbers).
    HFONT normal = nullptr, bold = nullptr, big = nullptr, mono = nullptr, monoBold = nullptr;
    int charW = 6, lineH = 23, denseH = 17, textH = 16;  // denseH: monospace lists (plans, logs); textH: one Segoe UI line
    void create(int dpi);
    void destroy();
};

class Painter {
public:
    Painter(HDC dc, const Theme& t, const Fonts& f) : dc_(dc), t_(t), f_(f) { SetBkMode(dc, TRANSPARENT); }
    void fill(const RECT& r, COLORREF c);
    void frame(const RECT& r, COLORREF c);
    void hline(int x0, int x1, int y, COLORREF c);
    void vline(int x, int y0, int y1, COLORREF c);
    // Draws text clipped to r, vertically centred; returns the width used. Text that does not fit ends in an
    // ellipsis; with DT_PATH_ELLIPSIS a path loses its middle instead, so the file name stays.
    int text(const RECT& r, const std::wstring& s, COLORREF c, HFONT font = nullptr, UINT align = DT_LEFT);
    void veil(const RECT& r, COLORREF c, int percent);  // lays c over what is drawn there
    int measure(const std::wstring& s, HFONT font = nullptr);
    std::wstring fit(const std::wstring& s, int maxPx, HFONT font = nullptr);
    void bitmap(HBITMAP b, const RECT& r);
    // Draws icon k centred in r; size is the glyph box in pixels, stroke the line width (0: by the size).
    void icon(int k, const RECT& r, COLORREF c, int size, float stroke = 0);

private:
    HDC dc_;
    const Theme& t_;
    const Fonts& f_;
};

// The app's own windows over another one: menus, dialogs, the cut editor.
RECT workArea(HWND h);                           // of its monitor
RECT centredOver(HWND owner, int w, int h);      // kept inside that area
// Not shown yet. `proc` finds `self` in GWLP_USERDATA; it is not there for the messages of the creation itself.
HWND openPopup(HWND owner, const wchar_t* cls, const std::wstring& title, WNDPROC proc, DWORD exStyle, const RECT& r, void* self);
void beginModal(HWND owner, HWND dialog);
void endModal(HWND owner, HWND dialog);  // closes the dialog
bool nextMessage(MSG& m);                // for a modal loop; false when the app quits (the loops outside hear it too)
void paintBuffered(HWND h, const Theme& t, const Fonts& f, const std::function<void(Painter&, HDC, const RECT&)>& draw);  // WM_PAINT, without flicker

// Layout sizes are design units: 0.7 px at 96 dpi (owner's request, 2026-11-21: the UI 30% smaller).
// Fonts are sized separately (Fonts::create) so text stays readable.
constexpr int kUiScale = 70;
inline int scale(int v, int dpi) { return MulDiv(v, dpi * kUiScale, 96 * 100); }

}  // namespace ea::ui
