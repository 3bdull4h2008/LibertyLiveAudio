# LibertyLiveAudio (v2.0)

Modern, zero-hook, zero-FPS-impact C++17 `.asi` open-world audio engine for **Grand Theft Auto IV: The Complete Edition (1.2.0.59)** powered by `miniaudio.h`.

## Priority Order (Coordinated with `CutsceneScoreIV` via `Local\LibertyAudioCoord_v1`)
1. Cutscene / Mission Score (`CutsceneScoreIV.asi`)
2. Police / Wanted Score (`[WANTED_TIER_1..3]`)
3. Flight / Helicopter Score (`[FLIGHT]`)
4. Living World 3D Ambience (`[AMBIENCE]`)

## Features
- **GTA V 3-Stem Layered Music Engine**: Synchronized `StemLow` / `StemMid` / `StemHigh` stems (Bass/Pad + Mid Pulse + High Drums) with organic anti-fatigue breathing and staggered escape resolution — plus full single-file or folder-playlist (`Track = ...`) support.
- **GTA V Dynamic Behaviors**:
  - Native `RADIO_OFF` on vehicle entry (radio wheel stays 100% unlocked for mouse/keyboard/controller; tuning any station smoothly yields the score).
  - Evading / Flashing Stars tension drop (`EvadingVolumeMult`, `EvadingLowPassHz`, `EvadingPitchMult`).
  - Wasted/Busted slow-down fade-out (`WastedFadePitch`) with clean hospital reset.
  - Closed-cabin car window muffling (`CarCabinLowPassHz`), interior LPF muffling, phone call auto-ducking, open-air speed wind rush, and waterfront/boat adaptation.
- **3D Spatialized Liberty City Ambience**: Borough-weighted & time-of-day-weighted distant vehicle pass-bys, far sirens, realistic 2–4 round distant gunfight bursts, and warm urban wind bed.
- **Hotkeys**: `F11` Hot-reload INI | `F12` Live mute/unmute (configurable via `ReloadKey` / `ToggleKey`).

## Build (Windows x86, VS 2022 Build Tools)
1. Run `build.bat` -> produces `build\LibertyLiveAudio.asi`.
2. Copy `build\LibertyLiveAudio.asi` and `config\LibertyLiveAudio.ini` into `<GTAIV>\plugins\`.

---

## Credits & Author
- **Author**: **Abdullah Atef (عبدالله عاطف)** — **Proud Jordanian 🇯🇴**
- All rights reserved © Abdullah Atef. Built for the GTA IV PC modding community.

