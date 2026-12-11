// Reading a link with yt-dlp, streamed: a playlist's entries arrive in batches while yt-dlp pages
// through it, so a long playlist shows up at once and a huge one never blocks anything.
#pragma once
#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "../core/process.h"
#include "ytdlp.h"

namespace ea {

constexpr int kPlaylistMax = 10000;  // entries read from one playlist; the rest are left out, and said so

struct AnalyzeResult {
    bool started = false;
    bool video = false;      // a single video: info and infoJson are set
    YtInfo info;
    std::string infoJson;    // its -j line, for the download's --load-info-json
    std::string playlistTitle;
    int entries = 0;         // entries handed to onEntries
    bool capped = false;     // stopped at kPlaylistMax
    bool stalled = false;    // yt-dlp went silent for too long and was stopped
    bool canceled = false;
    int code = -1;
    std::wstring error, hint;  // error: nothing usable came back
    std::wstring note;         // a playlist that ended early: what happened
};

// Runs exe with args (buildInfoArgs(url, true, ...)). onEntries gets each batch on the calling thread,
// at most every flushMs, with the playlist title. Returns when yt-dlp ends, is canceled or goes quiet.
AnalyzeResult analyzeLink(const std::wstring& exe, const std::vector<std::wstring>& args, const ProcOpts& opts,
                          const std::function<bool()>& canceled,
                          const std::function<void(const std::string& title, std::vector<YtEntry>&& batch)>& onEntries,
                          unsigned flushMs = 250, unsigned quietMs = 180000);

}  // namespace ea
