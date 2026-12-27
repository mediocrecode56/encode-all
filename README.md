# Encode All

A small, fast, native Windows app (C++ and Win32, 2.3 MB, no runtime) to download, convert and
remux video and audio with yt-dlp, FFmpeg and FFprobe. Paste a link or drop a file; it picks the
best source quality and tells you exactly what will happen before anything runs.

```
ENCODE ALL                                                                                _  []  X
[DOWNLOAD 2]  CONVERT   REMUX                                           (history) (log) (settings)
[ (link)  Paste links, or type one and press Enter                                 add links ]
VIDEO       [MP4|MOV|Original]  [H.264|H.265]  QUALITY [extreme|high|normal]
AUDIO ONLY  [MP3 320|WAV|Original]
SOUND       CHANNELS [source (5.1) v]
LINKS  [x] auto-clear playlists   1 ready (~812 MiB)  .  1 running   [clear all]  [pause all]  [download all 1 (v)]
[thumb]  A video title                          ~812 MiB    (cut) (v) (open) (folder) (x)
         03:12  .  2160p60 AV1 + Opus 5.1 -> MP4 H.264 + AAC
[thumb]  Another title                          48%  12 MB/s  00:41  (||) (open) (folder) (x)
         downloading  ________________
```

## Download
- Videos, playlists (entries appear as they are read, up to 10,000; thumbnails, durations, checkboxes, ranges like `1-5,8`, start one entry or all checked, even while the rest is still loading).
- **auto-clear playlists** (on by default): a YouTube video link that carries a playlist or a mix (`watch?v=...&list=...`) loses it before it shows in the link box, so only the video is added; a link to a playlist itself still lists it. Starting a playlist takes its unchecked entries out of the list, and once all of it is downloaded its videos leave too. Failed ones stay to be retried; files and History are never touched.
- The best source streams are always chosen and fetched bit-for-bit: highest resolution, then frame rate, then HDR, then codec (prefer H.264/AAC sources at equal quality if you like).
- **VIDEO**
  - **MP4**: then H.264 or H.265 + AAC 320 kb/s. QUALITY: **normal** (CRF 16 or the matching level of the graphics card, fast preset) is hard to tell from the source and encodes quickly; **high** and **extreme** (CRF 14 / 12, slow preset) take several times longer for the last bit. Encoded on the graphics card unless this section's **CPU only** is on (much slower, smaller files). Streams already in that codec (and AAC audio) are copied untouched.
  - **MOV**: the same video choices, with exact audio (copied, or PCM when MOV cannot hold it). Good for editing.
  - **Original**: the best quality exactly as it comes (VP9, AV1, Opus...), bit-for-bit.
- **AUDIO ONLY** (no video is downloaded): **MP3 320** (labelled lossy; MP3 cannot be bit-exact), **WAV** (exact decode), **Original** (the audio stream bit-for-bit).
- **SOUND**: CHANNELS shows what the link carries (mono, stereo, 5.1) and keeps it (**source**), or makes the audio **stereo** or **mono** for MP4, MOV, MP3 and WAV. Original outputs stay as they come.
- **Cut**: the scissors on a link or a playlist entry (or `Ctrl+K`) fetch a small copy of the video and open the same cut editor as Convert (see below). The full-quality video is then downloaded and cut:
  - **LOSSLESS** moves each cut to the nearest keyframe of the download (up to a few seconds away) and re-encodes nothing by itself. Original and its audio always cut this way.
  - **EXACT** cuts on the frame you picked and encodes the video. MP3 and WAV are always cut to the sample.
  - Other links whose small copy is already here are a page away in the editor. The small copies are deleted when their link goes or the app closes.
- Or type times (from/to in a link's details) to download only that part, quicker for a long video. It is cut at keyframes with stream copy, so it can start a little early rather than being re-encoded.
- Fast and resilient: 8 parallel fragments, retries, resumable `.part` files, automatic yt-dlp update and retry when a site changes, sign-in cookies from your browser for private or age-restricted videos.

## Convert
- Any input FFmpeg reads. Targets: H.264, H.265 (MP4 or MOV), DNxHR LB, SQ, HQ, HQX, 444 (MOV), copy video, FLAC, MP3, WAV.
- Encoder: automatically the fastest that works on your PC: NVENC, then Quick Sync, then AMF (each tested with a real encode), then software x264/x265. **CPU only** always uses x264/x265: slower, but the smallest file for a given quality. Convert and Download each have their own switch (Remux never encodes video); Settings > Encoding only picks which graphics encoder is used while it is off. Lossless stays on x264/x265.
- Quality per bit: an average or maximum bitrate with x264/x265 is encoded in two passes, so the bits go to the scenes that need them and the size lands on target. NVENC uses full-resolution multipass (except at the fast speeds, where it halves the speed), 32-frame lookahead, spatial and temporal adaptive quantisation and B-frame references where the GPU accepts them (tested at startup). H.265 from an 8-bit source encodes at 10-bit (Main 10): smaller at the same quality and no banding. No sharpening or other filters are ever added.
- **From Explorer**: select one or more media files, right-click and choose "Convert with Encode All" (on Windows 11 under "Show more options"); they open here. Settings > Windows turns the entry off; uninstalling removes it. `.ts` files have no entry (they are usually TypeScript): drop them in instead. Portable copies add it only when asked.
- Separate CRF and Mbps controls: quality or lossless, average bitrate target, or maximum video bitrate cap. The footer estimates the pending outputs. MP4 and MOV always use Faststart.
- Choose a portrait, landscape, source-aspect or custom canvas. Fit keeps the whole image, Fill crops to cover, Stretch changes proportions, and Centered crops or pads without zoom. Preview renders a random frame with the selected filters; it does not simulate compression or HDR playback.
- AAC, exact PCM or copied audio. MP4 never carries PCM (most players refuse it or play it slow and low): audio MP4 cannot copy becomes AAC, and PCM needs a MOV target. AAC is written at 48 or 44.1 kHz (players decode AAC up to 48 kHz), resampled with the SoX resampler; rounding to 16-bit is dithered. WAV, FLAC and MP3 hold one track; use a video target or Remux for multi-track input.
- Filters, each its own dropdown: PICTURE size (up to 8K or custom), frame rate, pixel format (8/10-bit, 4:2:0/4:2:2/4:4:4), deinterlace (auto, every frame, double rate), rotate or mirror, denoise, sharpen; SOUND channels (source, stereo or mono; the box names what the files hold, such as "source (5.1)"), loudness (-23, -16 or -14 LUFS), sample rate for audio files.
- Odd frame sizes, rotated phone clips, 192 kHz or surround audio are handled: the plan says what is cropped, turned, resampled or downmixed so the output always plays.
- Presets: lossless, max quality, balanced, compact, plus your own. The saved preset in use has buttons beside the box: **save changes** (once the options differ; the box says "edited"), **rename**, **delete** (asks first) and **at startup**; **save as new** keeps the current options under a new name.
- PICTURE keeps size and frame rate in view; pixel format, deinterlace, rotate, denoise and sharpen fold under "more options", which says how many of them are on.
- Every plan is labelled **STREAM COPY**, **LOSSLESS ENCODE** or **LOSSY ENCODE**, lists what happens to each stream, estimates the size (variable-bitrate estimates are marked), warns about bitrates above what the source needs, upscaling, bit-depth or chroma loss, and recommends Remux when the codec already matches.
- Metadata, chapters, colour tags and HDR10 mastering data are carried over.
- **Cut**: each file has its own cut. The scissors on a file's row (or `Ctrl+K`, or "cut" in its details) open the cut editor on that file, with every pending Convert file a page away, so a batch is cut in one pass and converted together:
  - Play it with sound (`Space`, or click the picture; `K` pauses, `L` plays); playback skips removed parts. Scrub the timeline to see the exact frame; Left/Right step a frame, Shift a second, Ctrl a keyframe; the wheel zooms.
  - `I` and `O` set the one In and one Out of the file at the playhead: a new In or Out replaces the old one. `Shift+I`/`Shift+O` jump to them. For more than one part, split at the playhead (`S`) and remove or keep parts (`Del`, or click them); `Backspace` deletes the nearest cut, `X` clears, `Ctrl+Z` undoes.
  - `Enter` moves to the next file (or finishes on the last), `PgUp`/`PgDn` go back and forth, `Esc` closes. Edits are kept per file; the row says what is kept, and the output is named `<file> (cut)`. The source is never changed.
  - **LOSSLESS** (the default): cuts land on keyframes (the ticks under the parts), and every stream is copied bit-for-bit into the same container. Nothing is re-encoded, the Convert options do not apply, and the output is the size of the kept parts. Cuts made before the keyframes are read are moved to the nearest keyframe when they arrive, or when the task runs. Audio is cut on its own packets, within half a packet of the picture (about 10 ms for AAC) and with no drift however many parts there are; PCM is cut to the sample. Subtitles keep their cues in the kept parts. Chapters are left out (the plan says so).
  - **EXACT**: cuts land on any frame. The video and audio are encoded with the Convert options (copy video cannot cut on a frame). Only the span from the first to the last kept part is decoded. Subtitles and chapters are left out.

## Remux
- Change container without re-encoding: MP4 or MOV.
- Audio: **Original** (copied bit-for-bit; where the container cannot hold a track, exact PCM in MOV and AAC in MP4), **Linear PCM** for every track (MOV only; exact, 16-bit, 24-bit or 32-bit float), or **AAC** 128/192/256/320k (labelled lossy; AAC tracks stay copied; surround gets a rate per channel).
- CHANNELS (as on Download and Convert): **source** keeps every track as it is; **stereo** or **mono** converts the tracks that differ (AAC in MP4, exact PCM in MOV). A track set to COPY stays bit-for-bit.
- Every track can be copied, decoded to PCM, encoded to AAC, converted to text subtitles, or excluded. Incompatibilities are listed before you start (with MOV or MP4 one click away when it keeps everything). Nothing is dropped silently.
- Presets: save the container, audio and channel options under a name; save changes, rename, delete or start with the one in use, as on Convert.

## One list per section
Each section has one list: what you added and what is running or finished, newest first. Every row
starts, pauses (the process tree is suspended), resumes, retries, cancels or removes itself, opens its
link or file and shows its folder; "download all" (convert all, remux all) starts everything that is ready. A click on a row shows
its details (plan, tracks, segment, result, log); a double click (or Enter) starts it, retries it or plays the result.
"retry failed" starts every failed task again, "clear all" empties the list after asking (files stay).
Items not started yet are still there after a restart. With Settings > Downloads > Auto-paste on (off by default), a YouTube
link copied in another app waits in the empty link box for Enter. Finished downloads are named after the video (and the segment, when there is one).

History lists every finished download: play it, show it, copy its path or link, download it again, or clear the whole list
(the files stay). Concurrency is per kind (Settings); tasks survive
restarts and updates.
Outputs are written under a temporary name and renamed only after every stream is checked against
the plan (codec, size, bit depth, chroma, channels, sample rate, duration) and the start, end and (for
long files) middle decode cleanly, as does every join of a cut;
existing files are never overwritten.

## Install and updates
- Run `EncodeAll-Setup-<version>.exe` (per user, no admin). First start downloads yt-dlp, FFmpeg and Deno from their official releases and verifies them; no Python, PATH or manual steps.
- Tools update in the background and never while a task uses them; the previous version is kept for rollback. Settings shows clickable tool warnings, Auto Repair and a report. Rebuild tools asks first and replaces only managed tool files, not your preferences, media, queue or history.
- Encode All updates itself from GitHub Releases (SHA-256 checked) checking at every start; a verified update restarts the app into the new version as soon as no task is running, waiting or paused (pending items come back); if a new version fails to start twice, the previous one comes back.
- Portable mode: put an empty file named `portable` next to `EncodeAll.exe`.

## Keys
`Ctrl+1/2/3` sections, `Enter` add the typed links, `Ctrl+Enter` download / convert / remux all, `Ctrl+O` add files, `Ctrl+V` paste links,
`Ctrl+L` log, `Ctrl+,` settings, `Up/Down/Home/End` select a row, `Enter` (or double click) start, retry or play the selected row,
`Space` start/pause/resume, `Ctrl+K` cut, `F5` retry, `Del` remove (cancel when running), `Esc` close panel.

## Build
Windows with MinGW-w64 GCC 13+, CMake and Ninja: `.\build.ps1 -Test`. `.\build.ps1 -Release` also needs Inno Setup 6.
Tests: `build\unit_tests.exe` (logic, under a second), `build\integration_tests.exe` (real media through every target and mode, and real downloads) and `tests\update-test.ps1` (self-update and rollback).

License: MIT. Third-party programs: see [THIRD_PARTY.md](THIRD_PARTY.md).
