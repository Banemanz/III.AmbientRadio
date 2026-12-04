#include "plugin.h"
#include "CPad.h"
#include "CPlayerPed.h"
#include "RadioPolicy.h"
#include "RadioPresentation.h"
#include "CSprite2d.h"
#include "RadioOccupancy.h"
#include "CControllerConfigManager.h"
#include "CMenuManager.h"
#include "CText.h"
#include "CFont.h"
#include "CCutsceneMgr.h"
#include "CCamera.h"
#include <cstring>
#include "cDMAudio.h"
#include "cMusicManager.h"
#include "CRunningScript.h"
#include "CTheScripts.h"
#include "CGame.h"
#include <fstream>
#include <string>
#include <atomic>
#include <windows.h>
#include <Xinput.h>
#pragma comment(lib, "Xinput.lib")

using namespace plugin;

// Defined in Main.cpp — shared debug log.
extern std::ofstream gLog;

// Shared variables — read by Main.cpp
bool gSwitchNext = false;
bool gSwitchPrev = false;
bool gSwitchFromWheel = false;

// Set true when the radio-switch button (keyboard or pad) is HELD ~2.5s — Main.cpp
// then turns the radio off (the same "Radio Off" state as scrolling past the last
// station). A quick tap of the same button still just changes station.
bool gRadioOff = false;

// Set by the SCM opcode hook below when the game's script fires opcode
// Native GTA III bridge announcements: 13 = COMOPEN, 14 = SUBOPEN.
 // -1 = nothing pending; 0 = COMOPEN, 1 = SUBOPEN.
// Read (and reset) by Main.cpp on the main thread. The hook runs on the same
// (main) thread during script processing, so this is never contended, but
// std::atomic keeps the access well-defined.
std::atomic<int> gPendingAnnouncement{ -1 };

// Set by the same hook when main.scm fires opcode 041E SET_RADIO_CHANNEL
// (missions that force a specific car-radio station). Holds the requested
// station index; -1 = nothing pending. Applied to the BASS radio by Main.cpp.
std::atomic<int> gPendingScmStation{ -1 };

// The second parameter of 041E: the requested playback position in ms, or -1
// meaning "continue" (use our synced clock). Main.cpp honors this only for the
// original III stations (indices 0..8); added stations always use the clock.
std::atomic<int> gPendingScmStationTime{ -1 };

// GetTickCount() deadlines until which Main.cpp ducks (dims) the radio, matching
// the original game's audio ducking. gMissionPassedDuckUntil is set by the
// "mission passed" tune (opcode 0394); gDialogueDuckUntil is refreshed by each
// mission dialogue line (opcode 03D1 PLAY_MISSION_AUDIO).
std::atomic<DWORD> gMissionPassedDuckUntil{ 0 };
std::atomic<DWORD> gDialogueDuckUntil{ 0 };

// Own both wheel directions before the native mouse-to-controller mapping.
// The previous gameProcessEvent ran after UpdatePads, allowing the scroll to
// become an additional vehicle action. Do not interfere with menu/on-foot input.
static bool gEarlyWheelHookInstalled = false;
static bool RadioInputAllowed()
{
    CPlayerPed* player = FindPlayerPed();
    return IsRadioSeated(player) && !FrontEndMenuManager.m_bMenuActive &&
        !FrontEndMenuManager.m_bWantToLoad && !FrontEndMenuManager.m_bWantToRestart &&
        !CCutsceneMgr::ms_running && !TheCamera.m_bWideScreenOn;
}

static void CaptureRadioWheel(bool allowed)
{
    auto& mouse = CPad::NewMouseControllerState;
    RadioPolicy::CaptureWheel(allowed, mouse.wheelUp, mouse.wheelDown,
        gSwitchNext, gSwitchPrev, gSwitchFromWheel);
}

static void __fastcall Hook_AffectPadFromMouse(CControllerConfigManager* self, void*)
{
    CaptureRadioWheel(RadioInputAllowed());
    self->AffectPadFromMouse(); // original function; only its call site is patched
}

static void InstallEarlyWheelHook()
{
    // CPad::UpdatePads + 0x35: CALL CControllerConfigManager::AffectPadFromMouse.
    const BYTE expected[] = {0xE8,0x46,0xAA,0x0F,0x00};
    BYTE actual[5]{};
    injector::ReadMemoryRaw(0x492755, actual, sizeof(actual), true);
    if (std::memcmp(actual, expected, sizeof(actual)) == 0) {
        injector::MakeCALL(0x492755, Hook_AffectPadFromMouse, true);
        gEarlyWheelHookInstalled = true;
    }
}

// Configurable keys
static int gRadioSwitchNextKey = 82;  // keyboard: R by default
static int gRadioSwitchNextPad = 0;   // controller: 0 = disabled

// [SETTINGS] ScriptIntegration — when false, the SCM opcode mid-hook is NOT
// installed, so the plugin never touches the game's script engine: no story
// announcements, no mission radio-station changes, and no audio ducking. The
// core radio (stations, vehicle assignment, ambient, suppression, volume) is
// unaffected. This exists for total-conversion mods whose custom main.scm has
// different opcode / mission-audio behavior and crashes under our interception.
// Default true (no behavior change for stock/standard installs).
static bool gScriptIntegrationEnabled = true;

static void LoadControlsFromINI()
{
    char path[MAX_PATH];
    HMODULE hModule = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCSTR)&LoadControlsFromINI, &hModule);
    GetModuleFileNameA(hModule, path, MAX_PATH);
    std::string scriptsFolder = std::string(path);
    scriptsFolder = scriptsFolder.substr(0, scriptsFolder.find_last_of("\\/") + 1);

    std::string iniPath = scriptsFolder + "III.AmbientRadio.ini";
    std::ifstream ini(iniPath, std::ios::binary);
    if (!ini.is_open())
        return;

    // Handle BOM
    unsigned char bom[3] = {};
    ini.read((char*)bom, 3);
    if (!(bom[0] == 0xEF && bom[1] == 0xBB && bom[2] == 0xBF))
        ini.seekg(0);

    auto trim = [](std::string& s) {
        size_t start = s.find_first_not_of(" \t\r\n");
        size_t end = s.find_last_not_of(" \t\r\n");
        s = (start == std::string::npos) ? "" : s.substr(start, end - start + 1);
        };

    bool inControlsSection = false;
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
            inControlsSection = (header == "[controls]");
            continue;
        }

        if (!inControlsSection)
            continue;

        size_t sep = line.find('=');
        if (sep == std::string::npos)
            continue;

        std::string key = line.substr(0, sep);
        std::string val = line.substr(sep + 1);
        trim(key);
        trim(val);
        std::transform(key.begin(), key.end(), key.begin(), ::tolower);

        if (key == "radioswitchnext" && !val.empty())
            gRadioSwitchNextKey = atoi(val.c_str());
        else if (key == "radioswitchnextpad" && !val.empty())
            gRadioSwitchNextPad = atoi(val.c_str());
    }
}

// Reads [SETTINGS] ScriptIntegration (default true). Called from the static
// plugin constructor BEFORE Main.cpp's gLog is guaranteed to be open, so it must
// not touch gLog. Self-contained INI scan, mirroring LoadControlsFromINI's
// folder lookup and parsing.
static bool ReadScriptIntegrationFlag()
{
    char path[MAX_PATH];
    HMODULE hModule = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCSTR)&ReadScriptIntegrationFlag, &hModule);
    GetModuleFileNameA(hModule, path, MAX_PATH);
    std::string scriptsFolder = std::string(path);
    scriptsFolder = scriptsFolder.substr(0, scriptsFolder.find_last_of("\\/") + 1);

    std::ifstream ini(scriptsFolder + "III.AmbientRadio.ini", std::ios::binary);
    if (!ini.is_open())
        return true; // default: enabled

    unsigned char bom[3] = {};
    ini.read((char*)bom, 3);
    if (!(bom[0] == 0xEF && bom[1] == 0xBB && bom[2] == 0xBF))
        ini.seekg(0);

    auto trim = [](std::string& s) {
        size_t start = s.find_first_not_of(" \t\r\n");
        size_t end = s.find_last_not_of(" \t\r\n");
        s = (start == std::string::npos) ? "" : s.substr(start, end - start + 1);
        };

    bool inSettings = false;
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
            inSettings = (header == "[settings]");
            continue;
        }
        if (!inSettings)
            continue;

        size_t sep = line.find('=');
        if (sep == std::string::npos)
            continue;
        std::string key = line.substr(0, sep);
        std::string val = line.substr(sep + 1);
        trim(key);
        trim(val);
        std::transform(key.begin(), key.end(), key.begin(), ::tolower);

        if (key == "scriptintegration" && !val.empty())
            return atoi(val.c_str()) != 0;
    }
    return true; // default: enabled
}

// Block game's radio switch button (keyboard / controller)
static bool __fastcall Hook_ChangeStationJustDown(CPad* self, void* edx)
{
    return false;
}

// Suppression of the native radio setter cDMAudio::SetRadioInCar (0x57CE60) and
// stock radio-name drawing (cMusicManager::DisplayRadioStationName, 0x57E6D0).
//
// GTA III does not have VC's standalone vehicle radio process at the VC address.
// The previous port accidentally patched cMusicManager::ServiceGameMode, which is
// III's main music service. Leave the music service alone; only block writes into
// the native radio and the stock station-name banner.
static BYTE gOrigSetRadioInCar[5];
static BYTE gOrigDisplayRadioStationName[5];
static bool gNativeAudioAllowed = false; // false = patches applied (suppressed)

extern bool gPlayerInVehicle; // defined in Main.cpp; updated every frame
bool ShouldSuppressNativeVehicleRadio(CVehicle* vehicle);
extern std::string gGameFolder;

// Patch targets — never called while the patches are lifted.
static void __fastcall Hook_SetRadioInCar(cDMAudio* self, void* edx, unsigned int radio)
{
    // Intentionally empty.
}

static void __fastcall Hook_DisplayRadioStationName(cMusicManager* self, void* edx)
{
    // Intentionally empty.
}

static void ApplyRadioSuppression(bool suppress)
{
    if (suppress) {
        injector::MakeJMP(0x57CE60, (void*)Hook_SetRadioInCar, true);
        injector::MakeJMP(0x57E6D0, (void*)Hook_DisplayRadioStationName, true);
    }
    else {
        injector::WriteMemoryRaw(0x57CE60, gOrigSetRadioInCar, sizeof(gOrigSetRadioInCar), true);
        injector::WriteMemoryRaw(0x57E6D0, gOrigDisplayRadioStationName, sizeof(gOrigDisplayRadioStationName), true);
    }
    gNativeAudioAllowed = !suppress;
}

// Only replace native car-tuning calls inside ServiceGameMode, not the music
// service, stream manager, or mission/front-end sound functions. Calling the
// original methods is safe because these hooks patch their CALLs, not entries.
static bool SuppressCurrentCarTuning()
{
    CPlayerPed* player = FindPlayerPed();
    return IsRadioSeated(player) &&
        ShouldSuppressNativeVehicleRadio(player->m_pVehicle);
}
static unsigned char __fastcall Hook_GetCarTuning(cMusicManager* self, void*)
{
    if (SuppressCurrentCarTuning()) return RadioPolicy::NativeOff;
    return self->GetCarTuning();
}
static unsigned char __fastcall Hook_GetNextCarTuning(cMusicManager* self, void*)
{
    if (SuppressCurrentCarTuning()) return RadioPolicy::NativeOff;
    return self->GetNextCarTuning();
}
static bool gNativeTuningHooksInstalled = false;
static bool gNativeF9Suppressed = false;
static void InstallNativeTuningHooks()
{
    // Verified against the original GTA III 1.0 US IDB. Never blindly overwrite
    // another plugin's hooks at these callsites.
    const unsigned addresses[] = { 0x57D7D8, 0x57D899, 0x57DC3A };
    const BYTE originals[][5] = {
        {0xE8,0x53,0x0D,0x00,0x00}, {0xE8,0x02,0x0D,0x00,0x00},
        {0xE8,0xF1,0x08,0x00,0x00}
    };
    bool valid = true;
    for (int i = 0; i < 3; ++i) {
        BYTE actual[5]{};
        injector::ReadMemoryRaw(addresses[i], actual, sizeof(actual), true);
        if (std::memcmp(actual, originals[i], sizeof(actual)) != 0) valid = false;
    }
    if (valid) {
        injector::MakeCALL(addresses[0], Hook_GetCarTuning, true);
        injector::MakeCALL(addresses[1], Hook_GetNextCarTuning, true);
        injector::MakeCALL(addresses[2], Hook_GetCarTuning, true);
        gNativeTuningHooksInstalled = true;
    }
    // F9 independently forces native MP3 directly, bypassing the normal radio
    // switch functions. Skip ONLY this game-mode shortcut; the BASS MP3 PLAYER
    // is still selectable through the mod's original controls.
    BYTE f9[2]{};
    injector::ReadMemoryRaw(0x57D7EC, f9, sizeof(f9), true);
    if (f9[0] == 0x74 && f9[1] == 0x68) {
        BYTE skip[] = {0xEB,0x68};
        injector::WriteMemoryRaw(0x57D7EC, skip, sizeof(skip), true);
        gNativeF9Suppressed = true;
    }
}

// GTA III's native radio preference is a signed byte and its track IDs
// overlap arbitrary custom station indices. Keep the actual menu selection
// separately, using a legal proxy for stock wrap logic and settings saves.
extern bool RequestRadioMenuPreview(int station);
extern void StopRadioMenuPreview();
extern void UpdateRadioMenuPreview();
extern int RadioMenuStationCount();
extern const std::string& RadioMenuStationName(int station);
extern bool UseUniformMenuRadioHighlight();
extern bool UseMenuRadioSelectionSquare();
extern bool DrawRadioStationLogo(const std::string& stationName, float x, float y,
                                 float w, float h, const CRGBA& modulation);

static bool gMenuPreviewHooksInstalled = false;
static int gMenuSelection = RadioPolicy::Unassigned;
static bool gMenuNativePlaylist = false;
static bool gMenuDrawing = false;
static bool gMenuLogoHooksInstalled = false;
using RadioPresentation::Rect;
static float gRadioRowAdvance = RadioPresentation::StockRowAdvance;
static Rect gStockFirst{};
struct MenuLogoHit { Rect rect; int station; };
static MenuLogoHit gExtraHits[RadioPresentation::RowCapacity]{};
static int gExtraHitCount = 0;
static bool gExtraMouseCaptured = false;

static bool SoundMenuActive() {
    return RadioPolicy::MenuPreviewAllowed(FrontEndMenuManager.m_bMenuActive,
        FrontEndMenuManager.m_nCurrentMenuPage == MENUPAGE_SOUND_SETTINGS,
        FrontEndMenuManager.m_bWantToLoad || FrontEndMenuManager.m_bWantToRestart);
}

// Used by native navigation and the added row. Keep custom IDs out of both
// CMenuManager's signed byte and the native streamed-track table.
static void PlayMenuSelection(cDMAudio* self, unsigned char loop)
{
    const int count = RadioMenuStationCount();
    CMenuManager::m_nPrefsRadioStation = char(RadioPolicy::MenuNativeProxy(gMenuSelection, count, gMenuNativePlaylist));
    if (gMenuNativePlaylist && gMenuSelection == count) {
        StopRadioMenuPreview();
        self->PlayFrontEndTrack(RadioPolicy::NativeMp3, loop);
    } else {
        self->StopFrontEndTrack();
        RequestRadioMenuPreview(gMenuSelection);
    }
}

enum class MenuTune { Direct, Enter, Next, Step };
static void TuneMenu(cDMAudio* self, unsigned char track, unsigned char loop, MenuTune action)
{
    const int count = RadioMenuStationCount();
    if (!loop || !SoundMenuActive() || count <= 0 || track > RadioPolicy::NativeMp3) {
        StopRadioMenuPreview();
        self->PlayFrontEndTrack(track, loop);
        return;
    }
    gMenuNativePlaylist = self->IsMP3RadioChannelAvailable();
    const int native = RadioPolicy::MenuNativeSelection(track, count, gMenuNativePlaylist);
    const bool valid = gMenuSelection >= 0 &&
        gMenuSelection < RadioPolicy::MenuCount(count, gMenuNativePlaylist);
    if (action == MenuTune::Step || action == MenuTune::Next) {
        const int previousProxy = RadioPolicy::MenuNativeProxy(gMenuSelection, count, gMenuNativePlaylist);
        const int direction = action == MenuTune::Next ? 1 :
            RadioPolicy::MenuDirection(previousProxy, track, gMenuNativePlaylist);
        gMenuSelection = valid ? RadioPolicy::MenuStep(gMenuSelection, direction, count, gMenuNativePlaylist) :
            (native >= 0 ? native : RadioPolicy::MenuStep(-1, direction, count, gMenuNativePlaylist));
    } else if (action == MenuTune::Direct || !valid) {
        // Mouse clicks on a stock icon or Restore Defaults select that slot.
        // Unconfigured slots cannot expose native police/mission streams.
        gMenuSelection = native >= 0 ? native : (valid ? gMenuSelection : 0);
    }
    PlayMenuSelection(self, loop);
}
static void __fastcall Hook_MenuPlayFrontEndTrack(cDMAudio* self, void*, unsigned char track, unsigned char loop) {
    TuneMenu(self, track, loop, MenuTune::Direct);
}
static void __fastcall Hook_MenuEnter(cDMAudio* self, void*, unsigned char track, unsigned char loop) {
    TuneMenu(self, track, loop, MenuTune::Enter);
}
static void __fastcall Hook_MenuNext(cDMAudio* self, void*, unsigned char track, unsigned char loop) {
    TuneMenu(self, track, loop, MenuTune::Next);
}
static void __fastcall Hook_MenuStep(cDMAudio* self, void*, unsigned char track, unsigned char loop) {
    TuneMenu(self, track, loop, MenuTune::Step);
}
static void __fastcall Hook_MenuStopFrontEndTrack(cDMAudio* self, void*)
{
    StopRadioMenuPreview();
    self->StopFrontEndTrack();
}

static void __fastcall Hook_MenuProcess(CMenuManager* self, void*)
{
    self->Process();
    if (!FrontEndMenuManager.m_bMenuActive || FrontEndMenuManager.m_bWantToLoad ||
        FrontEndMenuManager.m_bWantToRestart)
        gMenuSelection = RadioPolicy::Unassigned;
    if (!SoundMenuActive()) {
        gExtraHitCount = 0;
        gExtraMouseCaptured = false;
    }
    UpdateRadioMenuPreview(); // pause menu AND main frontend, even with no player
}

// Draw's radio action (case 16) looks up FEA_FM0..9 via a shared CText call.
// Replace only those names with the configured station name. For extra stations
// suppress the stock icon highlight by using a draw-only sentinel AFTER lookup.
// Restore the valid preference before returning to input or native audio.
static wchar_t* __fastcall Hook_MenuStationText(CText* self, void*, const char* key)
{
    const int count = RadioMenuStationCount();
    if (gMenuDrawing && SoundMenuActive() && key && std::strlen(key) == 7 &&
        std::memcmp(key, "FEA_FM", 6) == 0 && key[6] >= '0' && key[6] <= '9' &&
        gMenuSelection >= 0 && gMenuSelection < count) {
        static wchar_t name[128];
        const std::string label = RadioPresentation::SafeLabel(RadioMenuStationName(gMenuSelection));
        AsciiToUnicode(label.c_str(), name);
        if (gMenuSelection >= RadioPolicy::NativeMp3)
            CMenuManager::m_nPrefsRadioStation = 127; // Draw's icon compares only; never saved
        return name;
    }
    return self->Get(key);
}
// A text tile is preferable to claiming that a renamed station still uses
// its original logo. Restore font settings so later native menu items are
// unaffected; PrintString queues glyphs for the normal frontend font pass.
static void DrawMenuNameTile(const std::string& name, Rect rect, bool selected)
{
    const float padX = rect.w/30.0f, padY = rect.h/30.0f;
    const bool uniform = UseUniformMenuRadioHighlight();
    const auto style = RadioPresentation::MenuLogoHighlight(uniform, UseMenuRadioSelectionSquare(), selected);
    // Name tiles have no actual artwork. Keep their background legible, but
    // only draw a white border when the same policy would outline a logo.
    if (uniform) {
        const CRGBA edge = style.outline ? CRGBA(255,255,255,255) : CRGBA(180,70,70,170);
        CSprite2d::DrawRect(CRect(rect.x+padX, rect.y+padY,
                                rect.x+rect.w-padX, rect.y+rect.h-padY), edge);
    }
    CSprite2d::DrawRect(CRect(rect.x+padX*2, rect.y+padY*2,
                            rect.x+rect.w-padX*2, rect.y+rect.h-padY*2), CRGBA(16,16,16,190));

    const CFontDetails saved = CFont::Details;
    CFont::SetFontStyle(FONT_BANK);
    CFont::SetPropOn();
    CFont::SetBackgroundOff();
    CFont::SetJustifyOff();
    CFont::SetRightJustifyOff();
    CFont::SetCentreOn();
    CFont::SetSlant(0.0f);
    CFont::SetDropShadowPosition(0);
    CFont::SetAlphaFade(255.0f);
    CFont::SetColor(uniform
        ? (selected ? CRGBA(255,255,255,255) : CRGBA(235,180,180,220))
        : CRGBA(style.r,style.g,style.b,style.a));
    const float available = rect.w - padX*6;
    CFont::SetCentreSize(rect.w);
    const std::string label = RadioPresentation::SafeLabel(name, 24);
    // Split at a central word boundary when possible; fit each line without
    // allowing the font to wrap outside the tile.
    size_t split = label.size() > 8 ? label.rfind(' ', label.size()/2) : std::string::npos;
    if (split == 0 || split == std::string::npos) {
        split = label.size() > 8 ? label.find(' ', label.size()/2) : std::string::npos;
        if (split == label.size()-1) split = std::string::npos;
    }
    const auto printLine = [&](const std::string& line, float y) {
        wchar_t wide[32]{};
        AsciiToUnicode(line.c_str(), wide);
        const float sx = rect.w/125.0f, sy = rect.h/90.0f;
        CFont::SetScale(sx, sy);
        const float width = CFont::GetStringWidth(wide, true);
        if (width > available) CFont::SetScale(sx*available/width, sy);
        CFont::PrintString(rect.x+rect.w*0.5f, y, wide);
    };
    if (split != std::string::npos) {
        printLine(label.substr(0, split), rect.y+rect.h*0.22f);
        printLine(label.substr(split+1), rect.y+rect.h*0.52f);
    } else {
        printLine(label, rect.y+rect.h*0.35f);
    }
    CFont::Details = saved;
}

static void DrawMenuSelectionOutline(Rect rect)
{
    // Identical square for PNG artwork and the already-bound native sprite.
    const float bx = rect.w/60.0f, by = rect.h/60.0f;
    const CRGBA white(255,255,255,255);
    CSprite2d::DrawRect(CRect(rect.x,rect.y,rect.x+rect.w,rect.y+by),white);
    CSprite2d::DrawRect(CRect(rect.x,rect.y+rect.h-by,rect.x+rect.w,rect.y+rect.h),white);
    CSprite2d::DrawRect(CRect(rect.x,rect.y,rect.x+bx,rect.y+rect.h),white);
    CSprite2d::DrawRect(CRect(rect.x+rect.w-bx,rect.y,rect.x+rect.w,rect.y+rect.h),white);
}

static bool TryDrawMenuLogo(const std::string& name, Rect rect, bool selected)
{
    const float px = rect.w/15.0f, py = rect.h/15.0f;
    const auto style = RadioPresentation::MenuLogoHighlight(UseUniformMenuRadioHighlight(),
        UseMenuRadioSelectionSquare(), selected);
    if (!DrawRadioStationLogo(name, rect.x+px, rect.y+py, rect.w-2*px,
                              rect.h-2*py, CRGBA(style.r,style.g,style.b,style.a)))
        return false;
    if (style.outline) DrawMenuSelectionOutline(rect);
    return true;
}

// Never reload or replace the frontend texture: this sprite may already be
// modified by a custom menu TXD. Only change its vertex modulation and overlay.
static void DrawMenuNativeLogo(CSprite2d* sprite, Rect rect, bool selected, const CRGBA& original)
{
    const auto style = RadioPresentation::NativeLogoHighlight(UseUniformMenuRadioHighlight(),
        UseMenuRadioSelectionSquare(), selected, {original.r,original.g,original.b,original.a,false});
    sprite->Draw(rect.x,rect.y,rect.w,rect.h,CRGBA(style.r,style.g,style.b,style.a));
    if (style.outline) DrawMenuSelectionOutline(rect);
}

static void DrawMenuCustomLogo(const std::string& name, Rect rect, bool selected)
{
    if (!TryDrawMenuLogo(name, rect, selected)) DrawMenuNameTile(name, rect, selected);
}

static void DrawExtraMenuRow()
{
    const int count = RadioMenuStationCount();
    const int pages = RadioPresentation::PageCount(count);
    gExtraHitCount = 0;
    if (!pages) return;
    const int page = RadioPresentation::ExtraPage(gMenuSelection, count);
    for (int col = 0; col < RadioPresentation::PageCapacity(count); ++col) {
        const int station = RadioPresentation::ExtraStation(page, col, count);
        if (station < 0) break;
        const Rect rect = RadioPresentation::ExtraTile(gStockFirst, col);
        DrawMenuCustomLogo(RadioMenuStationName(station), rect, gMenuSelection == station);
        gExtraHits[gExtraHitCount++] = {rect, station};
    }
    if (pages > 1) {
        for (int dir : {-1, 1}) {
            const Rect rect = RadioPresentation::ExtraTile(gStockFirst, dir < 0 ? 8 : 9);
            DrawMenuNameTile(dir < 0 ? "PREV" : "NEXT", rect, false);
            gExtraHits[gExtraHitCount++] = {rect, RadioPresentation::OtherPageStation(page, dir, count)};
        }
    }
}

// The nine stock broadcast Draw calls (not the optional native MP3 icon) are
// distinct, verified CALL sites. Retain the game's own sprite for stock names
// without a PNG override; never reuse the old stock logo for a renamed slot.
template<int Slot>
static void __fastcall Hook_MenuLogo(CSprite2d* self, void*, float x, float y, float w, float h,
                                    const CRGBA& color)
{
    const int count = RadioMenuStationCount();
    if (!gMenuDrawing || !SoundMenuActive() || count <= 0) {
        self->Draw(x,y,w,h,color);
        return;
    }
    if (w <= 0.0f || h <= 0.0f) return;
    const Rect rect{x,y,w,h};
    if (Slot == 0) gStockFirst = rect;
    if (Slot < count) {
        const std::string& name = RadioMenuStationName(Slot);
        if (RadioPresentation::UsesStockLogo(Slot, name)) {
            // An explicitly supplied PNG can replace even an unrenamed logo.
            if (!TryDrawMenuLogo(name,rect,gMenuSelection == Slot))
                DrawMenuNativeLogo(self,rect,gMenuSelection == Slot,color);
        } else {
            DrawMenuCustomLogo(name, rect, gMenuSelection == Slot);
        }
    }
    if (Slot == RadioPresentation::FirstExtra-1) DrawExtraMenuRow();
}

static void __fastcall Hook_MenuButtons(CMenuManager* self, void*)
{
    // Native icon clicks use the LMB rising edge (0x48685A..0x486895).
    // Consume only a click on one of the exact additional drawn rectangles,
    // including its release, so no native menu action can see that click.
    bool& down = CPad::NewMouseControllerState.lmb;
    bool& oldDown = CPad::OldMouseControllerState.lmb;
    const bool savedDown = down, savedOldDown = oldDown;
    int hit = RadioPolicy::Unassigned;
    if (!SoundMenuActive()) gExtraMouseCaptured = false;
    if (SoundMenuActive() && down && !oldDown && self->m_bShowMouse) {
        for (int i = 0; i < gExtraHitCount; ++i) {
            if (gExtraHits[i].rect.Contains(float(self->m_nMousePosX), float(self->m_nMousePosY))) {
                hit = gExtraHits[i].station;
                gExtraMouseCaptured = true;
                break;
            }
        }
    }
    const bool consume = gExtraMouseCaptured;
    if (consume) down = oldDown = false;
    self->ProcessButtonPresses();
    if (consume) {
        down = savedDown;
        oldDown = savedOldDown;
        if (!savedDown) gExtraMouseCaptured = false;
    }
    if (SoundMenuActive() && hit >= RadioPresentation::FirstExtra && hit < RadioMenuStationCount()) {
        gMenuSelection = hit;
        // Give keyboard/controller left/right immediate ownership of the row.
        for (int i = 0; i < NUM_ENTRIES; ++i) {
            if (aScreens[MENUPAGE_SOUND_SETTINGS].m_aEntries[i].m_nAction == MENUACTION_RADIO) {
                self->m_nCurrentMenuEntry = i;
                break;
            }
        }
        gMenuNativePlaylist = DMAudio.IsMP3RadioChannelAvailable();
        DMAudio.PlayFrontEndSound(152, 0); // same click as native station icons
        PlayMenuSelection(&DMAudio, 1);
    }
}

static void __fastcall Hook_MenuDraw(CMenuManager* self, void*)
{
    const char saved = CMenuManager::m_nPrefsRadioStation;
    gExtraHitCount = 0;
    const int count = RadioMenuStationCount();
    if (SoundMenuActive() && count > 0) {
        gMenuNativePlaylist = DMAudio.IsMP3RadioChannelAvailable();
        if (gMenuSelection < 0 || gMenuSelection >= RadioPolicy::MenuCount(count,gMenuNativePlaylist)) {
            const int native = RadioPolicy::MenuNativeSelection(saved, count, gMenuNativePlaylist);
            gMenuSelection = native >= 0 ? native : 0;
        }
        CMenuManager::m_nPrefsRadioStation = char(RadioPolicy::MenuNativeProxy(
            gMenuSelection, count, gMenuNativePlaylist));
        if (gMenuLogoHooksInstalled && count > RadioPresentation::FirstExtra)
            gRadioRowAdvance = RadioPresentation::StockRowAdvance + RadioPresentation::ExtraRowAdvance;
    }
    gMenuDrawing = true;
    self->Draw();
    gMenuDrawing = false;
    gRadioRowAdvance = RadioPresentation::StockRowAdvance;
    CMenuManager::m_nPrefsRadioStation = saved;
}

static void InstallMenuPreviewHooks()
{
    // Verified against the original 1.0 US IDB: icon click, restore defaults,
    // sound-page entry, select, left/right; back/exit; game and frontend ticks.
    const unsigned playSites[] = {0x4869FF, 0x4875F4, 0x4877B0, 0x487C08, 0x4881A6};
    const unsigned stopSites[] = {0x48711A, 0x487CD2, 0x4888DF};
    const unsigned processSites[] = {0x48C8A4, 0x48E721};
    const auto matches = [](unsigned address, unsigned original) {
        BYTE actual[5]{};
        BYTE expected[5]{0xE8};
        const int relative = static_cast<int>(original) - static_cast<int>(address + 5);
        std::memcpy(expected + 1, &relative, sizeof(relative));
        injector::ReadMemoryRaw(address, actual, sizeof(actual), true);
        return std::memcmp(actual, expected, sizeof(actual)) == 0;
    };
    // All-or-nothing avoids mixing native and custom previews when another
    // menu plugin owns one of the paths. Never patch the function entries.
    for (unsigned address : playSites) if (!matches(address, 0x57CC80)) return;
    for (unsigned address : stopSites) if (!matches(address, 0x57CCB0)) return;
    for (unsigned address : processSites) if (!matches(address, 0x485100)) return;
    if (!matches(0x47BD47, 0x52C5A0) || !matches(0x47AB12, 0x47AE00)) return;
    injector::MakeCALL(0x4869FF, Hook_MenuPlayFrontEndTrack, true);
    injector::MakeCALL(0x4875F4, Hook_MenuPlayFrontEndTrack, true);
    injector::MakeCALL(0x4877B0, Hook_MenuEnter, true);
    injector::MakeCALL(0x487C08, Hook_MenuNext, true);
    injector::MakeCALL(0x4881A6, Hook_MenuStep, true);
    for (unsigned address : stopSites) injector::MakeCALL(address, Hook_MenuStopFrontEndTrack, true);
    for (unsigned address : processSites) injector::MakeCALL(address, Hook_MenuProcess, true);
    injector::MakeCALL(0x47BD47, Hook_MenuStationText, true);
    injector::MakeCALL(0x47AB12, Hook_MenuDraw, true);
    gMenuPreviewHooksInstalled = true;

    // Extension is optional as a unit: if another ASI owns any of these
    // render/input sites, keep the working independent preview/name selector.
    const unsigned logoSites[] = {
        0x47DB4A, 0x47DC7A, 0x47DDAA, 0x47DEDA, 0x47E00A,
        0x47E13A, 0x47E26A, 0x47E39A, 0x47E4CA
    };
    for (unsigned address : logoSites) if (!matches(address, 0x51ECE0)) return;
    if (!matches(0x4852FC, 0x4856F0)) return;
    // Draw's radio-row-only advance is FLD [rowY]; FADD [70.0]; FSTP [rowY].
    // Repoint just that operand, not the shared 70.0 constant. Both following
    // item painting and their native hit-tests then move with the same row.
    const BYTE advanceExpected[] = {0xD8,0x05,0xFC,0x34,0x5F,0x00};
    BYTE advanceActual[sizeof(advanceExpected)]{};
    injector::ReadMemoryRaw(0x47F0CB, advanceActual, sizeof(advanceActual), true);
    if (std::memcmp(advanceActual, advanceExpected, sizeof(advanceActual)) != 0) return;
    injector::MakeCALL(logoSites[0], Hook_MenuLogo<0>, true);
    injector::MakeCALL(logoSites[1], Hook_MenuLogo<1>, true);
    injector::MakeCALL(logoSites[2], Hook_MenuLogo<2>, true);
    injector::MakeCALL(logoSites[3], Hook_MenuLogo<3>, true);
    injector::MakeCALL(logoSites[4], Hook_MenuLogo<4>, true);
    injector::MakeCALL(logoSites[5], Hook_MenuLogo<5>, true);
    injector::MakeCALL(logoSites[6], Hook_MenuLogo<6>, true);
    injector::MakeCALL(logoSites[7], Hook_MenuLogo<7>, true);
    injector::MakeCALL(logoSites[8], Hook_MenuLogo<8>, true);
    injector::MakeCALL(0x4852FC, Hook_MenuButtons, true);
    const float* advance = &gRadioRowAdvance;
    injector::WriteMemoryRaw(0x47F0CD, &advance, sizeof(advance), true);
    gMenuLogoHooksInstalled = true;
}

// ---- Native GTA III bridge-announcement interception ----
// GTA III does not have VC's opcode 057D. The industrial/commercial-passed
// opcodes call cDMAudio::PlayRadioAnnouncement(13/14) at 0x57CC60.
// If the original COMOPEN.MP3 or SUBOPEN.MP3 exists, queue it for BASS so
// it plays through our own in-vehicle radio. If absent, retain the game's
// original cMusicManager path (no silent drop or fabricated VC filenames).
static void __fastcall Hook_PlayRadioAnnouncement(cDMAudio* self, void*, unsigned char announcement)
{
    if (announcement == RadioPolicy::NativePolice && SuppressCurrentCarTuning()) return;
    if (announcement == 13 || announcement == 14) {
        const char* basename = (announcement == 13) ? "COMOPEN" : "SUBOPEN";
        // Stock GTA III PC ships WAV bridge announcements; accept MP3
        // replacements without requiring a separate modded audio archive.
        std::string mp3 = gGameFolder + "audio\\" + basename + ".MP3";
        std::string wav = gGameFolder + "audio\\" + basename + ".WAV";
        DWORD attributesMp3 = GetFileAttributesA(mp3.c_str());
        DWORD attributesWav = GetFileAttributesA(wav.c_str());
        bool hasMp3 = attributesMp3 != INVALID_FILE_ATTRIBUTES &&
            !(attributesMp3 & FILE_ATTRIBUTE_DIRECTORY);
        bool hasWav = attributesWav != INVALID_FILE_ATTRIBUTES &&
            !(attributesWav & FILE_ATTRIBUTE_DIRECTORY);
        if (hasMp3 || hasWav) {
            gPendingAnnouncement.store(announcement == 13 ? 0 : 1, std::memory_order_release);
            return;
        }
    }
    gMusicManager.PlayAnnouncement(announcement);
}

// ---- SCM opcode interception: mission station changes + dialogue/tune ducking ----
//
// 041E SET_RADIO_CHANNEL: game script forces an in-car station and timecode.
 // 0394 PLAY_MISSION_PASSED_TUNE: native stream; only duck BASS.
 // 03D1 PLAY_MISSION_AUDIO: parameterless; only duck BASS.
 // GTA III bridge openings are handled by the separate native hook above.
//
// We hook the single CRunningScript::Process call site that dispatches
// ProcessOneCommand. The wrapper peeks at the current opcode, then calls the
// original method through plugin-sdk; the script engine still runs unmodified.
// At the call site, the thiscall 'this' pointer is still in ECX.
// Reads one SCM int parameter at ss[*off] and advances *off past it. Resolves
// immediates AND global/local script variables (so a mission passing the radio
// timecode in a variable is read correctly). Returns false only for parameter
// types we can't interpret. *typeOut receives the raw parameter type byte.
static bool ReadScmInt(CRunningScript* self, const unsigned char* ss, int* off, int* out, unsigned char* typeOut)
{
    unsigned char type = ss[*off];
    *off += 1;
    if (typeOut) *typeOut = type;
    switch (type) {
    case SCRIPTPARAM_STATIC_INT_32BITS:  *out = *(const int*)(ss + *off);          *off += 4; return true;
    case SCRIPTPARAM_STATIC_INT_16BITS:  *out = *(const short*)(ss + *off);        *off += 2; return true;
    case SCRIPTPARAM_STATIC_INT_8BITS:   *out = *(const signed char*)(ss + *off);  *off += 1; return true;
    case SCRIPTPARAM_STATIC_FLOAT:       *out = (int)*(const float*)(ss + *off);   *off += 4; return true;
    case SCRIPTPARAM_GLOBAL_NUMBER_VARIABLE: {
        unsigned short goff = *(const unsigned short*)(ss + *off); *off += 2;
        *out = *(const int*)(ss + goff); // globals live in the script space
        return true;
    }
    case SCRIPTPARAM_LOCAL_NUMBER_VARIABLE: {
        unsigned short idx = *(const unsigned short*)(ss + *off); *off += 2;
        if (self && idx < 16) { *out = self->m_aLocalVars[idx].iParam; return true; }
        return false;
    }
    default: return false;
    }
}

static void PeekScmCommand(CRunningScript* self)
{
    if (!self)
        return;

    int ip = self->m_nIp;
    if (ip < 0)
        return;

    const unsigned char* ss = CTheScripts::ScriptSpace;
    // Opcode is the low 15 bits; high bit is the "not" flag.
    unsigned short op = (*(const unsigned short*)(ss + ip)) & 0x7FFF;
    if (op != 0x041E && op != 0x0394 && op != 0x03D1)
        return;

    if (op == 0x0394) {          // PLAY_MISSION_PASSED_TUNE -> native channel 0
        gMissionPassedDuckUntil = GetTickCount() + 5000;
        return;
    }
    if (op == 0x03D1) {          // PLAY_MISSION_AUDIO has NO opcode parameters
        gDialogueDuckUntil = GetTickCount() + 5000;
        return;
    }

    int off = ip + 2;            // first parameter (skip the 2-byte opcode)
    int first;
    if (!ReadScmInt(self, ss, &off, &first, nullptr))
        return;                  // unsupported param — leave it to the game

    // 041E SET_RADIO_CHANNEL: param 1 = station index, param 2 = play timecode
    // in ms (-1 = continue). Decode param 2 (immediate OR variable); it stays -1
    // if the parameter type is unsupported (we then fall back to our synced clock).
    int timecode = -1;
    ReadScmInt(self, ss, &off, &timecode, nullptr);
    gPendingScmStationTime = timecode; // set time first, station last (the signal)
    gPendingScmStation = first;
}


static char __fastcall Hook_ProcessOneCommand(CRunningScript* self, void*)
{
    PeekScmCommand(self);
    return self->ProcessOneCommand();
}
class SwitchDetectorPlugin
{
public:
    SwitchDetectorPlugin()
    {
        injector::MakeJMP(0x493870, (void*)Hook_ChangeStationJustDown, true);
        // Save the original prologues, then suppress the native radio. The saved
        // bytes let gameProcessEvent lift the patches while the player is on foot
        // in an interior (so interior ambient music plays) and re-apply on exit.
        injector::ReadMemoryRaw(0x57CE60, gOrigSetRadioInCar, sizeof(gOrigSetRadioInCar), true);
        injector::ReadMemoryRaw(0x57E6D0, gOrigDisplayRadioStationName, sizeof(gOrigDisplayRadioStationName), true);
        ApplyRadioSuppression(true);
        InstallNativeTuningHooks();
        InstallEarlyWheelHook();
        InstallMenuPreviewHooks();

        // Watch the sole CRunningScript::Process -> ProcessOneCommand call for
        // opcodes 041E (mission radio-station changes),
        // 0394/03D1 (audio ducking). We patch the call site instead of using
        // safetyhook, which keeps this compatible with plugin-sdk generator
        // projects that already include their own safetyhook amalgamation.
        gScriptIntegrationEnabled = ReadScriptIntegrationFlag();
        if (gScriptIntegrationEnabled) {
            injector::MakeCALL(0x439485, Hook_ProcessOneCommand, true);
            injector::MakeJMP(0x57CC60, (void*)Hook_PlayRadioAnnouncement, true);
        }

        Events::initGameEvent.Add([]()
            {
                LoadControlsFromINI();
                if (gLog.is_open()) {
                    gLog << "ScriptIntegration (announcements / mission-radio / ducking): "
                         << (gScriptIntegrationEnabled ? "ENABLED"
                                                       : "DISABLED (SCM hook not installed)")
                         << std::endl;
                    gLog << "RadioHooks: Native OFF=11, police=10; car tuning hooks "
                        << (gNativeTuningHooksInstalled ? "ACTIVE" : "signature mismatch (not installed)")
                        << ", native F9 shortcut " << (gNativeF9Suppressed ? "disabled" : "unchanged") << std::endl;
                    gLog << "RadioHooks: pre-mapping scroll capture "
                        << (gEarlyWheelHookInstalled ? "ACTIVE" : "signature mismatch (late fallback)")
                        << std::endl;
                    gLog << "RadioHooks: configured audio-settings preview "
                        << (gMenuPreviewHooksInstalled ? "ACTIVE" : "signature mismatch (native preview retained)") << std::endl;
                    gLog << "RadioHooks: expanded station logo row "
                        << (gMenuLogoHooksInstalled ? "ACTIVE" : "signature mismatch (stock icons retained)") << std::endl;
                    gLog << "RadioHooks: native radio suppression; GTA III bridge hook at 0x57CC60 "
                         << (gScriptIntegrationEnabled ? "ACTIVE" : "DISABLED") << std::endl;
                    gLog.flush();
                }
            });

        Events::gameProcessEvent.Add([]()
            {
                // Native radio pass-through toggle: lift the suppression patches
                // only while the player is on foot inside an interior (clubs and
                // shops play their ambient music through the patched functions);
                // re-apply them everywhere else. Transitions are rare and happen
                // on the main thread — the same thread that runs those functions.
                bool allowNative = false; // GTA III has no VC-style currArea interior radio pass-through.
                if (allowNative != gNativeAudioAllowed)
                    ApplyRadioSuppression(!allowNative);

                // Only consume radio input while actually seated. On foot the wheel
                // is used for weapon switching; clearing it there broke the controls
                // and left deferred station changes visible outside vehicles.
                static bool gBtnWasDown = false;
                static DWORD gBtnDownTick = 0;
                static bool gHoldFired = false;
                if (!RadioInputAllowed()) {
                    gSwitchNext = gSwitchPrev = gRadioOff = gSwitchFromWheel = false;
                    gBtnWasDown = false;
                    gHoldFired = false;
                    return;
                }
                // Compatibility fallback if another mod owns the call site.
                // Do not recapture a wheel event after the early hook consumed it.
                if (!gEarlyWheelHookInstalled) CaptureRadioWheel(true);

                // Radio-switch button (keyboard key OR controller button): a quick
                // TAP changes station; a HOLD of ~2.5s turns the radio OFF (same as
                // scrolling past the last station). The switch fires on RELEASE so a
                // tap and a hold can be told apart. (Mouse scroll above stays tap-only.)
                bool keyDown = (GetAsyncKeyState(gRadioSwitchNextKey) & 0x8000) != 0;
                bool padDown = false;
                if (gRadioSwitchNextPad != 0) {
                    for (DWORD i = 0; i < XUSER_MAX_COUNT; i++) {
                        XINPUT_STATE state = {};
                        if (XInputGetState(i, &state) == ERROR_SUCCESS &&
                            (state.Gamepad.wButtons & gRadioSwitchNextPad)) {
                            padDown = true;
                            break;
                        }
                    }
                }
                bool btnDown = keyDown || padDown;

                const DWORD RADIO_OFF_HOLD_MS = 2500;

                if (btnDown && !gBtnWasDown) {          // press started
                    gBtnDownTick = GetTickCount();
                    gHoldFired = false;
                }
                else if (btnDown && gBtnWasDown) {      // still held
                    if (!gHoldFired && GetTickCount() - gBtnDownTick >= RADIO_OFF_HOLD_MS) {
                        gRadioOff = true;               // held long enough -> off (once)
                        gHoldFired = true;
                    }
                }
                else if (!btnDown && gBtnWasDown) {     // released
                    if (!gHoldFired && !gSwitchFromWheel)
                        gSwitchNext = true;             // it was a tap -> change station
                }
                gBtnWasDown = btnDown;
            });
    }
} switchDetectorPlugin;
