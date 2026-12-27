// Settings, presets and history, stored as small JSON files in the data folder.
#pragma once
#include <mutex>
#include <string>
#include <vector>

#include "../core/json.h"
#include "../dl/ytdlp.h"
#include "../media/encode.h"

namespace ea {

std::wstring dataDir();  // portable "data\" beside the exe, else %LOCALAPPDATA%\Encode All
void setDataDir(const std::wstring& dir);  // tests only: keeps their data away from the app's
bool isPortable();

struct Settings {
    std::wstring dlDir, convertDir, remuxDir;  // empty convert/remux dir = next to the source
    DlOut dlOut = DlOut::MP4;
    int dlCrf = 16;  // MP4/MOV download quality: 12 extreme, 14 high, 16 normal
    bool dlHevc = false;  // MP4/MOV download codec: H.265 instead of H.264
    int dlChannels = 0;   // 0 source (copied), 1 mono, 2 stereo; MP4, MOV, MP3 and WAV (Original stays as it comes)
    bool metadata = true, chapters = true, thumbnail = false, subs = false;
    int fragments = 8;
    std::wstring cookiesBrowser, cookiesFile;
    int maxDownloads = 3, maxEncodes = 1, maxRemux = 2;
    bool lowPriority = true;
    int theme = 0;  // 0 system, 1 dark, 2 light
    bool autoUpdateApp = true, autoUpdateDeps = true, nightlyFallback = true;
    bool keepAudioSource = false;
    bool autoClear = true;     // Download: video links lose the playlist in them; a playlist leaves the list once it is started and finished
    bool autoPaste = false;    // Download: a YouTube link copied in another app shows up in the empty link box
    bool explorerMenu = true;  // "Convert with Encode All" on media files in Explorer
    std::wstring convertDefault, remuxDefault;          // the saved presets to start with (empty: the options last used)
    std::wstring convertPresetName, remuxPresetName;    // the saved preset last picked (shown as "edited" once the options change)
    json::Value remuxPresets = json::Value::object();  // name -> RemuxSpec (Convert presets live in presets.json)
    ConvertSpec convert;
    Preset convertPreset = Preset::Balanced;
    Container remuxContainer = Container::MP4;  // MP4 or MOV
    RemuxAudio remuxAudio = RemuxAudio::Original;  // Remux audio: original, every track to linear PCM, or to AAC
    int remuxPcmBits = 0;    // 0 exact, 16, 24, 32 (float)
    int remuxAacKbps = 256;  // AAC quality (stereo bitrate; aacKbpsFor scales it per channel)
    int remuxChannels = 0;   // 0 source, 1 mono, 2 stereo
    RemuxSpec remuxSpec(const RemuxSpec& tracks) const;  // the track choices with the Remux options above
    void applyRemux(const RemuxSpec& r);                  // a saved Remux preset back to the options above
    // The encoder: each section that encodes video has its own CPU only switch. `gpu` is the graphics encoder
    // the others use (Auto = the fastest that works here); it never holds Software.
    bool dlCpu = false, convertCpu = false;
    Accel gpu = Accel::Auto;
    Accel dlEncoder() const { return dlCpu ? Accel::Software : gpu; }
    Accel convertEncoder() const { return convertCpu ? Accel::Software : gpu; }
    int winX = INT32_MIN, winY = INT32_MIN, winW = 0, winH = 0;
    bool winMax = false;
    int tab = 0;
    json::Value encoderCaps;  // cached EncoderCaps with the FFmpeg hash it belongs to
    std::string encoderCapsFor;

    json::Value toJson() const;
    void fromJson(const json::Value& v);
};

Settings loadSettings();
bool saveSettings(const Settings& s);

struct CustomPreset {
    std::wstring name;
    ConvertSpec spec;
};
std::vector<CustomPreset> loadPresets();
bool savePresets(const std::vector<CustomPreset>& p);

struct HistoryItem {
    std::wstring when, title, url, path;
};
void appendHistory(const HistoryItem& h);
std::vector<HistoryItem> loadHistory(size_t max = 500);
bool clearHistory();  // forgets every entry; the downloaded files stay

// App log: one file, trimmed to 1 MiB on start.
void logLine(const std::wstring& line);
std::vector<std::wstring> recentLog(size_t max);

}  // namespace ea
