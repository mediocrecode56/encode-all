// The cut editor: a modal, app-drawn timeline that steps through the files of Convert, or the videos of
// Download (from a small copy), one after another, for cutting many clips in one go. Play or scrub to find the frame, set one In and one Out (or split and remove
// parts in between). LOSSLESS cuts land on keyframes and copy every stream; EXACT cuts land on any frame and
// re-encode with the section's options. Every edit is kept as you go; the cut is made by "convert all" or
// "download all".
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
    uint64_t key = 0;  // the Convert file, or the Download link
    std::wstring path;
    MediaInfo info;
    CutList cuts;
    // Download: `path` is a small copy of the video. Its keyframes are not the download's, so LOSSLESS cuts
    // are placed freely and go to the nearest keyframe once the video is here.
    std::wstring title;  // shown instead of the file name
    bool preview = false;
    int sub = 0;  // the playlist entry
    enum Modes { Both, LosslessOnly, ExactOnly } modes = Both;  // what the output allows
};

// Opens at clips[start]; PageUp/PageDown or Enter move between the clips, and their cuts are edited in place.
void runCutEditor(HWND owner, std::vector<CutClip>& clips, int start, Deps& deps, const Theme& theme, const Fonts& fonts, int dpi);

}  // namespace ea::ui
