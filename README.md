# LibertyLiveAudio

ASI plugin for Grand Theft Auto IV: The Complete Edition (1.2.0.59) that adds wanted music, helicopter flight music, and 3D city ambience using `miniaudio`.

Works alongside FusionFix and doesn't require ScriptHookDotNet, IV-SDK .NET, or `bass.dll`.

## What it does
- **Wanted music (`[WANTED_TIER_1..3]`)**: Plays custom tracks, folder playlists, or 3-layer stems (`StemLow`, `StemMid`, `StemHigh`) depending on wanted level. Lowers volume/pitch and applies a low-pass filter while stars are flashing (evading), and fades out on escape or Wasted/Busted.
- **Flight music (`[FLIGHT]`)**: Plays when flying a helicopter/plane above `MinAltitudeZ`. Yields to wanted music and cutscenes.
- **3D city ambience (`[AMBIENCE]`)**: Spawns distant vehicle pass-bys, sirens, and gunfire around the player weighted by borough (`[DISTRICTS]`) and time of day, plus a looping city/wind bed. Automatically muffles inside buildings and closed cars, ducks during phone calls, and scales wind with open-air speed.
- **Car radio handling**: Turns the car radio off (`RADIO_OFF`) when wanted/flight music starts without touching `PREF_MUSIC_VOLUME`, so the radio wheel stays usable. Tuning a station fades the plugin music out; turning the radio off or leaving the car brings it back.
- **CutsceneScoreIV sync**: Shares state via `Local\LibertyAudioCoord_v1` so cutscene/mission cues take priority.

## Priority order
1. Cutscenes / `CutsceneScoreIV`
2. Wanted music
3. Flight music
4. World ambience

## Install
1. Copy `LibertyLiveAudio.asi` and `LibertyLiveAudio.ini` into `GTAIV\plugins\`.
2. Put your `.wav`/`.mp3`/`.flac`/`.ogg` files in the paths referenced by `LibertyLiveAudio.ini` (or edit the paths in the INI).

## Hotkeys
- `F11` - reload `LibertyLiveAudio.ini`
- `F12` - mute/unmute plugin

Both can be changed in `[SETTINGS]` via `ReloadKey` and `ToggleKey` (Windows virtual-key codes).

## Building
Requires Visual Studio 2022 Build Tools (x86). Run `build.bat` to output `build\LibertyLiveAudio.asi`.

## Credits
Created by Abdullah Atef (Proud Jordanian).
Uses [miniaudio](https://github.com/mackron/miniaudio) by David Reid.
