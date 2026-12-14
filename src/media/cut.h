// Cutting a file: the parts to keep, a lossless plan (cuts on keyframes, every stream copied
// bit-for-bit) and the frame-exact filters an encode uses instead.
#pragma once
#include <string>
#include <utility>
#include <vector>

#include "../core/json.h"
#include "encode.h"
#include "probe.h"

namespace ea {

using Range = std::pair<double, double>;  // [start, end) in seconds from the file's start

// Cut points split the timeline into parts; each part is kept or removed. Times count from the
// file's first timestamp (MediaInfo::startTime), as FFmpeg's -ss and filters see them.
struct CutList {
    std::vector<double> points;  // ascending, strictly inside (0, duration)
    std::vector<char> removed;   // one flag per part: points.size() + 1
    // LOSSLESS: the points are keyframes and every stream is copied (the Convert options do not apply).
    // EXACT: any frame; the video and audio are encoded with the Convert options.
    bool lossless = true;

    bool active() const;  // some part is removed
    int parts() const { return (int)points.size() + 1; }
    Range part(int i, double duration) const;
    int partAt(double t) const;
    std::vector<Range> keep(double duration) const;  // the kept parts, neighbours merged
    double kept(double duration) const;
    void normalize(double duration);  // sorted, deduplicated (1 ms), inside the file, flags sized
    void split(double t, double duration);  // a new point; both halves keep the part's flag
    void erase(int point);                  // joins the parts beside it (kept if either was)
    // Moves every point to its nearest one in `grid` (keyframes); flags follow the parts' middles.
    void snap(const std::vector<double>& grid, double duration);
    // One In and one Out per file: In is where the first kept part starts, Out where the last one ends
    // (0 and duration when nothing at the ends is removed). Setting one replaces it: everything before In
    // and after Out is removed, parts removed between them stay removed, the rest is kept. An In at or
    // after Out moves Out to the end (an Out at or before In moves In to the start).
    double inPoint(double duration) const;
    double outPoint(double duration) const;
    void setIn(double t, double duration);
    void setOut(double t, double duration);
    // The parts between In and Out that are removed (splits inside the kept span).
    std::vector<Range> innerRemoved(double duration) const;
    // Kept ranges back into points and flags.
    static CutList fromKeep(const std::vector<Range>& keep, double duration, bool lossless);
    json::Value toJson() const;
    static CutList fromJson(const json::Value& v);
};

// "keeps 2 parts, 01:23 of 04:10" (empty when nothing is removed).
std::wstring describeCuts(const CutList& c, double duration);
// The output file name gets this before its extension.
inline const wchar_t* kCutSuffix = L" (cut)";

// Frame-exact cuts for an encode. Video: select the kept frames and close the gaps (exact for any frame
// rate); `guard` (half a frame) keeps a frame on a cut point in the part it starts. Audio: sample-exact trims.
std::string cutVideoFilter(const std::vector<Range>& keep, double duration, double guard);
std::string cutAudioFilter(const std::vector<Range>& keep, double duration);

// The lossless cut: each stream is cut on its own into parts (the runner extracts them, see runners.cpp),
// then the parts are joined. The plan says what each stream gets and holds the join's arguments, with the
// inputs in CutJob order: the video's parts, each track's parts, then the source itself.
Plan planLosslessCut(const MediaInfo& m, const CutList& c);

// Keyframes of one stream from `ffprobe -show_entries packet=pts_time,flags -of csv=p=0`, relative to
// `startTime`, ascending.
std::vector<double> parseKeyframes(const std::string& csv, double startTime);
// Nearest value in an ascending list (or t itself when the list is empty).
double nearestIn(const std::vector<double>& v, double t);

// Audio packets for the lossless cut: packets cannot be split, so each part starts with the packet that
// keeps the audio where the video expects it and ends where the next part's video starts. The audio stays
// gapless and within half a packet of the picture, with no drift however many parts there are.
struct CutPacket {
    double pts = 0;  // relative to the file's start
};
struct AudioCut {
    bool ok = false;
    double first = 0;  // pts of the part's first packet
    double length = 0;  // up to the next part's first packet (0: to the end of the stream)
};
// `pk`: packets near the part's start and end, ascending. `placed`: where the audio written so far ends on
// the output timeline; `videoAt`: where this part's picture starts on it; `start`/`len` the part (len 0: to
// the end). The first part from 0 starts at the stream's first packet (even a negative priming one).
AudioCut pickAudioPackets(const std::vector<CutPacket>& pk, double placed, double videoAt, double start, double len, bool fromFileStart);

}  // namespace ea
