# Changelog

## 1.0.11 - 2026-12-13
- Updates arrive when you open the app: it checks for a new version at every start (it checked at most every 6 hours, so a release published after the last check waited for a later start), and once the update is downloaded and verified it restarts into the new version as soon as no task is running, waiting or paused; pending rows and the queue come back. With work in the queue, it waits until the queue is idle. A version that failed to start and was rolled back is never downloaded again, so a broken release cannot loop.
- Build: the project-root EncodeAll.exe is always the latest build. A running copy is renamed aside instead of being left at the old version, and the build fails if the copy does not report the new version.

## 1.0.10 - 2026-12-13
- Audio fix (slow, low-pitched sound): a source with 192 kHz PCM converted to MP4 kept its PCM, written as MP4 `ipcm`. FFmpeg writes it correctly, but most players refuse PCM in MP4 or play it at the wrong rate, so it sounded slowed down and dark. MP4 now never carries PCM: audio MP4 cannot copy becomes AAC (labelled lossy) in Convert, Remux and downloads, and PCM needs MOV (picking PCM on an MP4 target, or Remux's Linear PCM, switches to MOV and says so). AAC is written at 48 or 44.1 kHz: rates above 48 kHz (which AAC players do not decode) are resampled, so 88.2/96/176.4/192 kHz no longer reach an AAC track. Surround layouts AAC cannot name exactly (5.1(side)) are kept as AAC 5.1 with every channel, with a note; MOV keeps them exactly.
- Audio processing: every resample uses the SoX resampler at 28-bit precision (FFmpeg's default resampler was used before); rounding to 16-bit (WAV, FLAC, PCM) adds triangular dither instead of truncating. The plan line no longer says "loudness" when only a resample was planned.
- Video quality per bit (measured with VMAF on a 4K ProRes clip at 6 Mb/s): an average or maximum bitrate with x264/x265 now encodes in two passes (x265 one-pass overshot the target by 70%; two-pass lands on it with a better score). NVENC adds full-resolution multipass, 32-frame lookahead, spatial and temporal adaptive quantisation and B-frame references where the startup probe accepts them (+1.5 VMAF at a smaller size); the probe reruns once for this. H.265 from an 8-bit 4:2:0 source encodes at 10-bit (Main 10), which is smaller at the same quality and avoids banding. Nothing is sharpened or filtered beyond what you pick.
- CPU only: a toggle on the Convert options uses x264/x265 instead of the graphics card (the app-wide Encoding setting, also in Settings): slower, but the smallest file for a given quality.
- Presets: the saved preset in use has its own buttons beside the PRESET box: save changes (the box says "edited" once the options differ), rename, delete (asks first) and at startup; "save as new" asks before replacing a preset of the same name. The dropdown only picks presets now. Both Convert and Remux. The built-in lossless preset picks MOV, so audio MP4 cannot copy stays exact.
- Tests: unit checks for the 192 kHz PCM case in Convert and Remux, AAC rates, dither, two-pass arguments, tuned NVENC and 10-bit H.265; integration cases that encode the 192 kHz PCM clip two-pass to MP4 and check the 1 kHz test tone still plays at 1 kHz, Remux of it to MP4, and 16-bit dithered WAV.

## 1.0.9 - 2026-12-11
- Playlists load at once: entries appear in the list as yt-dlp reads each page (`-j --flat-playlist --lazy-playlist`), instead of after the whole playlist was fetched as one document. A channel of 7,000 videos showed nothing for about 90 s; its first entries now come in about 2 s, the rest in batches a few times a second. Reading stopped after 3 minutes before, so very long playlists failed outright.
- Large playlists: up to 10,000 entries are read, and the head says so when there are more. While a playlist is still being read its head says "reading…" and has a "stop reading" button that keeps what was read; entries can be checked and started meanwhile (new entries follow the checks: checked while every entry so far is), and the start confirmation says the rest is still loading. Removing the playlist or clearing the list stops its reading. A playlist cut short (stopped, a yt-dlp error, the app closing) keeps its entries and says why. A long playlist no longer holds one of the four analysis slots, so other links are read alongside it. Lines of any length are read whole (a single video's info can pass 1 MiB).
- Fixes: links, files and tasks no longer wait forever for a tool whose install failed (offline first run, a failed download); they fail with the reason, to retry once the tool is installed. A link analysed long before it was started is read again when it is started, as its format links expire (the age came from the start, not the analysis). Playlist entries that an extractor returns in full now download their page, not a raw media URL. Entries arriving no longer rewrite the RANGE box while it is being typed in.
- Tests: unit checks for the streamed lines (flat and full entries, single videos, live streams, the 10,000 cap, lines over 1 MiB, an empty answer, canceling) and the analysis arguments; integration checks that a 7,000-video channel streams its first entries within 20 s and that a single video still reads as one info document.

## 1.0.8 - 2026-12-09
- History: a "clear history" button (asks first; the files stay). Each entry can be played, shown in its folder, have its path or link copied, or be downloaded again.
- Faster to use: a double click (or Enter) on a row starts it, retries it or plays the finished file; Home/End jump through the list; "retry failed" restarts every failed task of a section; "clear all" empties a list after asking. Hovering a row says what the keyboard and a double click do. The log is back in the header (Ctrl+L still works). Empty lists show the shortcuts.
- Links: a YouTube link copied in another app waits in the empty link box for Enter (never added by itself, and never the app's own copies); Ctrl+V and "add links" put pasted links in the box for a look first. Playlist starts show a count and sample titles before they queue.
- Items not started yet (links, playlist selections and segments, files and their track choices) survive a normal restart.
- Downloads: finished files are named after the video, without the [id] suffix (with the segment, as in "Title (1.30-2.00)"); the original kept beside a converted file gets the same clean name. Download settings apply when a task actually starts. Size estimates follow the output (MP3, WAV, re-encoded MP4) and the segment. File names that Windows reserves (CON, NUL...) get a leading underscore.
- Convert and Remux: one PRESET dropdown each (built-in and saved presets, save, delete, and the preset to start with); Remux presets can now be deleted, and both boxes show a saved preset by name while the options match it. Convert's rarer PICTURE options fold under "more options", which says how many are on; "clear" stays in view. Preview sits at the top right. File rows show Windows thumbnails, loaded off the UI thread.
- Fixes: temporary encode files are unique per task, so two tasks writing the same name never meet; the back buffer is freed after it leaves the DC.
- Cleanup: one preset menu for both sections (the convert preset index state is gone), unused right-click plumbing and a duplicated pixel format list removed, the pending-items and settings code reformatted. Tests: download names, YouTube link detection and history clearing.

## 1.0.7 - 2026-11-23
- First published release since 1.0.5: it also carries everything in 1.0.6 (conversion preview and canvases, CRF/Mbps controls, audio track integrity, Auto Repair), listed below.
- Audio channels in every section: Download, Convert and Remux each have a SOUND row with CHANNELS. The box names what the source holds ("source (5.1)", "source (stereo, mono)" for several files, the selected one first) and keeps it, or makes every audio track stereo or mono. Downmixes use FFmpeg's standard matrix; mono to stereo copies the channel to both sides (no level drop). A track that changes is re-encoded and labelled lossy (AAC in MP4, exact PCM in MOV, the target codec for audio files); a track already at that count is not touched.
  - Download: MP4, MOV, MP3 and WAV (Original stays as it comes, and the box says so). Rows show the source's channels ("AAC stereo", "Opus 5.1") and what they become ("→ MP4 AAC mono").
  - Convert: mono sources can now become stereo (before, CHANNELS only downmixed).
  - Remux: tracks that change become AAC in MP4 (or with AUDIO on AAC) and exact PCM in MOV; a track set to COPY in its details stays bit-for-bit. The track list shows the result ("AAC 256k stereo").
- UI: Convert's PICTURE lines stay in place for every target, greyed when the video is not encoded, so the list no longer jumps when you switch to an audio or copy target. Greyed dropdowns for options that do not apply. One SOUND row per section with CHANNELS in the same place; row notes share one style.
- Downloads: a stream refused with HTTP 403 (YouTube does this now and then) is read again with fresh URLs and retried twice, instead of failing when yt-dlp is already current. Found by the integration run on 1.0.6.
- Cleanup: one helper builds the Remux spec from the settings (it was copied in four places), unused helpers and fields removed (`containerFromName`, `padRight`, `icontains`, `hasAudioFilters`, three window fields).
- Tests: unit checks for channel plans (downmix, mono to stereo, copy when unchanged, Remux overrides, download selection); integration cases for Remux to stereo and mono, mono to stereo WAV and MP3, FLAC mono, and MP3 and MP4 downloads mixed to mono. The bit-identity check's own reference fetch retries a YouTube 403 too.

## 1.0.6 - 2026-11-22
- Convert: portrait and landscape canvases, custom resolutions, Fit, Fill, Stretch and Centered, and a random-frame preview rendered with the conversion's filters. MP4 and MOV always use Faststart.
- Separate CRF and Mbps controls, with average targets and maximum video bitrate caps. Convert shows an estimated total for pending files and identifies content-dependent estimates.
- Convert and Remux verify audio counts, layouts and language, keep track order and names where supported, and use copy or exact PCM when AAC would change the layout. Single-track audio targets refuse multi-track input rather than selecting one silently.
- Settings: clickable tool warnings, background Auto Repair, a repair report, and a confirmed clean reinstall of managed tools. Replacements are verified and staged without interrupting running tasks. Removed the top tool-status indicator and redundant file-picker label.

## 1.0.5 - 2026-11-21
- Output integrity: before a file gets its name, every stream is checked against the plan (type, codec, size, bit depth, chroma, channels, sample rate) and the start and end of the file must decode. A mismatch fails the task and keeps nothing. Found and fixed with this:
  - odd frame sizes (321x241): x264 and x265 refused them at 4:2:0 and silently rounded them at 4:2:2, and DNxHR silently dropped a row. 4:2:0, 4:2:2 and DNxHR now crop to even sides and say so; 4:4:4 keeps odd sizes;
  - rotated phone clips: resizing used the stored sides, so "720p" of a portrait clip came out distorted. The rotation is applied first;
  - MP3 from 5.1 or 96/192 kHz sources failed: MP3 is now stereo at most and 48 kHz at most, resampled and downmixed with a note;
  - AAC from 192 kHz sources failed: it now uses a rate AAC stores (48 or 44.1 kHz). AAC bitrates follow the channel count (mono half, 5.1 a quarter per channel), so mono no longer asks for more than AAC can carry;
  - a lossless encode with a resize, frame rate, crop, bit depth or chroma change was labelled LOSSLESS; it is LOSSY now;
  - FLAC, MP3 and WAV outputs were never labelled lossless or lossy (always COPY); a 32-bit float WAV of a 24-bit source is exact and labelled so.
  - a decoder crash during that check (seen on this unstable test PC: a good 4K file crashed one decode in five) gets one more try, so a good file is never thrown away; a real decode error still fails.
- Remux: audio can now be converted to AAC, 128, 192, 256 or 320k (labelled lossy; AAC tracks stay copied). Each track's menu has it too.
- Convert filters, each in its own dropdown: PICTURE (size up to 8K or custom, frame rate up to 120 or custom, 8/10-bit 4:2:0/4:2:2/4:4:4, deinterlace, rotate or mirror, denoise, sharpen) and SOUND (stereo or mono downmix, loudness -23/-16/-14 LUFS, sample rate for audio files), with "clear" per row. Audio filters re-encode only the tracks they change; loudness keeps the source sample rate.
- "start all" is now "download all" (convert all, remux all) with its icon; downloads start with a download icon, files with an arrow (play only resumes).
- Rows: more room above, below and between the icons, larger thumbnails, and a short second line ("H.264 1080p60 · AAC stereo · 03:21 · 183 MiB"; for links "1080p60 VP9 + Opus → MP4 H.264 CRF 16 + AAC"). The full plan and log stay in the row's details.
- Fixes: dropping a big folder started one FFprobe per file at once (now four at a time) and listed non-media files (now skipped; an empty drop says so); a probe could see FFmpeg swapped by an update mid-way; the exe carried two manifests (WinLibs' default and ours), now only ours.
- Tests: an integration matrix of edge-case sources (odd sizes, rotation, 10-bit 4:2:2, interlaced, 5.1, 192 kHz, Opus/FLAC/ASS/SRT/chapters, VP9, ALAC with cover) through every Convert target, audio mode and filter, the fastest encoder and every Remux mode; each output is probed independently and decoded end to end.

## 1.0.4 - 2026-11-21
- Readability: text is 13 px Segoe UI and 12 px Consolas (was 12 and 11), the title 17 px; icons are about a third larger (row actions, header, bar), with bigger checkboxes, dropdown marks and window buttons. Thumbnails are larger. Spacing keeps the compact scale, so the window stays as small as 1.0.3.
- Labels no longer cut off: the label column fits "AUDIO ONLY", the download toggles (metadata, chapters...) measure their own checkbox, and Settings gives its labels and notes more room.
- Fix: the playlist RANGE box counts by the playlist numbers the rows show. Before, after an entry was started or removed, "5-10" picked the wrong entries. Entries without a playlist number get their position.
- Space on a failed or canceled task retries it (as its row's button does).

## 1.0.3 - 2026-11-21
- No more queue panel: every section works the same way. A bar at the top takes links (Download; every link on the clipboard is read at once) or files (Convert, Remux: click or drop), the options sit under it, and one list holds each item before and after it starts, newest first. Each row has its own actions: start (or pause, resume, retry), open the link or play the file, show its folder, remove or cancel. "start all" at the top right starts everything that is ready (Ctrl+Enter); pause all, resume all and clear finished act on that section only. A started item stays where it was and keeps its thumbnail.
- A click on a row unfolds its details under it: the segment boxes of a link, the plan and source streams of a conversion, the tracks of a remux, or the result, error, output, log and play/convert/remux of a task. Up/Down select rows, Space starts, pauses or resumes, Delete removes.
- 30% smaller: every size is 0.7 of what it was (fonts 12 px Segoe UI and 11 px Consolas), the window opens at 900x640 and can shrink further.
- Polish: line icons for start, pause, retry, open, folder, link and add; icon buttons name themselves in the header's hint line; section tabs show how many of their tasks are active; files show their extension where downloads show a thumbnail; a hairline progress bar under running rows.
- Removed: the sliding queue animation (there is no queue to slide), the checkboxes on single links and files (each row has its own start and remove).
- Fixes: "start all" no longer drops a playlist whose entries are all unchecked; the playlist range box follows the all/none buttons and the entry checkboxes; the encoder check flag is now thread-safe; a layout can no longer start inside another (an edit's change notice during a layout).
- Cleanup: the queue's own view, its sort and its animation code are gone; one row builder serves all three sections.

## 1.0.2 - 2026-11-21
- Convert: target, quality, speed, audio and filters (size, frame rate, pixel format, one sectioned list) sit in one TARGET row of identical dropdowns, wrapping on narrow windows; subtitles and faststart moved to the SAVE TO row (as on Download) with the encoder at its right. Presets: the four built-ins, then one dropdown to pick, save or delete your own (the dead "custom" cell and the separate save button are gone). Target and MP3 lists are grouped under section titles.
- Remux: container and audio in one row.
- Settings: the queue slides away when Settings opens and back when it closes (160 ms, no flicker; nothing else moves).
- Quitting with running tasks asks in the app's own dialog instead of a Windows message box; edit boxes use the app's own cut/copy/paste menu; the cookies file uses the same file dialog as Add files.
- Icons are anti-aliased with whole-pixel strokes, so the clock, gear and close marks are smooth and the window buttons stay sharp at every scale.
- Fixes: removing a link or file no longer loses or shifts the selection; the playlist range box shows the selected playlist's own range; "check now" never freezes the window while the startup update check waits; finished background threads are released as new ones start (they piled up until exit); text clipped to a negative width no longer spills over its neighbours; the log view repaints only changed lines.
- Cleanup: one helper for notices and one for the file dialog, a dead `.tmp.reserve` delete removed, singular and plural messages ("1 download queued").

## 1.0.1 - 2026-11-20
- Encoder: every encode picks the fastest encoder that works on this PC (NVENC, Quick Sync, AMF, then x264/x265), downloads included. The choice moved out of Convert into Settings (Encoding); presets no longer pin an encoder. Convert shows which encoder will run.
- Remux: MP4 or MOV (MKV removed). New audio choice: Original (copied) or Linear PCM for every track, exact or 16-bit, 24-bit or 32-bit float. AAC is no longer a Remux option.
- Clean log and queue: the integration tests now keep their own data folder (`build	est-data`), so the app no longer shows test tasks, history and log lines; the app log no longer records each start.
- Dropdowns and menus are drawn by the app itself (theme, fonts, check mark, keyboard and wheel), opened under the control instead of at the mouse.
- History, log and settings are icons at the right of the DOWNLOAD / CONVERT / REMUX row. Settings has sections with a label column and short notes; the log sits on a panel with dimmed times; history has WHEN / TITLE / FILE columns and an empty state.
- Every build also copies `EncodeAll.exe` to the project folder, so the latest version is always there to run.
- Polish: one label column for every row, scroll marks on all lists, empty states that say what to do, remove buttons as icons, track actions as dropdowns, file counts beside the action buttons, more even spacing.

## 1.0.0 - 2026-11-20
- First release: Download (yt-dlp; best streams fetched bit-for-bit; MP4 or MOV with H.264/H.265 at CRF 12/14/16, Original as it comes, audio-only MP3 320/WAV/Original; playlists with thumbnails, ranges and segments), Convert (H.264, H.265, DNxHR LB to 444, FLAC, MP3, WAV; NVENC, Quick Sync, AMF with software fallback), Remux (per-track copy, PCM, AAC, text or exclude, with container advice).
- One queue with pause, resume, cancel, retry, per-kind concurrency and persistence across restarts.
- Tools install and update themselves from official releases, verified by SHA-256, with rollback.
- Self-update through GitHub Releases with automatic recovery from a failed start.
- Monochrome interface: Segoe UI with boxed controls, Consolas for technical detail, dark and light themes, per-monitor DPI.
