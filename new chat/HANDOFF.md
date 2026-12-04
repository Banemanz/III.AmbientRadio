# NEW CHAT HANDOFF — III.AmbientRadio

Repository: https://github.com/Banemanz/III.AmbientRadio
Single draft PR: https://github.com/Banemanz/III.AmbientRadio/pull/1
Branch: `fix/audio-lifecycle-and-windows-ci`
Base: `main` at `74446c86c839f3dd0640e8ec8675fcb2e11fda8f`

## User requirements

- GTA III **1.0 US**, Plugin-SDK **October 25, 2025** pinned commit `624a6a49265fd7a6fc63bda1611013ceabeacb8a`.
- Windows GitHub Actions build and downloadable Win32 ASI + `bass.dll`.
- Fix radio station-switch artifact, car-exit latency, radio reading on foot, bridge announcements, mission passed tune, and NPC-vehicle radio acoustics. Improve performance and inspect other latent bugs.
- **Every source change stays on PR #1**; do not merge without request.

## Confirmed source defects and fixes in this PR

1. `Main.cpp`: `BASS_StreamCreateFile(TRUE, gLoadedBuffer.data(), ...)` borrowed memory from the staging vector. Replacing staging from the detached I/O thread could invalidate active playback. Fixed with separate `gActiveStreamBuffer` retained until `BASS_StreamFree` and generation-tracked background requests.
2. Startup loaded station 0 while the player was on foot. Removed eager `StartLoadingStation(0)`. HUD gated on player in a vehicle.
3. Car exit previously ran after queued-stream playback, announcements and station changes. Now performs exit teardown before any audio processing.
4. `ForceNativeRadioOff` called `cSampleManager::StopStreamedFile(0)` every frame and set `m_bDoTrackService=false`. The game's native streamed channel 0 also plays mission-passed and bridge audio. Removed unconditional stop and track-service suppression.
5. `Switch.cpp`: VC opcode `057D` does **not** exist in GTA III; GTA III has 0x394 mission passed, 0x3D1 parameterless PLAY_MISSION_AUDIO, 0x41E set radio, and bridge broadcasts call `cDMAudio::PlayRadioAnnouncement` at `0x57CC60` (13=COMOPEN, 14=SUBOPEN). Hook correct native function and use optional MP3s or stock WAVs if present, otherwise fall back to `cMusicManager::PlayAnnouncement`.
6. Wheel/key listeners swallowed input when on foot; gate them on actual seated player.
7. Wrong GTA:VC SDT SFX sample IDs caused static/tuning artifacts; now `RadioSwitchSfx=0` defaults off. Old INIs unchanged.
8. `AmbientCar.cpp` had borrowed-memory race and per-frame BASS_ChannelPlay. Separate ready/active buffers, cancel stale worker via generation; only resume from pause, use gentler EQ/compression, smooth volume, pan to nearby vehicles.
9. Audio files now resolve relative to `gta3.exe`, not the parent of the ASI (which can live anywhere under ModLoader).
10. Create default INI with `CreateFileA(CREATE_NEW)` not `ofstream(trunc)` to avoid overwriting an existing unreadable INI.

## Source reference verification

Verified against user-supplied original GTAIII IDB (gta3.exe 1.0 US):
- `0x57CC60` cDMAudio::PlayRadioAnnouncement(unsigned char), prologue `83 EC 08 8B 44 24 0C`
- `0x439485` script ProcessOneCommand CALL `E8 76 00 00 00`
- `0x57CE60` cDMAudio::SetRadioInCar
- `0x57E6D0` cMusicManager::DisplayRadioStationName
- `0x5680E0` cSampleManager::StopStreamedFile(0), previously called every frame.
Cross-checked with re3 MusicManager and ScriptCommands enum. 0x057D is outside GTA III supported script enum (max ~0x482).

## CI

`.github/workflows/build.yml`: Windows 2022, checkout pinned Plugin-SDK, call its `tools/generate/Visual Studio.bat`, MSBuild `plugin_iii` release, MSBuild original `IIIAmbientRadioEXP.vcxproj` Release GTA3/Win32, source regression checks, archive ASI + SDK-provided BASS runtime, upload artifact.
Local native game executable unavailable. CI compilation and regression checks MUST be consulted before calling changes build-verified.
BASS external library licenses apply.

## Next tasks

- Inspect CI run and fix any MSVC errors, repeating within this **same PR**.
- Test gameplay manually with station-change spam, ADF memory streams, large MP3 player folders, immediate car exit/re-enter, police car, mission-passed tune and bridge unlock missions. User will test actual GTA III.
- Check native radio suppression coexistence with original mission announcements (the native fallback may still require game-specific behaviour with music mode). Verify no simultaneous native radio + BASS.
- Consider improving station seeking and per-station audio caching without introducing unbounded RAM.
- Monitor `III.AmbientRadio.log` for BASS failures and async transitions.

## Late-pass improvements and caveats (2026-11-26)

- Player station `CancelPendingStationLoad` and `StartLoadingStation` now increment request generations **under the same mutex** used by workers to publish buffers. Previous implementation could pass the generation check just before cancellation and publish stale audio. Large ADF decrypt loops check for cancellation every 1 MiB.
- The original GTA III PC streamed-name table in re3 lists `AUDIO\\COMOPEN.WAV` and `AUDIO\\SUBOPEN.WAV`; bridge lookup now supports stock WAV plus MP3 overrides.
- Background workers now call `QueueRadioWorkerLog`, with the queue drained from the main gameProcessEvent; avoids concurrent unsynchronized writes to shared `std::ofstream`.
- Idle ambient loop avoids calling StopAmbientStream on every frame; retry logic checks nonzero deadline and signed timer difference so early uptime does not freeze retries.
- MP3 durations are read once and cached with std::call_once; NPC vehicle saved-station map uses `CPools::GetVehicleRef` handles and prunes dead slots.
- CI builds already succeeded for earlier commits, but **check the latest PR-head Actions run before claiming final revision is build-verified**. A green CI build is still not gameplay verification.
- Review: the native announcement fallback without a matching file may be suppressed when the native radio is off, and in-law-enforcement-car playback has not been runtime tested. Do not call bridge implementation fully proven until actual game testing.


## Follow-up: police bleed, ambient inheritance and configuration (2026-11-27)

The tester clarified that police radio is audible **while any custom station is ON**, not only when radio is off. Root cause verified in the GTA III 1.0 US IDB and re3: native radio IDs 0–8 are regular stations, 9 is MP3, **10 is POLICE.WAV and 11 is OFF / CITY.WAV**. The previous native-off code set 10, thus explicitly selecting dispatch beneath BASS. Native tuning is intentionally distinct from custom station indices (custom index 10 can still be a valid station).

- `RadioPolicy.h` centralizes native IDs, script mapping and entry selection. Native police tuning is only legitimate in actual police-radio vehicles (engine's UsesPoliceRadio predicate), unless explicitly [NORADIO] or overridden by a successfully playing optional police.mp3. Bad/missing custom police audio falls back to the native dispatch.
- Verified `GetCarTuning` at 0x57E530, `GetNextCarTuning` at 0x57E5A0. Hook only game-mode CALLs 0x57D7D8 (E8 53 0D 00 00), 0x57D899 (E8 02 0D 00 00), 0x57DC3A (E8 F1 08 00 00); signatures must all match. F9 branch at 0x57D7EC (74 68 -> EB 68) disables stock MP3 shortcut, not custom MP3 selection. No blanket stop of native streamed channel 0 or overwrite of its active track. In game mode ask native service to retune an already-running 0–10 stream, excluding announcements. Keep stock mission/front-end streaming.
- Native 041E script values are mapped, not interpreted as custom indices. 10 never becomes an arbitrary custom station, 11 is OFF, 9 resolves to the optional custom MP3 station.
- New INI and runtime default AmbientRadioDistance=20.0; preserve existing INIs, so manually change old 60.0 to 20.0. HUD uses RADIO OFF. Stock raw SFX sample numbers verified from the IDB/re3: 188 crackle, 343 click; avoid 344–355 (not radio static). Remains disabled by default.
- Vehicle assignment is keyed by generation-safe pool ref plus model. Ambient and player share the assignment, not a global nearest-station variable. Actual NPC assignment wins over auto-tune on entry; both use shared station clock. Player-selected station (including pending selection or explicit OFF) is remembered on exit. NPC radio skips real police, [NORADIO], and folder-only MP3 stations.
- Ambient acquisition scans at 100 ms intervals with 10% hysteresis, while live range/source validity is checked every frame. Async ready buffers are tagged/cancelled with generation + mutex, using shared chunked `RadioFileLoader.h`; retry is per-source, no raw dangling vehicle pointer. Proper source pan/volume before starting. MP3 playlist stream is non-looping so EOF advances. Manual switch cancels a stale forced SCM timecode.
- Local commands: `python tests/verify_source.py`; `g++ -std=c++17 -Wall -Wextra -Werror -O2 tests/test_radio.cpp -o /tmp/radio-test && /tmp/radio-test`. Tests model native IDs/police isolation, real production vehicle assignment, multi-car handoff, OFF/pending exit, recycled refs, MP3-only and ADF decryption/cancellation. CI also runs the portable C++ test under MSVC x86 before building the ASI.
- In-game acceptance: civilian car with every custom station ON, then OFF and F9; no police bleed. Verify genuine police vehicles (stock / optional override), NPC car station identity with auto-tune both ways, 20-unit ambient range, bridge/mission music, pause, re-entry, MP3 EOF. Linux tests are headless, not gameplay. Check the latest PR-head Windows CI and artifact before distributing.


## Follow-up: exit animation and mouse-wheel sounds (2026-11-27)

Tester reported radio continuing until the car door closes, and a car-like sound on wheel-up in an older build. Verified against the original 1.0 US IDB and pinned Plugin-SDK:

- At 0x57E4B0 native `cMusicManager::PlayerInCar` checks CPed state at +0x224, rejecting 51 (drag from car), 54 (exit car) and 56 (arrested). `CPed::SetExitCar` sets EXIT_CAR early, while `PedSetOutCarCB` clears the physical flag later. The mod previously used only m_bInVehicle. The new shared `RadioOccupancy.h` rejects these states plus death and incomplete entry/train transitions; compile-time assertions compare IDs against the exact SDK enum. Player BASS music/SFX teardown and decoder cancellation occurs before exit bookkeeping and pause/resume; the HUD/input/ambient gates use the same state. Ambient cannot misidentify the departing player's car as an NPC source.
- Original `CPad::UpdatePads` calls `CControllerConfigManager::AffectPadFromMouse` at 0x492755 (E8 46 AA 0F 00 -> 0x58D1A0), after UpdateMouse and before pad-state reconciliation. Previously the late gameProcessEvent cleared the raw wheel after its native action had already been generated. Verified signature and patch only this CALL, call the original mapping for every remaining action, and leave wheel alone on foot/in menus. If another mod owns the signature, log and retain the old late capture fallback. SDK `CPad::NewMouseControllerState.wheelUp/wheelDown` replaces raw bytes.
- Both scroll directions are always silent, irrespective of an old RadioSwitchSfx=1. Removed looping raw SDT static (including sample 188); optional keyboard/pad click retains verified GTA III sample 343. Clear stock retune counters even when native station has already switched to ambience. Cannot confirm recorded older sound's specific source without in-game audio; previous VC sample index bug is consistent with car-like noise.
- Regressions cover exit while the physical flag is still set, death/drag/entry states, both wheel directions, one-shot consumption, preserving unowned scroll, legacy SFX, source ordering, and hook signatures. In game, check that music stops as Claude starts to open the door, scroll both directions in a normal car, test the alternate INI value, pause/load, native police cars and on-foot weapon switching.


## Follow-up: configured radio preview in audio settings (2026-11-30, PR #2)

PR #1 was merged. The tester clarified that MP3 files are explicitly configured and work in ordinary play; only pause-menu audio settings preview is silent. Do not implement file-extension fallbacks. Native GTA III 1.0 US menu code invokes cDMAudio::PlayFrontEndTrack(track,1) directly, while Main.cpp deliberately pauses player BASS radio and AmbientCar pauses NPC audio. Native preview reads the original game's stream table rather than [STATIONS].

Verified original IDB frontend calls: PlayFrontEndTrack (0x57CC80) at 0x4869FF (icon selection), 0x4875F4 (restore sound defaults), 0x4877B0 (enter sound page), 0x487C08 (select), 0x4881A6 (left/right); StopFrontEndTrack (0x57CCB0) at 0x48711A, 0x487CD2, 0x4888DF; CMenuManager::Process (0x485100) at 0x48C8A4 (CGame::Process) and 0x48E721 (FrontendIdle). Verify all CALL bytes before installing; if a conflicting mod owns any, retain original preview rather than partially patching.
- Map stock radio IDs 0..8 to the corresponding configured station indices, not extension or station name. Preserve native MP3 PLAYER ID 9 and unrelated frontend tracks. Additional custom slots remain accessible in gameplay but aren't added to the native frontend UI.
- On a configured preview request, stop the native preview and create an independent BASS stream asynchronously; ADF uses existing cancellable chunked loader, WAV/MP3 use direct file path. Generation + mutex prevent stale result playback. Ownership of buffer and stream stays together; destructor frees stream first. No new codec or extension fallback.
- Pump after native menu processing, including FrontendIdle (no player) and paused world. Pause gameplay/ambient streams before playing; slider adjusts preview volume. Stop on native stop, leaving sound page, load/restart or init. Do not change active/pending car station or forced seek. Use shared timeline without modifying first-play anchors.
- Annotate generated INI values without changing defaults or overwriting user INIs.
- Verify on foot, in car and main menu: select explicit MP3/WAV/ADF files, move slider, quickly change stations, restore defaults, back out of sound page, resume and reload; no overlapping native preview or leaked audio. Only real game tests establish actual menu/audio behavior.


## Follow-up: complete station list and ADPCM continuity (2026-12-04, PR #2)

Current branch: `feature/mp3-station-files`, PR https://github.com/Banemanz/III.AmbientRadio/pull/2. Do not merge without request.
Tester reports looping back to the beginning partway through WAV IMA ADPCM broadcasts and missing extra stations (e.g. Balls FM) in the Audio Settings list.

- The 1.0 US IDB confirms native char preference `0x95CDA4`, hard-coded 9/10-slot wrap at 0x487BB1 and 0x48811F, direct icon selection at 0x4869FF, restore defaults 0x4875F4, entry 0x4877B0, select/next 0x487C08 and left/right 0x4881A6. The latter observes native wrapped preference relative to the last safe proxy to derive direction; independent int selection includes all configured stations, with the optional native folder MP3 slot last. Never pass arbitrary custom IDs to the native engine. Settings save retains legal native indices. Custom menu selection is session-local and preview-only.
- The Draw radio label switch at 0x47B828 resolves FEA_FM0..9 through the shared CText::Get CALL at 0x47BD47 (E8 54 08 0B 00 -> 0x52C5A0). Hook only that call, matching radio keys. Native Draw call 0x47AB12 (E8 E9 02 00 00 -> 0x47AE00) scopes the draw-only 127 sentinel after name lookup; the original icon highlight compares only 0..9 later. The selected custom station name is shown through the actual stock font/layout and no stock logo is falsely highlighted; restore native preference before returning. All 12 frontend CALL signatures checked before patching anything.
- `ImaWave.h` parses RIFF/WAVE format 0x11 and exposes a small PCM header and decoded block cache, using per-channel IMA predictor/index and interleaved 4-byte groups. Length is based on actual validated data blocks, valid final-block fact trims encoder padding; obviously invalid fact counts cannot cause premature wrap. `RadioStream.h` integrates through BASS unbuffered file callbacks with explicit ownership, full-file loop points and checked seeks. No disk conversion, whole-file decoding or additional dependency; exact files remain authoritative. Unsupported layouts retain the original BASS path.
- Ambient/preview seek at actual handoff, not at worker completion; monotonic clock includes time since last game tick (important for paused frontend); resumed broadcast sources rejoin live clock. Same-station ambient source transfer retains a valid existing or pending decoder. Errors do not silently play sample 0; player/ambient unexpected stops retry with bounded backoff. Existing offset/SCM exceptions and native MP3 playlist kept.
- Tests: Linux C++17 menu policy (including arbitrary indices >127, both directions and optional MP3), IMA mono/stereo fixtures, fact padding/bad counts, partial tail block, all byte seeks and EOF wrap. FFmpeg-generated 8.5 s 22.05 kHz mono/stereo IMA WAV decoded to exactly 187425 frames, matching source length; compared against FFmpeg PCM with RMS error ~10.5/32768 (rounding differences). Native IDB calls verified, SDK header pinned. Check latest Windows CI; actual GTA III runtime and the reporter's exact sound files are still required to confirm the symptom is gone.

- Also tested production BASS callbacks against the official Linux BASS 2.4 library using the pinned SDK header: exact lengths 374850 / 749700 bytes for 8.5 s mono/stereo; actual BASS read crossing EOF matched the decoded tail/head byte-for-byte and position returned 1024. Added `tests/test_bass_loop.cpp` to test the same path against the pinned Windows BASS DLL in CI.

## Follow-up: configurable station branding and second logo row (2026-12-04, PR #2)

User wants a stock rename such as Rise FM -> Frog FM to appear everywhere and appended stations such as Balls FM to have visible logos in Audio Settings. Keep station indices and stream IDs separate: renaming slot 3 changes the display text/artwork, not mission radio ID 3 or the audio file unless the path is also edited.

- `RadioPresentation.h` centralizes case-insensitive actual-name logo resolution, safe GXT labels, and the pure second-row layout/page policy. The prior FEA_FM0..9 label hook already read configured names; initialise the independent menu selection from a legal preference if needed, set a temporary draw-only proxy, then restore the native byte. The optional native MP3 PLAYER remains on its native row and outside the appended broadcast indexing.
- Shared `RadioIconHud.cpp` looks up explicit [STATIONICONS] entries first, then exact-name PNGs, underscore/compact slugs, FM stem, and canonical GTA III aliases (head/class/kjah/rise/lips/game/msx/flash/chat). No slot-based VC defaults; a renamed station does not inherit the obsolete logo. PNGs live beside the ASI in RadioHud, preserve aspect ratio, and are cached along with misses. RadioIconHud controls gameplay banner only. Menu prefers supplied PNGs, falls back to native stock sprite only for original names or a text tile for renamed/extra stations. Reconfiguring name-based vehicle/offset mappings may be required after rename; restart to reload INI and PNGs.
- IDB original Draw(float,float,float,float,const CRGBA&) target 0x51ECE0: nine CALL sites at 0x47DB4A, 0x47DC7A, 0x47DDAA, 0x47DEDA, 0x47E00A, 0x47E13A, 0x47E26A, 0x47E39A, 0x47E4CA; leave optional native MP3 at 0x47E60A alone. The first gives the real scaled rectangle (virtual x=30, w=h=60); after the ninth draw, append a second row 66 virtual units lower. This leaves stock row untouched and fits 10 columns inside 640 virtual units. With >10 extras, display 8 + PREV/NEXT (select first station of target page; keyboard cycling follows selected station). Selection outline preserves original PNG colors. GXT font details restored after fallback labels.
- Native radio-only row advance at 0x47F0CB is D8 05 FC 34 5F 00 (FADD [0x5F34FC], 70.0). Patch just the operand at 0x47F0CD to a plugin-owned float, 70 normally, 136 while drawing the extended sound page. This pushes subsequent rows and their native hover logic down together without modifying the shared original constant. All nine icon CALLs, button CALL and FADD signature checked as one group; if conflicting, retain prior name/preview/cycle functionality.
- ProcessButtonPresses CALL at 0x4852FC -> 0x4856F0. Native icon click is new LMB down / old LMB up at 0x48685A..0x486895. Cache exact drawn extra cells, intercept only extra tile clicks, suppress native left-button state temporarily through the captured press/release, then restore both mouse states. On extra select focus MENUACTION_RADIO and request BASS preview through common PlayMenuSelection. Safe native proxy only; do not save arbitrary IDs or retune gameplay. Clear hit cache on page exit.
- Test locally: test_radio now checks renamed/case-insensitive branding, aliases, GXT sanitization, 0/1/multiple extra pages, wrap and every extra index through 160, click bounds and 0.5x/1x/2x layouts. Existing IMA tests and verify_source passed. Need real GTA III 1.0 US visual/input testing: rename slot 3, add Balls FM, supply custom frog.png and balls.png, verify labels/selection, stock and second-row mouse clicks, Restore Defaults, Back, volume, multiple aspect ratios, native MP3 on/off, >10 extras, RadioIconHud=0 and missing PNG fallback. Game executable/artwork not bundled.

## Follow-up: consistent native menu logo highlights (2026-12-04, PR #2)

Tester screenshots show Game Radio, Chatterbox and Double Clef still recoloring and missing the selection square while Lips 106 has the new white outline. Previous PNG branch already uses white RGB modulation and a selected-only 4-rectangle square, but the native fallback branch passed through the original game tint (white selected, red/alpha 180 unselected) with no square.

- One default-enabled `[SETTINGS] MenuRadioUniformHighlight=1` applies the same untinted RGB, alpha (255 selected/180 unselected) and selected-only outline to the existing frontend broadcast sprite. With `0`, the exact original color is forwarded and the square omitted for native fallbacks; PNGs and extra-station presentation stay as before. No new hooks/addresses or changes to preview, input, audio, native MP3 or texture ownership. The renderer never rebinds/reloads the native sprite, preserving replacements in a custom frontend TXD. A resolved loose PNG still wins.
- Added compact FM-stem / alternate aliases (doubleclef, gamefm, chatter) after existing matches to avoid changing prior working PNG selection. Explicit mapping values may optionally include .png. One-time log per configured name identifies matched filename or missing match; this distinguishes loose PNG resolution from the existing native texture path. Existing INIs remain unchanged and missing key defaults to on.
- Regressions check selected/unselected colors and outlines with both settings for slots 1, 5, 8; default parsing, new names, prior alias priority, PNG mapping extension, and source guard confirming the bound sprite is not replaced. In-game verify the three reported icons cycle with a white outline and no dynamic RGB tint, then toggle to 0; if the artwork's color is baked into its texture, it is intentionally preserved.

## Follow-up: vanilla tint mode for all PNGs and optional selection square (2026-12-04, PR #2)

User clarified that mode 0 must reproduce GTA III's red unselected/normal selected look for **all** artwork (including custom PNGs/extra row), with no square. Additionally allow full-color mode without the square.

- `[SETTINGS] MenuRadioUniformHighlight=1` keeps full RGB (alpha 180 unselected/255 selected); `0` modulates all menu PNGs by native RGBA 255,0,0,180 unselected and 255,255,255,255 selected. Native fallbacks retain exact native RGBA in mode 0. New `MenuRadioSelectionSquare=1` defaults to enabled, but is effective only in full-color mode; setting 0 hides the square without tinting logos. This supersedes the previous native-only mode 0. Both keys default to 1 when absent. Name tiles follow the same selection policy and omit the white border when disabled. Optional native MP3 icon's behavior remains unchanged.
- `DrawRadioStationLogo` now accepts full CRGBA modulation; HUD always supplies white RGB + existing fade alpha, preserving in-car behavior. All art sources, fallback, PNG priorities, sizes, layout, native hooks, input and preview code are unchanged.
- Headless tests exhaustively verify all four option combinations and every selected/unselected index across nine stock and eleven extra stations; native pass-through, PNG modulation, name tile outline and unchanged HUD are source-guarded. Test in-game against the user's vanilla screenshot: all unselected logos red, selected normal, no square even with square=1 in mode 0; full-color with square toggled independently.
