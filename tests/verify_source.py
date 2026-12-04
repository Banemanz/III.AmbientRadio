"""Static regression checks for the GTA III 1.0 US audio plugin.

These are deliberately not presented as in-game tests: GitHub Actions has no
GTA III executable, game audio archives or runtime to exercise native hooks.
"""
from pathlib import Path
import re
import ast
import struct

root = Path(__file__).resolve().parents[1]
main = (root / "source/Main.cpp").read_text(encoding="utf-8")
ambient = (root / "source/AmbientCar.cpp").read_text(encoding="utf-8")
switch = (root / "source/Switch.cpp").read_text(encoding="utf-8")
stream = (root / "source/RadioStream.h").read_text(encoding="utf-8")
vehicles = (root / "source/RadioVehicles.cpp").read_text(encoding="utf-8")
policy = (root / "source/RadioPolicy.h").read_text(encoding="utf-8")
occupancy = (root / "source/RadioOccupancy.h").read_text(encoding="utf-8")
project = (root / "IIIAmbientRadioEXP.vcxproj").read_text(encoding="utf-8")
workflow = (root / ".github/workflows/build.yml").read_text(encoding="utf-8")

def require(condition, explanation):
    if not condition:
        raise AssertionError(explanation)

require("QueueRadioWorkerLog" in ambient and "FlushRadioWorkerLogs();" in main,
        "Background diagnostics must be serialized on the game thread")
require("gActiveStreamBuffer = std::move(gLoadedBuffer)" in main,
        "Player audio must own memory separately from the worker staging buffer")
require(main.index("BASS_StreamFree(gStream);") < main.index("gActiveStreamBuffer.clear();"),
        "Player stream must be freed before the backing memory")
require("std::call_once(gMp3DurationsOnce" in main and
        "gMp3DurationsMs[i]" in main,
        "MP3 selection must use cached metadata, not reopen every track")
require("std::lock_guard<std::mutex> lock(gLoadMutex);\n        generation = gLoadGeneration.fetch_add" in main,
        "Main thread must serialize generation bump with worker publication")
require("gLoadGeneration.fetch_add" in main and
        "gLoadGeneration.load(std::memory_order_acquire)" in main,
        "Player radio needs stale-worker cancellation")
require("StartLoadingStation(0);" not in main,
        "Do not load default radio station when on foot")
require("CREATE_NEW" in main and "std::ios::trunc" not in main,
        "INI must be created once, never truncate an existing file")
require("gRadioSwitchSfx = false" in main,
        "Legacy mismatched switch sounds must be opt-in")
require("if (!gPlayerInVehicle || !IsRadioSeated(player)" in main,
        "Radio banner should not appear on foot")
require("if (!inVehicle || vehicleRef != gActiveVehicleRef)" in main and
        main.index("// Process exit BEFORE") < main.index("// Pause gameplay radio") < main.index("if (gWasInVehicle && gWaitingToPlay"),
        "Exit must run before queued playback")
require("plugin::CallMethod<0x5680E0" not in main,
        "Do not stop shared streamed audio channel zero every frame")
require('basename + ".WAV"' in main and
        '"COMOPEN" : "SUBOPEN"' in main and
        'basename + ".WAV"' in switch,
        "Stock GTA III WAV bridge broadcasts must be supported")
require("Hook_PlayRadioAnnouncement" in switch and "0x57CC60" in switch,
        "Hook native GTA III announcement dispatch")
require("if (op != 0x041E && op != 0x0394 && op != 0x03D1)" in switch and
        "op == 0x057D" not in switch,
        "Do not misidentify a nonexistent GTA III opcode")
require(re.search(r'if \(op == 0x03D1\)[\s\S]{0,130}gDialogueDuckUntil', switch),
        "Mission-audio opcode has no arguments")
require("gSwitchNext = gSwitchPrev = gRadioOff = gSwitchFromWheel = false;" in switch,
        "Radio inputs must be disabled on foot")
require("gAmbientReadyBuffer = std::move(ownedAdfBuffer)" in ambient and
        "gAmbientActiveBuffer = std::move(gAmbientReadyBuffer)" in ambient,
        "Ambient decoder buffer lifetime must survive its stream")
require("retryAfter && (LONG)(GetTickCount() - retryAfter) < 0" in ambient,
        "Retry deadline must handle early Windows uptimes and timer rollover")
require("gAmbientGeneration.fetch_add" in ambient,
        "Ambient workers must be cancellable")
require("gAmbientWasPaused" in ambient and
        "gAmbientLastVolTick" in ambient and "BASS_ATTRIB_PAN" in ambient,
        "Ambient playback should resume once and have stereo positioning")
require("$(PLUGIN_SDK_DIR)\\shared\\bass" in project,
        "MSBuild must find pinned SDK BASS library")
require("624a6a49265fd7a6fc63bda1611013ceabeacb8a" in workflow and
        "windows-2022" in workflow,
        "CI must use the pinned Oct 25, 2025 Plugin-SDK on Windows")

require("gAmbientRadioDistance = 20.0f" in main and "AmbientRadioDistance=20.0" in main,
        "The runtime and new INI use the 20-unit default")
require('gStationNameToShow = "RADIO OFF";' in main,
        "Radio OFF HUD must be uppercase")
require("NativePolice = 10" in policy and "NativeOff = 11" in policy and
        "vehicle->m_nRadioStation = RadioPolicy::NativeOff" in main and
        "m_nRadioStation = 10" not in main and "m_nRadioInCar = 10" not in main,
        "Native OFF must never select POLICE.WAV")
require("gMusicManager.m_bSetNextStation = true" in main and
        "m_nCurrentStreamedSound =" not in main and "gMusicManager.m_bDoTrackService =" not in main,
        "Request native transition instead of clobbering active stream or mission service")
require(all(address in switch for address in ("0x57D7D8", "0x57D899", "0x57DC3A", "0x57D7EC")) and
        "std::memcmp" in switch and "return RadioPolicy::NativeOff" in switch,
        "Verified tuning callsites and F9 bypass must avoid stock playback")
require("GetAmbientStationForVehicle" in ambient and "GetStationForVehicle(pVehicle, &inheritedNpc)" in main
        and "SaveAssignment(vehicle, station, true)" in vehicles and "CPools::GetVehicle(handle)" in vehicles
        and "gAmbientVehicle == pVehicle" not in vehicles,
        "NPC assignment is persistent across audibility/entry, independent of event ordering")
require("LoadDecryptedAdf" in main and "LoadDecryptedAdf" in ambient,
        "Both workers use cancellable, bounded-chunk ADF reads")
require("gAmbientVehicleRef != sCachedVehicleRef" in ambient and
        "ResolveAmbientVehicle(gAmbientVehicleRef, ownVehicle, player)" in ambient,
        "Never publish obsolete ambient source or play exterior audio from entered car")
require("RadioPolicy::MapScriptStation" in main and "loadOne(343, gWavTuning)" in main and
        "loadOne(344 + i" not in main,
        "No VC-index or unrelated-SDT audio in station selection")
require("bool inVehicle = IsRadioSeated(pPlayer)" in main and
        "IsRadioSeated(player)" in switch and "IsRadioSeated(player)" in ambient and
        "PEDSTATE_EXIT_CAR" in occupancy and "PEDSTATE_DRAG_FROM_CAR" in occupancy,
        "All player radio, input, and ambience paths must respect exit animation")
exit_block = main[main.index("// Process exit BEFORE"):main.index("// Pause gameplay radio")]
require(exit_block.index("StopRadio();") < exit_block.index("OnPlayerExitVehicle(previous);") and
        "CancelPendingStationLoad();" in exit_block and "gWasPaused = false;" in exit_block,
        "Stop audio before exit bookkeeping, stale work and pause resume")
require("0x492755" in switch and "{0xE8,0x46,0xAA,0x0F,0x00}" in switch and
        switch.index("CaptureRadioWheel(RadioInputAllowed());") < switch.index("self->AffectPadFromMouse();") and
        "if (!gEarlyWheelHookInstalled) CaptureRadioWheel(true);" in switch,
        "Capture radio scroll before native mapping, with signature-safe fallback")
require("RadioPolicy::PlaySwitchClick(gRadioSwitchSfx, fromWheel)" in main and
        "gSfxStaticStream" not in main and "gWavStatic" not in main and
        "StartStaticSound()" not in main,
        "Wheel retunes never generate SFX, no looping raw static for other input")
require("gRetuneCounter = 0;" in main and
        main.index("gRetuneCounter = 0;") < main.index("RadioPolicy::NativeRadioTrack(gMusicManager.m_nCurrentStreamedSound)"),
        "Clear stale native retune crackle even when stock stream is already OFF")
# GTA III audio settings owns its preview separately from in-vehicle audio.
require(all(address in switch for address in ("0x4869FF", "0x4875F4", "0x4877B0", "0x487C08", "0x4881A6",
        "0x48711A", "0x487CD2", "0x4888DF", "0x48C8A4", "0x48E721", "0x47BD47", "0x47AB12")) and
        "InstallMenuPreviewHooks();" in switch and
        "self->StopFrontEndTrack();" in switch and
        "self->PlayFrontEndTrack(track, loop);" in switch and
        "self->Process();" in switch and "UpdateRadioMenuPreview();" in switch,
        "Hook the actual native preview, stop, and frontend/pause process CALL sites")
preview = main[main.index("struct MenuPreviewAudio"):main.index("class NoRadioPlugin")]
require("MENUPAGE_SOUND_SETTINGS" in preview and "MenuPreviewAllowed" in preview and
        "if (!IsSoundSettingsPreview())" in preview and "StopRadioMenuPreview();" in preview,
        "Preview must stop outside the audio settings page and on load/restart")
require("gGameFolder + stations[station].file" in preview and "ResolveStationFile" not in main and
        "OpenBroadcastFile(path)" in preview and "BASS_StreamCreateFile(FALSE, path.c_str(), 0, 0, flags)" in stream,
        "Use exact configured MP3/WAV station file, not a native stream or extension fallback")
require("gMenuPreviewActive" in preview and "gActiveStreamBuffer" not in preview and
        "gCurrentStation =" not in preview and "gPendingStation =" not in preview and
        "StationTimelineMs(gMenuPreviewStation, false)" in preview and
        "gMenuPreviewGeneration.fetch_add" in preview and "if (!cancelled()) gMenuPreviewReady" in preview,
        "Independent preview channel, no gameplay retune and stale-worker publication guard")
require("if (stream) BASS_StreamFree(stream)" in preview and
        "LoadDecryptedAdf(path, audio->adfBuffer, cancelled)" in preview,
        "Borrowed ADF preview storage survives its stream and can be cancelled")
require(preview.index("PauseAmbientForMenuPreview();", preview.index("void UpdateRadioMenuPreview()")) <
        preview.index("BASS_ChannelPlay(gMenuPreviewActive->stream") and
        "BASS_ChannelPause(gStream)" in preview and "RadioVolume(volume)" in preview,
        "Pause gameplay sound before preview and apply live volume slider")
require("Hook_MenuStationText" in switch and "Hook_MenuStep" in switch and
        "Hook_MenuNext" in switch and "MenuNativeProxy" in switch and
        "CMenuManager::m_nPrefsRadioStation = saved;" in switch,
        "Expanded menu uses independent indices, real INI names and restores the native preference")
require("OpenBroadcastFile(fullPath)" in main and "OpenBroadcastFile(fullPath)" in ambient and
        "SeekBroadcast" in main and "SeekBroadcast" in ambient and
        "STREAMFILE_NOBUFFER" in stream and "BASS_POS_LOOP" in stream and "BASS_POS_END" in stream,
        "All broadcast sources use shared seekable ADPCM and full-file looping")
require("gAmbientVehicleRef = sCachedVehicleRef;" in ambient and
        "gAmbientLoadingStation == station" in ambient and
        "RadioClockMs()" in main,
        "Same-station vehicle changes retain the decoder and the menu clock advances independently")
presentation = (root / "source/RadioPresentation.h").read_text()
icons = (root / "source/RadioIconHud.cpp").read_text()
require(all(address in switch for address in ("0x47DB4A","0x47DC7A","0x47DDAA","0x47DEDA",
        "0x47E00A","0x47E13A","0x47E26A","0x47E39A","0x47E4CA","0x4852FC","0x47F0CB","0x47F0CD")) and
        "matches(address, 0x51ECE0)" in switch and "matches(0x4852FC, 0x4856F0)" in switch and
        "std::memcmp(advanceActual, advanceExpected" in switch,
        "Logo drawing, row advance and mouse dispatch must check original GTA III bytes")
require("UsesStockLogo(Slot, name)" in switch and "RadioPresentation::SafeLabel" in switch and
        "RadioPresentation::IconCandidates(stationName)" in icons and "kIconName" not in icons and
        "DrawRadioStationLogo" in icons and "gIconOverride.find(key)" in icons and
        "if (!gEnabled) return false;" in icons,
        "Configured names and PNGs control branding independently of the optional gameplay icon HUD")
require("gRadioRowAdvance = RadioPresentation::StockRowAdvance;" in switch and
        "ExtraRowAdvance = 66.0f" in presentation and "gExtraHits[i].rect.Contains" in switch and
        "down = savedDown;" in switch and "oldDown = savedOldDown;" in switch and
        "PlayMenuSelection(&DMAudio, 1)" in switch,
        "Expanded logo row must move native rows, use drawn hitboxes and preserve input/native selection")
native_logo = switch[switch.index("static void DrawMenuNativeLogo"):switch.index("static void DrawMenuCustomLogo")]
png_logo = switch[switch.index("static bool TryDrawMenuLogo"):switch.index("static void DrawMenuNativeLogo")]
name_tile = switch[switch.index("static void DrawMenuNameTile"):switch.index("static void DrawMenuSelectionOutline")]
hud_logo = icons[icons.index("bool DrawRadioStationIcon("):]
require("MenuRadioUniformHighlight=1" in main and "DefaultUniformMenuHighlight = true" in presentation and
        "MenuRadioSelectionSquare=1" in main and "DefaultMenuSelectionSquare = true" in presentation and
        'lk == "menuradiouniformhighlight"' in icons and 'lk == "menuradioselectionsquare"' in icons and
        "NativeLogoHighlight(UseUniformMenuRadioHighlight()" in native_logo and
        "UseMenuRadioSelectionSquare(), selected" in native_logo and
        "sprite->Draw(" in native_logo and "if (style.outline) DrawMenuSelectionOutline(rect);" in native_logo and
        "m_pTexture" not in native_logo and "SetTexture" not in native_logo and
        "DrawMenuNativeLogo(self,rect,gMenuSelection == Slot,color)" in switch and
        switch.index("if (!TryDrawMenuLogo(name,rect,gMenuSelection == Slot))") <
        switch.index("DrawMenuNativeLogo(self,rect,gMenuSelection == Slot,color)"),
        "Default-enabled menu options preserve existing frontend sprites; PNG wins")
require("MenuLogoHighlight(UseUniformMenuRadioHighlight()" in png_logo and
        "UseMenuRadioSelectionSquare(), selected" in png_logo and
        "CRGBA(style.r,style.g,style.b,style.a)" in png_logo and
        "if (style.outline) DrawMenuSelectionOutline(rect);" in png_logo and
        "style.outline ? CRGBA(255,255,255,255)" in name_tile and
        "MenuLogoHighlight(uniform, UseMenuRadioSelectionSquare(), selected)" in name_tile and
        "const CRGBA& modulation" in icons and "modulation);" in icons and
        "CRGBA(255, 255, 255, alpha)" in hud_logo,
        "Vanilla tint and independent selection square apply to PNGs/name tiles without affecting in-car HUD colors")
default_ini = main[main.index("static bool GenerateDefaultINI("):main.index("static void LoadINI()")]
generated = "".join(ast.literal_eval(x) for x in re.findall(r'out << ("(?:[^"\\]|\\.)*");', default_ini))
require(generated == (root / "III.AmbientRadio.ini.example").read_text(encoding="utf-8"),
        "Annotated INI example must match generated defaults")
binary = root / "bin/GTA3/Release/III.AmbientRadio.asi"
if binary.exists():
    data = binary.read_bytes()
    require(data[:2] == b"MZ", "ASI must be a PE DLL")
    off = struct.unpack_from("<I", data, 0x3C)[0]
    require(data[off:off + 4] == b"PE" + bytes((0, 0)), "Missing PE signature")
    machine = struct.unpack_from("<H", data, off + 4)[0]
    require(machine == 0x14C, "ASI must be x86 (GTA III 1.0 US)")
print("PASS: static hook/stream lifetime/INI/CI checks" +
      (" and x86 PE build" if binary.exists() else " (source only)"))
