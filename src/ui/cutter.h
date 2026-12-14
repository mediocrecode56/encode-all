// The cut editor: a modal, app-drawn timeline that steps through the Convert files one after another, for
// cutting many clips in one go. Play or scrub to find the frame, set one In and one Out (or split and remove
// parts in between). LOSSLESS cuts land on keyframes and copy every stream; EXACT cuts land on any frame and
// re-encode with the Convert options. Every edit is kept as you go; the files are cut by "convert all".
#pragma once
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

#include "../app/deps.h"
#include "../media/cut.h"
#include "gfx.h"

namespace ea::ui {

struct CutClip {
    uint64_t key = 0;  // the Convert row
    std::wstring path;
    MediaInfo info;
    CutList cuts;
};

// Opens at clips[start]; PageUp/PageDown or Enter move between the clips, and their cuts are edited in place.
void runCutEditor(HWND owner, std::vector<CutClip>& clips, int start, Deps& deps, const Theme& theme, const Fonts& fonts, int dpi);

}  // namespace ea::ui
