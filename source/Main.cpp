#include "plugin.h"
#include "CPad.h"
#include "CPlayerPed.h"
#include "CVehicle.h"
#include "CPools.h"
#include "RadioPolicy.h"
#include "RadioOccupancy.h"
#include "RadioFileLoader.h"
#include "cDMAudio.h"
#include "cMusicManager.h"
#include "cSampleManager.h"
#include "CMenuManager.h"
#include "CHud.h"
#include "CFont.h"
#include "CControllerConfigManager.h"
#include "CCutsceneMgr.h"
#include "CCamera.h"
#include "bass\bass.h"
#include "RadioStream.h"
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <cmath>
#include <thread>
#include <atomic>
#include <mutex>
#include <memory>
#include <map>
#include <windows.h>

using namespace plugin;

// Declared in Switch.cpp
extern bool gSwitchNext;
extern bool gSwitchPrev;
extern bool gSwitchFromWheel; // wheel retunes are always silent
extern bool gRadioOff;   // set by Switch.cpp when the switch button is held ~2.5s

// Optional radio-icon HUD (defined in RadioIconHud.cpp, [SETTINGS] RadioIconHud=1).
// Returns true if it drew an icon for the station (so we skip the text banner).
bool DrawRadioStationIcon(const std::string& stationName, float resW, float resH, unsigned char alpha);

// Declared in RadioVehicles.cpp
int GetStationForVehicle(CVehicle* pVehicle, bool* inheritedNpc);
void OnPlayerExitVehicle(CVehicle* pVehicle);
bool IsNoRadioVehicle(int modelId);

// Game resolution addresses
static DWORD* const pResWidth = (DWORD*)0x8F436C;
static DWORD* const pResHeight = (DWORD*)0x8F4370;

struct RadioStation {
    std::string name;
    std::string file;
};

std::vector<RadioStation> stations;
static std::vector<std::string> gMp3Files;
static int gMp3StationIndex = -1;

std::string gGameFolder;
std::string gScriptsFolder;
std::ofstream gLog;
// Background workers enqueue diagnostics; only the game thread writes to
// the shared std::ofstream (concurrent operator<< on it is undefined behavior).
static std::mutex gQueuedRadioLogMutex;
static std::vector<std::string> gQueuedRadioLogs;
void QueueRadioWorkerLog(const std::string& line)
{
    std::lock_guard<std::mutex> lock(gQueuedRadioLogMutex);
    gQueuedRadioLogs.push_back(line);
}
static void FlushRadioWorkerLogs()
{
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lock(gQueuedRadioLogMutex);
        lines.swap(gQueuedRadioLogs);
    }
    if (gLog.is_open() && !lines.empty()) {
        for (const auto& line : lines) gLog << line << '\n';
        gLog.flush();
    }
}
bool gAmbientRadioEnabled = false;
float gAmbientRadioDistance = 20.0f;
float gAmbientRadioFullVolumeDistance = 8.0f;
float gAmbientRadioVolume = 1.0f;
float gAmbientRadioInCarVolume = 0.55f;
bool gAmbientRadioParamEq = true;
bool gAmbientRadioCompressor = true;
bool gAmbientRadioReverb = false;

static HSTREAM gStream = 0;
bool gWasInVehicle = false;

// True while the player is inside a vehicle (updated every frame). Switch.cpp
// and HUD use this radio occupancy, not merely the physical vehicle flag.
bool gPlayerInVehicle = false;

// The vehicle instance the player is currently in (or was just in). Updated every
// frame while inside a vehicle and used on exit to save the station to the correct
// instance — m_pVehicle is already null on the exit frame (instantly so when
// knocked off a bike), so without this the station would be saved to a null key
// and the vehicle would forget it after the 5s timer expired.
static int gActiveVehicleRef = -1;
bool gBassReady = false;
static bool gWasPaused = false;
static unsigned char gLastVolume = 0;

// Audio ducking: dim the radio under mission dialogue / the mission-passed tune,
// like the original game. gDuckFactor (1.0 = full, RADIO_DUCK_LEVEL = ducked)
// ramps smoothly toward its target each frame; UpdateVolume applies it.
extern std::atomic<DWORD> gMissionPassedDuckUntil; // set by the SCM hook (Switch.cpp)
extern std::atomic<DWORD> gDialogueDuckUntil;      // refreshed per mission-dialogue line
static float gDuckFactor = 1.0f;
static float gLastDuckApplied = 1.0f;
static const float RADIO_DUCK_LEVEL = 0.35f; // radio volume while ducked (35%)
static unsigned char GetMusicVolume()
{
    int volume = CMenuManager::m_nPrefsMusicVolume;
    if (volume < 0) volume = 0;
    if (volume > 127) volume = 127;
    return static_cast<unsigned char>(volume);
}
int gCurrentStation = -1;

// VC's "Radio Volume" slider (m_nPrefsMusicVolume) ranges 0..127.
// Map it to BASS's 0.0..1.0 range, where 1.0 = the audio file's own level with
// NO amplification, so the new radio sits near the game's baseline loudness
// instead of being roughly doubled (the old code divided by 64, which amplified
// up to ~2x). Tuning knob: increase MUSIC_VOLUME_MAX to make the radio quieter
// overall, decrease it to make it louder.
const float MUSIC_VOLUME_MAX = 127.0f;
float RadioVolume(unsigned int pref)
{
    float v = (float)pref / MUSIC_VOLUME_MAX;
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    return v;
}

// SCM opcode 041E can request a specific playback position (timecode in ms) for
// the original VC stations. When PlayLoadedStation plays the matching station it
// seeks to gForcedSeekMs instead of the synced radio clock. One-shot: consumed
// on the next PlayLoadedStation. gForcedSeekStation == -1 means "no forced seek".
static int gForcedSeekStation = -1;
static double gForcedSeekMs = 0.0;

// Global radio clock
double gRadioTime = 0.0;
static DWORD gLastTick = 0;
// The frontend may run without gameProcessEvent. Sample the current clock
// at the point of use, including time since the last gameplay update.
static double RadioClockMs() { return gRadioTime + double(DWORD(GetTickCount()-gLastTick)); }

// Initial random offset baked into gRadioTime at launch. The nine original VC
// stations subtract this so they play on a clock that starts at 0 (= the top of
// the broadcast, like stock VC -> a fresh game opens Flash FM on Billie Jean).
// Added / custom stations keep the offset so they feel "already playing".
static double gRadioStartOffset = 0.0;

// Optional per-station start offset in ms, from the INI [STARTOFFSET] section.
// Lets you open a station at a specific point in its broadcast (e.g. Flash FM on
// Billie Jean). Keyed by station index; absent = no offset.
std::map<int, double> gStationStartOffsetMs;

// Start offsets are meant to recreate the *new-game intro* (e.g. Flash FM opening
// on Billie Jean). Once the player loads a save this session, we stop applying
// them so a loaded save resumes the radio naturally instead of always replaying
// the intro song. Reset only by relaunching the game.
static bool gStartOffsetsActive = true;

// New game vs loaded save. The nine original VC stations open at the top of the
// broadcast (clock 0) ONLY on a brand-new game. After a save load they must
// resume at a randomized "already playing" spot like added stations, not replay
// from the top — otherwise relaunching and loading a save always restarts the
// track from 0 (because the originals' clock is "time since launch", which is ~0
// right after launch). Cleared together with gStartOffsetsActive on any load.
static bool gOriginalsFromTop = true;

// Per-station drift anchor, computed the first time an offset station plays this
// session: it opens exactly at the configured offset and then advances naturally,
// so announcements and re-tunes resume where it was instead of snapping back to
// the offset. Only ever touched on the main thread (player radio).
static std::map<int, double> gStationAnchorDelta;

// Parse "M:SS" / "M:SS.mmm" or a plain seconds value into milliseconds.
static double ParseTimecodeMs(const std::string& s)
{
    size_t colon = s.find(':');
    if (colon != std::string::npos) {
        double mins = atof(s.substr(0, colon).c_str());
        double secs = atof(s.substr(colon + 1).c_str());
        return (mins * 60.0 + secs) * 1000.0;
    }
    return atof(s.c_str()) * 1000.0; // bare number = seconds
}

// Shared playback position (ms, before wrapping) for a given station index.
// applyStartOffset must be true only for the player's own car radio (called on
// the main thread). The ambient/traffic radio passes false, so the intro cue
// stays on the player's radio and the anchor map is only ever touched on the
// main thread.
double StationTimelineMs(int index, bool applyStartOffset)
{
    // Indices 0..8 are the nine original GTA III stations (the INI lists them
    // in III's canonical order). Index 9 and up are added/custom stations.
    const double now = RadioClockMs();
    double base = (index >= 0 && index < 9 && gOriginalsFromTop)
        ? (now - gRadioStartOffset) // originals on a NEW GAME: clock starts at 0 (top of broadcast)
        : now;                              // added stations, and ALL stations after a save load: randomized "already playing" offset

    if (gStartOffsetsActive) {
        auto off = gStationStartOffsetMs.find(index);
        if (off != gStationStartOffsetMs.end()) {
            // Anchor on the station's FIRST play this session: it opens exactly at
            // the configured offset (independent of how long the intro cutscenes
            // ran), then drifts forward naturally — so an announcement or a re-tune
            // resumes where it was instead of snapping back to the offset.
            auto anc = gStationAnchorDelta.find(index);
            if (anc == gStationAnchorDelta.end() && applyStartOffset)
                anc = gStationAnchorDelta.emplace(index, off->second - base).first;
            if (anc != gStationAnchorDelta.end()) base += anc->second;
        }
    }
    return base;
}

// MP3 player state — protected by gMp3Mutex
static std::mutex gMp3Mutex;
static double gMp3SeekMs = 0.0;
static std::string gMp3FilePath = "";
static double gMp3RandomOffset = 0.0;
static double gMp3TotalDuration = 0.0;

// Background loading — gLoadedBuffer protected by gLoadMutex
static std::mutex gLoadMutex;
static std::vector<BYTE> gLoadedBuffer;  // producer staging only; never passed to BASS
static std::vector<BYTE> gActiveStreamBuffer; // BASS uses this memory until StreamFree
static std::atomic<unsigned int> gLoadGeneration{ 0 }; // invalidates outdated detached workers
static std::atomic<bool> gBufferReady(false);
static std::atomic<bool> gLoadingInProgress(false);
static int gLoadingStation = -1;

// Station display + debounce
static bool gWaitingToPlay = false;
static bool gPoliceRadioPlaying = false;
static bool gPoliceOverrideActive = false;
int gPendingStation = -1;
static DWORD gLastSwitchTick = 0;
static DWORD gBroadcastRetryTick = 0;
static const DWORD SWITCH_DEBOUNCE_MS = 500;
static std::string gStationNameToShow = "";
static DWORD gStationNameTimer = 0;
static const DWORD STATION_NAME_DURATION = 3000;

// Native III bridge announcements. gPendingAnnouncement is set by the
// hook in Switch.cpp (0 = COMOPEN, 1 = SUBOPEN, -1 = none). gQueuedAnnouncement
// holds a request until the player is actually in a vehicle (matching the
// game's native behaviour of waiting until you're driving).
extern std::atomic<int> gPendingAnnouncement;
static bool gAnnouncementPlaying = false;
static int gQueuedAnnouncement = -1;

// Set by the SCM hook (Switch.cpp) when a mission forces a station via opcode
// 041E SET_RADIO_CHANNEL. Applied to the BASS radio in gameProcessEvent.
extern std::atomic<int> gPendingScmStation;
extern std::atomic<int> gPendingScmStationTime; // param 2: timecode ms, or -1

// True while the player is in a vehicle listed in the [NORADIO] section.
static bool gNoRadioVehicle = false;

// SFX
static HSTREAM gSfxTuningStream = 0;
static bool gSfxLoaded = false;
static bool gSfxLoadAttempted = false;
static bool gRadioSwitchSfx = false; // optional single click for keyboard/pad only

// GTA III PC SDT entry: 20 bytes (offset,size,frequency,loop fields).
struct SdtEntry {
    DWORD offset;
    DWORD size;
    DWORD sampleRate;
    DWORD loopStart;
    DWORD loopEnd;
};

// III sample bank: 343 = RADIO_CLICK. No looping crackle or raw static.
static std::vector<BYTE> gWavTuning;

static bool FileExists(const std::string& path)
{
    DWORD attr = GetFileAttributesA(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static void BuildWav(const std::vector<BYTE>& pcm, DWORD sampleRate, std::vector<BYTE>& out)
{
    DWORD dataSize = (DWORD)pcm.size();
    out.resize(44 + dataSize);
    BYTE* p = out.data();

    auto write4 = [&](DWORD v) { memcpy(p, &v, 4); p += 4; };
    auto write2 = [&](WORD v) { memcpy(p, &v, 2); p += 2; };

    memcpy(p, "RIFF", 4); p += 4;
    write4(36 + dataSize);
    memcpy(p, "WAVE", 4); p += 4;
    memcpy(p, "fmt ", 4); p += 4;
    write4(16);
    write2(1);
    write2(1);
    write4(sampleRate);
    write4(sampleRate * 2);
    write2(2);
    write2(16);
    memcpy(p, "data", 4); p += 4;
    write4(dataSize);
    memcpy(p, pcm.data(), dataSize);
}

static HSTREAM CreateRawStream(const std::vector<BYTE>& wavBuf)
{
    if (wavBuf.empty()) return 0;
    HSTREAM s = BASS_StreamCreateFile(TRUE, wavBuf.data(), 0, (QWORD)wavBuf.size(),
        0);
    if (!s) {
        gLog << "SFX: stream error " << BASS_ErrorGetCode() << std::endl;
        gLog.flush();
    }
    return s;
}

static void LoadAllSfx()
{
    gSfxLoadAttempted = true;

    std::string baseFolder = gGameFolder;
    std::string sdtPath = baseFolder + "audio\\SFX.SDT";
    std::string rawPath = baseFolder + "audio\\SFX.RAW";

    // If the ASI is installed directly in the GTA root instead of a scripts
    // subfolder, gGameFolder may already be the module folder's parent. Fall back
    // to the module folder so root\audio installs do not spam missing-SFX logs.
    if (!FileExists(sdtPath) || !FileExists(rawPath)) {
        std::string moduleSdt = gScriptsFolder + "audio\\SFX.SDT";
        std::string moduleRaw = gScriptsFolder + "audio\\SFX.RAW";
        if (FileExists(moduleSdt) && FileExists(moduleRaw)) {
            baseFolder = gScriptsFolder;
            sdtPath = moduleSdt;
            rawPath = moduleRaw;
        }
    }

    std::ifstream sdt(sdtPath, std::ios::binary);
    if (!sdt.is_open()) {
        gLog << "SFX: cannot open " << sdtPath << std::endl;
        gLog.flush();
        return;
    }
    std::ifstream raw(rawPath, std::ios::binary);
    if (!raw.is_open()) {
        gLog << "SFX: cannot open " << rawPath << std::endl;
        gLog.flush();
        return;
    }

    gLog << "SFX: loading from " << baseFolder << "audio\\" << std::endl;

    auto loadOne = [&](int index, std::vector<BYTE>& wavOut) -> bool {
        SdtEntry entry{};
        sdt.clear();
        sdt.seekg(index * sizeof(SdtEntry));
        if (!sdt.read((char*)&entry, sizeof(SdtEntry))) return false;
        if (entry.size == 0 || entry.size > 4u * 1024u * 1024u ||
            entry.sampleRate < 4000 || entry.sampleRate > 192000 || (entry.size & 1)) {
            gLog << "SFX: entry " << index << " has zero size" << std::endl;
            return false;
        }
        std::vector<BYTE> pcm(entry.size);
        raw.clear();
        raw.seekg(entry.offset);
        if (!raw.read((char*)pcm.data(), entry.size)) return false;
        BuildWav(pcm, entry.sampleRate, wavOut);
        gLog << "SFX: sound " << index << " loaded — " << entry.size << " bytes @ " << entry.sampleRate << " Hz" << std::endl;
        return true;
        };

    bool ok = loadOne(343, gWavTuning);

    sdt.close();
    raw.close();

    gSfxLoaded = ok;
    gLog << "SFX loaded: " << (ok ? "yes" : "partial/failed") << std::endl;
    gLog.flush();
}

static void PlayTuningSound()
{
    if (!gSfxLoaded || gWavTuning.empty()) return;

    if (gSfxTuningStream) {
        BASS_ChannelStop(gSfxTuningStream);
        BASS_StreamFree(gSfxTuningStream);
        gSfxTuningStream = 0;
    }

    gSfxTuningStream = CreateRawStream(gWavTuning);
    if (gSfxTuningStream) {
        BASS_ChannelSetAttribute(gSfxTuningStream, BASS_ATTRIB_VOL, RadioVolume(GetMusicVolume()));
        BASS_ChannelPlay(gSfxTuningStream, FALSE);
    }
}

static void StopSwitchSound()
{
    if (gSfxTuningStream) {
        BASS_ChannelStop(gSfxTuningStream);
        BASS_StreamFree(gSfxTuningStream);
        gSfxTuningStream = 0;
    }
}

// Invalidate outstanding background loads before clearing their staging buffer.
// Workers only publish results when their captured generation still matches.
static void CancelPendingStationLoad()
{
    // Serialize the generation bump with worker publication. A worker that
    // passed its generation test before a switch cannot subsequently publish
    // into a newly queued station's staging buffer.
    std::lock_guard<std::mutex> lock(gLoadMutex);
    gLoadGeneration.fetch_add(1, std::memory_order_acq_rel);
    gLoadingInProgress.store(false, std::memory_order_release);
    gBufferReady.store(false, std::memory_order_release);
    gWaitingToPlay = false;
    gLoadedBuffer.clear();
}

static void TurnRadioOff()
{
    if (gStream) {
        BASS_ChannelStop(gStream);
        BASS_StreamFree(gStream);
        gStream = 0;
    }
    gActiveStreamBuffer.clear();
    StopSwitchSound();
    CancelPendingStationLoad();
    gCurrentStation = -1;
    gForcedSeekStation = -1;
    gWaitingToPlay = false;
    gStationNameToShow = "RADIO OFF";
    gStationNameTimer = GetTickCount();
    gLog << "Radio off" << std::endl;
    gLog.flush();
}

static void StopRadio()
{
    if (gStream) {
        BASS_ChannelStop(gStream);
        BASS_StreamFree(gStream);
        gStream = 0;
    }
    // BASS_StreamCreateFile(mem=TRUE) borrows our pointer: free data AFTER StreamFree.
    gActiveStreamBuffer.clear();
}

// Fully tear down the radio and reset all per-session state. Used when the game
// isn't in normal play (loading screen / no player) or when a save or restart is
// loaded from the menu, so audio never bleeds over a load and the next session
// starts clean.
static void StopAndResetRadio()
{
    StopRadio();
    StopSwitchSound();
    CancelPendingStationLoad();
    gWasInVehicle = false;
    gPlayerInVehicle = false;
    gActiveVehicleRef = -1;
    gCurrentStation = -1;
    gPendingStation = -1;
    gLastSwitchTick = 0;
    gBroadcastRetryTick = 0;
    gAnnouncementPlaying = false;
    gQueuedAnnouncement = -1;
    gPendingAnnouncement.exchange(-1);
    gPoliceRadioPlaying = false;
    gPoliceOverrideActive = false;
    gNoRadioVehicle = false;
    gForcedSeekStation = -1;
    gSwitchNext = gSwitchPrev = gRadioOff = gSwitchFromWheel = false;
    gDuckFactor = gLastDuckApplied = 1.0f;
    gPendingScmStation.exchange(-1);
    gPendingScmStationTime.exchange(-1);
    gStationNameToShow = "";
}

// Native police vehicles use the engine's exact UsesPoliceRadio predicate.
// Keep native dispatch in genuine police vehicles unless the optional custom
// police.mp3 successfully plays. All civilian and [NORADIO] cars use native OFF.
bool ShouldSuppressNativeVehicleRadio(CVehicle* vehicle)
{
    if (!vehicle) return false;
    const bool customPolice = gPoliceOverrideActive && gActiveVehicleRef >= 0 && CPools::ms_pVehiclePool &&
        CPools::GetVehicle(gActiveVehicleRef) == vehicle;
    return RadioPolicy::SuppressNativeTuning(IsNoRadioVehicle(vehicle->m_nModelIndex),
        gMusicManager.UsesPoliceRadio(vehicle), customPolice);
}

static void ForceNativeRadioOff(CVehicle* vehicle)
{
    if (!ShouldSuppressNativeVehicleRadio(vehicle)) return;
    vehicle->m_nRadioStation = RadioPolicy::NativeOff;
    // The stream manager's active track fields are deliberately NOT overwritten.
    // The native game service must finish/transition tracks normally; 11 is
    // OFF/city ambience, whereas 10 is POLICE.WAV, the underlying bug.
    if (gMusicManager.m_nMusicMode != RadioPolicy::NativeGameMode) return;
    gMusicManager.m_nRadioInCar = RadioPolicy::NativeOff;
    gMusicManager.m_nRadioStation = RadioPolicy::NativeOff;
    gMusicManager.m_bRadioSetByScript = false;
    // A leftover native retune counter can produce crackle even if the
    // stock streamed channel already moved to city ambience.
    gNumRetunePresses = 0;
    gRetuneCounter = 0;
    if (RadioPolicy::NativeRadioTrack(gMusicManager.m_nCurrentStreamedSound) &&
        !gMusicManager.m_bAnnouncementInProgress) {
        gMusicManager.m_bSetNextStation = true;
    }
}

static bool IsADF(const std::string& path)
{
    std::string ext = path.size() >= 4 ? path.substr(path.size() - 4) : "";
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    return ext == ".adf";
}

static void UpdateVolume()
{
    unsigned char vol = GetMusicVolume();
    float bassVol = RadioVolume(vol) * gDuckFactor;
    bool prefChanged = (vol != gLastVolume);
    bool duckChanged = (fabsf(gDuckFactor - gLastDuckApplied) > 0.001f);
    if (!prefChanged && !duckChanged)
        return;
    gLastVolume = vol;
    gLastDuckApplied = gDuckFactor;
    if (gStream)
        BASS_ChannelSetAttribute(gStream, BASS_ATTRIB_VOL, bassVol);
    if (gSfxTuningStream)
        BASS_ChannelSetAttribute(gSfxTuningStream, BASS_ATTRIB_VOL, bassVol);
}

static std::vector<std::string> ScanMp3Folder(const std::string& folder)
{
    std::vector<std::string> files;
    std::string searchPath = folder + "mp3\\*.mp3";
    WIN32_FIND_DATAA fd;
    HANDLE hFind = FindFirstFileA(searchPath.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE)
        return files;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            files.push_back(folder + "mp3\\" + fd.cFileName);
    } while (FindNextFileA(hFind, &fd));
    FindClose(hFind);
    std::sort(files.begin(), files.end());
    return files;
}

// BASS stream headers are opened exactly once per MP3 file (on the first
// MP3-player selection). Subsequent song changes use cached durations.
static std::once_flag gMp3DurationsOnce;
static std::vector<double> gMp3DurationsMs;

static void EnsureMp3Durations()
{
    std::call_once(gMp3DurationsOnce, []() {
        double total = 0.0;
        gMp3DurationsMs.reserve(gMp3Files.size());
        for (const auto& file : gMp3Files) {
            double duration = 1.0;
            HSTREAM metadata = BASS_StreamCreateFile(FALSE, file.c_str(), 0, 0, 0);
            if (metadata) {
                QWORD bytes = BASS_ChannelGetLength(metadata, BASS_POS_BYTE);
                double seconds = BASS_ChannelBytes2Seconds(metadata, bytes);
                if (seconds > 0.0) duration = seconds * 1000.0;
                BASS_StreamFree(metadata);
            }
            gMp3DurationsMs.push_back(duration);
            total += duration;
        }
        std::lock_guard<std::mutex> lock(gMp3Mutex);
        gMp3TotalDuration = total;
        if (total > 0.0)
            gMp3RandomOffset = fmod((double)(rand() % 1000000), total);
    });
}

static void GetMp3PlayerPosition(double radioTime, int& fileIndex, double& seekMs)
{
    if (gMp3Files.empty()) { fileIndex = 0; seekMs = 0; return; }
    EnsureMp3Durations();

    double total, offset;
    {
        std::lock_guard<std::mutex> lock(gMp3Mutex);
        total = gMp3TotalDuration;
        offset = gMp3RandomOffset;
    }
    if (total <= 0.0) { fileIndex = 0; seekMs = 0; return; }
    double pos = fmod(radioTime + offset, total);
    if (pos < 0.0) pos += total;
    for (size_t i = 0; i < gMp3DurationsMs.size(); ++i) {
        const double duration = gMp3DurationsMs[i];
        if (pos < duration) {
            fileIndex = static_cast<int>(i);
            seekMs = pos;
            return;
        }
        pos -= duration;
    }
    fileIndex = 0;
    seekMs = 0;
}

static void LoadStationThread(int index, unsigned int generation, double timelineSnapshot)
{
    if (index < 0 || index >= (int)stations.size())
        return;
    if (index == gMp3StationIndex) {
        if (gMp3Files.empty()) return;
        int fileIndex;
        double seekMs;
        GetMp3PlayerPosition(timelineSnapshot, fileIndex, seekMs);

        {
            std::lock_guard<std::mutex> lock(gLoadMutex);
            if (gLoadGeneration.load(std::memory_order_acquire) != generation) return;
            {
                std::lock_guard<std::mutex> mp3Lock(gMp3Mutex);
                gMp3FilePath = gMp3Files[fileIndex];
                gMp3SeekMs = seekMs;
            }
            gLoadedBuffer.clear();
            gBufferReady.store(true, std::memory_order_release);
            gLoadingInProgress.store(false, std::memory_order_release);
        }
        return;
    }

    std::string fullPath = gGameFolder + stations[index].file;
    QueueRadioWorkerLog("Thread: loading " + fullPath);

    std::vector<BYTE> buf;

    if (IsADF(fullPath))
    {
        const auto cancelled = [generation]() {
            return gLoadGeneration.load(std::memory_order_acquire) != generation;
        };
        if (!LoadDecryptedAdf(fullPath, buf, cancelled)) {
            if (cancelled()) return;
            QueueRadioWorkerLog("Thread: could not read/decrypt " + fullPath);
            std::lock_guard<std::mutex> lock(gLoadMutex);
            if (!cancelled()) {
                gLoadingInProgress.store(false, std::memory_order_release);
                gBufferReady.store(true, std::memory_order_release);
            }
            return;
        }
    }

    QueueRadioWorkerLog("Thread: loaded " + std::to_string(buf.size()) + " bytes");

    {
        std::lock_guard<std::mutex> lock(gLoadMutex);
        if (gLoadGeneration.load(std::memory_order_acquire) != generation) return;
        gLoadedBuffer = std::move(buf);
        gBufferReady.store(true, std::memory_order_release);
        gLoadingInProgress.store(false, std::memory_order_release);
    }
}

static void StartLoadingStation(int index)
{
    if (index < 0 || index >= (int)stations.size()) return;
    unsigned int generation;
    {
        // Workers publish under this same lock, so a new request cannot race
        // between an old worker's generation check and its result publication.
        std::lock_guard<std::mutex> lock(gLoadMutex);
        generation = gLoadGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;
        gLoadedBuffer.clear();
        gBufferReady.store(false, std::memory_order_release);
        gLoadingInProgress.store(true, std::memory_order_release);
        gLoadingStation = index;
        gWaitingToPlay = true;
    }
    try {
        std::thread(LoadStationThread, index, generation, RadioClockMs()).detach();
    } catch (...) {
        CancelPendingStationLoad();
        gBroadcastRetryTick = GetTickCount();
        gLog << "Radio: could not create station worker" << std::endl;
    }
}

static void PlayLoadedStation(int index)
{
    StopRadio();
    StopSwitchSound();
    gWaitingToPlay = false;
    gBroadcastRetryTick = GetTickCount();

    if (index == gMp3StationIndex) {
        std::string filePath;
        double seekMs;
        {
            std::lock_guard<std::mutex> lock(gMp3Mutex);
            filePath = gMp3FilePath;
            seekMs = gMp3SeekMs;
        }
        gStream = BASS_StreamCreateFile(FALSE, filePath.c_str(), 0, 0, 0); // advance playlist at EOF
        if (!gStream) {
            gLog << "BASS MP3 error: " << BASS_ErrorGetCode() << std::endl;
            gLog.flush();
            return;
        }
        QWORD seekBytes = BASS_ChannelSeconds2Bytes(gStream, seekMs / 1000.0);
        BASS_ChannelSetPosition(gStream, seekBytes, BASS_POS_BYTE);
        gLog << "MP3 PLAYER: " << filePath << " at " << (DWORD)seekMs << " ms" << std::endl;
        gLog.flush();
    }
    else {
        {
            std::lock_guard<std::mutex> lock(gLoadMutex);
            gActiveStreamBuffer = std::move(gLoadedBuffer);
            gLoadedBuffer.clear();
        }

        if (!gActiveStreamBuffer.empty()) {
            gStream = BASS_StreamCreateFile(TRUE, gActiveStreamBuffer.data(), 0,
                (QWORD)gActiveStreamBuffer.size(), BASS_SAMPLE_LOOP);
            if (!gStream) {
                gLog << "BASS error: " << BASS_ErrorGetCode() << std::endl;
                gLog.flush();
                gActiveStreamBuffer.clear();
                return;
            }
        }
        else {
            std::string fullPath = gGameFolder + stations[index].file;
            if (IsADF(fullPath)) { gLog << "ADF unavailable: " << fullPath << std::endl; return; }
            gStream = OpenBroadcastFile(fullPath);
            if (!gStream) {
                gLog << "BASS error: " << BASS_ErrorGetCode() << std::endl;
                gLog.flush();
                return;
            }
        }

        // Preserve a forced SCM cue; otherwise all listeners share the live
        // broadcast timeline. Seek in decoded bytes using the actual duration.
        const double seek = index == gForcedSeekStation && gForcedSeekMs >= 0.0
            ? gForcedSeekMs : StationTimelineMs(index, true);
        gForcedSeekStation = -1;
        if (!SeekBroadcast(gStream, seek, stations[index].name)) {
            StopRadio(); // never silently restart a failed seek at sample zero
            return;
        }
    }

    unsigned char vol = GetMusicVolume();
    gLastVolume = vol;
    BASS_ChannelSetAttribute(gStream, BASS_ATTRIB_VOL, RadioVolume(vol) * gDuckFactor);
    if (!BASS_ChannelPlay(gStream, FALSE)) {
        gLog << "Radio: playback error " << BASS_ErrorGetCode() << std::endl;
        StopRadio();
        return;
    }
    gCurrentStation = index;
    if (index >= 0 && index < (int)stations.size()) {
        gStationNameToShow = stations[index].name;
        gStationNameTimer = GetTickCount();
    }
}


static bool GenerateDefaultINI(const std::string& iniPath)
{
    HANDLE iniHandle = CreateFileA(iniPath.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr); // cannot replace an existing INI
    if (iniHandle == INVALID_HANDLE_VALUE)
        return false;
    std::ostringstream out;

    out << "# III.AmbientRadio autogenerated default configuration.\n";
    out << "# This file is created only when missing; existing configs are never overwritten.\n";
    out << "# Station paths are relative to the GTA III game folder. Replace them with your ported radio files as needed.\n\n";

    out << "[SETTINGS]\n";
    out << "# NPC vehicle radio audio: 1 enables nearby broadcasts, 0 disables exterior radio.\n";
    out << "AmbientRadio=1\n";
    out << "# Maximum audible distance in game units (5-200); default 20.\n";
    out << "AmbientRadioDistance=20.0\n";
    out << "# Full-volume radius in game units; beyond it, volume falls to zero at the maximum distance.\n";
    out << "AmbientRadioFullVolumeDistance=8.0\n";
    out << "# Exterior volume multiplier (0-2); 1 = normal, 0 = silent. Also follows Music Volume.\n";
    out << "AmbientRadioVolume=1.0\n";
    out << "# Exterior radio volume multiplier while seated in a vehicle (0-1).\n";
    out << "AmbientRadioInCarVolume=0.55\n";
    out << "# Small-speaker EQ (1 enabled, 0 disabled).\n";
    out << "AmbientRadioParamEq=1\n";
    out << "# Gentle exterior dynamic-range compression (1 enabled, 0 disabled).\n";
    out << "AmbientRadioCompressor=1\n";
    out << "# Optional exterior reverb (1 enabled, 0 disabled).\n";
    out << "AmbientRadioReverb=0\n";
    out << "# 1 carries the last station to a new car; an existing NPC station always takes priority.\n";
    out << "RadioAutoTune=0\n";
    out << "# 1 shows in-car station PNGs; 0 keeps the text banner. Audio Settings logos are independent.\n";
    out << "RadioIconHud=0\n";
    out << "# 1 keeps all menu logos in full color; 0 uses vanilla red tint until selected, with no selection square.\n";
    out << "MenuRadioUniformHighlight=1\n";
    out << "# 1 draws a white square around the selected station in full-color mode; 0 hides it. Ignored in vanilla mode.\n";
    out << "MenuRadioSelectionSquare=1\n";
    out << "# Icon size as a fraction of screen height (0.10 = 10%).\n";
    out << "RadioIconScale=0.10\n";
    out << "# Icon top position as a fraction of screen height (0.05 = 5%).\n";
    out << "RadioIconY=0.05\n";
    out << "# 1 enables mission-script radio/announcements/ducking. Set 0 for incompatible custom scripts.\n";
    out << "ScriptIntegration=1\n";
    out << "# Optional keyboard/pad station click; wheel is always silent.\n";
    out << "RadioSwitchSfx=0\n\n";

    out << "[CONTROLS]\n";
    out << "# Virtual-key code; 82 is R. Hold for ~2.5 seconds to turn radio off.\n";
    out << "RadioSwitchNext=82\n";
    out << "# XInput button mask, 0 disables controller radio switching.\n";
    out << "RadioSwitchNextPad=0\n\n";

    out << "[STATIONS]\n";
    out << "# Station Name | exact relative path (.wav, .mp3 or .adf). No automatic extension substitution.\n";
    out << "# Keep the first nine entries in GTA III station order for mission IDs; names and logos can change.\n";
    out << "# Append custom stations here; all are selectable in Audio Settings and gameplay.\n";
    out << "HEAD RADIO | audio\\HEAD.wav\n";
    out << "DOUBLE CLEF FM | audio\\CLASS.wav\n";
    out << "K-JAH | audio\\KJAH.wav\n";
    out << "RISE FM | audio\\RISE.wav\n";
    out << "LIPS 106 | audio\\LIPS.wav\n";
    out << "GAME RADIO | audio\\GAME.wav\n";
    out << "MSX FM | audio\\MSX.wav\n";
    out << "FLASHBACK FM | audio\\FLASH.wav\n";
    out << "CHATTERBOX FM | audio\\CHAT.wav\n\n";

    out << "[VEHICLES]\n";
    out << "# Optional per-model station mapping: modelId | Station Name; repeat a model for multiple choices.\n";
    out << "# 90 | HEAD RADIO\n\n";

    out << "[NORADIO]\n";
    out << "# Optional vehicle model IDs that should never play radio. One ID per line.\n\n";

    out << "[STARTOFFSET]\n";
    out << "# Optional first-play time on a new game: Station Name | M:SS.mmm (or seconds).\n";
    out << "# HEAD RADIO | 0:00\n\n";

    out << "[STATIONICONS]\n";
    out << "# Optional icon mapping: Station Name | textureName (loads RadioHud\\textureName.png; .png suffix optional)\n";
    out << "# HEAD RADIO | head\n";
    out << "# FROG FM | frog\n";
    out << "# BALLS FM | balls\n";
    out << "# Without a mapping, PNGs are matched by station name (e.g. frog_fm.png or frog.png).\n";
    std::string contents = out.str();
    DWORD written = 0;
    BOOL ok = WriteFile(iniHandle, contents.data(), (DWORD)contents.size(), &written, nullptr);
    CloseHandle(iniHandle);
    return ok && written == contents.size();
}

static void LoadINI()
{
    char path[MAX_PATH];
    HMODULE hModule = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCSTR)&LoadINI, &hModule);
    GetModuleFileNameA(hModule, path, MAX_PATH);
    gScriptsFolder = std::string(path);
    gScriptsFolder = gScriptsFolder.substr(0, gScriptsFolder.find_last_of("\\/") + 1);

    // ModLoader installations can nest ASIs multiple directories deep.
    // Asset paths must resolve relative to gta3.exe, not the ASI's parent folder.
    char exePath[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exePath, MAX_PATH);
    gGameFolder = std::string(exePath);
    gGameFolder = gGameFolder.substr(0, gGameFolder.find_last_of("\\/") + 1);

    std::string iniPath = gScriptsFolder + "III.AmbientRadio.ini";
    std::string logPath = gScriptsFolder + "III.AmbientRadio.log";

    gLog.open(logPath);
    gLog << "Game folder: " << gGameFolder << std::endl;
    gLog << "Scripts folder: " << gScriptsFolder << std::endl;

    std::ifstream iniBin(iniPath, std::ios::binary);
    if (!iniBin.is_open()) {
        if (GenerateDefaultINI(iniPath)) {
            gLog << "INI: III.AmbientRadio.ini not found; generated default config" << std::endl;
            iniBin.open(iniPath, std::ios::binary);
        }
        else {
            gLog << "ERROR: III.AmbientRadio.ini not found and default config could not be generated" << std::endl;
            gLog.flush();
            return;
        }
    }
    if (!iniBin.is_open()) {
        gLog << "ERROR: III.AmbientRadio.ini generated but could not be reopened" << std::endl;
        gLog.flush();
        return;
    }
    std::vector<BYTE> rawBytes((std::istreambuf_iterator<char>(iniBin)),
        std::istreambuf_iterator<char>());
    iniBin.close();

    std::string iniContent;

    if (rawBytes.size() >= 2 && rawBytes[0] == 0xFF && rawBytes[1] == 0xFE) {
        const wchar_t* wstr = (const wchar_t*)(rawBytes.data() + 2);
        int wlen = (int)((rawBytes.size() - 2) / 2);
        int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, wlen, nullptr, 0, nullptr, nullptr);
        iniContent.resize(needed);
        WideCharToMultiByte(CP_UTF8, 0, wstr, wlen, &iniContent[0], needed, nullptr, nullptr);
        gLog << "INI: detected UTF-16 LE, converted automatically" << std::endl;
    }
    else if (rawBytes.size() >= 2 && rawBytes[0] == 0xFE && rawBytes[1] == 0xFF) {
        std::vector<BYTE> swapped(rawBytes.begin() + 2, rawBytes.end());
        for (size_t i = 0; i + 1 < swapped.size(); i += 2)
            std::swap(swapped[i], swapped[i + 1]);
        const wchar_t* wstr = (const wchar_t*)swapped.data();
        int wlen = (int)(swapped.size() / 2);
        int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, wlen, nullptr, 0, nullptr, nullptr);
        iniContent.resize(needed);
        WideCharToMultiByte(CP_UTF8, 0, wstr, wlen, &iniContent[0], needed, nullptr, nullptr);
        gLog << "INI: detected UTF-16 BE, converted automatically" << std::endl;
    }
    else if (rawBytes.size() >= 3 && rawBytes[0] == 0xEF && rawBytes[1] == 0xBB && rawBytes[2] == 0xBF) {
        iniContent.assign(rawBytes.begin() + 3, rawBytes.end());
        gLog << "INI: detected UTF-8 BOM, stripped automatically" << std::endl;
    }
    else if (rawBytes.size() >= 2 && rawBytes[0] == '{' && rawBytes[1] == '\\') {
        gLog << "ERROR: III.AmbientRadio.ini is saved as RTF format." << std::endl;
        gLog << "Please open it in Notepad (not WordPad) and save as plain text." << std::endl;
        gLog.flush();
        return;
    }
    else {
        iniContent.assign(rawBytes.begin(), rawBytes.end());
    }

    std::istringstream ini(iniContent);

    auto trim = [](std::string& s) {
        size_t start = s.find_first_not_of(" \t\r\n");
        size_t end = s.find_last_not_of(" \t\r\n");
        s = (start == std::string::npos) ? "" : s.substr(start, end - start + 1);
        };

    bool inStationsSection = false;
    bool inSettingsSection = false;
    bool inOffsetSection = false;
    std::map<std::string, double> pendingOffsets; // station name (lower) -> start offset ms
    std::string line;
    while (std::getline(ini, line))
    {
        size_t comment = line.find('#');
        if (comment != std::string::npos)
            line = line.substr(0, comment);

        trim(line);
        if (line.empty())
            continue;

        if (line[0] == '[') {
            std::string header = line;
            std::transform(header.begin(), header.end(), header.begin(), ::tolower);
            trim(header);
            inStationsSection = (header == "[stations]");
            inSettingsSection = (header == "[settings]");
            inOffsetSection = (header == "[startoffset]");
            continue;
        }

        // [STARTOFFSET]: "Station Name | M:SS"  (open that station at this point)
        if (inOffsetSection) {
            size_t sep = line.find('|');
            if (sep == std::string::npos)
                continue;
            std::string name = line.substr(0, sep);
            std::string tc = line.substr(sep + 1);
            trim(name);
            trim(tc);
            if (name.size() >= 2 && name.front() == '"' && name.back() == '"')
                name = name.substr(1, name.size() - 2);
            std::transform(name.begin(), name.end(), name.begin(), ::tolower);
            if (!name.empty() && !tc.empty())
                pendingOffsets[name] = ParseTimecodeMs(tc);
            continue;
        }

        if (inSettingsSection) {
            size_t eq = line.find('=');
            if (eq != std::string::npos) {
                std::string key = line.substr(0, eq);
                std::string val = line.substr(eq + 1);
                trim(key);
                trim(val);
                std::transform(key.begin(), key.end(), key.begin(), ::tolower);
                if (key == "ambientradio")
                    gAmbientRadioEnabled = (val == "1");
                else if (key == "ambientradiodistance")
                    gAmbientRadioDistance = (float)atof(val.c_str());
                else if (key == "ambientradiofullvolumedistance")
                    gAmbientRadioFullVolumeDistance = (float)atof(val.c_str());
                else if (key == "ambientradiovolume")
                    gAmbientRadioVolume = (float)atof(val.c_str());
                else if (key == "ambientradioincarvolume")
                    gAmbientRadioInCarVolume = (float)atof(val.c_str());
                else if (key == "ambientradioparameq")
                    gAmbientRadioParamEq = (atoi(val.c_str()) != 0);
                else if (key == "ambientradiocompressor")
                    gAmbientRadioCompressor = (atoi(val.c_str()) != 0);
                else if (key == "ambientradioreverb")
                    gAmbientRadioReverb = (atoi(val.c_str()) != 0);
                else if (key == "radioswitchsfx")
                    gRadioSwitchSfx = (atoi(val.c_str()) != 0);
            }
            continue;
        }

        if (!inStationsSection)
            continue;

        size_t sep = line.find('|');
        if (sep == std::string::npos)
            sep = line.find('\t');
        if (sep == std::string::npos)
            continue;

        RadioStation station;
        station.name = line.substr(0, sep);
        station.file = line.substr(sep + 1);
        trim(station.name);
        trim(station.file);

        if (station.name.empty() || station.file.empty())
            continue;

        if (station.name.size() >= 2 && station.name.front() == '"' && station.name.back() == '"')
            station.name = station.name.substr(1, station.name.size() - 2);

        stations.push_back(station);
        gLog << "Station " << stations.size() << ": [" << station.name << "] -> [" << station.file << "]" << std::endl;
    }

    gLog << "Total stations loaded: " << stations.size() << std::endl;

    gMp3Files = ScanMp3Folder(gGameFolder);
    if (!gMp3Files.empty()) {
        gMp3StationIndex = (int)stations.size();
        RadioStation mp3Station;
        mp3Station.name = "MP3 PLAYER";
        mp3Station.file = "";
        stations.push_back(mp3Station);
        gLog << "MP3 PLAYER station added with " << gMp3Files.size() << " files" << std::endl;
    }

    // Resolve [STARTOFFSET] entries (matched by station name) to station indices.
    if (!pendingOffsets.empty()) {
        for (int i = 0; i < (int)stations.size(); i++) {
            std::string lname = stations[i].name;
            std::transform(lname.begin(), lname.end(), lname.begin(), ::tolower);
            auto it = pendingOffsets.find(lname);
            if (it != pendingOffsets.end()) {
                gStationStartOffsetMs[i] = it->second;
                gLog << "Start offset: [" << stations[i].name << "] -> " << (DWORD)it->second << " ms" << std::endl;
            }
        }
    }

    if (!std::isfinite(gAmbientRadioDistance)) gAmbientRadioDistance = 20.0f;
    if (!std::isfinite(gAmbientRadioFullVolumeDistance)) gAmbientRadioFullVolumeDistance = 8.0f;
    if (!std::isfinite(gAmbientRadioVolume)) gAmbientRadioVolume = 1.0f;
    if (!std::isfinite(gAmbientRadioInCarVolume)) gAmbientRadioInCarVolume = 0.55f;
    if (gAmbientRadioDistance < 5.0f) gAmbientRadioDistance = 5.0f;
    if (gAmbientRadioDistance > 200.0f) gAmbientRadioDistance = 200.0f;
    if (gAmbientRadioFullVolumeDistance < 1.0f) gAmbientRadioFullVolumeDistance = 1.0f;
    if (gAmbientRadioFullVolumeDistance >= gAmbientRadioDistance)
        gAmbientRadioFullVolumeDistance = gAmbientRadioDistance * 0.5f;
    if (gAmbientRadioVolume < 0.0f) gAmbientRadioVolume = 0.0f;
    if (gAmbientRadioVolume > 2.0f) gAmbientRadioVolume = 2.0f;
    if (gAmbientRadioInCarVolume < 0.0f) gAmbientRadioInCarVolume = 0.0f;
    if (gAmbientRadioInCarVolume > 1.0f) gAmbientRadioInCarVolume = 1.0f;

    gLog << "AmbientRadio: distance=" << gAmbientRadioDistance
        << ", fullVolumeDistance=" << gAmbientRadioFullVolumeDistance
        << ", volume=" << gAmbientRadioVolume
        << ", inCarVolume=" << gAmbientRadioInCarVolume
        << ", effects(EQ/Comp/Reverb)=" << (gAmbientRadioParamEq ? 1 : 0)
        << "/" << (gAmbientRadioCompressor ? 1 : 0)
        << "/" << (gAmbientRadioReverb ? 1 : 0) << std::endl;

    gLog.flush();
}

static bool EnsureBassReady()
{
    if (!gBassReady) {
        if (BASS_Init(-1, 44100, 0, 0, NULL)) {
            gBassReady = true;
        }
        else {
            int bassError = BASS_ErrorGetCode();
            if (bassError == BASS_ERROR_ALREADY) {
                gBassReady = true;
            }
            else {
                static int sLastBassInitError = 0;
                if (bassError != sLastBassInitError) {
                    gLog << "BASS init error: " << bassError << std::endl;
                    sLastBassInitError = bassError;
                }
            }
        }

        if (gBassReady) {
            gLog << "BASS ready: 1" << std::endl;
            gLog.flush();
        }
    }

    if (!gBassReady)
        return false;

    // The old bootstrap loaded and displayed station zero while on foot.
    // Defer all radio loads until an actual vehicle-enter transition.
    if (gRadioSwitchSfx && !gSfxLoaded && !gSfxLoadAttempted)
        LoadAllSfx();

    return true;
}

// Menu radio preview is separate from player/ambient state. The expanded
// menu selector passes configured indices, not native track IDs. Route all
// configured broadcasts to BASS; keep the native folder MP3 PLAYER unchanged. A separate, cancellable worker avoids synchronous ADF decoding.
struct MenuPreviewAudio {
    std::vector<BYTE> adfBuffer;
    HSTREAM stream = 0;

    ~MenuPreviewAudio() {
        if (stream) BASS_StreamFree(stream); // before the borrowed ADF buffer dies
    }
};

static std::mutex gMenuPreviewMutex;
static std::atomic<unsigned int> gMenuPreviewGeneration{0};
static std::unique_ptr<MenuPreviewAudio> gMenuPreviewReady;
static std::unique_ptr<MenuPreviewAudio> gMenuPreviewActive;
static int gMenuPreviewStation = -1;
static int gMenuPreviewVolume = -1;

static bool IsSoundSettingsPreview()
{
    return RadioPolicy::MenuPreviewAllowed(FrontEndMenuManager.m_bMenuActive,
        FrontEndMenuManager.m_nCurrentMenuPage == MENUPAGE_SOUND_SETTINGS,
        FrontEndMenuManager.m_bWantToLoad || FrontEndMenuManager.m_bWantToRestart);
}

void StopRadioMenuPreview()
{
    if (gMenuPreviewStation < 0) return;
    {
        std::lock_guard<std::mutex> lock(gMenuPreviewMutex);
        gMenuPreviewGeneration.fetch_add(1, std::memory_order_acq_rel);
        gMenuPreviewReady.reset();
    }
    gMenuPreviewActive.reset();
    gMenuPreviewStation = -1;
    gMenuPreviewVolume = -1;
}

static void LoadRadioMenuPreview(std::string path, unsigned int generation)
{
    const auto cancelled = [generation]() {
        return gMenuPreviewGeneration.load(std::memory_order_acquire) != generation;
    };
    if (cancelled()) return;
    auto audio = std::make_unique<MenuPreviewAudio>();
    if (IsADF(path)) {
        if (!LoadDecryptedAdf(path, audio->adfBuffer, cancelled)) {
            if (!cancelled()) QueueRadioWorkerLog("Menu preview: could not read/decrypt " + path);
            return;
        }
        audio->stream = BASS_StreamCreateFile(TRUE, audio->adfBuffer.data(), 0,
            (QWORD)audio->adfBuffer.size(), BASS_SAMPLE_LOOP);
    } else {
        // Use the EXACT file named in [STATIONS], regardless of its codec.
        // The shared opener handles IMA WAV and BASS formats. No path substitution.
        audio->stream = OpenBroadcastFile(path);
    }
    if (cancelled()) return;
    if (!audio->stream) {
        QueueRadioWorkerLog("Menu preview: BASS error " + std::to_string(BASS_ErrorGetCode()) + " (" + path + ")");
        return;
    }

    {
        std::lock_guard<std::mutex> lock(gMenuPreviewMutex);
        if (!cancelled()) gMenuPreviewReady = std::move(audio);
    }
    // A stale result destroys its stream/buffer locally and never starts playing.
}

int RadioMenuStationCount() { return gMp3StationIndex >= 0 ? gMp3StationIndex : int(stations.size()); }
const std::string& RadioMenuStationName(int station) { return stations[station].name; }

bool RequestRadioMenuPreview(int station)
{
    if (!IsSoundSettingsPreview()) return false;
    if (station == gMenuPreviewStation && station >= 0) return true;
    StopRadioMenuPreview();
    if (station < 0 || station >= RadioMenuStationCount() || stations[station].file.empty()) return false;
    if (!EnsureBassReady()) return true; // configured path only: do not fall back to an unrelated stock track

    unsigned int generation;
    {
        std::lock_guard<std::mutex> lock(gMenuPreviewMutex);
        generation = gMenuPreviewGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;
        gMenuPreviewStation = station;
    }
    try {
        std::thread(LoadRadioMenuPreview, gGameFolder + stations[station].file,
            generation).detach();
    } catch (...) {
        StopRadioMenuPreview();
        gLog << "Menu preview: could not start loading worker" << std::endl;
    }
    return true; // this slot is explicitly configured; don't play native audio over it
}

void PauseAmbientForMenuPreview();

void UpdateRadioMenuPreview()
{
    if (!IsSoundSettingsPreview()) {
        StopRadioMenuPreview();
        return;
    }
    if (gMenuPreviewStation < 0) return;
    // Ensure the gameplay sources are paused BEFORE starting the preview.
    // The ordinary gameplay/ambient events retain their existing resume logic.
    if (!gWasPaused) {
        if (gStream) BASS_ChannelPause(gStream);
        if (gSfxTuningStream) BASS_ChannelPause(gSfxTuningStream);
        gWasPaused = true;
    }
    PauseAmbientForMenuPreview();

    std::unique_ptr<MenuPreviewAudio> ready;
    {
        std::lock_guard<std::mutex> lock(gMenuPreviewMutex);
        ready = std::move(gMenuPreviewReady);
    }
    if (ready) {
        gMenuPreviewActive = std::move(ready);
        gMenuPreviewVolume = GetMusicVolume();
        BASS_ChannelSetAttribute(gMenuPreviewActive->stream, BASS_ATTRIB_VOL,
            RadioVolume(gMenuPreviewVolume));
        if (!SeekBroadcast(gMenuPreviewActive->stream, StationTimelineMs(gMenuPreviewStation, false),
            stations[gMenuPreviewStation].name) || !BASS_ChannelPlay(gMenuPreviewActive->stream, FALSE)) {
            gLog << "Menu preview: playback error " << BASS_ErrorGetCode() << std::endl;
            StopRadioMenuPreview();
        } else {
            gLog << "Menu preview: [" << stations[gMenuPreviewStation].name << "] "
                 << stations[gMenuPreviewStation].file << std::endl;
        }
    }
    // Menu processing runs even while the world simulation is paused.
    // Keep the Music Volume slider responsive without retuning/reloading.
    const int volume = GetMusicVolume();
    if (gMenuPreviewActive && volume != gMenuPreviewVolume) {
        gMenuPreviewVolume = volume;
        BASS_ChannelSetAttribute(gMenuPreviewActive->stream, BASS_ATTRIB_VOL, RadioVolume(volume));
    }
    FlushRadioWorkerLogs();
}

class NoRadioPlugin
{
public:
    NoRadioPlugin()
    {
        LoadINI();

        srand((unsigned int)time(NULL));
        double randomMs = (double)((((DWORD)rand() << 15) | (DWORD)rand()) % 7200000U);
        gRadioTime = randomMs;
        gRadioStartOffset = randomMs; // originals play from (gRadioTime - this) = 0 at launch
        gLastTick = GetTickCount();
        gLog << "Radio time start: " << (DWORD)gRadioTime << " ms (offset " << (DWORD)gRadioStartOffset
            << "; original stations start at 0)" << std::endl;
        gLog.flush();

        Events::initGameEvent.Add([]()
            {
                // If this game-init was triggered by loading a save, disable the
                // intro start-offset so Flash FM resumes naturally — only a brand-new
                // game should open on Billie Jean. m_bWantToLoad is reliably set here
                // at init time (the per-frame check missed it because the game loop is
                // suspended during the load). Done conservatively: we only ever disable,
                // so a new game (m_bWantToLoad == false) is untouched and the intro works.
                if (FrontEndMenuManager.m_bWantToLoad) {
                    gStartOffsetsActive = false;
                    gOriginalsFromTop = false; // loaded save: originals resume at a random spot, not the top
                }

                StopRadioMenuPreview(); // no preview may survive a world reload
                EnsureBassReady();
            });

        Events::gameProcessEvent.Add([]()
            {
                FlushRadioWorkerLogs();
                if (!IsSoundSettingsPreview()) StopRadioMenuPreview();
                DWORD now = GetTickCount();
                gRadioTime += (double)(now - gLastTick);
                gLastTick = now;

                // A save load / restart was requested from the menu: the world is
                // being rebuilt, so keep the radio fully torn down and run no other
                // logic until it's done. Without this the radio resumes over the
                // loading screen (and could restart from a stale "in vehicle" state).
                if (FrontEndMenuManager.m_bWantToLoad || FrontEndMenuManager.m_bWantToRestart) {
                    // Loading a save (not a fresh new game) means the intro is over —
                    // stop applying [STARTOFFSET] so loaded saves resume the radio
                    // naturally instead of always replaying the intro song.
                    if (FrontEndMenuManager.m_bWantToLoad) {
                        gStartOffsetsActive = false;
                        gOriginalsFromTop = false; // loaded save: originals resume at a random spot, not the top
                    }
                    StopAndResetRadio();
                    gWasPaused = false;
                    return;
                }

                // BASS can fail during early game init if the device is not ready or
                // another plugin races us. Retry from the game loop until it is ready;
                // without this, one transient init failure leaves all radio streams silent.
                EnsureBassReady();
                if (!gBassReady) return;

                CPlayerPed* pPlayer = FindPlayerPed();
                if (!pPlayer) {
                    // No player ped (loading screen / teardown) — ensure silence and
                    // don't leave a "was paused" flag that would resume a stale stream.
                    StopAndResetRadio();
                    gWasPaused = false;
                    return;
                }

                // A change of player ped (after the first one this session) means the
                // world was rebuilt — a save was loaded or the game restarted. Once the
                // intro start-offset has already been applied, stop applying it so a
                // loaded save resumes the radio naturally instead of replaying the intro
                // song. (m_bWantToLoad isn't reliably observable here because the game
                // loop is suspended during the load.)
                {
                    static CPlayerPed* sLastPed = nullptr;
                    if (sLastPed && sLastPed != pPlayer && !gStationAnchorDelta.empty()) {
                        gStartOffsetsActive = false;
                        gOriginalsFromTop = false;
                        gStationAnchorDelta.clear();
                    }
                    sLastPed = pPlayer;
                }

                // Never leave the previous frame's seated flag active during a
                // pause menu, failed entry, or an instantaneous bike exit.
                CVehicle* pVehicle = pPlayer->m_pVehicle;
                bool inVehicle = IsRadioSeated(pPlayer);
                gPlayerInVehicle = inVehicle;

                // Handle normal exit AND an instantaneous vehicle-to-vehicle
                // transition. Resolve the old pool handle instead of dereferencing
                // a raw vehicle pointer that may already have been recycled.
                const int vehicleRef = inVehicle && CPools::ms_pVehiclePool ?
                    CPools::GetVehicleRef(pVehicle) : -1;
                // Process exit BEFORE queued decoder playback or announcements.
                if (!inVehicle || vehicleRef != gActiveVehicleRef) {
                    const bool hadRadioSession = gWasInVehicle || gStream || gWaitingToPlay || gPendingStation != -1;
                    // At PEDSTATE_EXIT_CAR the physical seat flag may remain set for
                    // seconds. Stop all BASS output before any bookkeeping.
                    if (hadRadioSession) {
                        StopRadio();
                        StopSwitchSound();
                        CancelPendingStationLoad();
                    }
                    if (gWasInVehicle && !gNoRadioVehicle && !gPoliceRadioPlaying) {
                        CVehicle* previous = gActiveVehicleRef >= 0 && CPools::ms_pVehiclePool ?
                            CPools::GetVehicle(gActiveVehicleRef) : nullptr;
                        OnPlayerExitVehicle(previous);
                    }
                    if (hadRadioSession) {
                        gLog << "Radio: ended vehicle session at ped state "
                             << int(pPlayer->m_ePedState) << std::endl;
                    }
                    gWasPaused = false;
                    gActiveVehicleRef = -1;
                    gWasInVehicle = false;
                    gNoRadioVehicle = false;
                    gPoliceRadioPlaying = false;
                    gPoliceOverrideActive = false;
                    gCurrentStation = -1;
                    gPendingStation = -1;
                    gLastSwitchTick = 0;
                    gForcedSeekStation = -1;
                    gAnnouncementPlaying = false;
                    gStationNameToShow.clear();
                    gSwitchNext = gSwitchPrev = gRadioOff = gSwitchFromWheel = false;
                    if (!inVehicle) {
                        UpdateVolume();
                        return; // queued bridge broadcasts can wait until driving
                    }
                }
                gActiveVehicleRef = vehicleRef;

                // Pause gameplay radio while the menu is open (the audio settings
                // preview has its own BASS stream) OR while
                // a cutscene / scripted scene is playing — otherwise the radio keeps
                // blaring under a mission cutscene you triggered from a vehicle.
                // ms_running covers theatrical cutscenes; the camera's widescreen
                // (cinematic) bars cover scripted in-mission camera scenes. The new
                // Radio Volume level is applied on the way out (UpdateVolume below).
                bool inCutscene = CCutsceneMgr::ms_running || TheCamera.m_bWideScreenOn;
                bool isPaused = FrontEndMenuManager.m_bMenuActive || inCutscene;
                if (isPaused && !gWasPaused) {
                    if (gStream) BASS_ChannelPause(gStream);
                    if (gSfxTuningStream) BASS_ChannelPause(gSfxTuningStream);
                    gWasPaused = true;
                }
                else if (!isPaused && gWasPaused) {
                    UpdateVolume();
                    if (gStream) {
                        const bool broadcast = !gAnnouncementPlaying && !gPoliceRadioPlaying &&
                            gCurrentStation >= 0 && gCurrentStation != gMp3StationIndex;
                        if (broadcast && !SeekBroadcast(gStream, StationTimelineMs(gCurrentStation, false),
                            stations[gCurrentStation].name))
                            StopRadio();
                        else BASS_ChannelPlay(gStream, FALSE);
                    }
                    if (gSfxTuningStream && BASS_ChannelIsActive(gSfxTuningStream) == BASS_ACTIVE_PAUSED)
                        BASS_ChannelPlay(gSfxTuningStream, FALSE);
                    gWasPaused = false;
                }
                if (isPaused) return;


                if (IsNoRadioVehicle(pVehicle->m_nModelIndex)) {
                    if (!gNoRadioVehicle) {
                        CancelPendingStationLoad();
                        StopRadio();
                        StopSwitchSound();
                        gNoRadioVehicle = true;
                        gWasInVehicle = true;
                        gStationNameToShow.clear();
                        gLog << "No-radio vehicle (model " << pVehicle->m_nModelIndex << ")" << std::endl;
                    }
                    ForceNativeRadioOff(pVehicle);
                    gSwitchNext = gSwitchPrev = gRadioOff = gSwitchFromWheel = false;
                    gPendingScmStation.exchange(-1);
                    gPendingScmStationTime.exchange(-1);
                    UpdateVolume();
                    return;
                }

                if (gMusicManager.UsesPoliceRadio(pVehicle)) {
                    if (!gPoliceRadioPlaying) {
                        CancelPendingStationLoad();
                        StopRadio();
                        StopSwitchSound();
                        gWasInVehicle = true;
                        gPoliceRadioPlaying = true;
                        gCurrentStation = gPendingStation = -1;
                        gStationNameToShow.clear();
                        const std::string policePath = gGameFolder + "audio\\police.mp3";
                        if (FileExists(policePath))
                            gStream = BASS_StreamCreateFile(FALSE, policePath.c_str(), 0, 0, BASS_SAMPLE_LOOP);
                        if (gStream) {
                            BASS_ChannelSetAttribute(gStream, BASS_ATTRIB_VOL, RadioVolume(GetMusicVolume()));
                            gPoliceOverrideActive = BASS_ChannelPlay(gStream, FALSE) != FALSE;
                            if (!gPoliceOverrideActive) StopRadio();
                        }
                        if (!gPoliceOverrideActive && gMusicManager.m_nMusicMode == RadioPolicy::NativeGameMode &&
                            !gMusicManager.m_bAnnouncementInProgress)
                            gMusicManager.m_bSetNextStation = true; // native police fallback
                        gLog << "Police vehicle: " << (gPoliceOverrideActive ? "custom police.mp3" : "native police radio") << std::endl;
                    }
                    if (gPoliceOverrideActive && (!gStream || BASS_ChannelIsActive(gStream) == BASS_ACTIVE_STOPPED)) {
                        StopRadio();
                        gPoliceOverrideActive = false;
                        if (gMusicManager.m_nMusicMode == RadioPolicy::NativeGameMode &&
                            !gMusicManager.m_bAnnouncementInProgress)
                            gMusicManager.m_bSetNextStation = true;
                    }
                    ForceNativeRadioOff(pVehicle); // only if custom playback, never native police fallback
                    gSwitchNext = gSwitchPrev = gRadioOff = gSwitchFromWheel = false;
                    gPendingScmStation.exchange(-1);
                    gPendingScmStationTime.exchange(-1);
                    UpdateVolume();
                    return;
                }

                ForceNativeRadioOff(pVehicle);
                // Native byte is now strictly a suppression sentinel, NOT a
                // custom station index. SCM requests come from the opcode hook.
                // Do not accidentally interpret 10 (police) as a custom station.
                if (!gWasInVehicle) {
                    gWasInVehicle = true;
                    bool inheritedNpc = false;
                    const int station = GetStationForVehicle(pVehicle, &inheritedNpc);
                    StopRadio();
                    CancelPendingStationLoad();
                    gCurrentStation = station;
                    if (station >= 0) {
                        // The exterior stream uses the same station clock. Do
                        // not restart a broadcast at a first-listen cue upon entry.
                        if (inheritedNpc) gStationAnchorDelta.emplace(station, 0.0);
                        StartLoadingStation(station);
                    } else {
                        TurnRadioOff();
                    }
                }

                if (gWasInVehicle && gWaitingToPlay && gBufferReady) {
                    PlayLoadedStation(gLoadingStation);
                }

                // ===== GTA III native bridge announcements (13=COMOPEN, 14=SUBOPEN) =====
                {
                    int req = gPendingAnnouncement.exchange(-1);
                    if (req == 0 || req == 1)
                        gQueuedAnnouncement = req;
                }

                if (gAnnouncementPlaying) {
                    if (!inVehicle) {
                        // Player left the car mid-announcement: stop it and let the
                        // normal "exited vehicle" logic below take over.
                        StopRadio();
                        gAnnouncementPlaying = false;
                        gQueuedAnnouncement = -1;
                    }
                    else if (!gStream || BASS_ChannelIsActive(gStream) == BASS_ACTIVE_STOPPED) {
                        // Announcement finished: resume the station from the live
                        // radio clock (it kept advancing, so we rejoin "in progress").
                        gAnnouncementPlaying = false;
                        gSwitchNext = false;
                        gSwitchPrev = gSwitchFromWheel = false;
                        if (gCurrentStation >= 0) {
                            StopRadio();
                            {
                                std::lock_guard<std::mutex> lock(gLoadMutex);
                                gLoadedBuffer.clear();
                            }
                            gBufferReady = false;
                            StartLoadingStation(gCurrentStation);
                            gLog << "Announcement finished, resuming station" << std::endl;
                            gLog.flush();
                        }
                        UpdateVolume();
                        return;
                    }
                    else {
                        // Still playing: freeze radio controls until it ends, exactly
                        // like the native announcement ("radio cannot be switched").
                        gSwitchNext = false;
                        gSwitchPrev = gSwitchFromWheel = false;
                        gRadioOff = false;
                        UpdateVolume();
                        return;
                    }
                }
                else if (gQueuedAnnouncement != -1 && gWasInVehicle && inVehicle &&
                    (gCurrentStation >= 0 || gPendingStation >= 0)) {
                    int ann = gQueuedAnnouncement;
                    gQueuedAnnouncement = -1;
                    // Stock GTA III uses COMOPEN.WAV / SUBOPEN.WAV. Prefer
                    // an optional MP3 override; otherwise play the original WAV.
                    const char* basename = ann == 0 ? "COMOPEN" : "SUBOPEN";
                    std::string annFile = gGameFolder + "audio\\" + basename + ".MP3";
                    if (!FileExists(annFile))
                        annFile = gGameFolder + "audio\\" + basename + ".WAV";

                    if (gPendingStation >= 0) gCurrentStation = gPendingStation;
                    StopRadio();
                    StopSwitchSound();
                    CancelPendingStationLoad();
                    gPendingStation = -1;
                    gLastSwitchTick = 0;
                    gSwitchNext = false;
                    gSwitchPrev = gSwitchFromWheel = false;

                    gStream = BASS_StreamCreateFile(FALSE, annFile.c_str(), 0, 0, 0); // not looped
                    if (gStream) {
                        unsigned char vol = GetMusicVolume();
                        gLastVolume = vol;
                        BASS_ChannelSetAttribute(gStream, BASS_ATTRIB_VOL, RadioVolume(vol) * gDuckFactor);
                        BASS_ChannelPlay(gStream, FALSE);
                        gAnnouncementPlaying = true;
                        gStationNameToShow = ""; // announcements never show a station banner
                        gLog << "Announcement playing: " << annFile << std::endl;
                        gLog.flush();
                        UpdateVolume();
                        return;
                    }
                    else {
                        gLog << "Announcement: BASS error " << BASS_ErrorGetCode() << " (" << annFile << ")" << std::endl;
                        gLog.flush();
                        // Restore the selected station immediately on decode failure.
                        if (gCurrentStation >= 0) StartLoadingStation(gCurrentStation);
                    }
                }

                // ===== Mission-scripted radio change (SCM opcode 041E) =====
                // main.scm forces a specific station during some missions. The
                // hook in Switch.cpp captured the requested index; apply it here.
                // Leave requests pending until seated. A mission retune may
                // supersede an existing decoder request immediately.
                {
                    int scmStation = gPendingScmStation.load();
                    if (scmStation >= 0 && inVehicle && gWasInVehicle) {
                        int scmTime = gPendingScmStationTime.load();
                        gPendingScmStation = -1;     // consume now that we can act on it
                        gPendingScmStationTime = -1;
                        const int station = RadioPolicy::MapScriptStation(scmStation,
                            (int)stations.size(), gMp3StationIndex);
                        if (station == RadioPolicy::Off) {
                            gPendingStation = -1;
                            gLastSwitchTick = 0;
                            TurnRadioOff();
                        } else if (station >= 0 && (station != gCurrentStation || scmTime >= 0)) {
                            StopRadio();
                            StopSwitchSound();
                            CancelPendingStationLoad();
                            gPendingStation = -1;
                            gLastSwitchTick = 0;
                            gCurrentStation = station;
                            gForcedSeekStation = scmTime >= 0 && station != gMp3StationIndex ? station : -1;
                            gForcedSeekMs = (double)scmTime;
                            StartLoadingStation(station);
                            gLog << "SCM 041E: radio -> [" << stations[station].name << "]" << std::endl;
                        }
                        // Native police 10 (and other non-music IDs) are never
                        // allowed to become an arbitrary configured music station.
                    }
                }

                // A broadcast should loop inside BASS, never reload each frame.
                // Recover a decoder/file failure at the live position, rate-limited.
                if (gCurrentStation >= 0 && gCurrentStation != gMp3StationIndex &&
                    gPendingStation < 0 && !gWaitingToPlay &&
                    (!gStream || BASS_ChannelIsActive(gStream) == BASS_ACTIVE_STOPPED) &&
                    DWORD(GetTickCount()-gBroadcastRetryTick) >= 2000) {
                    gBroadcastRetryTick = GetTickCount();
                    StopRadio();
                    StartLoadingStation(gCurrentStation);
                }

                // MP3 PLAYER: advance to next file when current ends
                if (gCurrentStation == gMp3StationIndex && gStream) {
                    if (BASS_ChannelIsActive(gStream) == BASS_ACTIVE_STOPPED) {
                        StopRadio();
                        {
                            std::lock_guard<std::mutex> lock(gLoadMutex);
                            gLoadedBuffer.clear();
                        }
                        gBufferReady = false;
                        StartLoadingStation(gMp3StationIndex);
                    }
                }

                // Hold-to-off: the radio-switch button held ~2.5s sets gRadioOff in
                // Switch.cpp. Turn the radio off — same path as scrolling past the
                // last station; TurnRadioOff() shows the "RADIO OFF" banner.
                if (gRadioOff) {
                    gRadioOff = false;
                    if (gWasInVehicle) {
                        gSwitchNext = false;
                        gSwitchPrev = gSwitchFromWheel = false;
                        gPendingStation = -1;
                        gLastSwitchTick = 0;
                        TurnRadioOff();
                    }
                }

                if (gSwitchNext || gSwitchPrev) {
                    bool goNext = gSwitchNext;
                    const bool fromWheel = gSwitchFromWheel;
                    gSwitchNext = false;
                    gSwitchPrev = gSwitchFromWheel = false;

                    if (gWasInVehicle) {
                        int next;
                        if (gCurrentStation == -1 && gPendingStation == -1) {
                            next = goNext ? 0 : (int)stations.size() - 1;
                        }
                        else {
                            int base = gPendingStation != -1 ? gPendingStation : gCurrentStation;
                            next = base + (goNext ? 1 : -1);
                        }

                        // A manual switch supersedes any pending script timecode.
                        gForcedSeekStation = -1;
                        // No extra click/crackle on either wheel direction, even
                        // with RadioSwitchSfx enabled by an older configuration.
                        StopSwitchSound();
                        if (RadioPolicy::PlaySwitchClick(gRadioSwitchSfx, fromWheel))
                            PlayTuningSound();

                        if (next < 0 || next >= (int)stations.size()) {
                            gPendingStation = -1;
                            gLastSwitchTick = 0;
                            StopSwitchSound();
                            TurnRadioOff();
                        }
                        else {
                            StopRadio();
                            CancelPendingStationLoad();
                            gPendingStation = next;
                            gLastSwitchTick = GetTickCount();
                            gStationNameToShow = stations[next].name;
                            gStationNameTimer = GetTickCount();
                            gLog << "Pending: [" << stations[next].name << "]" << std::endl;
                            gLog.flush();
                        }
                    }
                }

                if (gPendingStation != -1 && gLastSwitchTick != 0) {
                    if (GetTickCount() - gLastSwitchTick >= SWITCH_DEBOUNCE_MS) {
                        int next = gPendingStation;
                        gPendingStation = -1;
                        gLastSwitchTick = 0;
                        gCurrentStation = next;
                        StartLoadingStation(next);
                        gLog << "Loading: [" << stations[next].name << "]" << std::endl;
                        gLog.flush();
                    }
                }

                // ===== Audio ducking: dim the radio under mission dialogue (opcode
                // 03D1, refreshed per line) and the mission-passed tune (opcode 0394),
                // like the original game. Both deadlines are set by the SCM hook. =====
                {
                    DWORD nowTick = GetTickCount();
                    bool duck = gStream && (gDialogueDuckUntil.load() > nowTick
                        || gMissionPassedDuckUntil.load() > nowTick);
                    float target = duck ? RADIO_DUCK_LEVEL : 1.0f;
                    gDuckFactor += (target - gDuckFactor) * 0.18f; // smooth ramp in/out
                    if (gDuckFactor > 0.999f) gDuckFactor = 1.0f;
                    if (gDuckFactor < RADIO_DUCK_LEVEL) gDuckFactor = RADIO_DUCK_LEVEL;
                }

                UpdateVolume();
            });

        Events::drawHudEvent.Add([]()
            {
                // Re-pin the native vehicle radio to OFF right before the HUD draws.
                // A fast-scroll race can briefly set a real native station between our
                // per-frame cleanup passes; clamping here, just before the HUD renders,
                // stops the stock radio-name banner flashing top-center behind ours.
                CPlayerPed* player = FindPlayerPed();
                if (player && player->m_bInVehicle && player->m_pVehicle)
                    ForceNativeRadioOff(player->m_pVehicle);

                if (!gPlayerInVehicle || !IsRadioSeated(player) ||
                    gStationNameToShow.empty()) return;
                if (GetTickCount() - gStationNameTimer > STATION_NAME_DURATION) {
                    gStationNameToShow = "";
                    return;
                }

                float resW = (float)*pResWidth;
                float resH = (float)*pResHeight;

                // Experimental radio-icon HUD: if enabled and this station has an
                // icon, draw it instead of the text name. Falls through to text
                // for custom stations (no icon) or when the feature is off.
                if (DrawRadioStationIcon(gStationNameToShow, resW, resH, 255))
                    return;

                // Scale relative to a 1920px-wide baseline, then bump ~10% so the
                // station name reads a touch larger. (scale = 1.10 at 1920px,
                // scaling proportionally at lower/higher resolutions.)
                float scale = (resW / 1920.0f) * 1.10f;

                wchar_t wname[256];
                AsciiToUnicode(gStationNameToShow.c_str(), wname);

                CFont::SetCentreOff();
                CFont::SetRightJustifyOff();
                CFont::SetJustifyOff();
                // Explicitly clear background state — if another HUD element
                // (weapon name, zone, etc.) left SetBackground on, it bleeds
                // into our render and draws an unwanted black box.
                CFont::SetBackgroundOff();
                CFont::SetBackGroundOnlyTextOff();

                CFont::SetFontStyle(FONT_HEADING);
                CFont::SetScale(scale, scale * 1.5f);
                CFont::SetProportional(true);

                // GetStringWidth reflects the current scale, so centering stays correct.
                float textWidth = CFont::GetStringWidth(wname, true);
                float centerX = (resW * 0.5f) - (textWidth * 0.5f);
                float posY = resH * 0.05f;

                // Shadow offset scales with font so it stays visually proportional.
                // To change text color: edit the CRGBA below.
                //   White  (VC default): CRGBA(255, 255, 255, 255)
                //   Silver/grey:         CRGBA(192, 192, 192, 255)
                //   Gold:                CRGBA(255, 200,  50, 255)
                CFont::SetColor(CRGBA(0, 0, 0, 200));
                CFont::PrintString(centerX + 2.0f * scale, posY + 2.0f * scale, wname);

                CFont::SetColor(CRGBA(255, 255, 255, 255));
                CFont::PrintString(centerX, posY, wname);
            });
    }
} noRadioPlugin;
