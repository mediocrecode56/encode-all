// The task queue: one list for downloads, conversions and remuxes, with per-kind concurrency,
// pause (suspends the process tree), resume, cancel, retry and persistence across restarts.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../core/json.h"
#include "../core/process.h"
#include "../media/encode.h"
#include "deps.h"
#include "settings.h"

namespace ea {

enum class TaskKind { Download = 0, Convert = 1, Remux = 2 };
enum class TaskState { Waiting = 0, Running = 1, Paused = 2, Done = 3, Failed = 4, Canceled = 5 };
const wchar_t* stateName(TaskState s);

// What the queue and the window both know about a task.
struct TaskInfo {
    uint64_t id = 0;
    TaskKind kind = TaskKind::Download;
    TaskState state = TaskState::Waiting;
    std::wstring title, stage, output, error, hint, result, speed;
    double progress = -1, eta = -1;
    int attempts = 0;
    QualityClass cls = QualityClass::Copy;
};

// The window's copy of a task (snapshot).
struct TaskView : TaskInfo {
    // From the spec: the list position the item had before it started ("order", "orderSub"), what it
    // came from ("url" or "input"), where it goes ("outDir") and its thumbnail ("thumb").
    int64_t order = 0;
    int sub = 0;
    std::wstring source, outDir;
    std::string thumb;
};

struct Task : TaskInfo {
    json::Value spec;
    std::vector<std::wstring> log;
    // runtime only
    int autoRetries = 0;
    bool triedUpdate = false, triedSoftware = false;
    std::atomic<bool> cancel{false};
    std::atomic<bool> interrupted{false};  // canceled by app shutdown: resume next start, keep partial files
    bool pauseWanted = false;
    bool removeWanted = false;  // dropped from the list once its thread ends
    bool ended = false;         // the runner returned; the scheduler joins the thread
    bool live() const { return th.joinable() && !ended; }
    Process* proc = nullptr;
    std::thread th;
    int64_t retryAt = 0;  // automatic retry time (ms tick), 0 = none
};

class Queue;

// What a runner sees: progress reporting, logging and process control routed through the queue.
struct RunCtx {
    Queue& q;
    Task& t;
    Deps& deps;
    Settings settings;
    EncoderCaps caps;
    void stage(const std::wstring& s);
    void progress(double p, double eta, const std::wstring& speed);
    // A step of a longer job reports 0..1 of its own: it lands in [progFrom, progFrom + progSpan] of the task.
    double progFrom = 0, progSpan = 1;
    void log(const std::wstring& line);
    void setClass(QualityClass c);
    void setOutput(const std::wstring& o);
    void setTitle(const std::wstring& t);
    void saveSpec();  // persist spec changes (e.g. the chosen file name)
    json::Value spec();  // a copy, taken under the queue lock
    void specSet(const std::string& key, json::Value v);
    bool canceled() const { return t.cancel.load(); }
    // Runs a process registered with the task (pause/cancel work on it). Returns the exit code, -1 if it never started.
    int run(const std::wstring& exe, const std::vector<std::wstring>& args, const ProcOpts& opts, const Process::LineFn& onLine,
            std::wstring* startErr = nullptr, std::string* rawOut = nullptr);
};

struct RunResult {
    bool ok = false;
    std::wstring error, hint, result;
    bool retryNow = false;     // retry immediately (after a yt-dlp update or a hardware fallback)
    int retryAfterMs = 0;      // automatic retry for transient failures
};

using Runner = std::function<RunResult(RunCtx&)>;

// A task that ended without a result: `canceled` when the user stopped it, else removed from the list.
struct TaskDiscard {
    TaskKind kind;
    json::Value spec;
    bool canceled;
};

// A task to add (Queue::add).
struct NewTask {
    TaskKind kind = TaskKind::Download;
    std::wstring title;
    json::Value spec;
};

class Queue {
public:
    using Notify = std::function<void()>;  // something changed; called from any thread
    void init(Deps* deps, std::function<Settings()> settings, std::function<EncoderCaps()> caps, Notify notify);
    void setRunner(TaskKind k, Runner r) { runners_[(int)k] = std::move(r); }
    // Deletes what an unfinished task left on disk, once it is canceled or removed. Never on the UI thread.
    void setDiscard(std::function<void(const TaskDiscard&)> f) { discard_ = std::move(f); }
    void shutdown();

    uint64_t add(TaskKind kind, const std::wstring& title, const json::Value& spec);
    uint64_t add(std::vector<NewTask> tasks);  // a whole list in one step; the first one's id (0: none)
    void pause(uint64_t id);
    void resume(uint64_t id);
    void cancel(uint64_t id);
    void retry(uint64_t id);
    void remove(uint64_t id);  // a running one is canceled first
    // Every task of a kind, in one step however long the list is.
    void clearFinished(TaskKind kind);
    void clearFinished(const std::vector<uint64_t>& ids);  // those of them that are finished or canceled
    void pauseAll(TaskKind kind);
    void resumeAll(TaskKind kind);
    int retryFailed(TaskKind kind);  // how many
    void removeAll(TaskKind kind);

    std::vector<TaskView> snapshot();
    std::vector<std::wstring> taskLog(uint64_t id);
    int running() const;
    bool busy() const;  // something running, paused or waiting
    void kick();        // re-evaluate scheduling (settings changed, deps ready)

    // Called by RunCtx.
    void update(Task& t, const std::function<void(Task&)>& f);
    void attach(Task& t, Process* p);
    void persist();
    std::mutex& lock() { return mu_; }

private:
    void load();
    void scheduler();
    void runTask(Task* t);
    // Runs f on the tasks (all of them, or one) under the lock, then saves, schedules and refreshes.
    void change(const std::function<void()>& f);
    void changeOne(uint64_t id, const std::function<void(Task&)>& f);
    void changeAll(TaskKind kind, const std::function<void(Task&)>& f);
    void eraseIf(const std::function<bool(Task&)>& f);  // drops the tasks f says yes to
    // The caller holds mu_.
    void schedule();
    Task* find(uint64_t id);
    uint64_t addOne(NewTask&& n);
    void pauseOne(Task& t);
    void resumeOne(Task& t);
    bool retryOne(Task& t);
    bool removeOne(Task& t);  // true: it can be erased now
    bool clearOne(Task& t);  // drops a finished or canceled task
    void discardLater(const Task& t, bool canceled);
    void runDiscards(std::unique_lock<std::mutex>& lk);  // lets go of mu_ while files are deleted

    Deps* deps_ = nullptr;
    std::function<Settings()> settings_;
    std::function<EncoderCaps()> caps_;
    Notify notify_;
    Runner runners_[3];
    std::function<void(const TaskDiscard&)> discard_;
    std::vector<TaskDiscard> discards_;  // under mu_: the scheduler works them off before it starts anything
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::list<std::unique_ptr<Task>> tasks_;
    uint64_t nextId_ = 1;
    std::thread sched_;
    bool stop_ = false, wake_ = false;  // under mu_: what the scheduler sleeps on
    bool dirty_ = false;                // under mu_: queue.json is behind the list
    std::mutex saveMu_;                 // one save at a time (they share a file); taken before mu_
};

}  // namespace ea
