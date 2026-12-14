// The cut editor: a modal, app-drawn timeline over one file. Scrub to see the exact frame, split it into
// parts, remove the parts to drop. LOSSLESS cuts land on keyframes and copy every stream; EXACT cuts land on
// any frame and re-encode with the Convert options.
#pragma once
#include <windows.h>

#include <string>

#include "../app/deps.h"
#include "../media/cut.h"
#include "gfx.h"

namespace ea::ui {

// Edits `cuts` in place; true when the user applied (cuts may then be inactive: nothing removed).
bool runCutEditor(HWND owner, const std::wstring& path, const MediaInfo& info, CutList& cuts, Deps& deps, const Theme& theme, const Fonts& fonts, int dpi);

}  // namespace ea::ui
