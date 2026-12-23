#include "shellmenu.h"

#include <windows.h>
#include <shlobj.h>

#include "../core/util.h"
#include "../media/probe.h"

namespace ea {

static const wchar_t* kVerb = L"\\shell\\EncodeAll.Convert";

static std::wstring readValue(const std::wstring& key, const wchar_t* name) {
    wchar_t buf[2048];
    DWORD size = sizeof buf;
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return L"";
    return buf;
}

static bool writeValue(const std::wstring& key, const wchar_t* name, const std::wstring& value, bool& changed) {
    if (readValue(key, name) == value) return true;
    changed = true;
    return RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_SZ, value.c_str(), (DWORD)((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

bool setExplorerMenu(bool on, const std::wstring& exe, const std::wstring& root) {
    const std::wstring command = L"\"" + exe + L"\" \"%1\"";
    bool ok = true, changed = false;
    for (auto ext : mediaExtensions()) {
        if (std::wstring(ext) == L".ts") continue;  // far more often a TypeScript source than an MPEG stream
        const std::wstring type = root + L"\\" + ext, key = type + kVerb;
        if (on) {
            ok &= writeValue(key + L"\\command", nullptr, command, changed);
            ok &= writeValue(key, nullptr, L"Convert with Encode All", changed);
            ok &= writeValue(key, L"Icon", L"\"" + exe + L"\",0", changed);
            ok &= writeValue(key, L"MultiSelectModel", L"Player", changed);  // offered for any number of files
        } else if (lower(readValue(key + L"\\command", nullptr)) == lower(command)) {
            changed = true;
            ok &= RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str()) == ERROR_SUCCESS;
            // The parents go too when this left them empty (RegDeleteKey refuses a key that still has subkeys).
            DWORD values = 0;
            for (const std::wstring& up : {type + L"\\shell", type}) {
                HKEY h;
                if (RegOpenKeyExW(HKEY_CURRENT_USER, up.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) break;
                DWORD subkeys = 0;
                RegQueryInfoKeyW(h, nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr);
                RegCloseKey(h);
                if (subkeys || values || RegDeleteKeyW(HKEY_CURRENT_USER, up.c_str()) != ERROR_SUCCESS) break;
            }
        }
    }
    if (changed && root.find(L"SystemFileAssociations") != std::wstring::npos) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok;
}

}  // namespace ea
