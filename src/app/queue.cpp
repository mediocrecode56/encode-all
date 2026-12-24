#include "queue.h"

#include <windows.h>

#include <algorithm>

#include "../core/util.h"

namespace ea {

const wchar_t* stateName(TaskState s) {
    static const wchar_t* names[] = {L"waiting", L"running", L"paused", L"done", L"failed", L"canceled"};
    return names[(int)s];
}

static std::wstring queuePath() { return joinPath(dataDir(), L"queue.json"); }
static const wchar_t* kPausedStage = L"paused (resume continues)";

// What queue.json keeps of a task (see json::Save and json::Load).
template <class T, class F> static void fields(T& t, F&& f) {
    f("kind", t.kind, 0, 2);
    f("state", t.state, 0, 5);
    f("title", t.title);
    f("spec", t.spec);
    f("output", t.output);
    f("error", t.error);
    f("hint", t.hint);
    f("result", t.result);
    f("attempts", t.attempts);
    f("cls", t.cls, 0, 2);
}

// ---------- RunCtx ----------

void RunCtx::stage(const std::wstring& s) {
    q.update(t, [&](Task& x) {
        x.stage = s;
        x.progress = -1;
        x.eta = -1;
        x.speed.clear();
    });
    log(s);
}

void RunCtx::progress(double p, double eta, const std::wstring& speed) {
    if (p >= 0) p = progFrom + p * progSpan;
    q.update(t, [&](Task& x) {
        x.progress = p;
        x.eta = eta;
        x.speed = speed;
    });
}

void RunCtx::log(const std::wstring& line) {
    q.update(t, [&](Task& x) {
        x.log.push_back(line);
        if (x.log.size() > 600) x.log.erase(x.log.begin(), x.log.begin() + 100);
    });
}

void RunCtx::setClass(QualityClass c) { q.update(t, [&](Task& x) { x.cls = c; }); }
void RunCtx::setOutput(const std::wstring& o) { q.update(t, [&](Task& x) { x.output = o; }); }
void RunCtx::setTitle(const std::wstring& s) { q.update(t, [&](Task& x) { x.title = s; }); }
void RunCtx::saveSpec() { q.persist(); }

json::Value RunCtx::spec() {
    std::lock_guard<std::mutex> lk(q.lock());
    return t.spec;
}

void RunCtx::specSet(const std::string& key, json::Value v) {
    std::lock_guard<std::mutex> lk(q.lock());
    t.spec.set(key, std::move(v));
}

int RunCtx::run(const std::wstring& exe, const std::vector<std::wstring>& args, const ProcOpts& opts, const Process::LineFn& onLine,
                std::wstring* startErr, std::string* rawOut) {
    if (canceled()) return -1;
    Process p;
    if (rawOut) p.captureStdout(rawOut);
    log(L"> " + fileName(exe) + L" " + joinArgs(args));
    std::wstring err;
    if (!p.start(exe, args, opts, onLine, &err)) {
        if (startErr) *startErr = err;
        log(err);
        return -1;
    }
    q.attach(t, &p);
    int code = p.wait();
    q.attach(t, nullptr);
    return code;
}

// ---------- Queue ----------

void Queue::init(Deps* deps, std::function<Settings()> settings, std::function<EncoderCaps()> caps, Notify notify) {
    deps_ = deps;
    settings_ = std::move(settings);
    caps_ = std::move(caps);
    notify_ = std::move(notify);
    load();
    sched_ = std::thread(&Queue::scheduler, this);
}

void Queue::shutdown() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
        for (auto& t : tasks_) {
            if (t->th.joinable()) {
                if (!t->cancel) t->interrupted = true;  // one the user already canceled stays canceled
                t->cancel = true;
                if (t->proc) t->proc->kill();
            }
        }
    }
    cv_.notify_all();
    if (sched_.joinable()) sched_.join();
    for (auto& t : tasks_)
        if (t->th.joinable()) t->th.join();
    {
        std::unique_lock<std::mutex> lk(mu_);
        runDiscards(lk);
    }
    persist();
}

void Queue::load() {
    const json::Value v = json::load(queuePath());
    for (auto& o : v["tasks"].a) {
        if (o["spec"]["_remove"].boolean()) continue;  // 1.0.13 and earlier: removed while the app was closing
        auto t = std::make_unique<Task>();
        t->id = nextId_++;
        fields(*t, json::Load{o});
        if (t->state == TaskState::Running) t->state = TaskState::Waiting;  // interrupted: resume
        if (t->state == TaskState::Paused) t->stage = kPausedStage;
        tasks_.push_back(std::move(t));
    }
}

void Queue::persist() {
    std::lock_guard<std::mutex> one(saveMu_);
    json::Value root = json::Value::object();
    json::Value arr = json::Value::array();
    {
        std::lock_guard<std::mutex> lk(mu_);
        dirty_ = false;  // a change made while this is written saves again
        for (auto& t : tasks_) {
            if (t->state == TaskState::Canceled || t->removeWanted) continue;
            json::Save o;
            fields(*t, o);
            if (t->state == TaskState::Running) o("state", TaskState::Waiting);
            arr.push(std::move(o.v));
        }
    }
    root.set("version", 1);
    root.set("tasks", std::move(arr));
    if (!writeFileAtomic(queuePath(), json::dump(root, false))) logLine(L"Could not save the task list");
}

void Queue::change(const std::function<void()>& f) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        f();
        dirty_ = wake_ = true;
    }
    cv_.notify_all();
    if (notify_) notify_();
}

void Queue::changeOne(uint64_t id, const std::function<void(Task&)>& f) {
    change([&] {
        if (Task* t = find(id)) f(*t);
    });
}

void Queue::changeAll(TaskKind kind, const std::function<void(Task&)>& f) {
    change([&] {
        for (auto& t : tasks_)
            if (t->kind == kind) f(*t);
    });
}

void Queue::eraseIf(const std::function<bool(Task&)>& f) {
    change([&] { tasks_.remove_if([&](const std::unique_ptr<Task>& t) { return f(*t); }); });
}

uint64_t Queue::addOne(NewTask&& n) {
    auto t = std::make_unique<Task>();
    t->id = nextId_++;
    t->kind = n.kind;
    t->title = std::move(n.title);
    t->spec = std::move(n.spec);
    tasks_.push_back(std::move(t));
    return tasks_.back()->id;
}

uint64_t Queue::add(TaskKind kind, const std::wstring& title, const json::Value& spec) { return add(std::vector<NewTask>{{kind, title, spec}}); }

uint64_t Queue::add(std::vector<NewTask> tasks) {
    uint64_t first = 0;
    if (tasks.empty()) return 0;
    change([&] {
        for (auto& n : tasks) {
            uint64_t id = addOne(std::move(n));
            if (!first) first = id;
        }
    });
    return first;
}

Task* Queue::find(uint64_t id) {
    for (auto& t : tasks_)
        if (t->id == id) return t.get();
    return nullptr;
}

void Queue::update(Task& t, const std::function<void(Task&)>& f) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        f(t);
    }
    if (notify_) notify_();
}

void Queue::attach(Task& t, Process* p) {
    std::lock_guard<std::mutex> lk(mu_);
    t.proc = p;
    if (p && t.cancel) {  // canceled while it was starting: nothing else would stop it
        p->kill();
    } else if (p && t.pauseWanted) {
        p->suspend();
        t.state = TaskState::Paused;
    }
}

void Queue::pauseOne(Task& t) {
    if (t.state == TaskState::Waiting) {
        t.state = TaskState::Paused;
    } else if (t.state == TaskState::Running) {
        t.pauseWanted = true;  // between two processes: the next one starts suspended (attach)
        if (t.proc && t.proc->suspend()) t.state = TaskState::Paused;
    }
}

void Queue::resumeOne(Task& t) {
    if (t.state != TaskState::Paused) return;
    t.pauseWanted = false;
    if (t.live()) {
        if (t.proc) t.proc->resume();
        t.state = TaskState::Running;
    } else {
        t.state = TaskState::Waiting;
        t.stage.clear();
    }
}

bool Queue::retryOne(Task& t) {
    if (t.th.joinable() || (t.state != TaskState::Failed && t.state != TaskState::Canceled)) return false;
    t.state = TaskState::Waiting;
    t.error.clear();
    t.hint.clear();
    t.stage.clear();
    t.progress = -1;
    t.retryAt = 0;
    t.autoRetries = 0;
    t.triedUpdate = false;
    t.triedSoftware = false;  // the encoder choice or the driver may have changed
    return true;
}

void Queue::discardLater(const Task& t, bool canceled) {
    if (discard_) discards_.push_back({t.kind, t.spec, canceled});
}

void Queue::runDiscards(std::unique_lock<std::mutex>& lk) {
    if (discards_.empty()) return;
    std::vector<TaskDiscard> todo;
    todo.swap(discards_);
    lk.unlock();
    for (auto& d : todo) discard_(d);
    lk.lock();
}

bool Queue::removeOne(Task& t) {
    if (!t.live() && t.state != TaskState::Done && t.state != TaskState::Canceled) discardLater(t, false);
    if (!t.th.joinable()) return true;
    t.cancel = true;
    if (t.proc) t.proc->kill();
    t.removeWanted = true;
    return false;
}

void Queue::pause(uint64_t id) {
    changeOne(id, [this](Task& t) { pauseOne(t); });
}

void Queue::resume(uint64_t id) {
    changeOne(id, [this](Task& t) { resumeOne(t); });
}

void Queue::retry(uint64_t id) {
    changeOne(id, [this](Task& t) { retryOne(t); });
}

void Queue::cancel(uint64_t id) {
    changeOne(id, [this](Task& t) {
        if (t.live() && (t.state == TaskState::Running || t.state == TaskState::Paused)) {
            t.cancel = true;
            if (t.proc) t.proc->kill();
        } else if (t.state == TaskState::Waiting || t.state == TaskState::Paused || t.state == TaskState::Failed) {
            t.state = TaskState::Canceled;
            t.stage = L"canceled";
            discardLater(t, true);
        }
    });
}

void Queue::remove(uint64_t id) {
    eraseIf([&](Task& t) { return t.id == id && removeOne(t); });
}

// A task that ended a moment ago may still wait for the scheduler to join its thread: it goes then.
bool Queue::clearOne(Task& t) {
    if (t.state != TaskState::Done && t.state != TaskState::Canceled) return false;
    if (t.th.joinable()) t.removeWanted = true;
    return !t.th.joinable();
}

void Queue::clearFinished(TaskKind kind) {
    eraseIf([&](Task& t) { return t.kind == kind && clearOne(t); });
}

void Queue::clearFinished(const std::vector<uint64_t>& ids) {
    eraseIf([&](Task& t) { return std::find(ids.begin(), ids.end(), t.id) != ids.end() && clearOne(t); });
}

void Queue::pauseAll(TaskKind kind) {
    changeAll(kind, [this](Task& t) { pauseOne(t); });
}

void Queue::resumeAll(TaskKind kind) {
    changeAll(kind, [this](Task& t) { resumeOne(t); });
}

int Queue::retryFailed(TaskKind kind) {
    int n = 0;
    changeAll(kind, [&](Task& t) { n += t.state == TaskState::Failed && retryOne(t); });
    return n;
}

void Queue::removeAll(TaskKind kind) {
    eraseIf([&](Task& t) { return t.kind == kind && removeOne(t); });
}

std::vector<TaskView> Queue::snapshot() {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<TaskView> r;
    r.reserve(tasks_.size());
    for (auto& t : tasks_) {
        if (t->removeWanted) continue;
        TaskView v;
        static_cast<TaskInfo&>(v) = *t;
        v.order = t->spec["order"].integer(0);
        v.sub = (int)t->spec["orderSub"].integer(0);
        v.source = t->spec[t->kind == TaskKind::Download ? "url" : "input"].wstr();
        v.outDir = t->spec["outDir"].wstr();
        v.thumb = t->spec["thumb"].str();
        r.push_back(std::move(v));
    }
    return r;
}

std::vector<std::wstring> Queue::taskLog(uint64_t id) {
    std::lock_guard<std::mutex> lk(mu_);
    Task* t = find(id);
    return t ? t->log : std::vector<std::wstring>();
}

int Queue::running() const {
    std::lock_guard<std::mutex> lk(mu_);
    int n = 0;
    for (auto& t : tasks_)
        if (t->th.joinable()) n++;
    return n;
}

bool Queue::busy() const {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& t : tasks_)
        if (t->th.joinable() || t->state == TaskState::Waiting || t->state == TaskState::Paused) return true;
    return false;
}

void Queue::kick() {
    std::lock_guard<std::mutex> lk(mu_);
    wake_ = true;
    cv_.notify_all();
}

void Queue::schedule() {
    int64_t now = (int64_t)GetTickCount64();
    int counts[3] = {0, 0, 0};
    for (auto& t : tasks_)
        if (t->th.joinable()) counts[(int)t->kind]++;
    const Settings s = settings_ ? settings_() : Settings();
    const int limits[3] = {s.maxDownloads, s.maxEncodes, s.maxRemux};
    for (auto& up : tasks_) {
        Task* t = up.get();
        if (t->state != TaskState::Waiting || t->th.joinable()) continue;
        if (t->retryAt && now < t->retryAt) continue;
        int k = (int)t->kind;
        if (counts[k] >= limits[k]) continue;
        counts[k]++;
        t->state = TaskState::Running;
        t->cancel = false;
        t->pauseWanted = false;
        t->ended = false;
        t->retryAt = 0;
        t->error.clear();
        t->hint.clear();
        t->stage = L"starting";
        t->th = std::thread(&Queue::runTask, this, t);
    }
}

void Queue::scheduler() {
    int64_t nextSave = 0;
    std::unique_lock<std::mutex> lk(mu_);
    while (true) {
        // Asleep until something changes, an automatic retry is due or a save is due: no timer while idle.
        int64_t now = (int64_t)GetTickCount64(), due = dirty_ ? nextSave : INT64_MAX;
        for (auto& t : tasks_)
            if (t->state == TaskState::Waiting && t->retryAt > now) due = std::min(due, t->retryAt);
        auto awake = [this] { return stop_ || wake_; };
        if (due == INT64_MAX) cv_.wait(lk, awake);
        else if (due > now) cv_.wait_for(lk, std::chrono::milliseconds(due - now), awake);
        if (stop_) return;
        wake_ = false;
        runDiscards(lk);  // before a retry of the same task can start
        // Join finished runners; drop tasks removed while running.
        std::vector<std::thread> toJoin;
        for (auto it = tasks_.begin(); it != tasks_.end();) {
            Task* t = it->get();
            if (t->th.joinable() && t->ended) toJoin.push_back(std::move(t->th));
            if (!t->th.joinable() && t->removeWanted) it = tasks_.erase(it);
            else ++it;
        }
        schedule();
        bool save = dirty_ && (int64_t)GetTickCount64() >= nextSave;
        lk.unlock();
        for (auto& th : toJoin) th.join();
        if (save) {
            // Once a second at most, and less often when a huge list takes long to write.
            int64_t t0 = (int64_t)GetTickCount64();
            persist();
            int64_t t1 = (int64_t)GetTickCount64();
            nextSave = t1 + std::max<int64_t>(1000, 20 * (t1 - t0));
        }
        lk.lock();
    }
}

void Queue::runTask(Task* t) {
    RunCtx ctx{*this, *t, *deps_, settings_ ? settings_() : Settings(), caps_ ? caps_() : EncoderCaps()};
    RunResult r;
    Runner& run = runners_[(int)t->kind];
    if (run) r = run(ctx);
    else r.error = L"No runner";
    std::wstring outcome;
    {
        std::lock_guard<std::mutex> lk(mu_);
        t->proc = nullptr;
        t->ended = true;
        t->speed.clear();
        t->eta = -1;
        auto end = [&](TaskState s, const std::wstring& stage) {
            t->state = s;
            t->stage = stage;
            t->progress = s == TaskState::Done ? 1 : -1;
        };
        if (r.ok) {  // finished, even if a cancel or the app's end came in its last moments
            end(TaskState::Done, L"done");
            t->result = r.result;
        } else if (t->interrupted) {
            // App shutdown: keep the task (a paused one stays paused) so the next start continues it.
            if (t->state == TaskState::Paused) t->pauseWanted = true;
            end(TaskState::Waiting, L"interrupted, resumes");
        } else if (t->cancel) {
            end(TaskState::Canceled, L"canceled");
            discardLater(*t, true);
        } else if (r.retryNow) {
            end(TaskState::Waiting, L"retrying");
            t->attempts++;
            t->error = r.error;
        } else if (r.retryAfterMs > 0 && t->autoRetries < 2) {
            end(TaskState::Waiting, L"retrying in " + std::to_wstring(r.retryAfterMs / 1000) + L" s");
            t->autoRetries++;
            t->attempts++;
            t->retryAt = (int64_t)GetTickCount64() + r.retryAfterMs;
            t->error = r.error;
            t->hint = r.hint;
        } else {
            end(TaskState::Failed, L"failed");
            t->error = r.error.empty() ? L"Failed" : r.error;
            t->hint = r.hint;
        }
        if (t->state == TaskState::Waiting && t->pauseWanted) end(TaskState::Paused, kPausedStage);  // a pause asked for before the retry holds it
        if (t->state == TaskState::Done && !t->result.empty()) t->log.push_back(L"done: " + t->result);
        if (t->state == TaskState::Failed) t->log.push_back(L"failed: " + t->error + (t->hint.empty() ? L"" : L"  (" + t->hint + L")"));
        dirty_ = wake_ = true;
        outcome = std::wstring(stateName(t->state)) + L": " + t->title + (t->error.empty() || t->state == TaskState::Done ? L"" : L" - " + t->error);
    }
    logLine(outcome);
    cv_.notify_all();
    if (notify_) notify_();
}

}  // namespace ea
