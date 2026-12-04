# III.AmbientRadio

GTA III 1.0 US ASI for custom in-car radio and nearby NPC-vehicle radio audio using [BASS](https://www.un4seen.com/bass.html).

## Build (Windows / GitHub Actions)

CI builds **Win32 x86** with Visual Studio 2022. It checks out Plugin-SDK revision `624a6a49265fd7a6fc63bda1611013ceabeacb8a` (October 25, 2025), builds `plugin_iii.lib`, then builds the original project. BASS headers, import library and runtime come from `Plugin-SDK/shared/bass`. No game executable or radio tracks are included.

The Actions artifact contains `III.AmbientRadio.asi` and `bass.dll`. For local builds set `PLUGIN_SDK_DIR` and build **Release GTA3 | Win32** using Visual Studio 2022.

## Installation

Place `III.AmbientRadio.asi` and `bass.dll` in GTA III's `scripts` folder (or another ASI-loader directory). The mod generates `III.AmbientRadio.ini` if missing and keeps existing settings. Station paths are relative to the GTA III executable folder; supply your own station audio.

`[SETTINGS]` includes ambient-radio EQ/compression/reverb options, `ScriptIntegration`, and `RadioSwitchSfx` (optional keyboard/controller click; default off; scroll is always silent). `[CONTROLS]` configures keyboard/controller radio switching. Existing INIs remain compatible. **AmbientRadioDistance defaults to 20.0 game units** for new INIs and absent settings. If your existing INI says `AmbientRadioDistance=60.0`, change that line to `AmbientRadioDistance=20.0`; the mod intentionally never overwrites your configuration.

## Station files and audio settings

`[STATIONS]` accepts exact paths to WAV, MP3 and ADF files. For example:

```ini
[STATIONS]
HEAD RADIO | audio\HEAD.mp3
DOUBLE CLEF FM | audio\CLASS.wav
```

Keep the first nine entries in the stock GTA III station order shown in the generated INI for mission radio IDs; their display names and logos can be changed freely. Append any additional stations below them (e.g. `BALLS FM | audio\balls.wav`). In **Audio Settings**, select the radio station row and use left/right or the normal select action to cycle through every configured broadcast and the optional native MP3 PLAYER. The value shows the configured station name. An additional clickable logo row appears only when there are more than nine stations. It shows up to ten extra stations; larger lists use eight logos plus previous/next page tiles, and keyboard/controller cycling follows the selected station automatically. The optional native MP3 icon stays on the original row. Clicking a logo or a name tile selects and previews the corresponding station. Preview uses BASS and responds to the Music Volume slider, stops when leaving Audio Settings, and does not retune the player's custom gameplay station. Extra menu selections are not written into GTA III's native settings byte. Paths are used exactly as written (no extension fallback). New INIs have comments explaining every setting. The included `III.AmbientRadio.ini.example` is a reference for existing installations; existing files are never overwritten.

### Renaming stations and providing logos

The station name comes directly from `[STATIONS]` in both the Audio Settings label and the in-car banner. To rename Rise FM, change the fourth entry, not its position:

```ini
[STATIONS]
# ... first three entries ...
FROG FM | audio\RISE.wav
# ... remaining six stock entries, then additional stations ...
BALLS FM | audio\balls.wav
```

Create a `RadioHud` folder next to the ASI, and place your own transparent PNG artwork inside it. For the example, `RadioHud/frog.png` and `RadioHud/balls.png` work automatically; names such as `frog_fm.png`, `frogfm.png`, and `Frog FM.png` also work. To explicitly assign a differently named PNG, add:

```ini
[STATIONICONS]
FROG FM | frog
BALLS FM | balls
```

The value is the PNG filename (with or without .png); matching is case-insensitive. Explicit mappings take precedence. Original GTA III station names retain the game's own menu logos unless a corresponding PNG is supplied. Renamed and added stations with no matching PNG show a readable selectable name tile instead of an incorrect stock logo. PNGs retain their aspect ratio. Under `[SETTINGS]`, `MenuRadioUniformHighlight=1` (default) displays native and custom artwork in full color; `0` uses the original game's red modulation (RGBA 255,0,0,180 when unselected; white and fully opaque when selected) on **all** broadcast logos, including the additional row, with no selection square. `MenuRadioSelectionSquare=1` (default) draws a white outline around the selected station in full-color mode only; use `0` for full-color artwork without a square. Vanilla mode always hides the square. The native sprite's bound texture is not changed or reloaded; custom frontend TXD replacements remain intact. The optional native MP3 PLAYER keeps its original behavior, and neither setting affects the in-car HUD. Existing INIs default to enabled when the keys are absent. Additional filename aliases include `doubleclef.png`, `gamefm.png` and `chatter.png`. The log identifies resolved PNG filenames or missing PNG matches so you can check the artwork source. `RadioIconHud=0` controls the **in-car** banner only; Audio Settings still loads logos. Restart the game after editing the INI or adding artwork. If you have name-based `[VEHICLES]` or `[STARTOFFSET]` mappings, update those keys to the new name as well.

### Looping and WAV compatibility

IMA/DVI ADPCM (WAV format 0x11) mono and stereo stations are decoded incrementally into a seekable PCM view shared by the player, NPC and menu preview. No transcoding, new DLL, full-station memory expansion, or new INI setting is required. The loop covers the complete audio data; a valid final-block `fact` sample count trims encoder padding, while impossible or prematurely short counts are ignored and logged. Other BASS-supported file formats retain their original path and playback method.

The global broadcast clock continues while the game is paused. Decoder handoffs and resumes calculate the live position at playback time, and switching between nearby cars playing the same station retains the existing decoder. A configured `[STARTOFFSET]` is still a first-play cue for a new game, not a loop endpoint. Check the log for the selected decoder, requested position, full duration and seek failures if a station still restarts early.

## What this branch changes

- Keeps BASS backing buffers alive for the lifetime of both player and ambient streams; obsolete file-loading workers cannot replace a newer station's audio.
- Stops the player radio and clears the station banner at the start of the exit animation, not the door-closing callback. Cancels decoder work before pause/resume or station playback. Radio controls leave on-foot weapon switching and menu scroll alone.
- Leaves GTA III's native streamed audio channel available for mission-passed music, mission dialogue and bridge broadcasts.
- Handles bridge announcements using the native GTA III dispatch; uses optional `audio/COMOPEN.MP3` and `audio/SUBOPEN.MP3` overrides or stock `audio/COMOPEN.WAV` and `audio/SUBOPEN.WAV`. If neither file exists, the game gets the original announcement call.
- Uses the verified GTA III native radio identifiers: police stream 10, OFF 11 (city ambience). Redirects the three stock game-mode tuning call sites and prevents the native F9 MP3 shortcut from starting a second radio underneath BASS. Genuine police-radio vehicles keep stock dispatch unless a usable optional `audio/police.mp3` replaces it. Native tuning and mission audio servicing remain separate.
- The off-state HUD reads **RADIO OFF**. Both mouse-wheel directions retune silently, even with a legacy `RadioSwitchSfx=1`. The input hook captures wheel directions before native mouse-to-pad mapping. Optional keyboard/controller SFX use a single GTA III click (sample 343); looping static/crackle has been removed. `RadioSwitchSfx=0` remains the default.
- Improves NPC-vehicle audio with gentler EQ/compression, stereo positioning, smoothed distance volume and single-shot resume from pause.
- Caches MP3 player track durations, avoids needless idle scanning locks, and queues worker diagnostics for safe game-thread logging.
- Inherits the actual NPC car's ambient station, even if the nearest audible vehicle has changed, and seeks to the shared station timeline. This takes priority over `RadioAutoTune`; that option still applies otherwise. Remembers the player's final selection (including OFF) on exit. Vehicle IDs are generation-safe and checked against the model; an MP3 folder-only station does not become an exterior radio source.
- Scans for nearby vehicles at 10 Hz, measures the current source's distance every frame, uses switching hysteresis, and changes BASS attributes only when needed. Obsolete exterior decodes are cancelled before playback, and ADF reads/decryption use bounded chunks. MP3 playlists advance at EOF instead of looping a single track indefinitely.

## In-game regression checklist

The Actions build can verify compilation, not actual GTA III audio. Test with one copy of the ASI loaded:

1. Walk on foot, scroll the mouse wheel and press the radio key: no radio starts, no HUD station text appears, and weapon switching remains functional.
2. Enter a normal car, switch stations quickly (including ADF and MP3 files), and exit immediately while a station is still loading: no music during the exit/door-closing animation, stale station audio, or static artifacts. Try being dragged out of a vehicle, and both wheel directions with `RadioSwitchSfx=0` and `1`; verify no unexpected car sounds or other mapped inputs.
3. With `RadioAutoTune` both on and off, approach a car playing a known station, pass a second car playing a different station, then enter the first car. The inherited station should match the first car, continuing the shared broadcast. Switch to another station or RADIO OFF, exit and re-enter; confirm persistence with auto-tune off.
4. While a custom station is ON in a civilian car, confirm no stock police dispatch or second station is audible; cycle all stations including MP3 and RADIO OFF. Try F9. Enter a real police car and verify legitimate dispatch, with and without a usable `audio/police.mp3`.
5. Trigger a mission-passed tune and story bridge unlock while in a normal car. Check both `COMOPEN.WAV` and `SUBOPEN.WAV` and optional MP3 overrides.
6. Test police/emergency and `[NORADIO]` vehicles, cutscenes, new game and save loading. Open Audio Settings on foot and in a car, select an explicitly configured MP3 station, adjust Music Volume, switch between WAV/ADF/MP3 slots rapidly, leave the sound page, and resume gameplay. No duplicate native radio or preview after leaving the menu.
7. Add a tenth station, then several more, and cycle the Audio Settings radio row both ways (with and without the native MP3 folder). Rename Rise FM to Frog FM and provide frog.png and balls.png; verify the configured labels, replacement logo, additional row, mouse clicks on both rows, keyboard/controller wrapping, pagination with more than ten extras, and Restore Defaults/Back. Repeat with RadioIconHud=0, missing PNGs, and no custom stations to verify text fallback and the unchanged one-row layout. Test all four combinations of MenuRadioUniformHighlight and MenuRadioSelectionSquare on native, overridden, and extra PNG logos. Verify red-until-selected and no square in vanilla mode; neutral RGB with an optional selected-only square in full-color mode. Verify the text fallback has no selected white border when disabled and in-car HUD colors remain unchanged.
8. Stand near several NPC-driven vehicles, approach, pass, turn around and enter one. Check the 20-unit range, distance rolloff, panning, and station handoff. Assign two nearby vehicles the same IMA ADPCM station and switch nearest source; the music must not restart.
9. Test a known short mono/stereo IMA ADPCM WAV to hear multiple complete loops; try a long station across retunes, pause and re-entry. Confirm no early loop, and compare the logged duration with the source file.
10. Review `III.AmbientRadio.log` for missing BASS files, failed decoder streams, native-hook signature mismatches or unexpected reloads.

The mod only supports GTA III 1.0 US native addresses. BASS is required: if you manually install just the ASI, copy an appropriately licensed `bass.dll` alongside it.

## Limits

Built for **GTA III 1.0 US**. GitHub Actions checks compilation, source invariants, and headless C++ vehicle assignment, expanded menu, ADF-loader and IMA ADPCM streaming regression tests; gameplay sound, mission events, and interactions with other audio mods require in-game testing. Please check `new chat/HANDOFF.md` for technical details and test cases.

BASS is a third-party library from Un4seen; review its [license](https://www.un4seen.com/bass.html) for your distribution/use.
