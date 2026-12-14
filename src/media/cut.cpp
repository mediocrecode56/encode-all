#include "cut.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "../core/util.h"
#include "compat.h"

namespace ea {

static std::string num(double v) {
    char b[32];
    snprintf(b, sizeof b, "%.6f", v);
    return b;
}

bool CutList::active() const {
    for (char r : removed)
        if (r) return true;
    return false;
}

Range CutList::part(int i, double duration) const {
    double a = i > 0 && i - 1 < (int)points.size() ? points[i - 1] : 0;
    double b = i < (int)points.size() ? points[i] : duration;
    return {a, b};
}

int CutList::partAt(double t) const {
    return (int)(std::upper_bound(points.begin(), points.end(), t) - points.begin());
}

std::vector<Range> CutList::keep(double duration) const {
    std::vector<Range> r;
    for (int i = 0; i < parts(); i++) {
        if (i < (int)removed.size() && removed[i]) continue;
        Range p = part(i, duration);
        if (p.second <= p.first) continue;
        if (!r.empty() && std::fabs(r.back().second - p.first) < 1e-9) r.back().second = p.second;
        else r.push_back(p);
    }
    return r;
}

double CutList::kept(double duration) const {
    double s = 0;
    for (auto& k : keep(duration)) s += k.second - k.first;
    return s;
}

void CutList::normalize(double duration) {
    // Flags follow the part each point list had; rebuild them by the middles of the new parts.
    CutList old = *this;
    old.removed.resize(old.parts(), 0);
    std::vector<double> p;
    for (double t : points)
        if (std::isfinite(t) && t > 0.0005 && (duration <= 0 || t < duration - 0.0005)) p.push_back(t);
    std::sort(p.begin(), p.end());
    std::vector<double> u;
    for (double t : p)
        if (u.empty() || t - u.back() >= 0.001) u.push_back(t);
    points = u;
    removed.assign(parts(), 0);
    for (int i = 0; i < parts(); i++) {
        Range r = part(i, duration > 0 ? duration : (points.empty() ? 1 : points.back() + 1));
        removed[i] = old.removed[old.partAt((r.first + r.second) / 2)];
    }
}

void CutList::split(double t, double duration) {
    if (t <= 0 || (duration > 0 && t >= duration)) return;
    for (double p : points)
        if (std::fabs(p - t) < 0.001) return;
    removed.resize(parts(), 0);
    int i = partAt(t);
    points.insert(points.begin() + i, t);
    removed.insert(removed.begin() + i, removed[i]);
}

void CutList::erase(int point) {
    if (point < 0 || point >= (int)points.size()) return;
    removed.resize(parts(), 0);
    char joined = removed[point] && removed[point + 1];
    points.erase(points.begin() + point);
    removed.erase(removed.begin() + point);
    removed[point] = joined;
}

void CutList::snap(const std::vector<double>& grid, double duration) {
    if (grid.empty()) return;
    for (double& t : points) t = nearestIn(grid, t);
    normalize(duration);
}

double CutList::inPoint(double duration) const {
    auto k = keep(duration);
    return k.empty() ? 0 : k.front().first;
}

double CutList::outPoint(double duration) const {
    auto k = keep(duration);
    return k.empty() ? duration : k.back().second;
}

std::vector<Range> CutList::innerRemoved(double duration) const {
    std::vector<Range> r;
    auto k = keep(duration);
    for (size_t i = 1; i < k.size(); i++) r.push_back({k[i - 1].second, k[i].first});
    return r;
}

CutList CutList::fromKeep(const std::vector<Range>& keep, double duration, bool lossless) {
    CutList c;
    c.lossless = lossless;
    std::vector<Range> k;
    for (auto r : keep) {
        r.first = std::max(0.0, r.first);
        r.second = std::min(duration, r.second);
        if (r.second - r.first >= 0.001) k.push_back(r);
    }
    std::sort(k.begin(), k.end());
    for (auto& r : k) {
        if (r.first > 0.0005) c.points.push_back(r.first);
        if (r.second < duration - 0.0005) c.points.push_back(r.second);
    }
    c.normalize(duration);
    for (int i = 0; i < c.parts(); i++) {
        Range p = c.part(i, duration);
        double mid = (p.first + p.second) / 2;
        bool in = false;
        for (auto& r : k) in = in || (mid >= r.first && mid < r.second);
        c.removed[i] = in ? 0 : 1;
    }
    return c;
}

// The span [a, b] kept, minus the removed parts inside it.
static CutList withSpan(const CutList& c, double a, double b, double duration) {
    std::vector<Range> keep;
    double at = a;
    for (auto& r : c.innerRemoved(duration)) {
        if (r.second <= a || r.first >= b) continue;
        if (r.first > at) keep.push_back({at, r.first});
        at = std::max(at, r.second);
    }
    if (b > at) keep.push_back({at, b});
    return CutList::fromKeep(keep, duration, c.lossless);
}

void CutList::setIn(double t, double duration) {
    t = std::clamp(t, 0.0, duration);
    double out = outPoint(duration);
    if (t >= out - 0.0005) out = duration;
    if (t >= duration - 0.0005) return;
    *this = withSpan(*this, t, out, duration);
}

void CutList::setOut(double t, double duration) {
    t = std::clamp(t, 0.0, duration);
    double in = inPoint(duration);
    if (t <= in + 0.0005) in = 0;
    if (t <= 0.0005) return;
    *this = withSpan(*this, in, t, duration);
}

json::Value CutList::toJson() const {
    json::Value v = json::Value::object();
    json::Value p = json::Value::array(), r = json::Value::array();
    for (double t : points) p.push(t);
    for (int i = 0; i < parts(); i++) r.push(i < (int)removed.size() && removed[i] != 0);
    v.set("points", p);
    v.set("removed", r);
    v.set("lossless", lossless);
    return v;
}

CutList CutList::fromJson(const json::Value& v) {
    CutList c;
    if (!v.isObj()) return c;
    for (auto& t : v["points"].a) c.points.push_back(t.num());
    for (auto& r : v["removed"].a) c.removed.push_back(r.boolean() ? 1 : 0);
    c.lossless = v["lossless"].boolean(true);
    c.removed.resize(c.parts(), 0);
    return c;
}

std::wstring describeCuts(const CutList& c, double duration) {
    if (!c.active()) return L"";
    auto k = c.keep(duration);
    if (k.empty()) return L"every part removed";
    return L"keeps " + std::to_wstring(k.size()) + (k.size() == 1 ? L" part, " : L" parts, ") + fmtDuration(c.kept(duration)) + L" of " +
           fmtDuration(duration);
}

static bool openEnd(const Range& r, double duration) { return duration > 0 && r.second >= duration - 1e-6; }

std::string cutVideoFilter(const std::vector<Range>& keep, double duration, double guard) {
    std::string sel, off;
    for (size_t i = 0; i < keep.size(); i++) {
        const Range& r = keep[i];
        std::string term = "gte(t," + num(r.first - guard) + ")";
        if (!openEnd(r, duration)) term += "*lt(t," + num(r.second - guard) + ")";
        sel += (sel.empty() ? "" : "+") + term;
        // Each kept frame moves back by the time removed before it.
        if (i == 0) {
            if (r.first > 0) off = num(r.first);
        } else {
            off += (off.empty() ? "" : "+") + std::string("gte(T,") + num(r.first - guard) + ")*" + num(r.first - keep[i - 1].second);
        }
    }
    std::string f = "select='" + sel + "'";
    if (!off.empty()) f += ",setpts='PTS-(" + off + ")/TB'";
    return f;
}

std::string cutAudioFilter(const std::vector<Range>& keep, double duration) {
    auto trim = [&](const Range& r) {
        std::string t = "atrim=start=" + num(r.first);
        if (!openEnd(r, duration)) t += ":end=" + num(r.second);
        if (r.first > 0) t += ",asetpts=PTS-STARTPTS";  // a part from 0 keeps the stream's own start
        return t;
    };
    if (keep.size() == 1) return trim(keep[0]);
    std::string n = std::to_string(keep.size());
    std::string f = "asplit=" + n;
    for (size_t i = 0; i < keep.size(); i++) f += "[eacut" + std::to_string(i) + "]";
    for (size_t i = 0; i < keep.size(); i++) f += ";[eacut" + std::to_string(i) + "]" + trim(keep[i]) + "[eapart" + std::to_string(i) + "]";
    f += ";";
    for (size_t i = 0; i < keep.size(); i++) f += "[eapart" + std::to_string(i) + "]";
    return f + "concat=n=" + n + ":v=0:a=1";
}

std::vector<double> parseKeyframes(const std::string& csv, double startTime) {
    std::vector<double> r;
    size_t i = 0;
    while (i < csv.size()) {
        size_t e = csv.find('\n', i);
        if (e == std::string::npos) e = csv.size();
        std::string line = csv.substr(i, e - i);
        i = e + 1;
        size_t comma = line.find(',');
        if (comma == std::string::npos || line.find('K', comma) == std::string::npos) continue;
        char* end = nullptr;
        double t = strtod(line.c_str(), &end);
        if (end == line.c_str() || !std::isfinite(t)) continue;  // "N/A"
        r.push_back(t - startTime);
    }
    std::sort(r.begin(), r.end());
    r.erase(std::unique(r.begin(), r.end(), [](double a, double b) { return std::fabs(a - b) < 1e-6; }), r.end());
    return r;
}

double nearestIn(const std::vector<double>& v, double t) {
    if (v.empty()) return t;
    auto it = std::lower_bound(v.begin(), v.end(), t);
    if (it == v.end()) return v.back();
    if (it == v.begin()) return *it;
    return (t - *(it - 1) <= *it - t) ? *(it - 1) : *it;
}

AudioCut pickAudioPackets(const std::vector<CutPacket>& pk, double placed, double videoAt, double start, double len, bool fromFileStart) {
    AudioCut r;
    if (pk.empty()) return r;
    auto nearest = [&](double want, double after) {
        int best = -1;
        for (int i = 0; i < (int)pk.size(); i++) {
            if (pk[i].pts <= after) continue;
            if (best < 0 || std::fabs(pk[i].pts - want) < std::fabs(pk[best].pts - want)) best = i;
        }
        return best;
    };
    int s = fromFileStart ? 0 : nearest(start + (placed - videoAt), -1e18);
    if (s < 0) return r;
    r.first = pk[s].pts;
    if (fromFileStart) placed = r.first;
    if (len > 0) {
        // The part ends where the next part's picture starts on the output timeline.
        int e = nearest(r.first + (videoAt + len - placed), r.first);
        if (e < 0) return r;
        r.length = pk[e].pts - r.first;
    }
    r.ok = true;
    return r;
}

// ---------- the lossless plan ----------

namespace {
struct OutFormat {
    const wchar_t* ext;
    const char* muxer;
    bool mov;          // MP4 family: hvc1 tag, faststart
    bool attachments;  // Matroska
};
OutFormat formatFor(const std::wstring& path) {
    std::wstring e = extension(path);
    if (e == L".mp4" || e == L".m4v") return {e == L".m4v" ? L".m4v" : L".mp4", "mp4", true, false};
    if (e == L".mov") return {L".mov", "mov", true, false};
    if (e == L".m4a") return {L".m4a", "ipod", true, false};
    if (e == L".mkv") return {L".mkv", "matroska", false, true};
    if (e == L".mka") return {L".mka", "matroska", false, true};
    if (e == L".webm") return {L".webm", "webm", false, false};
    if (e == L".mp3") return {L".mp3", "mp3", false, false};
    if (e == L".flac") return {L".flac", "flac", false, false};
    if (e == L".wav") return {L".wav", "wav", false, false};
    if (e == L".ogg") return {L".ogg", "ogg", false, false};
    if (e == L".opus") return {L".opus", "opus", false, false};
    if (e == L".ts" || e == L".m2ts" || e == L".mts") return {L".ts", "mpegts", false, false};
    return {nullptr, "matroska", false, true};
}
std::wstring W(const std::string& s) { return widen(s); }
std::wstring I(int n) { return std::to_wstring(n); }
}  // namespace

Plan planLosslessCut(const MediaInfo& m, const CutList& c) {
    Plan p;
    if (!m.ok) {
        p.error = m.error.empty() ? L"File not analysed" : m.error;
        return p;
    }
    auto keep = c.keep(m.duration);
    if (keep.empty()) {
        p.error = L"Every part is removed: keep at least one.";
        return p;
    }
    OutFormat f = formatFor(m.path);
    p.ext = f.ext ? f.ext : L".mkv";
    p.cls = QualityClass::Copy;
    p.cut.keep = keep;
    double kept = c.kept(m.duration);
    p.outDuration = kept;
    p.lines.push_back(L"cut: " + describeCuts(c, m.duration) + L", on keyframes; nothing is re-encoded");
    if (!f.ext) p.lines.push_back(L"saved as MKV (Matroska holds every stream of this " + extension(m.path) + L" file)");
    const StreamInfo* v = m.video();
    std::vector<const StreamInfo*> fromSource;
    for (const auto& st : m.streams) {
        if (st.isVideo()) {
            if (&st != v) {
                p.lines.push_back(L"video #" + I(st.index) + L": NOT included (a lossless cut keeps the first video track)");
                continue;
            }
            p.cut.tracks.push_back({CutTrack::Video, st.index, st.codec});
            p.lines.push_back(L"video #" + I(st.index) + L": copied bit-for-bit (" + W(st.codec) + L"), whole GOPs from each cut");
        } else if (st.isAudio()) {
            bool pcm = startsWith(st.codec, "pcm_");
            p.cut.tracks.push_back({pcm ? CutTrack::Pcm : CutTrack::Packets, st.index, st.codec});
            p.lines.push_back(L"audio #" + I(st.index) + (pcm ? L": PCM, cut to the sample (identical samples)"
                                                              : L": copied bit-for-bit (" + W(st.codec) + L"), cut on its packets (within " +
                                                                    (st.sampleRate > 0 ? I((int)std::lround(512000.0 / st.sampleRate)) : I(11)) + L" ms of the picture)"));
        } else if (st.isSub()) {
            p.cut.tracks.push_back({CutTrack::Subtitle, st.index, st.codec});
            p.lines.push_back(L"subtitle #" + I(st.index) + L": copied (" + W(st.codec) + L"), cues moved with their parts");
        } else if (st.type == "video" && st.attachedPic) {
            fromSource.push_back(&st);
            p.lines.push_back(L"cover #" + I(st.index) + L": copied");
        } else if (st.type == "attachment") {
            if (f.attachments) {
                fromSource.push_back(&st);
                p.lines.push_back(L"attachment #" + I(st.index) + L": copied");
            } else {
                p.lines.push_back(L"attachment #" + I(st.index) + L" (" + W(st.filename) + L"): NOT included (only MKV holds attachments)");
            }
        } else {
            p.lines.push_back(W(st.type) + L" #" + I(st.index) + L" (" + W(st.codec) + L"): NOT included (data streams are not carried)");
        }
    }
    if (p.cut.tracks.empty()) {
        p.error = L"Nothing to cut: the file has no video or audio stream.";
        p.cut = {};
        return p;
    }
    if (m.chapters) p.lines.push_back(I(m.chapters) + L" chapters: NOT included (the cut moves them)");
    // The join: input i is track i's parts, then the source (metadata, covers, attachments).
    int src = (int)p.cut.tracks.size(), o = 0;
    auto meta = [&](const StreamInfo& st) {
        p.args.insert(p.args.end(), {L"-map_metadata:s:" + I(o), I(src) + L":s:" + I(st.index)});
        std::wstring d = st.isDefault ? L"default" : L"";
        if (st.forced) d += d.empty() ? L"forced" : L"+forced";
        p.args.insert(p.args.end(), {L"-disposition:" + I(o), d.empty() ? L"0" : d});
    };
    for (size_t i = 0; i < p.cut.tracks.size(); i++) {
        const CutTrack& t = p.cut.tracks[i];
        const StreamInfo* st = nullptr;
        for (auto& s : m.streams)
            if (s.index == t.index) st = &s;
        p.args.insert(p.args.end(), {L"-map", I((int)i) + L":0"});
        if (t.mode == CutTrack::Video && st->codec == "hevc" && f.mov) p.args.insert(p.args.end(), {L"-tag:" + I(o), L"hvc1"});
        meta(*st);
        OutExpect e;
        if (st->isAudio()) {
            e.type = "audio";
            e.codec = st->codec;
            e.channels = st->channels;
            e.sampleRate = st->sampleRate;
        } else {
            e.type = st->type;
            e.codec = st->codec;
        }
        if (t.mode != CutTrack::Pcm) p.copiedSourceStreams.push_back(st->index);
        p.expect.push_back(e);
        o++;
    }
    for (auto* st : fromSource) {
        p.args.insert(p.args.end(), {L"-map", I(src) + L":" + I(st->index)});
        if (st->attachedPic) p.args.insert(p.args.end(), {L"-disposition:" + I(o), L"attached_pic"});
        OutExpect e;
        e.type = st->type;
        if (st->type != "attachment") e.codec = st->codec;
        p.expect.push_back(e);
        o++;
    }
    p.args.insert(p.args.end(), {L"-c", L"copy", L"-map_metadata", I(src), L"-map_chapters", L"-1"});
    if (f.mov) p.args.insert(p.args.end(), {L"-movflags", L"+faststart"});
    p.args.insert(p.args.end(), {L"-max_muxing_queue_size", L"4096", L"-f", W(f.muxer)});
    p.outStreams = o;
    p.estBytes = m.duration > 0 ? (double)m.size * kept / m.duration : 0;
    p.estText = p.estBytes > 0 ? L"~" + fmtBytes(p.estBytes) : L"unknown";
    p.ok = true;
    return p;
}

}  // namespace ea
