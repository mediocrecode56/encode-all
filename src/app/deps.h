// Installs and updates yt-dlp, FFmpeg/FFprobe and Deno in the data folder. Each tool lives in
// deps\<tool>\current, with the version before it in deps\<tool>\previous for rollback.
// A swap waits until no task uses the tool.
#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <thread>
#include <vector>

namespace ea {

enum class Dep { YtDlp = 0, FFmpeg = 1, Deno = 2 };
constexpr int kDeps = 3;
struct Settings;
const wchar_t* depName(Dep d);

struct DepView {
    bool present = false, busy = false;
    double progress = -1;
    std::wstring version, status, error, health, channel = L"stable", path;
    bool staged = false;  // an update waits for the tasks that use the tool
    int64_t checked = 0;
    bool hasPrevious = false;
};

class Deps {
public:
    using Notify = std::function<void()>;
    void init(const std::wstring& dataDir, Notify notify);
    void shutdown();

    std::wstring ytdlp() const;
    std::wstring ffmpeg() const;
    std::wstring ffprobe() const;
    std::wstring ffmpegDir() const;
    std::wstring deno() const;
    std::string ffmpegHash() const;  // identifies the FFmpeg build (encoder cache key)
    bool ready(Dep d) const;
    DepView view(Dep d) const;

    // Background: install missing tools, then (if due or forced) look for updates.
    void startMaintenance(bool autoUpdate, bool force);
    // Synchronous, from a task thread after `used` (the version it ran) could not read a page. Newer: another
    // yt-dlp is in place now, whoever installed it. Staged: one is ready but other tasks still hold the old one.
    enum class YtUpdate { None, Newer, Staged };
    YtUpdate updateYtDlpNow(const std::wstring& used, bool allowNightly, std::wstring& note);
    bool rollback(Dep d, std::wstring& note);
    bool startRepair(bool rebuild, std::vector<std::wstring> recentErrors, const Settings& settings);
    bool repairing() const { return repairing_; }
    bool maintaining() const { return maintaining_; }  // installing or updating tools in the background
    std::vector<std::wstring> repairReport() const;

    // Tasks hold a tool while it runs so it is never swapped underneath them.
    void acquire(Dep d);
    void release(Dep d);
    // Blocks until the tool is installed or cancel is set.
    // False when canceled, stopping, or the tool is missing and its install failed (view(d).error says why).
    bool waitReady(Dep d, const std::atomic<bool>& cancel);
    std::wstring whyMissing(Dep d) const { return std::wstring(depName(d)) + L" is not installed: " + view(d).error; }

private:
    struct State : DepView {
        std::string sha, skipSha;
        int64_t installed = 0;
        int users = 0;
        std::wstring pendingVersion, pendingChannel;
        std::string pendingSha;
    };
    template <class S, class F> static void fields(S& s, F&& f);  // what deps.json keeps of a tool
    std::wstring root(Dep d) const;
    std::wstring current(Dep d) const;
    std::wstring exeIn(Dep d, const std::wstring& dir) const;
    bool complete(Dep d, const std::wstring& dir) const;  // the folder has every program of the tool
    bool hasPrevious(Dep d) const;  // looks at the disk
    bool install(Dep d, bool reinstall, std::wstring& note, const wchar_t* requestedChannel = nullptr);
    bool checkLocal(Dep d, std::wstring& version, std::wstring& error);
    bool launchMaintenance(std::function<void()> work);
    void repair(bool rebuild, const std::vector<std::wstring>& recentErrors, const Settings& settings);
    bool fetchExpected(Dep d, const std::wstring& channel, std::string& sha, std::wstring& err);
    bool stage(Dep d, const std::wstring& channel, const std::string& sha, std::wstring& version, std::wstring& err);
    bool smoke(Dep d, const std::wstring& dir, std::wstring& version, std::wstring& err);
    bool swapIn(Dep d);
    void load();
    void save();
    void set(Dep d, const std::function<void(State&)>& f);

    std::wstring dir_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    State st_[kDeps];
    Notify notify_;
    std::thread worker_;
    std::atomic<bool> stop_{false};
    std::mutex installMu_;  // one install at a time
    std::mutex maintMu_;    // one maintenance thread at a time
    std::mutex saveMu_;
    std::atomic<bool> maintaining_{false}, repairing_{false};
    std::vector<std::wstring> repairReport_;
};

std::string extractHash(const std::string& text, const std::string& name);

// Keeps tools from being swapped by an update while they are used.
class Hold {
public:
    Hold(Deps& d, std::vector<Dep> tools) : deps_(d), tools_(std::move(tools)) {
        for (Dep t : tools_) deps_.acquire(t);
    }
    ~Hold() { drop(); }
    Hold(const Hold&) = delete;
    Hold& operator=(const Hold&) = delete;
    void drop() {
        for (Dep t : std::exchange(tools_, {})) deps_.release(t);
    }

private:
    Deps& deps_;
    std::vector<Dep> tools_;
};

}  // namespace ea
