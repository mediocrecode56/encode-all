// Entry point: --version for the updater's self-test, single instance, update guard, message loop.
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <cstdio>
#include <string>
#include <vector>

#include "../app/appupdate.h"
#include "../app/settings.h"
#include "../app/shellmenu.h"
#include "../core/util.h"
#include "../version.h"
#include "window.h"

using namespace ea;

static void attachConsoleOut(const char* text) {
    // GUI exe: write to an inherited stdout (pipes from the updater) or the parent console.
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!h || h == INVALID_HANDLE_VALUE) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) h = GetStdHandle(STD_OUTPUT_HANDLE);
    }
    if (h && h != INVALID_HANDLE_VALUE) {
        DWORD w;
        WriteFile(h, text, (DWORD)strlen(text), &w, nullptr);
    }
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args;
    bool relaunched = false;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        if (a == L"--version") {
            attachConsoleOut(EA_VERSION "\n");
            return 0;
        }
        if (a == L"--update-now") {  // scripted update check (tests/update-test.ps1)
            AppUpdater u;
            std::atomic<bool> stop{false};
            u.checkAndStage(stop);
            UpdateState st = u.state();
            std::string msg = narrow(st.staged ? L"staged " + st.stagedVersion : st.error.empty() ? st.status : st.error) + "\n";
            attachConsoleOut(msg.c_str());
            return st.staged ? 0 : st.error.empty() ? 1 : 2;
        }
        if (a == L"--startup-check") {  // the start-up guard alone, without a window (update test)
            return AppUpdater::startupGuard(false) ? 3 : 0;
        }
        if (a == L"--remove-explorer-menu") return setExplorerMenu(false, exePath()) ? 0 : 1;  // the uninstaller
        if (a == L"--relaunched") {
            relaunched = true;
            continue;
        }
        // Another window may take it, with its own current folder.
        if (wchar_t full[32768]; a.size() < 32768 && (fileExists(a) || dirExists(a)) && GetFullPathNameW(a.c_str(), 32768, full, nullptr)) a = full;
        args.push_back(a);
    }
    LocalFree(argv);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // One window: a second launch hands its files/links to the first one. Explorer starts one process per
    // selected file, so the first may not have its window yet, or an old one may still be closing: keep
    // looking for a while, for a window to hand over to or for the turn to be the first.
    HANDLE mutex = nullptr;
    for (int attempt = 0; attempt < 200; attempt++) {
        mutex = CreateMutexW(nullptr, TRUE, L"Local\\EncodeAll.SingleInstance");
        if (GetLastError() != ERROR_ALREADY_EXISTS) break;
        if (mutex) CloseHandle(mutex);
        mutex = nullptr;
        HWND other = relaunched ? nullptr : FindWindowW(L"EncodeAllMain", nullptr);  // after an update the old window is closing
        if (other) {
            std::wstring joined;
            for (auto& a : args) joined += a + L'\n';
            COPYDATASTRUCT cd{0xEA01, (DWORD)(joined.size() * sizeof(wchar_t)), (void*)joined.c_str()};
            DWORD_PTR taken = 0;
            if (SendMessageTimeoutW(other, WM_COPYDATA, 0, (LPARAM)&cd, SMTO_ABORTIFHUNG, 10000, &taken) && taken) {
                if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
                SetForegroundWindow(GetLastActivePopup(other));  // a dialog of its own (the cut editor) stays in front
                return 0;
            }
        }
        Sleep(100);
    }
    if (!mutex) return 0;
    if (AppUpdater::startupGuard()) return 0;
    OleInitialize(nullptr);  // COM for the file dialogs, OLE for drag and drop
    ui::MainWindow win;
    if (!win.create(inst, show, args)) {
        MessageBoxW(nullptr, L"Could not create the window.", L"Encode All", MB_ICONERROR);
        return 1;
    }
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (win.preTranslate(m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    OleUninitialize();
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return 0;
}
