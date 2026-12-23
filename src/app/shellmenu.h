// "Convert with Encode All" on Explorer's right-click menu for media files: one clip or a selection opens
// in Convert. Per user (HKCU, no admin), one key per media extension; Explorer starts the exe once per file
// and the running window gathers them.
#pragma once
#include <string>

namespace ea {

// Adds the menu (or points it at this exe), or removes it. Only writes what differs. Returns false when a
// key could not be written. Removing leaves an entry that belongs to another copy of the app alone.
// `root` is the registry path under HKCU that holds the per-extension keys (tests use their own).
bool setExplorerMenu(bool on, const std::wstring& exe, const std::wstring& root = L"Software\\Classes\\SystemFileAssociations");

}  // namespace ea
