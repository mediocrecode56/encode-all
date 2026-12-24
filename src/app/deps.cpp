#include "deps.h"

#include <algorithm>
#include <chrono>

#include "../media/hwenc.h"
#include <windows.h>

#include "../core/json.h"
#include "../core/net.h"
#include "../core/process.h"
#include "../core/util.h"
#include "settings.h"

namespace ea {

static const struct {
    const wchar_t *name, *folder, *exe;
} kTools[kDeps] = {{L"yt-dlp", L"yt-dlp", L"yt-dlp.exe"}, {L"FFmpeg", L"ffmpeg", L"ffmpeg.exe"}, {L"Deno", L"deno", L"deno.exe"}};

const wchar_t* depName(Dep d) { return kTools[(int)d].name; }

static const int64_t kDay = 86400;

std::string extractHash(const std::string& text, const std::string& name) {
    if (!name.empty()) return findHash(text, name);
    // Deno publishes PowerShell Get-FileHash output: "Hash : CBA8...". Take the first 64-hex run.
    std::string run;
    for (char c : text + " ") {
        bool hx = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (hx) run += c;
        else {
            if (run.size() == 64) return lower(run);
            run.clear();
        }
    }
    return {};
}

std::wstring Deps::root(Dep d) const { return joinPath(joinPath(dir_, L"deps"), kTools[(int)d].folder); }
std::wstring Deps::current(Dep d) const { return joinPath(root(d), L"current"); }
std::wstring Deps::exeIn(Dep d, const std::wstring& dir) const { return joinPath(dir, kTools[(int)d].exe); }
bool Deps::complete(Dep d, const std::wstring& dir) const { return fileExists(exeIn(d, dir)) && (d != Dep::FFmpeg || fileExists(joinPath(dir, L"ffprobe.exe"))); }
bool Deps::hasPrevious(Dep d) const { return fileExists(exeIn(d, joinPath(root(d), L"previous"))); }

std::wstring Deps::ytdlp() const { return exeIn(Dep::YtDlp, current(Dep::YtDlp)); }
std::wstring Deps::ffmpeg() const { return exeIn(Dep::FFmpeg, ffmpegDir()); }
std::wstring Deps::ffprobe() const { return joinPath(ffmpegDir(), L"ffprobe.exe"); }
std::wstring Deps::ffmpegDir() const { return current(Dep::FFmpeg); }
std::wstring Deps::deno() const { return exeIn(Dep::Deno, current(Dep::Deno)); }

std::string Deps::ffmpegHash() const {
    std::lock_guard<std::mutex> lk(mu_);
    return st_[1].sha;
}

bool Deps::ready(Dep d) const {
    std::lock_guard<std::mutex> lk(mu_);
    return st_[(int)d].present;
}

DepView Deps::view(Dep d) const {
    std::lock_guard<std::mutex> lk(mu_);
    DepView v = st_[(int)d];
    v.path = exeIn(d, current(d));
    return v;
}

void Deps::set(Dep d, const std::function<void(State&)>& f) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        f(st_[(int)d]);
    }
    cv_.notify_all();
    if (notify_) notify_();
}

template <class S, class F> void Deps::fields(S& s, F&& f) {
    f("version", s.version);
    f("channel", s.channel);
    f("sha", s.sha);
    f("skipSha", s.skipSha);
    f("checked", s.checked);
    f("installed", s.installed);
    if (!s.staged) return;
    f("pendingVersion", s.pendingVersion);
    f("pendingChannel", s.pendingChannel);
    f("pendingSha", s.pendingSha);
}

void Deps::load() {
    const json::Value v = json::load(joinPath(joinPath(dir_, L"deps"), L"deps.json"));
    for (int i = 0; i < kDeps; i++) {
        const Dep d = (Dep)i;
        const json::Value& o = v[narrow(kTools[i].folder)];
        State& s = st_[i];
        // A staged update left from a previous session is swapped in now (init): nothing uses it yet.
        s.staged = o["pendingSha"].isStr() && fileExists(exeIn(d, joinPath(root(d), L"new")));
        s.pendingChannel = o["channel"].wstr(L"stable");
        fields(s, json::Load{o});
        s.present = complete(d, current(d));
        s.hasPrevious = hasPrevious(d);
    }
}

void Deps::save() {
    std::lock_guard<std::mutex> serial(saveMu_);
    json::Value v = json::Value::object();
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (int i = 0; i < kDeps; i++) {
            json::Save o;
            fields(st_[i], o);
            v.set(narrow(kTools[i].folder), o.v);
        }
    }
    makeDirs(joinPath(dir_, L"deps"));
    writeFileAtomic(joinPath(joinPath(dir_, L"deps"), L"deps.json"), json::dump(v, true));
}

void Deps::init(const std::wstring& dataDir, Notify notify) {
    dir_ = dataDir;
    notify_ = std::move(notify);
    load();
    for (int i = 0; i < kDeps; i++)
        if (st_[i].staged) swapIn((Dep)i);
}

void Deps::shutdown() {
    stop_ = true;
    cv_.notify_all();
    std::lock_guard<std::mutex> one(maintMu_);
    if (worker_.joinable()) worker_.join();
}

void Deps::acquire(Dep d) {
    std::lock_guard<std::mutex> lk(mu_);
    st_[(int)d].users++;
}

void Deps::release(Dep d) {
    bool swap = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        State& s = st_[(int)d];
        if (s.users > 0) s.users--;
        swap = s.users == 0 && s.staged;
    }
    if (swap) swapIn(d);
}

bool Deps::waitReady(Dep d, const std::atomic<bool>& cancel) {
    std::unique_lock<std::mutex> lk(mu_);
    while (!st_[(int)d].present) {
        if (cancel || stop_) return false;
        // A failed install is not retried by itself: waiting on it would hang (Settings > Tools retries).
        if (!st_[(int)d].busy && !st_[(int)d].error.empty()) return false;
        cv_.wait_for(lk, std::chrono::milliseconds(250));
    }
    return true;
}

// Where a tool comes from: the release folder, the file in it and the published checksums.
struct Source {
    std::wstring base, file, sums;
    std::string listed;  // the file's name in the checksum list ("": the list is about this file alone)
};

static Source sourceOf(Dep d, const std::wstring& channel) {
    const std::wstring gh = L"https://github.com/";
    switch (d) {
        case Dep::YtDlp:
            return {gh + (channel == L"nightly" ? L"yt-dlp/yt-dlp-nightly-builds" : L"yt-dlp/yt-dlp") + L"/releases/latest/download/", L"yt-dlp.exe", L"SHA2-256SUMS",
                    "yt-dlp.exe"};
        case Dep::FFmpeg:
            return {gh + L"yt-dlp/FFmpeg-Builds/releases/download/latest/", L"ffmpeg-master-latest-win64-gpl.zip", L"checksums.sha256",
                    "ffmpeg-master-latest-win64-gpl.zip"};
        case Dep::Deno:
            return {gh + L"denoland/deno/releases/latest/download/", L"deno-x86_64-pc-windows-msvc.zip", L"deno-x86_64-pc-windows-msvc.zip.sha256sum", ""};
    }
    return {};
}

bool Deps::fetchExpected(Dep d, const std::wstring& channel, std::string& sha, std::wstring& err) {
    const Source src = sourceOf(d, channel);
    std::string body;
    auto r = httpGet(src.base + src.sums, &body, L"", nullptr, &stop_, 1 << 20);
    if (!r.ok) {
        err = L"Could not reach GitHub (" + r.error + L")";
        return false;
    }
    sha = extractHash(body, src.listed);
    if (sha.empty()) {
        err = L"No published checksum found";
        return false;
    }
    return true;
}

static std::wstring firstLine(const std::string& s) {
    std::string l = s.substr(0, s.find_first_of("\r\n"));
    return widen(trim(l));
}

bool Deps::smoke(Dep d, const std::wstring& dir, std::wstring& version, std::wstring& err) {
    std::wstring exe = exeIn(d, dir);
    Capture c;
    switch (d) {
        case Dep::YtDlp:
            c = runCapture(exe, {L"--ignore-config", L"--version"}, {}, 60000, &stop_);
            if (c.code == 0) version = firstLine(c.out);
            break;
        case Dep::FFmpeg: {
            c = runCapture(exe, {L"-hide_banner", L"-v", L"error", L"-f", L"lavfi", L"-i", L"testsrc2=s=128x72:d=0.2", L"-c:v", L"libx264", L"-f", L"null", L"-"}, {},
                           60000, &stop_);
            if (c.code != 0) break;
            auto pv = runCapture(joinPath(dir, L"ffprobe.exe"), {L"-v", L"error", L"-f", L"lavfi", L"-i", L"color=s=16x16:d=0.1",
                                 L"-show_entries", L"stream=width,height", L"-of", L"json"}, {}, 15000, &stop_);
            json::Value probe;
            if (pv.code == 0 && (!json::parse(pv.out, probe) || probe["streams"].a.empty())) pv.code = -1;
            if (pv.code != 0) {
                c = pv;
                break;
            }
            c = runCapture(exe, {L"-version"}, {}, 30000, &stop_);
            if (c.code == 0) {
                std::wstring l = firstLine(c.out);  // ffmpeg version N-12345-gabc-20261118 Copyright ...
                auto parts = splitLines(replaceAll(l, L" ", L"\n"));
                version = parts.size() > 2 ? parts[2] : l;
            }
            break;
        }
        case Dep::Deno:
            c = runCapture(exe, {L"eval", L"if (3 * 7 !== 21) Deno.exit(1); console.log(Deno.version.deno)"}, {}, 60000, &stop_);
            if (c.code == 0) version = firstLine(c.out);
            break;
    }
    if (c.code != 0 || version.empty()) {
        err = L"Self-test failed" + (c.startError.empty() ? (c.err.empty() ? L"" : L": " + widen(trim(c.err).substr(0, 200))) : L": " + c.startError);
        return false;
    }
    return true;
}

bool Deps::stage(Dep d, const std::wstring& channel, const std::string& sha, std::wstring& version, std::wstring& err) {
    std::wstring r = root(d), staged = joinPath(r, L"new"), dl = joinPath(r, L"download");
    auto fail = [&](const std::wstring& why) {
        err = why;
        return false;
    };
    removeTree(staged);
    removeTree(dl);
    if (dirExists(staged) || dirExists(dl) || !makeDirs(staged) || !makeDirs(dl)) return fail(L"Cannot create a clean staging area in " + r + L". Check disk space and folder permissions.");
    const Source src = sourceOf(d, channel);
    const std::wstring file = joinPath(dl, src.file);
    uint64_t last = 0;
    auto res = httpGet(src.base + src.file, nullptr, file,
                       [&](uint64_t done, uint64_t total) {
                           if (done - last < (1u << 20) && done != total) return;
                           last = done;
                           set(d, [&](State& s) {
                               s.progress = total ? (double)done / total : -1;
                               s.status = L"downloading " + fmtBytes((double)done) + (total ? L" / " + fmtBytes((double)total) : L"");
                           });
                       },
                       &stop_);
    if (!res.ok) return fail(L"Download failed: " + res.error);
    set(d, [&](State& s) {
        s.status = L"verifying";
        s.progress = -1;
    });
    std::string got = sha256File(file);
    if (got != sha) {
        removeTree(dl);
        return fail(L"Checksum mismatch (expected " + widen(sha.substr(0, 12)) + L"..., got " + widen(got.substr(0, 12)) + L"...). Nothing was changed.");
    }
    if (d == Dep::YtDlp) {
        if (!moveReplace(file, joinPath(staged, L"yt-dlp.exe"))) return fail(L"Could not stage yt-dlp");
    } else {
        set(d, [&](State& s) { s.status = L"unpacking"; });
        const std::wstring unpack = joinPath(dl, L"x");
        makeDirs(unpack);
        auto c = unzip(file, unpack, 600000, &stop_);
        if (c.code != 0) return fail(L"Unpacking failed: " + widen(trim(c.err).substr(0, 200)) + c.startError);
        // Find the binaries anywhere in the archive.
        std::vector<std::wstring> want = d == Dep::FFmpeg ? std::vector<std::wstring>{L"ffmpeg.exe", L"ffprobe.exe", L"LICENSE.txt"}
                                                          : std::vector<std::wstring>{L"deno.exe"};
        std::function<void(const std::wstring&)> walk = [&](const std::wstring& dir) {
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(joinPath(dir, L"*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) return;
            do {
                std::wstring n = fd.cFileName;
                if (n == L"." || n == L".." || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
                std::wstring p = joinPath(dir, n);
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) walk(p);
                else
                    for (auto& w : want)
                        if (lower(n) == lower(w) && !fileExists(joinPath(staged, w))) moveReplace(p, joinPath(staged, w));
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        };
        walk(unpack);
        if (!complete(d, staged)) return fail(L"The archive did not contain the expected programs");
    }
    removeTree(dl);
    set(d, [&](State& s) { s.status = L"testing"; });
    if (!smoke(d, staged, version, err)) {
        removeTree(staged);
        return false;
    }
    return true;
}

bool Deps::swapIn(Dep d) {
    std::wstring r = root(d), cur = joinPath(r, L"current"), prev = joinPath(r, L"previous"), staged = joinPath(r, L"new");
    std::wstring version;
    bool installed = false;
    {
        // The check and rename must be atomic with acquire(), including the state publication.
        std::lock_guard<std::mutex> lk(mu_);
        State& s = st_[(int)d];
        if (s.users || !s.staged) return false;
        if (complete(d, staged)) {
            bool hadCur = dirExists(cur);
            if (hadCur) removeTree(prev);
            if (!hadCur || MoveFileExW(cur.c_str(), prev.c_str(), 0)) {
                installed = MoveFileExW(staged.c_str(), cur.c_str(), 0) != FALSE;
                if (!installed && hadCur) MoveFileExW(prev.c_str(), cur.c_str(), 0);
            }
        }
        s.hasPrevious = hasPrevious(d);
        if (installed) {
            s.present = true;
            version = s.version = s.pendingVersion;
            s.sha = s.pendingSha;
            s.channel = s.pendingChannel;
            s.installed = nowUnix();
            s.staged = false;
            s.status.clear();
            s.error.clear();
            s.health.clear();
            s.progress = -1;
            removeTree(joinPath(r, L"rollback"));  // left by an interrupted rollback: it would block the next one
        } else {
            s.present = complete(d, cur);
            s.error = L"Could not activate the staged tool. Check access to the tool folder, close other app instances, then retry.";
        }
    }
    cv_.notify_all();
    save();
    if (notify_) notify_();
    if (installed) logLine(std::wstring(depName(d)) + L" " + version + L" installed");
    return installed;
}

bool Deps::install(Dep d, bool reinstall, std::wstring& note, const wchar_t* requestedChannel) {
    std::lock_guard<std::mutex> one(installMu_);
    if (stop_) return false;
    if (!reinstall && !requestedChannel && swapIn(d)) {
        set(d, [](State& s) { s.busy = false; });
        note = std::wstring(depName(d)) + L" activated its staged update";
        return true;
    }
    State was;
    {
        std::lock_guard<std::mutex> lk(mu_);
        was = st_[(int)d];
    }
    const std::wstring channel = requestedChannel ? requestedChannel : was.channel;
    if (!reinstall && was.staged) {
        note = std::wstring(depName(d)) + (was.error.empty() ? L" has a verified update waiting for active tasks" : L": " + was.error);
        set(d, [](State& s) { s.busy = false; });
        return false;
    }
    set(d, [&](State& s) {
        s.busy = true;
        s.error.clear();
        s.status = L"checking";
    });
    std::string sha;
    std::wstring err, version;
    auto idle = [&] {
        set(d, [&](State& s) {
            s.busy = false;
            s.status.clear();
            s.progress = -1;
            if (!err.empty()) s.error = err;
        });
        note = err;
        return false;
    };
    if (!fetchExpected(d, channel, sha, err)) return idle();
    if (was.present && (sha == was.sha || sha == was.skipSha) && !reinstall) {
        set(d, [&](State& s) { s.checked = nowUnix(); });
        idle();
        save();
        note = std::wstring(depName(d)) + (sha == was.sha ? L" is up to date" : L" uses a rollback; the latest build is skipped by preference");
        return false;
    }
    // A previously pending release must never be swapped while its staging folder is rewritten.
    set(d, [](State& s) { s.staged = false; });
    save();
    if (stage(d, channel, sha, version, err)) {
        set(d, [&](State& s) {
            s.staged = true;
            s.pendingVersion = version;
            s.pendingChannel = channel;
            s.pendingSha = sha;
            if (reinstall) s.skipSha.clear();
            s.checked = nowUnix();
            s.status = L"ready, waiting for running tasks";
        });
        save();
        const bool changed = swapIn(d);
        auto current = view(d);
        note = std::wstring(depName(d)) + L" " + version + (changed || (current.present && current.status.empty() && current.error.empty())
                   ? L" installed and verified" : !current.error.empty() ? L": " + current.error : L" verified and staged (applies when idle)");
        set(d, [&](State& s) { s.busy = false; });
        return changed;
    }
    logLine(std::wstring(depName(d)) + L" update failed: " + err);
    return idle();
}

bool Deps::launchMaintenance(std::function<void()> work) {
    std::lock_guard<std::mutex> one(maintMu_);
    if (stop_ || maintaining_) return false;
    if (worker_.joinable()) worker_.join();
    maintaining_ = true;
    worker_ = std::thread([this, work = std::move(work)] {
        work();
        maintaining_ = false;
        if (notify_) notify_();
    });
    return true;
}

bool Deps::checkLocal(Dep d, std::wstring& version, std::wstring& error) {
    Hold hold(*this, {d});
    auto v = view(d);
    bool ok = smoke(d, dirName(v.path), version, error);
    set(d, [&](State& s) {
        s.health = !ok ? error : !s.version.empty() && s.version != version ? L"Installed executable does not match the recorded version." : L"";
        if (ok && s.version.empty()) s.version = version;
    });
    hold.drop();  // may put a waiting update in place
    return ok && view(d).health.empty();
}

void Deps::startMaintenance(bool autoUpdate, bool force) {
    launchMaintenance([this, autoUpdate, force] {
        // Missing tools first, smallest first so downloads can start early.
        Dep order[] = {Dep::YtDlp, Dep::Deno, Dep::FFmpeg};
        for (Dep d : order) {
            if (stop_) return;
            if (ready(d)) {
                std::wstring version, error;
                checkLocal(d, version, error);
            } else {
                std::wstring n;
                for (int attempt = 0; attempt < 3 && !ready(d) && !stop_; attempt++) {
                    install(d, false, n);
                    if (!ready(d)) {
                        std::unique_lock<std::mutex> lk(mu_);
                        cv_.wait_for(lk, std::chrono::seconds(3 * (attempt + 1)), [&] { return stop_.load(); });
                    }
                }
            }
        }
        if (!autoUpdate && !force) return;
        for (Dep d : order) {
            if (stop_) return;
            int64_t age;
            {
                std::lock_guard<std::mutex> lk(mu_);
                age = nowUnix() - st_[(int)d].checked;
            }
            int64_t due = d == Dep::YtDlp ? kDay : 7 * kDay;
            if (force || age > due) {
                std::wstring n;
                install(d, false, n);
            }
        }
    });
}

Deps::YtUpdate Deps::updateYtDlpNow(const std::wstring& used, bool allowNightly, std::wstring& note) {
    auto newer = [&] { return view(Dep::YtDlp).version != used; };
    auto installedBefore = [&] {
        note = L"yt-dlp " + view(Dep::YtDlp).version + L" is already in place (this try ran " + used + L")";
        return YtUpdate::Newer;
    };
    if (newer()) return installedBefore();
    if (install(Dep::YtDlp, false, note)) return YtUpdate::Newer;
    if (newer()) return installedBefore();  // another failed download installed it while this one waited
    auto v = view(Dep::YtDlp);
    if (v.staged && v.error.empty()) return YtUpdate::Staged;
    if (!allowNightly || repairing_ || stop_ || v.channel == L"nightly" || !v.error.empty()) return YtUpdate::None;
    std::wstring n;
    bool changed = install(Dep::YtDlp, false, n, L"nightly");
    v = view(Dep::YtDlp);
    changed = changed || v.version != used;
    note = changed || v.staged ? L"yt-dlp switches to the nightly build: " + n : n;
    return changed ? YtUpdate::Newer : v.staged && v.error.empty() ? YtUpdate::Staged : YtUpdate::None;
}

bool Deps::rollback(Dep d, std::wstring& note) {
    std::lock_guard<std::mutex> serial(installMu_);
    auto fail = [&](const std::wstring& why) {
        note = why;
        return false;
    };
    std::wstring r = root(d), cur = joinPath(r, L"current"), prev = joinPath(r, L"previous"), tmp = joinPath(r, L"rollback");
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (st_[(int)d].users > 0) return fail(L"In use by a running task; try again when it finishes.");
    }
    if (!fileExists(exeIn(d, prev))) return fail(L"No previous version kept.");
    std::wstring version, err;
    if (!smoke(d, prev, version, err)) return fail(L"The previous version fails its self-test: " + err);
    {
        std::lock_guard<std::mutex> lk(mu_);
        State& s = st_[(int)d];
        if (s.users || s.staged) return fail(L"In use or awaiting an update; try again when it finishes.");
        if (dirExists(tmp)) return fail(L"An interrupted rollback needs attention in " + r + L". Use Auto Repair to stage a clean build.");
        if (!MoveFileExW(cur.c_str(), tmp.c_str(), 0)) return fail(L"Could not move the current tool.");
        if (!MoveFileExW(prev.c_str(), cur.c_str(), 0)) {
            MoveFileExW(tmp.c_str(), cur.c_str(), 0);
            return fail(L"Could not start the previous tool; the current tool was not replaced.");
        }
        bool kept = MoveFileExW(tmp.c_str(), prev.c_str(), 0) != FALSE;
        s.hasPrevious = kept;
        s.version = version;
        if (!s.sha.empty()) s.skipSha = s.sha;
        s.sha.clear();
        s.present = true;
        s.error.clear();
        s.health.clear();
        if (!kept) s.error = L"The replaced version was retained in the rollback folder.";
    }
    save();
    note = std::wstring(depName(d)) + L" rolled back to " + version;
    logLine(note);
    if (notify_) notify_();
    return true;
}

bool Deps::startRepair(bool rebuild, std::vector<std::wstring> recentErrors, const Settings& settings) {
    if (repairing_.exchange(true)) return false;
    if (launchMaintenance([this, rebuild, errors = std::move(recentErrors), settings] {
        repair(rebuild, errors, settings);
        repairing_ = false;
    })) return true;
    repairing_ = false;
    return false;
}

std::vector<std::wstring> Deps::repairReport() const {
    std::lock_guard<std::mutex> lk(mu_);
    return repairReport_;
}

void Deps::repair(bool rebuild, const std::vector<std::wstring>& errors, const Settings& settings) {
    std::vector<std::wstring> report;
    for (Dep d : {Dep::YtDlp, Dep::Deno, Dep::FFmpeg}) {
        if (stop_) return;
        set(d, [](State& s) { s.busy = true; s.status = L"running diagnostics"; });
        std::wstring version, error;
        bool healthy = checkLocal(d, version, error);
        auto before = view(d);
        std::wstring note;
        bool changed = install(d, rebuild || !healthy, note);
        auto current = view(d);
        if (!healthy && error.empty()) error = before.health;
        if (changed) {
            std::wstring installedVersion, installedError;
            if (!checkLocal(d, installedVersion, installedError))
                report.push_back(std::wstring(depName(d)) + L" after activation: " + view(d).health);
        }
        if (d == Dep::YtDlp && settings.nightlyFallback && !changed && !current.staged && current.error.empty() && current.health.empty() && current.channel != L"nightly") {
            bool extraction = std::any_of(errors.begin(), errors.end(), [](const std::wstring& line) {
                auto t = lower(line);
                return t.find(L"unable to extract") != t.npos || t.find(L"signature extraction") != t.npos || t.find(L"nsig") != t.npos;
            });
            if (extraction) {
                std::wstring next;
                if (install(d, false, next, L"nightly") || view(d).staged) report.push_back(L"Recent extraction failure: " + next);
                else report.push_back(L"Nightly fallback did not replace yt-dlp: " + next);
            }
        }
        if (healthy && !version.empty()) report.push_back(std::wstring(depName(d)) + L" " + version + L" passed its local test.");
        else report.push_back(std::wstring(depName(d)) + L": " + error);
        report.push_back(note);
        if (!current.error.empty() && current.error != note) report.push_back(current.error);
    }
    if (!settings.cookiesFile.empty() && !fileExists(settings.cookiesFile))
        report.push_back(L"Cookies file is missing. Choose a replacement or none under Downloads > Sign-in cookies.");
    const std::pair<const wchar_t*, const std::wstring*> outputs[] = {{L"Download", &settings.dlDir}, {L"Convert", &settings.convertDir}, {L"Remux", &settings.remuxDir}};
    for (const auto& [label, path] : outputs) {
        if (path->empty()) continue;
        if (!dirExists(*path)) report.push_back(std::wstring(label) + L" output folder does not exist. Check its drive or choose another folder.");
        else {
            auto free = freeSpace(*path);
            if (free == UINT64_MAX || !free) report.push_back(std::wstring(label) + L" output folder is inaccessible or out of space.");
            else {
                std::wstring probe = joinPath(*path, L".encodeall-write-test-" + std::to_wstring(GetCurrentProcessId()));
                HANDLE file = CreateFileW(probe.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                          FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
                if (file == INVALID_HANDLE_VALUE) report.push_back(std::wstring(label) + L" output folder did not allow a temporary file. Check write access.");
                else CloseHandle(file);
            }
        }
    }
    if (settings.gpu != Accel::Auto && ready(Dep::FFmpeg) && !stop_) {
        Hold hold(*this, {Dep::FFmpeg});
        EncoderCaps caps = detectEncoders(ffmpeg(), &stop_);
        const char* suffix = settings.gpu == Accel::NVENC ? "nvenc" : settings.gpu == Accel::QSV ? "qsv" : "amf";
        if (!caps.has(std::string("h264_") + suffix) && !caps.has(std::string("hevc_") + suffix))
            report.push_back(L"The chosen graphics encoder failed. Choose Automatic in Settings, or update your graphics driver.");
    }
    for (const auto& line : errors) {
        const std::wstring t = lower(line);
        auto has = [&](const wchar_t* word) { return t.find(word) != std::wstring::npos; };
        std::wstring advice;
        if (has(L"cookie") || has(L"sign in") || has(L"sign-in"))
            advice = L"Download: check Sign-in cookies for the site. Auto Repair does not read or change credentials.";
        else if (has(L"no space") || has(L"disk full") || has(L"output folder") || has(L"permission denied"))
            advice = L"Output: check free space and write access, or choose a different Save To folder.";
        else if (has(L"timed out") || has(L"certificate") || has(L"network"))
            advice = L"Network: check connectivity and proxy/certificate settings before retrying.";
        else if (has(L"nvenc") || has(L"qsv") || has(L"amf"))
            advice = L"Convert: if the graphics encoder keeps failing, update its driver or turn on CPU only in that section.";
        else if (has(L"channel layout") || has(L"cannot be copied") || has(L"not supported in container"))
            advice = L"Convert/Remux: inspect the failing track in the plan; try MOV with original audio or exact PCM.";
        else if (has(L"extract") || has(L"signature") || has(L"javascript"))
            advice = L"Download: yt-dlp and Deno were tested and checked for updates. If extraction still fails, the site may need an upstream fix.";
        if (!advice.empty() && std::find(report.begin(), report.end(), advice) == report.end()) report.push_back(std::move(advice));
    }
    if (!errors.empty()) report.push_back(L"Reviewed " + std::to_wstring(errors.size()) + L" recent error lines. Existing tasks and preferences were not changed.");
    {
        std::lock_guard<std::mutex> lk(mu_);
        repairReport_ = report;
    }
    for (const auto& line : report) logLine(L"Auto Repair: " + line);
}

}  // namespace ea
