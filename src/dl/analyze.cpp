#include "analyze.h"

#include <windows.h>

#include <mutex>

#include "../core/util.h"

namespace ea {

AnalyzeResult analyzeLink(const std::wstring& exe, const std::vector<std::wstring>& args, const ProcOpts& opts,
                          const std::function<bool()>& canceled,
                          const std::function<void(const std::string&, std::vector<YtEntry>&&)>& onEntries, unsigned flushMs,
                          unsigned quietMs) {
    AnalyzeResult r;
    std::mutex mu;
    std::string inbox, err;  // raw stdout not yet split; stderr lines
    ULONGLONG lastActivity = GetTickCount64();
    Process p;
    p.streamStdout([&](const char* b, size_t n) {
        std::lock_guard<std::mutex> lk(mu);
        inbox.append(b, n);
        lastActivity = GetTickCount64();
    });
    if (!p.start(exe, args, opts,
                 [&](const std::string& l, bool) {
                     std::lock_guard<std::mutex> lk(mu);
                     if (err.size() < (1 << 20)) err += l + "\n";
                     lastActivity = GetTickCount64();
                 },
                 &r.error))
        return r;
    r.started = true;

    std::string pending;  // the unfinished last line
    std::vector<YtEntry> batch;
    std::wstring lineError;
    int position = 0;
    ULONGLONG lastFlush = 0;
    auto flush = [&] {
        if (batch.empty()) return;
        r.entries += (int)batch.size();
        onEntries(r.playlistTitle, std::move(batch));
        batch.clear();
        lastFlush = GetTickCount64();
    };
    auto take = [&](const std::string& line) {
        if (r.capped || line.empty() || line[0] != '{') return;
        YtResult y = parseYtLine(line, ++position);
        if (!y.ok) {
            if (y.playlist || lineError.empty()) lineError = y.error;
            return;
        }
        if (!y.playlist) {
            if (!r.video && !r.entries && batch.empty()) {
                r.video = true;
                r.info = std::move(y.info);
                r.infoJson = line;
            }
            return;
        }
        if (r.playlistTitle.empty()) r.playlistTitle = y.playlistTitle;
        for (auto& e : y.entries) batch.push_back(std::move(e));
        if (r.entries + (int)batch.size() >= kPlaylistMax) r.capped = true;
    };
    auto drain = [&](bool all) {
        std::string chunk;
        {
            std::lock_guard<std::mutex> lk(mu);
            chunk.swap(inbox);
        }
        pending += chunk;
        size_t start = 0, nl;
        while ((nl = pending.find('\n', start)) != std::string::npos) {
            size_t end = nl > start && pending[nl - 1] == '\r' ? nl - 1 : nl;
            take(pending.substr(start, end - start));
            start = nl + 1;
        }
        pending.erase(0, start);
        if (all && !pending.empty()) {
            take(pending);
            pending.clear();
        }
    };

    bool ended = false;
    while (!ended) {
        ended = p.waitFor(100);
        drain(false);
        if (canceled && canceled()) {
            r.canceled = true;
            p.kill();
            break;
        }
        if (r.capped) {
            p.kill();
            break;
        }
        ULONGLONG now = GetTickCount64(), quiet;
        {
            std::lock_guard<std::mutex> lk(mu);
            quiet = now - lastActivity;
        }
        if (!ended && quiet > quietMs) {
            r.stalled = true;
            p.kill();
            break;
        }
        if (!batch.empty() && (r.entries == 0 || now - lastFlush >= flushMs)) flush();
    }
    r.code = p.wait();
    drain(true);
    if (r.capped && r.entries + (int)batch.size() > kPlaylistMax) batch.resize(kPlaylistMax - r.entries);
    flush();
    if (r.canceled) return r;

    std::string errText;
    {
        std::lock_guard<std::mutex> lk(mu);
        errText = err;
    }
    std::wstring msg, hint;
    if (r.code != 0 && !r.capped) classifyError(errText, msg, hint);
    if (r.video) return r;  // live and upcoming streams fail in parseYtLine (lineError)
    if (r.entries) {
        if (r.capped) r.note = L"Only the first " + std::to_wstring(kPlaylistMax) + L" entries were read.";
        else if (r.stalled) r.note = L"yt-dlp stopped answering; the entries read so far are listed.";
        else if (r.code != 0) r.note = L"The playlist was read only in part" + (msg.empty() ? std::wstring(L".") : L": " + msg);
        return r;
    }
    if (r.stalled) r.error = L"yt-dlp did not answer for " + std::to_wstring(quietMs / 1000) + L" s.";
    else if (r.code != 0) {
        r.error = msg.empty() ? L"yt-dlp could not read this link" : msg;
        r.hint = hint;
    } else if (!lineError.empty()) r.error = lineError;
    else r.error = position ? L"The playlist has no available entries." : L"yt-dlp found nothing to download at this link.";
    return r;
}

}  // namespace ea
