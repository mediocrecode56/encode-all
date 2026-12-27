#include "settings.h"

#include <algorithm>
#include <deque>

#include "../core/util.h"

namespace ea {

bool isPortable() {
    static const bool portable = fileExists(joinPath(dirName(exePath()), L"portable"));
    return portable;
}

static std::wstring gDataDir;

void setDataDir(const std::wstring& dir) { gDataDir = dir; }

std::wstring dataDir() {
    std::wstring& d = gDataDir;
    static bool made = false;
    if (d.empty()) d = isPortable() ? joinPath(dirName(exePath()), L"data") : joinPath(localAppData(), L"Encode All");
    if (!made) made = makeDirs(d);
    return d;
}

static std::wstring settingsPath() { return joinPath(dataDir(), L"settings.json"); }

// Every stored setting, once (see json::Save and json::Load).
template <class S, class F> static void fields(S& s, F&& f) {
    f("dlDir", s.dlDir);
    f("convertDir", s.convertDir);
    f("remuxDir", s.remuxDir);
    f("dlOut", s.dlOut, 0, 5);
    f("dlCrf", s.dlCrf, 0, 51);
    f("dlHevc", s.dlHevc);
    f("dlChannels", s.dlChannels, 0, 2);
    f("metadata", s.metadata);
    f("chapters", s.chapters);
    f("thumbnail", s.thumbnail);
    f("subs", s.subs);
    f("fragments", s.fragments, 1, 32);
    f("cookiesBrowser", s.cookiesBrowser);
    f("cookiesFile", s.cookiesFile);
    f("maxDownloads", s.maxDownloads, 1, 8);
    f("maxEncodes", s.maxEncodes, 1, 4);
    f("maxRemux", s.maxRemux, 1, 8);
    f("lowPriority", s.lowPriority);
    f("theme", s.theme, 0, 2);
    f("autoUpdateApp", s.autoUpdateApp);
    f("autoUpdateDeps", s.autoUpdateDeps);
    f("nightlyFallback", s.nightlyFallback);
    f("keepAudioSource", s.keepAudioSource);
    f("convertDefault", s.convertDefault);
    f("remuxDefault", s.remuxDefault);
    f("convertPresetName", s.convertPresetName);
    f("remuxPresetName", s.remuxPresetName);
    f("remuxPresets", s.remuxPresets);
    f("convert", s.convert);
    f("convertPreset", s.convertPreset, 0, 4);
    f("remuxContainer", s.remuxContainer, 0, 1);  // MP4 or MOV (an old MKV choice becomes MP4)
    f("remuxAudio", s.remuxAudio, 0, 2);
    f("remuxAacKbps", s.remuxAacKbps, 64, 512);
    f("remuxChannels", s.remuxChannels, 0, 2);
    f("remuxPcmBits", s.remuxPcmBits);
    f("dlCpu", s.dlCpu);
    f("convertCpu", s.convertCpu);
    f("gpu", s.gpu, 0, (int)Accel::AMF);
    f("autoClear", s.autoClear);
    f("autoPaste", s.autoPaste);
    f("explorerMenu", s.explorerMenu);
    f("winX", s.winX);
    f("winY", s.winY);
    f("winW", s.winW);
    f("winH", s.winH);
    f("winMax", s.winMax);
    f("tab", s.tab, 0, 2);
    f("encoderCaps", s.encoderCaps);
    f("encoderCapsFor", s.encoderCapsFor);
}

json::Value Settings::toJson() const {
    json::Save out;
    fields(*this, out);
    return out.v;
}

void Settings::fromJson(const json::Value& v) {
    *this = Settings();
    explorerMenu = !isPortable();  // a portable copy leaves no trace unless asked
    // 1.0.4 and earlier stored a PCM switch.
    if (!v.has("remuxAudio") && v["remuxPcm"].boolean()) remuxAudio = RemuxAudio::PCM;
    // 1.0.14 and earlier had one encoder for the whole app, whose CPU only switch sat on Convert: it stays
    // a Convert choice, and downloads go back to the graphics card.
    const Accel old = (Accel)std::clamp((int)v["encoder"].num(0), 0, (int)Accel::AMF);
    convertCpu = old == Accel::Software;
    if (!v.has("gpu")) gpu = old;
    fields(*this, json::Load{v});
    if (gpu == Accel::Software) gpu = Accel::Auto;
    if (!remuxPresets.isObj()) remuxPresets = json::Value::object();
    remuxPcmBits = pcmBitsOr0(remuxPcmBits);
}

Settings loadSettings() {
    Settings s;
    s.fromJson(json::load(settingsPath()));
    if (s.dlDir.empty()) s.dlDir = downloadsFolder();
    return s;
}

RemuxSpec Settings::remuxSpec(const RemuxSpec& tracks) const {
    RemuxSpec rs = tracks;
    rs.container = remuxContainer;
    rs.audio = remuxAudio;
    rs.pcmBits = remuxPcmBits;
    rs.aacKbps = remuxAacKbps;
    rs.channels = remuxChannels;
    return rs;
}

void Settings::applyRemux(const RemuxSpec& r) {
    remuxContainer = r.container;
    remuxAudio = r.audio;
    remuxPcmBits = r.pcmBits;
    remuxAacKbps = r.aacKbps;
    remuxChannels = r.channels;
}

bool saveSettings(const Settings& s) { return writeFileAtomic(settingsPath(), json::dump(s.toJson(), true)); }

std::vector<CustomPreset> loadPresets() {
    std::vector<CustomPreset> r;
    for (auto& p : json::load(joinPath(dataDir(), L"presets.json")).a) r.push_back({p["name"].wstr(), ConvertSpec::fromJson(p["spec"])});
    return r;
}

bool savePresets(const std::vector<CustomPreset>& ps) {
    json::Value a = json::Value::array();
    for (auto& p : ps) {
        json::Value o = json::Value::object();
        o.set("name", p.name);
        o.set("spec", p.spec.toJson());
        a.push(o);
    }
    return writeFileAtomic(joinPath(dataDir(), L"presets.json"), json::dump(a, true));
}

static std::mutex gHistMu;
static std::wstring historyPath() { return joinPath(dataDir(), L"history.jsonl"); }

void appendHistory(const HistoryItem& h) {
    std::lock_guard<std::mutex> lk(gHistMu);
    json::Value o = json::Value::object();
    o.set("when", h.when);
    o.set("title", h.title);
    o.set("url", h.url);
    o.set("path", h.path);
    appendFile(historyPath(), json::dump(o) + "\n");
}

std::vector<HistoryItem> loadHistory(size_t max) {
    std::lock_guard<std::mutex> lk(gHistMu);
    std::vector<HistoryItem> r;
    std::string t;
    if (!readFile(historyPath(), t)) return r;
    auto lines = split(t, '\n');
    for (size_t i = lines.size(); i-- > 0 && r.size() < max;) {
        json::Value o;
        if (!json::parse(lines[i], o)) continue;
        r.push_back({o["when"].wstr(), o["title"].wstr(), o["url"].wstr(), o["path"].wstr()});
    }
    return r;
}

bool clearHistory() {
    std::lock_guard<std::mutex> lk(gHistMu);
    return !fileExists(historyPath()) || removeFile(historyPath());
}

static std::mutex gLogMu;
static std::deque<std::wstring> gLogTail;

void logLine(const std::wstring& line) {
    std::lock_guard<std::mutex> lk(gLogMu);
    static bool trimmed = false;
    std::wstring p = joinPath(dataDir(), L"encodeall.log");
    if (!trimmed) {
        trimmed = true;
        if (fileSize(p) > (1u << 20)) {
            std::string t;
            if (readFile(p, t)) writeFileAtomic(p, t.substr(t.size() - (256u << 10)));
        }
    }
    std::wstring full = nowStamp() + L"  " + line;
    gLogTail.push_back(full);
    while (gLogTail.size() > 2000) gLogTail.pop_front();
    appendFile(p, narrow(full) + "\r\n");
}

std::vector<std::wstring> recentLog(size_t max) {
    std::lock_guard<std::mutex> lk(gLogMu);
    size_t n = std::min(max, gLogTail.size());
    return std::vector<std::wstring>(gLogTail.end() - n, gLogTail.end());
}

}  // namespace ea
