# Encode All: bible

Native Windows downloader, converter and remuxer around yt-dlp, FFmpeg and FFprobe. Layout and user-facing options: `README.md` and code.

## Rules (never break)
- The yt-dlp step is bit-for-bit: format IDs from `src/dl/ytdlp.cpp`, merged or remuxed with `-c copy` only (never `--recode-video`, `--force-keyframes-at-cuts`, `--audio-format` or filters).
- Every lossy step is labelled LOSSY; any filter, crop, downmix or depth/chroma drop makes a lossless encode LOSSY. Video already in the target codec is copied.
- CPU only is one switch per section that encodes video (`dlCpu`, `convertCpu`), never shared or app-wide; `Settings::gpu` only names the graphics encoder (Auto = `pickEncoder`). Runners read `c.settings.dlEncoder()`/`convertEncoder()`; the encoder is never a job option. A hardware failure retries once in software.
- Download "normal" must stay fast: `downloadVideo` (fast preset, no NVENC multipass, GPU level = CRF + 4, chosen with VMAF).
- Never overwrite: outputs go through `uniquePath` and a `.tmp` name, renamed only after `checkExpect` (every stream matches the plan), duration matches and start/end decode. Never drop a stream silently: list it in the plan.
- A download's working files are named `<title>.ea-<time>-<id>`, its alone: `discardDownload` deletes them on cancel (all) or removal (unfinished ones only), on the queue's thread. Never delete by a plain title.
- AAC rates via `aacKbpsFor`/`aacSampleRate`. 4:2:0, 4:2:2 and DNxHR crop odd sizes to even; rotation is applied before size math.
- Performance: no timers while idle, repaint only changed rectangles, FFmpeg at below-normal priority, all work off the UI thread. Runners read specs only through `RunCtx::spec()`/`specSet()`.
- UI: monochrome, no colours, no animation. Sizes are `S()` design units (`kUiScale`); fonts and icons are sized separately, never shrunk with the scale. Text widths are measured (`tw`). Every menu, dropdown and confirmation is the app's own (`src/ui/menu.cpp`), never native menus or `MessageBox`; only file pickers stay native. `relayout()` never nests (`building_`). Row actions look up their row by `RowId` (`withRow`). Grays have roles (`Theme`: `faint` row hover, `rule` separators, `line` frames, `dim` disabled, `mid` quiet text): pick by role, never a new shade. A list row is one `S_Row` item; scroll areas count pixels, not lines. The playlist RANGE speaks playlist numbers (`YtEntry::index`).
- Links are read streamed (`analyzeLink`: `-j --flat-playlist --lazy-playlist`, entries posted in batches, capped at `kPlaylistMax`), never as one `-J` document: a big playlist must show entries at once and never block the UI or the analysis slots.
- Text becomes links only through `linksIn` (auto-clear takes the playlist out of a video link there, before the box shows it). The clipboard is read a moment after it changes, never at once: the copying app fails otherwise.
- Whatever adds to or takes from the lists of items not started calls `pendingChanged()`; saved only at close, cleared items come back after a crash.
- Tests never share the app's data: `setDataDir(build\test-data...)` is the first line of each test `main` (the default folder is the owner's real one); never put a `portable` file in `build\`.
- Download cuts are made on a small preview (`buildPreviewArgs`, `cut-*` in the temp folder) whose keyframes are not the download's: `runDownload` snaps LOSSLESS cuts on the real file.
- Explorer's menu (`shellmenu.cpp`, HKCU) is written by the installed app at start: never from tests (own key) or a portable copy.
- Shared pieces, never a second copy: a stored struct names each field once in its `fields` function (`json::Save`/`json::Load`), so a new setting is one line there; a tool in use is held with `Hold`; bitmaps are `Picture`; the app's own windows go through `openPopup`, `beginModal`/`endModal` and `nextMessage` (`gfx.h`).
- UI items are found by key (`group`, `file`, `DlGroup::item`), again after anything modal; plans and format choices come from the caches (`plan`, `picked`), erased when the item changes. Links and files are read through a `Lane`, not a thread each.
- Updates never touch running tasks: tool swaps wait for idle, app updates are checked at every start and applied (restart in place) once nothing runs, waits or is paused. The project-root `EncodeAll.exe` is always the latest build (`build.ps1` renames a running one aside and checks the copied version). Tool swaps are atomic with leases.

## Dependencies (downloaded at first run, never bundled)
- yt-dlp (`SHA2-256SUMS`; nightly only after an extraction failure on stable), FFmpeg/FFprobe (`yt-dlp/FFmpeg-Builds`, `checksums.sha256`), Deno (`.sha256sum`, `extractHash`). Download, verify, unzip with System32 `tar.exe`, self-test, `current` → `previous`. No GitHub API.
- YouTube thumbnails: `mqdefault.jpg` only (sized `sqp=` ones can be WebP).
- Data: `%LOCALAPPDATA%\Encode All`; a `portable` file beside the exe keeps it in `data\`.

## Build and test
- `.\build.ps1` (WinLibs, CMake, Ninja from TOOLS; static) builds `build\EncodeAll.exe` and the tests and copies the exe to the root (always the latest; close it if running and rebuild). `-Release` stages `build\stage` and `dist\`.
- `build\unit_tests.exe` on every change (<1 s). `build\integration_tests.exe [--no-net]` (~5 min with network): real media, the matrix, live downloads; faster as four processes at once, `--part basic|cut|matrix|net`. Odd-size fixtures use `testsrc`, not `testsrc2`.
- Interface-only change (owner): unit tests and a look at the screens in WinTest are enough, with no new tests; say the integration suite was not run.
- `tests\update-test.ps1`: fake 9.9.9 update served locally; pipe GUI-exe calls to `Out-Null`.
- GUI checks in WinTest: `launch encodeall` (fixture `build\stage`; guest has network and NVENC/QSV). Open dropdowns are separate `EncodeAllMenu` windows: screenshot with `--window`. Open a file with `exec` of the guest's `EncodeAll.exe <file>`.

## Release
- Version: `src/version.h` (`EA_VERSION`, `EA_VERSION_W`, `EA_VERSION_NUM`) and CHANGELOG.md.
- Steps: `.\build.ps1 -Release`, unit, integration and update tests, WinTest launch check, CHANGELOG, commit, tag `v<version>`, `git push origin main v<version>` (owner's yes). GitHub Actions `release.yml` builds and uploads Setup, win64 zip and `SHA256SUMS` to public `mediocrecode56/encode-all`; confirm it is not a draft and has all three.
- App update: verified zip, exe renamed `.old`, new one started in its place once the queue is idle; a third unhealthy start restores `.old`.
