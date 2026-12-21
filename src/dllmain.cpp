#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
#include "LibertyAudioCoord.h"

namespace fs = std::filesystem;

namespace
{
    enum class MusicMode
    {
        None = 0,
        WantedTier1 = 1, // 1-2 stars
        WantedTier2 = 2, // 3-4 stars
        WantedTier3 = 3, // 5-6 stars
        Combat = 4,      // Sustained zero-star mission/world gunfight (all GTA IV missions)
        Flight = 5       // Helicopter / Plane above MinAltitudeZ
    };

    enum class Borough
    {
        Algonquin = 0,
        BrokerAndDukes = 1,
        Bohan = 2,
        Alderney = 3,
        ChargeIsland = 4,
        ColonyIsland = 5,
        HappinessIsland = 6
    };

    const char* ModeName(MusicMode m)
    {
        switch (m)
        {
        case MusicMode::WantedTier1: return "WANTED_TIER_1";
        case MusicMode::WantedTier2: return "WANTED_TIER_2";
        case MusicMode::WantedTier3: return "WANTED_TIER_3";
        case MusicMode::Combat:      return "COMBAT";
        case MusicMode::Flight:      return "FLIGHT";
        default:                     return "NONE";
        }
    }

    const char* BoroughName(Borough b)
    {
        switch (b)
        {
        case Borough::Algonquin:       return "Algonquin";
        case Borough::BrokerAndDukes:  return "BrokerAndDukes";
        case Borough::Bohan:           return "Bohan";
        case Borough::Alderney:        return "Alderney";
        case Borough::ChargeIsland:    return "ChargeIsland";
        case Borough::ColonyIsland:    return "ColonyIsland";
        case Borough::HappinessIsland: return "HappinessIsland";
        default:                       return "Unknown";
        }
    }

    struct StemPoolEntry
    {
        std::string tag; // "car", "foot", "night", "siege", or ""
        std::string dir;
    };

    struct LayerConfig
    {
        bool enabled = true;
        std::string trackPath;   // Single file OR folder path (relative to plugins\ or absolute)
        std::string stemLowPath; // Optional GTA V multi-stem layer 1 (Bass / Dark Pad)
        std::string stemMidPath; // Optional GTA V multi-stem layer 2 (Mid Pulse / Rhythm)
        std::string stemHighPath;// Optional GTA V multi-stem layer 3 (High Drums / Siege)
        std::vector<StemPoolEntry> stemPool; // Context-aware 3-stem pool (never repeats back-to-back)
        float stemLowGain = 1.0f;
        float stemMidGain = 1.0f;
        float stemHighGain = 1.0f;
        float volume = 0.25f;
        int fadeInMs = 2500;
        int fadeOutMs = 3500;
        int loopStartMs = 0;
        int loopEndMs = 0;       // 0 = auto-computed by AutoLoopSeam
        int loopCrossfadeMs = 3500;
        bool autoLoopSeam = true;
        float lowPassHz = 0.0f;  // 0 = off
        float pitch = 1.0f;      // 0.75..1.15 (slower = heavier emotion, faster = adrenaline build)
        bool muteGameMusic = false;
        bool respectCarRadio = false; // If true & MuteGameMusic=0 & in-car radio ON -> duck/yield
        float carRadioDuckMult = 0.0f; // 0.0 = yield completely to car radio, 0.25 = subtle bed
    };

    struct CombatConfig : LayerConfig
    {
        int minBursts = 3;        // distinct shot bursts within windowMs to confirm real gunfight
        int windowMs = 10000;
        int clearDelayMs = 14000; // quiet ms after last shot before resolving
    };

    struct FlightConfig : LayerConfig
    {
        std::string nightTrackPath;
        float minAltitudeZ = 18.0f;
        float exitAltitudeZ = 10.0f;
        int enterDelayMs = 1500;
    };

    struct BoroughWeights
    {
        float traffic = 1.0f;
        float sirens = 1.0f;
        float guns = 1.0f;
    };

    struct AmbienceConfig
    {
        bool enabled = true;
        bool enable3D = true;
        float masterVolume = 0.42f;
        float cityBedVolume = 0.16f;
        float highAltitudeWindBoost = 1.85f;
        float rainBedBoost = 1.45f;
        float duckDuringMusic = 0.40f;      // Keep subtle world life under Wanted/Flight
        float interiorVolumeMult = 0.30f;   // Quieter indoors
        float interiorLowPassHz = 650.0f;   // Warm muffled city echo indoors
        float carCabinVolumeMult = 0.62f;   // GTA V closed-cabin window muffling
        float carCabinLowPassHz = 2200.0f;  // Warm rolled-up window LPF
        float speedWindBoost = 1.75f;       // Open-air wind rush on bikes/boats/heli
        float phoneDuckMult = 0.40f;        // GTA V phone call auto-ducking
        std::string cityBedPath = "LibertyLiveAudio\\sfx_v2\\city_bed";
        std::string sirensPath = "LibertyLiveAudio\\sfx_v2\\distant_sirens";
        std::string gunsPath = "LibertyLiveAudio\\sfx_v2\\distant_guns";
        std::string trafficPath = "LibertyLiveAudio\\sfx_v2\\distant_traffic";
        float sirensVolume = 0.24f;
        float gunsVolume = 0.22f;
        float trafficVolume = 0.32f;
        int minIntervalMs = 18000;
        int maxIntervalMs = 42000;
        float minDistance = 110.0f;
        float maxDistance = 250.0f;
        BoroughWeights borough[7];
    };

    struct Settings
    {
        bool enabled = true;
        float masterVolume = 0.65f;
        bool scaleByGameMusicVolume = true;
        bool pauseOnFocusLoss = true;
        bool logEvents = true;
        int reloadKey = VK_F11;
        int toggleKey = VK_F12;
        int pollMs = 30;
        int wantedExitDelayMs = 1800; // Brief grace before fading out after stars clear
        int musicCooldownMs = 10000;  // Post-action breathing silence before next non-urgent layer
        float musicWorldLowPassHz = 5000.0f;    // sits music behind SFX instead of floating on top
        float interiorMusicLowPassHz = 3000.0f; // subtle room/tunnel warmth on music
        float evadingVolumeMult = 0.68f;
        float evadingLowPassHz = 1200.0f;
        float evadingPitchMult = 0.92f;
        float escapeFadePitch = 0.90f;
        float wastedFadePitch = 0.72f;
        float wastedLowPassHz = 700.0f;
        float phoneMusicDuckMult = 0.38f;
        float phoneMusicLowPassHz = 1600.0f;
        float dialogueMusicDuckMult = 0.42f;
        float dialogueMusicLowPassHz = 1800.0f;
        bool useTrackOutro = true;
        int outroTailMs = 6500;
        bool pauseMenuMuffle = true;            // muffle music in ESC menu instead of hard stop
        float pauseMenuVolumeMult = 0.24f;
        float pauseMenuLowPassHz = 750.0f;
        LayerConfig wanted[3];        // [0]=1-2*, [1]=3-4*, [2]=5-6*
        CombatConfig combat;          // Universal zero-star sustained gunfight layer
        FlightConfig flight;
        AmbienceConfig ambience;
    };

    struct GameSnapshot
    {
        bool valid = false;
        bool inCutscene = false;
        bool menuActive = false;
        bool loading = false;
        int wantedLevel = 0;
        bool wantedFlashing = false;
        bool isWastedOrBusted = false;
        bool phoneOpen = false;
        bool inConversation = false;
        bool isShooting = false;
        bool inVehicle = false;
        uint32_t vehicleType = 0; // 0=AUTO, 1=BIKE, 2=BOAT, 3=TRAIN, 4=HELI, 5=PLANE
        bool inHeliOrPlane = false;
        bool inClosedCar = false;
        bool inBoat = false;
        bool inBike = false;
        bool carRadioOn = false;
        float x = 0.0f, y = 0.0f, z = 0.0f;
        float speedMps = 0.0f;
        float fwdX = 0.0f, fwdY = 1.0f, fwdZ = 0.0f;
        float interiorBlend = 0.0f;
        float rain = 0.0f;
        int hour = 12;
        Borough borough = Borough::BrokerAndDukes;
    };

    std::string g_baseDir;
    std::string g_iniPath;
    std::string g_logPath;
    std::mutex g_mutex;
    Settings g_settings;
    LibertyAudioCoord g_coord;

    // Verified GTA IV 1.2.0.59 memory pointers (resolved dynamically via pattern scan)
    uint32_t* g_pCutsceneState = nullptr;
    bool* g_pMenuActive = nullptr;
    uint8_t* g_pLoadscreenShown = nullptr;
    int32_t* g_pMusicVolumePref = nullptr;
    int32_t* g_pPlayerInFocus = nullptr;
    uintptr_t* g_ppPlayers = nullptr;
    uint32_t g_offPlayerPed = 0x598;
    uint32_t g_offInVehFlags = 0x26C;
    uint32_t g_offPedShootFlags = 0x29C; // CPed + 0x29C, bit 0x08000000 = IS_CHAR_SHOOTING
    uint32_t g_offPedVehicle = 0xB30;
    uint32_t g_offVehicleType = 0x1304;
    uint32_t g_offWantedLevel = 0x3F4; // CPlayerInfo + 0x70 (CWanted) + 0x384 (m_nWantedLevel)
    float* g_pInteriorBlend = nullptr;
    float* g_pRain = nullptr;
    uint8_t* g_pClockHours = nullptr;
    int32_t* g_pRadioStationRaw = nullptr;
    bool* g_pPhoneDisplay = nullptr;
    const uint8_t* g_pScriptConvObj = nullptr; // IS_SCRIPTED_CONVERSATION_ONGOING (+0x08 active, +0x0A paused)
    int32_t* g_pWantedHudIdx = nullptr;
    uintptr_t* g_ppWantedHudArr = nullptr;
    uint32_t g_offPlayerState = 0x4E8; // CPlayerInfo::m_nState (3=Wasted, 4=Busted)

    // Radio state (GTA V-style: retunes car radio to OFF without locking PREF_MUSIC_VOLUME)
    bool g_gameMusicMutedByUs = false;
    int32_t g_savedGameMusicVol = -1;
    int32_t g_targetGameMusicVol = -1;
    std::chrono::steady_clock::time_point g_lastRadioStep{};
    bool g_userOverrodeRadio = false;
    bool g_wasInVeh = false;
    std::chrono::steady_clock::time_point g_radioGraceUntil{};
    bool g_radioSecondOffPending = false;
    std::chrono::steady_clock::time_point g_radioSecondOffAt{};

    void TurnOffCarRadioOnce()
    {
        if (!g_pRadioStationRaw) return;
        int32_t* pRetune = g_pRadioStationRaw + 2; // audRadioAudioEntity + 0x80 (RETUNE_RADIO_TO_STATION_INDEX)
        __try { *pRetune = 255; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    // Worker thread & audio engine
    std::atomic<bool> g_running{ false };
    std::thread g_worker;
    ma_engine g_engine{};
    bool g_engineReady = false;

    // Music layer (Dual-voice Equal-Power Crossfade Loop + Optional 3-Stem GTA V Layering)
    ma_sound g_musicA{};
    ma_sound g_musicB{};
    bool g_musicALoaded = false;
    bool g_musicBLoaded = false;
    int g_activeVoice = 0;
    float g_voiceVol[2] = { 0.0f, 0.0f };

    // Optional 3-stem synchronized voices (Low=Bass/Pad, Mid=Pulse, High=Drums)
    bool g_stemMode = false;
    ma_sound g_stems[3]{};
    bool g_stemLoaded[3] = { false, false, false };
    float g_stemCurGain[3] = { 0.0f, 0.0f, 0.0f };
    float g_stemFadeStartVol[3] = { 0.0f, 0.0f, 0.0f };
    std::string g_activeStemKey;
    std::chrono::steady_clock::time_point g_stemStartTime{};
    ma_lpf_node g_musicLpf{};
    bool g_musicLpfReady = false;
    float g_musicCurrentCutoff = 18000.0f;

    MusicMode g_currentMode = MusicMode::None;
    LayerConfig g_activeLayerCfg{};
    std::string g_activeTrackPath;
    int g_computedLoopEndMs = 0;

    bool g_fadeInActive = false;
    std::chrono::steady_clock::time_point g_fadeInStart{};
    int g_fadeInDurationMs = 2000;
    float g_fadeInTargetVol = 0.25f;

    bool g_fadeOutActive = false;
    std::chrono::steady_clock::time_point g_fadeOutStart{};
    int g_fadeOutDurationMs = 2500;
    float g_fadeOutStartVol[2] = { 0.0f, 0.0f };
    MusicMode g_pendingModeAfterFade = MusicMode::None;

    bool g_xfadeActive = false;
    std::chrono::steady_clock::time_point g_xfadeStart{};
    int g_xfadeDurationMs = 3500;
    float g_xfadeFromVol = 0.25f;
    float g_xfadeTargetVol = 0.25f;

    float g_musicDynamicScale = 1.0f; // Smoothly interpolates for car radio ducking / slider changes
    float g_musicCurrentPitch = 1.0f; // Smoothly interpolates for Slow-Down / Speed-Up system
    bool g_fadeOutWasWasted = false;

    // City Bed layer (looping seamless bed + dynamic interior LPF)
    ma_sound g_bedSound{};
    bool g_bedLoaded = false;
    ma_lpf_node g_bedLpf{};
    bool g_bedLpfReady = false;
    float g_bedCurrentVol = 0.0f;
    float g_bedCurrentCutoff = 18000.0f;

    // 3D Spatialized One-Shot pool (sirens, distant vehicle pass-bys, realistic gunfight bursts)
    static constexpr int kOneShotPoolSize = 6;
    struct OneShotVoice
    {
        ma_sound sound{};
        bool loaded = false;
        float baseVol = 0.3f;
    };
    OneShotVoice g_oneShots[kOneShotPoolSize];
    ma_lpf_node g_oneShotLpf{};
    bool g_oneShotLpfReady = false;
    float g_oneShotCurrentCutoff = 16000.0f;
    std::string g_loadedBedDir;

    // Pending distant gunfight burst state (2-4 shots from the SAME far 3D location)
    int g_burstRemaining = 0;
    std::string g_burstClipPath;
    float g_burstX = 0.0f, g_burstY = 0.0f, g_burstZ = 0.0f;
    float g_burstVol = 0.2f;
    std::chrono::steady_clock::time_point g_nextBurstShotAt{};

    struct TrackAnalysis
    {
        bool valid = false;
        int totalMs = 0;
        int trimStartMs = 0;
        int audioEndMs = 0;
    };

    // AutoLoopSeam cache, track endpoint cache, folder file list cache (zero repeated disk I/O), & random playlist memory
    std::unordered_map<std::string, int> g_autoSeamCache;
    std::unordered_map<std::string, TrackAnalysis> g_trackAnalysisCache;
    bool g_outroActive = false;
    int g_outroEndMs = 0;
    std::chrono::steady_clock::time_point g_musicCooldownUntil{};
    std::unordered_map<std::string, std::vector<std::string>> g_folderFileCache;
    std::unordered_map<std::string, std::string> g_lastPickedTrack;
    std::mt19937 g_rng{ std::random_device{}() };

    std::string ToLower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return s;
    }

    std::string Trim(std::string s)
    {
        auto notSpace = [](unsigned char c) { return !std::isspace(c); };
        s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
        s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
        return s;
    }

    void LogLine(const std::string& msg)
    {
        if (g_logPath.empty()) return;
        std::ofstream f(g_logPath, std::ios::app);
        if (!f.is_open()) return;
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char ts[32]{};
        std::snprintf(ts, sizeof(ts), "%02d:%02d:%02d.%03d", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        f << "[" << ts << "] " << msg << "\n";
    }

    uint8_t* FindPattern(const char* patternStr)
    {
        HMODULE mod = GetModuleHandleW(nullptr);
        if (!mod) return nullptr;
        auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
        auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(mod) + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;

        std::vector<int> pat;
        std::istringstream iss(patternStr);
        std::string tok;
        while (iss >> tok)
        {
            if (tok == "?" || tok == "??") pat.push_back(-1);
            else pat.push_back(static_cast<int>(std::strtoul(tok.c_str(), nullptr, 16)));
        }
        if (pat.empty()) return nullptr;

        auto* base = reinterpret_cast<uint8_t*>(mod);
        size_t size = nt->OptionalHeader.SizeOfImage;
        if (size < pat.size()) return nullptr;

        for (size_t i = 0; i <= size - pat.size(); ++i)
        {
            bool match = true;
            for (size_t j = 0; j < pat.size(); ++j)
            {
                if (pat[j] != -1 && base[i + j] != static_cast<uint8_t>(pat[j]))
                {
                    match = false;
                    break;
                }
            }
            if (match) return base + i;
        }
        return nullptr;
    }

    template <typename T>
    bool SafeRead(const T* ptr, T& out)
    {
        if (!ptr) return false;
        __try
        {
            out = *ptr;
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    template <typename T>
    bool SafeWrite(T* ptr, T val)
    {
        if (!ptr) return false;
        __try
        {
            *ptr = val;
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool ParseBool(const std::string& val, bool fallback)
    {
        std::string l = ToLower(Trim(val));
        if (l == "1" || l == "true" || l == "yes" || l == "on") return true;
        if (l == "0" || l == "false" || l == "no" || l == "off") return false;
        return fallback;
    }

    std::string ResolvePath(const std::string& p)
    {
        if (p.empty()) return {};
        if (p.size() >= 2 && p[1] == ':') return p;
        return g_baseDir + "\\" + p;
    }

    bool IsAudioExt(const std::string& extLower)
    {
        return extLower == ".wav" || extLower == ".mp3" || extLower == ".flac" || extLower == ".ogg";
    }

    std::vector<std::string> CollectAudioFiles(const std::string& pathStr)
    {
        if (auto it = g_folderFileCache.find(pathStr); it != g_folderFileCache.end())
            return it->second;
        std::vector<std::string> out;
        std::string resolved = ResolvePath(pathStr);
        if (resolved.empty()) return out;
        std::error_code ec;
        if (fs::is_regular_file(resolved, ec))
        {
            out.push_back(resolved);
            g_folderFileCache[pathStr] = out;
            return out;
        }
        if (fs::is_directory(resolved, ec))
        {
            for (const auto& entry : fs::directory_iterator(resolved, ec))
            {
                if (!entry.is_regular_file(ec)) continue;
                std::string ext = ToLower(entry.path().extension().string());
                if (IsAudioExt(ext))
                    out.push_back(entry.path().string());
            }
            std::sort(out.begin(), out.end());
        }
        g_folderFileCache[pathStr] = out;
        return out;
    }

    std::string PickTrackFromPath(const std::string& pathStr, const std::string& categoryKey)
    {
        auto files = CollectAudioFiles(pathStr);
        if (files.empty()) return {};
        if (files.size() == 1) return files[0];

        std::string last = g_lastPickedTrack[categoryKey];
        std::uniform_int_distribution<size_t> dist(0, files.size() - 1);
        std::string chosen = files[dist(g_rng)];
        for (int tries = 0; tries < 5 && chosen == last; ++tries)
            chosen = files[dist(g_rng)];
        g_lastPickedTrack[categoryKey] = chosen;
        return chosen;
    }

    void InitDefaultSettings(Settings& s)
    {
        // Wanted Tier 1 (1-2 stars): Respects car radio by default
        s.wanted[0].enabled = true;
        s.wanted[0].trackPath = "CutsceneScore\\tracks\\iv_menu_streamed.wav";
        s.wanted[0].volume = 0.24f;
        s.wanted[0].fadeInMs = 2400;
        s.wanted[0].fadeOutMs = 3200;
        s.wanted[0].loopCrossfadeMs = 3500;
        s.wanted[0].autoLoopSeam = true;
        s.wanted[0].muteGameMusic = false;
        s.wanted[0].respectCarRadio = true;
        s.wanted[0].carRadioDuckMult = 0.0f;

        // Wanted Tier 2 (3-4 stars): Escalating chase -> ducks car radio smoothly
        s.wanted[1].enabled = true;
        s.wanted[1].trackPath = "CutsceneScore\\tracks\\fus_sneakinintheback.wav";
        s.wanted[1].volume = 0.30f;
        s.wanted[1].fadeInMs = 1800;
        s.wanted[1].fadeOutMs = 3500;
        s.wanted[1].loopCrossfadeMs = 3500;
        s.wanted[1].autoLoopSeam = true;
        s.wanted[1].muteGameMusic = true;
        s.wanted[1].respectCarRadio = false;

        // Wanted Tier 3 (5-6 stars): Full Liberty City NOOSE/FIB siege
        s.wanted[2].enabled = true;
        s.wanted[2].trackPath = "CutsceneScore\\tracks\\fus_stratus.wav";
        s.wanted[2].volume = 0.34f;
        s.wanted[2].fadeInMs = 1500;
        s.wanted[2].fadeOutMs = 4000;
        s.wanted[2].loopCrossfadeMs = 3500;
        s.wanted[2].autoLoopSeam = true;
        s.wanted[2].muteGameMusic = true;
        s.wanted[2].respectCarRadio = false;

        // Universal Sustained Combat (all ~88 GTA IV missions with 0-star scripted enemies)
        s.combat.enabled = true;
        s.combat.volume = 0.27f;
        s.combat.fadeInMs = 1800;
        s.combat.fadeOutMs = 4200;
        s.combat.stemLowGain = 1.0f;
        s.combat.stemMidGain = 0.85f;
        s.combat.stemHighGain = 0.55f;
        s.combat.pitch = 0.96f;
        s.combat.muteGameMusic = false;
        s.combat.respectCarRadio = true;
        s.combat.carRadioDuckMult = 0.0f;

        // Flight / Helicopter: Smooth atmospheric Liberty City skyline score
        s.flight.enabled = true;
        s.flight.trackPath = "CutsceneScore\\tracks\\journey_oxygene.wav";
        s.flight.volume = 0.28f;
        s.flight.fadeInMs = 3000;
        s.flight.fadeOutMs = 4000;
        s.flight.loopCrossfadeMs = 4000;
        s.flight.autoLoopSeam = true;
        s.flight.muteGameMusic = true;
        s.flight.respectCarRadio = false;
        s.flight.minAltitudeZ = 18.0f;
        s.flight.exitAltitudeZ = 10.0f;
        s.flight.enterDelayMs = 1500;

        // Borough weights (traffic, sirens, guns)
        s.ambience.borough[static_cast<int>(Borough::Algonquin)]       = { 1.40f, 1.15f, 0.35f };
        s.ambience.borough[static_cast<int>(Borough::BrokerAndDukes)]  = { 1.00f, 1.00f, 1.15f };
        s.ambience.borough[static_cast<int>(Borough::Bohan)]           = { 0.85f, 1.25f, 1.45f };
        s.ambience.borough[static_cast<int>(Borough::Alderney)]        = { 1.10f, 1.10f, 1.20f };
        s.ambience.borough[static_cast<int>(Borough::ChargeIsland)]    = { 0.45f, 0.40f, 0.00f };
        s.ambience.borough[static_cast<int>(Borough::ColonyIsland)]    = { 0.50f, 0.50f, 0.20f };
        s.ambience.borough[static_cast<int>(Borough::HappinessIsland)] = { 0.15f, 0.15f, 0.00f };
    }

    void ApplyLayerKey(LayerConfig& cfg, const std::string& key, const std::string& val)
    {
        if (key == "enabled") cfg.enabled = ParseBool(val, cfg.enabled);
        else if (key == "track" || key == "path" || key == "folder") cfg.trackPath = val;
        else if (key == "stemlow") cfg.stemLowPath = val;
        else if (key == "stemmid") cfg.stemMidPath = val;
        else if (key == "stemhigh") cfg.stemHighPath = val;
        else if (key == "stempool")
        {
            cfg.stemPool.clear();
            std::istringstream pss(val);
            std::string item;
            while (std::getline(pss, item, ','))
            {
                item = Trim(item);
                if (item.empty()) continue;
                StemPoolEntry e{};
                size_t col = item.find(':');
                // Guard against drive letter C:\...
                if (col != std::string::npos && col >= 2 && col <= 10)
                {
                    e.tag = ToLower(Trim(item.substr(0, col)));
                    e.dir = Trim(item.substr(col + 1));
                }
                else
                {
                    e.dir = item;
                }
                if (!e.dir.empty()) cfg.stemPool.push_back(std::move(e));
            }
        }
        else if (key == "stemlowgain") cfg.stemLowGain = std::clamp(std::stof(val), 0.0f, 1.5f);
        else if (key == "stemmidgain") cfg.stemMidGain = std::clamp(std::stof(val), 0.0f, 1.5f);
        else if (key == "stemhighgain") cfg.stemHighGain = std::clamp(std::stof(val), 0.0f, 1.5f);
        else if (key == "volume") cfg.volume = std::clamp(std::stof(val), 0.0f, 1.0f);
        else if (key == "fadeinms") cfg.fadeInMs = std::max(0, std::stoi(val));
        else if (key == "fadeoutms") cfg.fadeOutMs = std::max(0, std::stoi(val));
        else if (key == "loopstartms") cfg.loopStartMs = std::max(0, std::stoi(val));
        else if (key == "loopendms") cfg.loopEndMs = std::max(0, std::stoi(val));
        else if (key == "loopcrossfadems") cfg.loopCrossfadeMs = std::max(0, std::stoi(val));
        else if (key == "autoloopseam") cfg.autoLoopSeam = ParseBool(val, cfg.autoLoopSeam);
        else if (key == "lowpasshz") cfg.lowPassHz = std::clamp(std::stof(val), 0.0f, 18000.0f);
        else if (key == "pitch")
        {
            float pv = std::stof(val);
            cfg.pitch = (pv > 0.0f) ? std::clamp(pv, 0.65f, 1.25f) : 1.0f;
        }
        else if (key == "mutegamemusic") cfg.muteGameMusic = ParseBool(val, cfg.muteGameMusic);
        else if (key == "respectcarradio") cfg.respectCarRadio = ParseBool(val, cfg.respectCarRadio);
        else if (key == "carradioduckmult") cfg.carRadioDuckMult = std::clamp(std::stof(val), 0.0f, 1.0f);
    }

    void LoadConfig()
    {
        Settings s;
        InitDefaultSettings(s);

        std::ifstream f(g_iniPath);
        if (!f.is_open())
        {
            LogLine("INI not found at " + g_iniPath + " -> using built-in GTA IV defaults.");
            std::lock_guard<std::mutex> lock(g_mutex);
            g_settings = s;
            return;
        }

        std::string section;
        std::string line;
        bool firstLine = true;
        while (std::getline(f, line))
        {
            if (firstLine)
            {
                firstLine = false;
                if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
                    static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF)
                    line.erase(0, 3);
            }
            size_t comment = line.find_first_of(";#");
            if (comment != std::string::npos) line = line.substr(0, comment);
            line = Trim(line);
            if (line.empty()) continue;

            if (line.front() == '[' && line.back() == ']')
            {
                section = ToLower(Trim(line.substr(1, line.size() - 2)));
                continue;
            }
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string key = ToLower(Trim(line.substr(0, eq)));
            std::string val = Trim(line.substr(eq + 1));

            try
            {
                if (section == "settings")
                {
                    if (key == "enabled") s.enabled = ParseBool(val, s.enabled);
                    else if (key == "mastervolume") s.masterVolume = std::clamp(std::stof(val), 0.0f, 1.0f);
                    else if (key == "scalebygamemusicvolume") s.scaleByGameMusicVolume = ParseBool(val, s.scaleByGameMusicVolume);
                    else if (key == "pauseonfocusloss") s.pauseOnFocusLoss = ParseBool(val, s.pauseOnFocusLoss);
                    else if (key == "logevents") s.logEvents = ParseBool(val, s.logEvents);
                    else if (key == "pollms") s.pollMs = std::clamp(std::stoi(val), 15, 100);
                    else if (key == "reloadkey") s.reloadKey = std::stoi(val, nullptr, 0);
                    else if (key == "togglekey") s.toggleKey = std::stoi(val, nullptr, 0);
                    else if (key == "wantedexitdelayms") s.wantedExitDelayMs = std::clamp(std::stoi(val), 0, 8000);
                    else if (key == "musiccooldownms") s.musicCooldownMs = std::clamp(std::stoi(val), 0, 30000);
                    else if (key == "musicworldlowpasshz") s.musicWorldLowPassHz = std::clamp(std::stof(val), 1500.0f, 18000.0f);
                    else if (key == "interiormusiclowpasshz") s.interiorMusicLowPassHz = std::clamp(std::stof(val), 800.0f, 18000.0f);
                    else if (key == "evadingvolumemult") s.evadingVolumeMult = std::clamp(std::stof(val), 0.2f, 1.0f);
                    else if (key == "evadinglowpasshz") s.evadingLowPassHz = std::clamp(std::stof(val), 400.0f, 16000.0f);
                    else if (key == "evadingpitchmult") s.evadingPitchMult = std::clamp(std::stof(val), 0.75f, 1.05f);
                    else if (key == "escapefadepitch") s.escapeFadePitch = std::clamp(std::stof(val), 0.70f, 1.05f);
                    else if (key == "wastedfadepitch") s.wastedFadePitch = std::clamp(std::stof(val), 0.55f, 1.0f);
                    else if (key == "wastedlowpasshz") s.wastedLowPassHz = std::clamp(std::stof(val), 300.0f, 4000.0f);
                    else if (key == "phonemusicduckmult") s.phoneMusicDuckMult = std::clamp(std::stof(val), 0.0f, 1.0f);
                    else if (key == "phonemusiclowpasshz") s.phoneMusicLowPassHz = std::clamp(std::stof(val), 500.0f, 18000.0f);
                    else if (key == "dialoguemusicduckmult") s.dialogueMusicDuckMult = std::clamp(std::stof(val), 0.15f, 1.0f);
                    else if (key == "dialoguemusiclowpasshz") s.dialogueMusicLowPassHz = std::clamp(std::stof(val), 600.0f, 18000.0f);
                    else if (key == "usetrackoutro") s.useTrackOutro = ParseBool(val, s.useTrackOutro);
                    else if (key == "outrotailms") s.outroTailMs = std::clamp(std::stoi(val), 2500, 18000);
                    else if (key == "pausemenumuffle") s.pauseMenuMuffle = ParseBool(val, s.pauseMenuMuffle);
                    else if (key == "pausemenuvolumemult") s.pauseMenuVolumeMult = std::clamp(std::stof(val), 0.0f, 1.0f);
                    else if (key == "pausemenulowpasshz") s.pauseMenuLowPassHz = std::clamp(std::stof(val), 300.0f, 6000.0f);
                }
                else if (section == "wanted_tier_1") ApplyLayerKey(s.wanted[0], key, val);
                else if (section == "wanted_tier_2") ApplyLayerKey(s.wanted[1], key, val);
                else if (section == "wanted_tier_3") ApplyLayerKey(s.wanted[2], key, val);
                else if (section == "combat")
                {
                    ApplyLayerKey(s.combat, key, val);
                    if (key == "minbursts") s.combat.minBursts = std::clamp(std::stoi(val), 1, 10);
                    else if (key == "windowms") s.combat.windowMs = std::clamp(std::stoi(val), 2000, 30000);
                    else if (key == "cleardelayms") s.combat.clearDelayMs = std::clamp(std::stoi(val), 4000, 45000);
                }
                else if (section == "flight")
                {
                    ApplyLayerKey(s.flight, key, val);
                    if (key == "nighttrack") s.flight.nightTrackPath = val;
                    else if (key == "minaltitudez") s.flight.minAltitudeZ = std::stof(val);
                    else if (key == "exitaltitudez") s.flight.exitAltitudeZ = std::stof(val);
                    else if (key == "enterdelayms") s.flight.enterDelayMs = std::max(0, std::stoi(val));
                }
                else if (section == "ambience")
                {
                    auto& a = s.ambience;
                    if (key == "enabled") a.enabled = ParseBool(val, a.enabled);
                    else if (key == "enable3d") a.enable3D = ParseBool(val, a.enable3D);
                    else if (key == "mastervolume") a.masterVolume = std::clamp(std::stof(val), 0.0f, 1.0f);
                    else if (key == "citybedvolume") a.cityBedVolume = std::clamp(std::stof(val), 0.0f, 1.0f);
                    else if (key == "highaltitudewindboost") a.highAltitudeWindBoost = std::clamp(std::stof(val), 0.5f, 3.0f);
                    else if (key == "rainbedboost") a.rainBedBoost = std::clamp(std::stof(val), 0.5f, 3.0f);
                    else if (key == "duckduringmusic") a.duckDuringMusic = std::clamp(std::stof(val), 0.0f, 1.0f);
                    else if (key == "interiorvolumemult") a.interiorVolumeMult = std::clamp(std::stof(val), 0.0f, 1.0f);
                    else if (key == "interiorlowpasshz") a.interiorLowPassHz = std::clamp(std::stof(val), 250.0f, 12000.0f);
                    else if (key == "carcabinvolumemult") a.carCabinVolumeMult = std::clamp(std::stof(val), 0.2f, 1.0f);
                    else if (key == "carcabinlowpasshz") a.carCabinLowPassHz = std::clamp(std::stof(val), 600.0f, 16000.0f);
                    else if (key == "speedwindboost") a.speedWindBoost = std::clamp(std::stof(val), 1.0f, 3.0f);
                    else if (key == "phoneduckmult") a.phoneDuckMult = std::clamp(std::stof(val), 0.0f, 1.0f);
                    else if (key == "citybedpath") a.cityBedPath = val;
                    else if (key == "sirenspath") a.sirensPath = val;
                    else if (key == "gunspath") a.gunsPath = val;
                    else if (key == "trafficpath") a.trafficPath = val;
                    else if (key == "sirensvolume") a.sirensVolume = std::clamp(std::stof(val), 0.0f, 1.0f);
                    else if (key == "gunsvolume") a.gunsVolume = std::clamp(std::stof(val), 0.0f, 1.0f);
                    else if (key == "trafficvolume") a.trafficVolume = std::clamp(std::stof(val), 0.0f, 1.0f);
                    else if (key == "minintervalms") a.minIntervalMs = std::max(1000, std::stoi(val));
                    else if (key == "maxintervalms") a.maxIntervalMs = std::max(a.minIntervalMs + 500, std::stoi(val));
                    else if (key == "mindistance") a.minDistance = std::clamp(std::stof(val), 10.0f, 200.0f);
                    else if (key == "maxdistance") a.maxDistance = std::clamp(std::stof(val), a.minDistance + 5.0f, 400.0f);
                }
                else if (section == "districts")
                {
                    // Format: Algonquin = 1.4, 1.15, 0.35 (traffic, sirens, guns)
                    Borough b = Borough::BrokerAndDukes;
                    bool matched = true;
                    if (key == "algonquin") b = Borough::Algonquin;
                    else if (key == "brokeranddukes") b = Borough::BrokerAndDukes;
                    else if (key == "bohan") b = Borough::Bohan;
                    else if (key == "alderney") b = Borough::Alderney;
                    else if (key == "chargeisland") b = Borough::ChargeIsland;
                    else if (key == "colonyisland") b = Borough::ColonyIsland;
                    else if (key == "happinessisland") b = Borough::HappinessIsland;
                    else matched = false;

                    if (matched)
                    {
                        float t = 1.0f, si = 1.0f, gu = 1.0f;
                        if (std::sscanf(val.c_str(), "%f , %f , %f", &t, &si, &gu) >= 3)
                        {
                            s.ambience.borough[static_cast<int>(b)] = {
                                std::max(0.0f, t), std::max(0.0f, si), std::max(0.0f, gu)
                            };
                        }
                    }
                }
            }
            catch (...) {}
        }

        // Defensive sanitization of INI values against bad/inverted user edits
        if (s.flight.exitAltitudeZ >= s.flight.minAltitudeZ - 1.0f)
            s.flight.exitAltitudeZ = s.flight.minAltitudeZ - 4.0f;
        if (s.ambience.maxIntervalMs < s.ambience.minIntervalMs + 500)
            s.ambience.maxIntervalMs = s.ambience.minIntervalMs + 1000;
        if (s.ambience.maxDistance < s.ambience.minDistance + 5.0f)
            s.ambience.maxDistance = s.ambience.minDistance + 20.0f;
        for (int i = 0; i < 3; ++i)
        {
            if (s.wanted[i].loopEndMs > 0 && s.wanted[i].loopEndMs <= s.wanted[i].loopStartMs + s.wanted[i].loopCrossfadeMs)
                s.wanted[i].loopEndMs = 0;
        }
        if (s.flight.loopEndMs > 0 && s.flight.loopEndMs <= s.flight.loopStartMs + s.flight.loopCrossfadeMs)
            s.flight.loopEndMs = 0;

        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_settings = s;
        }
        g_folderFileCache.clear(); // refresh cached audio directories on config load/reload
        LogLine("Config loaded. Enabled=" + std::to_string(s.enabled) +
                " MasterVol=" + std::to_string(s.masterVolume) +
                " Ambience=" + std::to_string(s.ambience.enabled) +
                " Flight=" + std::to_string(s.flight.enabled));
    }

    bool IsGameWindowFocused()
    {
        HWND fg = GetForegroundWindow();
        if (!fg || IsIconic(fg)) return false;
        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        return fgPid == GetCurrentProcessId();
    }

    Borough ClassifyBorough(float x, float y)
    {
        if (x < -420.0f && y < -780.0f) return Borough::HappinessIsland;
        if (x < -380.0f) return Borough::Alderney;
        if (x > 220.0f && y > 1050.0f) return Borough::Bohan;
        if (x > 420.0f && x < 950.0f && y > 380.0f && y <= 1050.0f) return Borough::ChargeIsland;
        if (x > 340.0f && x < 680.0f && y > -450.0f && y <= 380.0f) return Borough::ColonyIsland;
        if (x >= -380.0f && x <= 420.0f && y >= -1100.0f && y <= 1450.0f) return Borough::Algonquin;
        return Borough::BrokerAndDukes;
    }

    GameSnapshot ReadGameSnapshot()
    {
        GameSnapshot g{};

        uint32_t csState = 0;
        if (SafeRead(g_pCutsceneState, csState))
            g.inCutscene = (csState >= 8 && csState <= 11);

        bool menu = false;
        if (SafeRead(g_pMenuActive, menu))
            g.menuActive = menu;

        uint8_t load = 0;
        if (SafeRead(g_pLoadscreenShown, load))
            g.loading = (load != 0);

        float ib = 0.0f;
        if (SafeRead(g_pInteriorBlend, ib) && std::isfinite(ib))
            g.interiorBlend = std::clamp(ib, 0.0f, 1.0f);

        float rain = 0.0f;
        if (SafeRead(g_pRain, rain) && std::isfinite(rain))
            g.rain = std::clamp(rain, 0.0f, 1.0f);

        uint8_t hr = 12;
        if (SafeRead(g_pClockHours, hr) && hr < 24)
            g.hour = static_cast<int>(hr);

        int32_t rawStation = 0x18;
        if (SafeRead(g_pRadioStationRaw, rawStation))
            g.carRadioOn = (rawStation >= 0 && rawStation < 0x18 && rawStation != 0x10);

        bool phone = false;
        if (SafeRead(g_pPhoneDisplay, phone))
            g.phoneOpen = phone;

        if (g_pScriptConvObj)
        {
            uint8_t convAct = 0, convPau = 0;
            if (SafeRead(g_pScriptConvObj + 0x08, convAct) && convAct != 0 &&
                (!SafeRead(g_pScriptConvObj + 0x0A, convPau) || convPau == 0))
            {
                g.inConversation = true;
            }
        }

        if (g_pWantedHudIdx && g_ppWantedHudArr)
        {
            int32_t widx = -1;
            uintptr_t hudObj = 0;
            uint32_t flashFlag = 0;
            if (SafeRead(g_pWantedHudIdx, widx) && widx >= 0 && widx < 32 &&
                SafeRead(g_ppWantedHudArr + widx, hudObj) && hudObj >= 0x10000 &&
                SafeRead(reinterpret_cast<const uint32_t*>(hudObj + 0x5C), flashFlag))
            {
                g.wantedFlashing = (flashFlag != 0);
            }
        }

        int32_t focusIdx = -1;
        if (!SafeRead(g_pPlayerInFocus, focusIdx) || focusIdx < 0 || focusIdx >= 32 || !g_ppPlayers)
            return g;

        uintptr_t pPlayerInfo = 0;
        if (!SafeRead(g_ppPlayers + focusIdx, pPlayerInfo) || pPlayerInfo < 0x10000)
            return g;

        int32_t pState = 0;
        if (SafeRead(reinterpret_cast<const int32_t*>(pPlayerInfo + g_offPlayerState), pState))
            g.isWastedOrBusted = (pState == 3 || pState == 4);

        uintptr_t pPed = 0;
        if (!SafeRead(reinterpret_cast<const uintptr_t*>(pPlayerInfo + g_offPlayerPed), pPed) || pPed < 0x10000)
            return g;

        g.valid = true;

        // Exact GTA IV 1.2.0.59 STORE_WANTED_LEVEL chain:
        // pPed -> *(pPed + 0x228) -> +0x70 (CWanted) -> +0x384 (m_nWantedLevel) = +0x3F4
        uintptr_t pPedPlayerInfo = 0;
        if (SafeRead(reinterpret_cast<const uintptr_t*>(pPed + 0x228), pPedPlayerInfo) && pPedPlayerInfo >= 0x10000)
        {
            int32_t wanted = 0;
            if (SafeRead(reinterpret_cast<const int32_t*>(pPedPlayerInfo + g_offWantedLevel), wanted))
            {
                if (wanted >= 0 && wanted <= 6)
                    g.wantedLevel = wanted;
            }
        }
        // Fallback: also check pPlayerInfo + g_offWantedLevel if pPedPlayerInfo was null
        if (g.wantedLevel == 0)
        {
            int32_t wanted2 = 0;
            if (SafeRead(reinterpret_cast<const int32_t*>(pPlayerInfo + g_offWantedLevel), wanted2) && wanted2 >= 1 && wanted2 <= 6)
                g.wantedLevel = wanted2;
        }

        uint32_t shootFlags = 0;
        if (SafeRead(reinterpret_cast<const uint32_t*>(pPed + g_offPedShootFlags), shootFlags))
            g.isShooting = (shootFlags & 0x08000000u) != 0;

        uint8_t vehFlags = 0;
        uintptr_t pVeh = 0;
        if (SafeRead(reinterpret_cast<const uint8_t*>(pPed + g_offInVehFlags), vehFlags) && (vehFlags & 4) != 0)
        {
            if (SafeRead(reinterpret_cast<const uintptr_t*>(pPed + g_offPedVehicle), pVeh) && pVeh >= 0x10000)
            {
                g.inVehicle = true;
                uint32_t vtype = 0;
                if (SafeRead(reinterpret_cast<const uint32_t*>(pVeh + g_offVehicleType), vtype))
                {
                    g.vehicleType = vtype;
                    g.inClosedCar = (vtype == 0);
                    g.inBike = (vtype == 1);
                    g.inBoat = (vtype == 2);
                    g.inHeliOrPlane = (vtype == 4 || vtype == 5);
                }
            }
        }

        uintptr_t entity = (g.inVehicle && pVeh >= 0x10000) ? pVeh : pPed;
        uintptr_t pMat = 0;
        if (SafeRead(reinterpret_cast<const uintptr_t*>(entity + 0x20), pMat) && pMat >= 0x10000)
        {
            float px = 0, py = 0, pz = 0;
            float fx = 0, fy = 1, fz = 0;
            if (SafeRead(reinterpret_cast<const float*>(pMat + 0x30), px) &&
                SafeRead(reinterpret_cast<const float*>(pMat + 0x34), py) &&
                SafeRead(reinterpret_cast<const float*>(pMat + 0x38), pz) &&
                std::isfinite(px) && std::isfinite(py) && std::isfinite(pz))
            {
                g.x = px; g.y = py; g.z = pz;
                g.borough = ClassifyBorough(px, py);
            }
            if (SafeRead(reinterpret_cast<const float*>(pMat + 0x10), fx) &&
                SafeRead(reinterpret_cast<const float*>(pMat + 0x14), fy) &&
                SafeRead(reinterpret_cast<const float*>(pMat + 0x18), fz) &&
                std::isfinite(fx) && std::isfinite(fy) && std::isfinite(fz))
            {
                g.fwdX = fx; g.fwdY = fy; g.fwdZ = fz;
            }
        }

        return g;
    }

    // Coordinated PREF_MUSIC_VOLUME helper (never collides with CutsceneScoreIV or ESC/Alt+F4)
    float GetEffectiveMusicMaster(const Settings& s)
    {
        float vol = s.masterVolume;
        if (s.scaleByGameMusicVolume && g_pMusicVolumePref)
        {
            int32_t gameVol = -1;
            if ((g_gameMusicMutedByUs || g_targetGameMusicVol >= 0) && g_savedGameMusicVol >= 0)
                gameVol = g_savedGameMusicVol;
            else if (g_coord.IsCutsceneMutingRadio() && g_coord.GetSharedSavedMusicVol() >= 0)
                gameVol = g_coord.GetSharedSavedMusicVol();
            else
                SafeRead(g_pMusicVolumePref, gameVol);

            if (gameVol >= 0 && gameVol <= 10)
                vol *= (static_cast<float>(gameVol) / 10.0f);
        }
        return std::clamp(vol, 0.0f, 1.0f);
    }

    void SetGameMusicMuted(bool mute)
    {
        if (!g_pMusicVolumePref) return;
        // Never fight CutsceneScoreIV if it owns PREF_MUSIC_VOLUME
        if (g_coord.IsCutsceneMutingRadio())
        {
            if (!mute && g_gameMusicMutedByUs)
            {
                g_gameMusicMutedByUs = false;
                g_targetGameMusicVol = -1;
                if (auto* cd = g_coord.Data())
                    InterlockedExchange(&cd->liveMutedRadio, 0);
            }
            return;
        }

        int32_t cur = 0;
        if (!SafeRead(g_pMusicVolumePref, cur)) return;

        if (mute)
        {
            if (!g_gameMusicMutedByUs && g_targetGameMusicVol < 0)
            {
                if (cur <= 0) return; // User already has game music at 0
                g_savedGameMusicVol = cur;
            }
            if (g_savedGameMusicVol > 0)
            {
                g_targetGameMusicVol = 0;
                g_gameMusicMutedByUs = true;
                g_coord.SetSharedSavedMusicVol(g_savedGameMusicVol);
                if (auto* cd = g_coord.Data())
                    InterlockedExchange(&cd->liveMutedRadio, 1);
                g_lastRadioStep = std::chrono::steady_clock::now();
                LogLine("SMART RADIO: Easing down PREF_MUSIC_VOLUME (saved=" + std::to_string(g_savedGameMusicVol) + " -> 0)");
            }
        }
        else if (g_gameMusicMutedByUs)
        {
            g_gameMusicMutedByUs = false;
            if (auto* cd = g_coord.Data())
                InterlockedExchange(&cd->liveMutedRadio, 0);
            if (!g_coord.IsCutsceneMutingRadio())
            {
                g_targetGameMusicVol = (g_savedGameMusicVol >= 0) ? g_savedGameMusicVol : cur;
                g_lastRadioStep = std::chrono::steady_clock::now();
                LogLine("SMART RADIO: Easing up PREF_MUSIC_VOLUME (-> " + std::to_string(g_targetGameMusicVol) + ")");
            }
            else
            {
                g_targetGameMusicVol = -1;
            }
        }
    }

    void RestoreGameMusicImmediate()
    {
        if (!g_pMusicVolumePref) return;
        if (g_coord.IsCutsceneMutingRadio()) return;
        if (g_savedGameMusicVol >= 0 && (g_gameMusicMutedByUs || g_targetGameMusicVol >= 0))
            SafeWrite(g_pMusicVolumePref, g_savedGameMusicVol);
    }

    void UpdateGameMusicEase(std::chrono::steady_clock::time_point now, bool immediate = false)
    {
        if (!g_pMusicVolumePref || g_targetGameMusicVol < 0) return;
        if (g_coord.IsCutsceneMutingRadio())
        {
            g_targetGameMusicVol = -1;
            return;
        }
        int32_t cur = 0;
        if (!SafeRead(g_pMusicVolumePref, cur)) return;
        if (cur == g_targetGameMusicVol)
        {
            if (!g_gameMusicMutedByUs)
            {
                g_targetGameMusicVol = -1;
                g_savedGameMusicVol = -1;
            }
            return;
        }
        if (immediate)
        {
            SafeWrite(g_pMusicVolumePref, g_targetGameMusicVol);
            if (!g_gameMusicMutedByUs)
            {
                g_targetGameMusicVol = -1;
                g_savedGameMusicVol = -1;
            }
            return;
        }
        auto dt = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_lastRadioStep).count();
        if (dt >= 180)
        {
            g_lastRadioStep = now;
            if (cur > g_targetGameMusicVol) SafeWrite(g_pMusicVolumePref, cur - 1);
            else if (cur < g_targetGameMusicVol) SafeWrite(g_pMusicVolumePref, cur + 1);
        }
    }

    // Dynamic AutoLoopSeam (identical proven algorithm from CutsceneScoreIV)
    int ComputeAutoLoopEndMs(const std::string& path, int loopStartMs, int xfadeMs)
    {
        std::string cacheKey = path + "|" + std::to_string(loopStartMs) + "|" + std::to_string(xfadeMs);
        if (auto it = g_autoSeamCache.find(cacheKey); it != g_autoSeamCache.end())
            return it->second;

        ma_decoder_config dcfg = ma_decoder_config_init(ma_format_f32, 1, 22050);
        ma_decoder dec{};
        if (ma_decoder_init_file(path.c_str(), &dcfg, &dec) != MA_SUCCESS)
            return 0;

        constexpr ma_uint32 hopFrames = 1102;
        std::vector<float> buf(hopFrames);
        std::vector<float> env;
        env.reserve(4096);

        while (true)
        {
            ma_uint64 read = 0;
            ma_result r = ma_decoder_read_pcm_frames(&dec, buf.data(), hopFrames, &read);
            if (read == 0) break;
            double sq = 0.0;
            for (ma_uint64 i = 0; i < read; ++i)
                sq += static_cast<double>(buf[i]) * static_cast<double>(buf[i]);
            env.push_back(static_cast<float>(std::sqrt(sq / static_cast<double>(read))));
            if (r != MA_SUCCESS || read < hopFrames) break;
        }
        ma_decoder_uninit(&dec);

        int nHops = static_cast<int>(env.size());
        int stH = std::max(0, loopStartMs / 50);
        int xfH = std::max(10, xfadeMs / 50);
        if (nHops <= stH + xfH * 3) return 0;

        int remH = nHops - stH;
        int loH = stH + std::max(xfH * 2, (remH * 45) / 100);
        int hiH = nHops - xfH - 1;
        if (loH >= hiH) return 0;

        double refMean = 0.0;
        for (int i = 0; i < xfH; ++i) refMean += env[stH + i];
        refMean /= xfH;
        double refNorm = 0.0;
        for (int i = 0; i < xfH; ++i)
        {
            double d = env[stH + i] - refMean;
            refNorm += d * d;
        }
        refNorm = std::sqrt(refNorm) + 1e-8;

        int bestEndH = hiH + xfH;
        double bestScore = -1e9;
        for (int h = loH; h < hiH; ++h)
        {
            double cMean = 0.0;
            for (int i = 0; i < xfH; ++i) cMean += env[h + i];
            cMean /= xfH;
            double dot = 0.0, cNorm = 0.0;
            for (int i = 0; i < xfH; ++i)
            {
                double a = env[stH + i] - refMean;
                double b = env[h + i] - cMean;
                dot += a * b;
                cNorm += b * b;
            }
            double corr = dot / (refNorm * (std::sqrt(cNorm) + 1e-8));
            double ldiff = std::fabs(refMean - cMean);
            double score = corr - 2.0 * ldiff;
            if (score > bestScore)
            {
                bestScore = score;
                bestEndH = h + xfH;
            }
        }

        int bestEndMs = bestEndH * 50;
        g_autoSeamCache[cacheKey] = bestEndMs;
        LogLine("AUTO-SEAM: " + fs::path(path).filename().string() + " -> loopEnd=" + std::to_string(bestEndMs) + "ms");
        return bestEndMs;
    }

    TrackAnalysis AnalyzeTrackEndpoints(const std::string& path)
    {
        if (auto it = g_trackAnalysisCache.find(path); it != g_trackAnalysisCache.end())
            return it->second;

        TrackAnalysis res{};
        ma_decoder_config dcfg = ma_decoder_config_init(ma_format_f32, 1, 22050);
        ma_decoder dec{};
        if (ma_decoder_init_file(path.c_str(), &dcfg, &dec) != MA_SUCCESS)
            return res;

        constexpr ma_uint32 hopFrames = 1102;
        std::vector<float> buf(hopFrames);
        std::vector<float> env;
        env.reserve(4096);

        while (true)
        {
            ma_uint64 read = 0;
            ma_result r = ma_decoder_read_pcm_frames(&dec, buf.data(), hopFrames, &read);
            if (read == 0) break;
            double sq = 0.0;
            for (ma_uint64 i = 0; i < read; ++i)
                sq += static_cast<double>(buf[i]) * static_cast<double>(buf[i]);
            env.push_back(static_cast<float>(std::sqrt(sq / static_cast<double>(read))));
            if (r != MA_SUCCESS || read < hopFrames) break;
        }
        ma_decoder_uninit(&dec);

        int nHops = static_cast<int>(env.size());
        if (nHops < 40) return res;

        float peak = 0.0f;
        for (float v : env) peak = std::max(peak, v);
        if (peak < 1e-5f) return res;

        float thresh = peak * 0.008f;
        int firstH = 0;
        while (firstH < nHops && env[firstH] < thresh) ++firstH;
        int lastH = nHops - 1;
        while (lastH > firstH && env[lastH] < thresh) --lastH;

        res.valid = true;
        res.totalMs = nHops * 50;
        res.trimStartMs = (firstH > 3) ? (firstH - 1) * 50 : 0;
        res.audioEndMs = std::min(res.totalMs, (lastH + 5) * 50);
        g_trackAnalysisCache[path] = res;
        LogLine("TRACK ANALYSIS: " + fs::path(path).filename().string() + " total=" + std::to_string(res.totalMs) +
                "ms trimStart=" + std::to_string(res.trimStartMs) + "ms audioEnd=" + std::to_string(res.audioEndMs) + "ms");
        return res;
    }

    ma_sound* ActiveMusicSound() { return (g_activeVoice == 0) ? (g_musicALoaded ? &g_musicA : nullptr) : (g_musicBLoaded ? &g_musicB : nullptr); }
    ma_sound* InactiveMusicSound() { return (g_activeVoice == 0) ? (g_musicBLoaded ? &g_musicB : nullptr) : (g_musicALoaded ? &g_musicA : nullptr); }

    void SetMusicVoiceVol(int idx, float v)
    {
        v = std::clamp(v, 0.0f, 1.0f);
        g_voiceVol[idx] = v;
        ma_sound* s = (idx == 0) ? (g_musicALoaded ? &g_musicA : nullptr) : (g_musicBLoaded ? &g_musicB : nullptr);
        if (s) ma_sound_set_volume(s, v);
    }

    void UnloadMusic()
    {
        SetGameMusicMuted(false);
        if (g_musicALoaded) { ma_sound_uninit(&g_musicA); g_musicALoaded = false; }
        if (g_musicBLoaded) { ma_sound_uninit(&g_musicB); g_musicBLoaded = false; }
        for (int i = 0; i < 3; ++i)
        {
            if (g_stemLoaded[i]) { ma_sound_uninit(&g_stems[i]); g_stemLoaded[i] = false; }
            g_stemCurGain[i] = 0.0f;
            g_stemFadeStartVol[i] = 0.0f;
        }
        g_stemMode = false;
        g_activeStemKey.clear();
        g_activeVoice = 0;
        g_voiceVol[0] = g_voiceVol[1] = 0.0f;
        g_fadeInActive = false;
        g_fadeOutActive = false;
        g_xfadeActive = false;
        g_outroActive = false;
        g_outroEndMs = 0;
        g_currentMode = MusicMode::None;
        g_activeTrackPath.clear();
        g_computedLoopEndMs = 0;
    }

    void BeginMusicFadeOut(int durationMs, MusicMode nextMode)
    {
        SetGameMusicMuted(false);
        g_pendingModeAfterFade = nextMode;
        if (!g_musicALoaded && !g_musicBLoaded && !g_stemMode)
        {
            g_fadeOutActive = false;
            return;
        }
        g_fadeInActive = false;
        g_xfadeActive = false;
        g_outroActive = false;
        g_fadeOutActive = true;
        g_fadeOutStart = std::chrono::steady_clock::now();
        g_fadeOutDurationMs = std::max(150, durationMs);
        g_fadeOutStartVol[0] = g_voiceVol[0];
        g_fadeOutStartVol[1] = g_voiceVol[1];
        for (int i = 0; i < 3; ++i)
            g_stemFadeStartVol[i] = g_stemLoaded[i] ? ma_sound_get_volume(&g_stems[i]) : 0.0f;
    }

    bool TryStartMusicOutro(const Settings& s, std::chrono::steady_clock::time_point now)
    {
        if (!s.useTrackOutro || g_stemMode || !g_musicALoaded || g_activeTrackPath.empty())
            return false;
        TrackAnalysis ta = AnalyzeTrackEndpoints(g_activeTrackPath);
        if (!ta.valid || ta.totalMs < 12000) return false;

        int tailMs = std::clamp(s.outroTailMs, 2500, ta.audioEndMs / 2);
        int outroStartMs = std::max(ta.trimStartMs, ta.audioEndMs - tailMs);
        if (ta.audioEndMs - outroStartMs < 2500) return false;

        ma_sound* cur = ActiveMusicSound();
        if (!cur) return false;

        ma_uint32 sr = ma_engine_get_sample_rate(&g_engine);
        ma_uint64 curFrames = 0;
        ma_sound_get_cursor_in_pcm_frames(cur, &curFrames);
        int curMs = (sr > 0) ? static_cast<int>((curFrames * 1000ULL) / sr) : 0;

        SetGameMusicMuted(false);
        g_pendingModeAfterFade = MusicMode::None;

        if (curMs >= outroStartMs && curMs < ta.audioEndMs - 800)
        {
            ma_sound_set_looping(cur, MA_FALSE);
            g_fadeInActive = false;
            g_xfadeActive = false;
            g_outroActive = true;
            g_outroEndMs = ta.audioEndMs;
            if (s.logEvents)
                LogLine("OUTRO RESOLVE: finishing track naturally (" + std::to_string(curMs) + "ms -> " + std::to_string(ta.audioEndMs) + "ms)");
            return true;
        }

        ma_sound* next = InactiveMusicSound();
        if (!next) return false;

        ma_uint64 outroFrame = (static_cast<ma_uint64>(outroStartMs) * sr) / 1000ULL;
        ma_sound_stop(next);
        ma_sound_set_looping(next, MA_FALSE);
        ma_sound_seek_to_pcm_frame(next, outroFrame);
        ma_sound_set_pitch(next, g_musicCurrentPitch);

        g_fadeInActive = false;
        g_xfadeFromVol = g_voiceVol[g_activeVoice];
        g_xfadeTargetVol = std::max(0.05f, g_voiceVol[g_activeVoice]);
        g_xfadeDurationMs = 1800;
        g_xfadeStart = now;
        g_xfadeActive = true;

        int nextIdx = (g_activeVoice == 0) ? 1 : 0;
        SetMusicVoiceVol(nextIdx, 0.0f);
        ma_sound_start(next);
        g_activeVoice = nextIdx;
        g_outroActive = true;
        g_outroEndMs = ta.audioEndMs;
        if (s.logEvents)
            LogLine("OUTRO RESOLVE: crossfading into track ending (" + std::to_string(outroStartMs) + "ms -> " + std::to_string(ta.audioEndMs) + "ms)");
        return true;
    }

    std::string PickStemPackDir(const LayerConfig& cfg, const GameSnapshot& g, const char* catKey)
    {
        if (cfg.stemPool.empty()) return {};
        if (cfg.stemPool.size() == 1) return ResolvePath(cfg.stemPool[0].dir);

        bool isNight = (g.hour >= 20 || g.hour < 6);
        std::string last = g_lastPickedTrack[catKey];
        std::uniform_real_distribution<float> jitter(0.0f, 1.8f);

        float bestScore = -1e9f;
        std::string bestDir;
        for (const auto& entry : cfg.stemPool)
        {
            std::string fullDir = ResolvePath(entry.dir);
            std::error_code ec;
            if (!fs::is_directory(fullDir, ec)) continue;

            float score = jitter(g_rng);
            if (entry.tag == "car" && g.inVehicle) score += 3.0f;
            else if (entry.tag == "foot" && !g.inVehicle) score += 3.0f;
            else if (entry.tag == "night" && isNight) score += 3.2f;
            else if (entry.tag == "siege" && g.wantedLevel >= 6) score += 3.5f;

            if (ToLower(fullDir) == ToLower(last))
                score -= 100.0f; // never repeat back-to-back

            if (score > bestScore)
            {
                bestScore = score;
                bestDir = fullDir;
            }
        }
        if (!bestDir.empty())
            g_lastPickedTrack[catKey] = bestDir;
        return bestDir;
    }

    bool StartMusicMode(MusicMode mode, const Settings& settings, const GameSnapshot& g, float initialDynScale)
    {
        if (!g_engineReady || mode == MusicMode::None) return false;

        LayerConfig cfg{};
        if (mode == MusicMode::WantedTier1) cfg = settings.wanted[0];
        else if (mode == MusicMode::WantedTier2) cfg = settings.wanted[1];
        else if (mode == MusicMode::WantedTier3) cfg = settings.wanted[2];
        else if (mode == MusicMode::Combat) cfg = settings.combat;
        else if (mode == MusicMode::Flight)
        {
            cfg = settings.flight;
            bool isNight = (g.hour >= 19 || g.hour < 6);
            if (isNight && !settings.flight.nightTrackPath.empty())
                cfg.trackPath = settings.flight.nightTrackPath;
        }

        // Resolve Context-Aware StemPool if configured
        std::string stemDir = PickStemPackDir(cfg, g, "WANTED_STEM_POOL");
        if (!stemDir.empty())
        {
            cfg.stemLowPath  = stemDir + "\\stem_low_bass.wav";
            cfg.stemMidPath  = stemDir + "\\stem_mid_pulse.wav";
            cfg.stemHighPath = stemDir + "\\stem_high_drums.wav";
        }

        bool hasStems = (!cfg.stemLowPath.empty() && !cfg.stemMidPath.empty() && !cfg.stemHighPath.empty());
        if (!cfg.enabled || (!hasStems && cfg.trackPath.empty()) || cfg.volume <= 0.0f) return false;

        // Multi-Stem GTA V Mode (3 synchronized phase-locked stems)
        if (hasStems)
        {
            std::string p[3] = { ResolvePath(cfg.stemLowPath), ResolvePath(cfg.stemMidPath), ResolvePath(cfg.stemHighPath) };
            UnloadMusic();

            double initCut = (cfg.lowPassHz > 0.0f) ? static_cast<double>(cfg.lowPassHz) : 18000.0;
            if (!g_musicLpfReady)
            {
                ma_lpf_node_config lcfg = ma_lpf_node_config_init(
                    ma_engine_get_channels(&g_engine),
                    ma_engine_get_sample_rate(&g_engine),
                    initCut, 2);
                if (ma_lpf_node_init(ma_engine_get_node_graph(&g_engine), &lcfg, nullptr, &g_musicLpf) == MA_SUCCESS)
                {
                    ma_node_attach_output_bus(&g_musicLpf, 0, ma_engine_get_endpoint(&g_engine), 0);
                    g_musicLpfReady = true;
                }
            }
            if (g_musicLpfReady)
            {
                ma_lpf_config lc = ma_lpf_config_init(ma_format_f32, ma_engine_get_channels(&g_engine),
                    ma_engine_get_sample_rate(&g_engine), initCut, 2);
                ma_lpf_node_reinit(&lc, &g_musicLpf);
                g_musicCurrentCutoff = static_cast<float>(initCut);
            }

            ma_uint32 flags = MA_SOUND_FLAG_DECODE | MA_SOUND_FLAG_NO_SPATIALIZATION;
            for (int i = 0; i < 3; ++i)
            {
                if (ma_sound_init_from_file(&g_engine, p[i].c_str(), flags, nullptr, nullptr, &g_stems[i]) != MA_SUCCESS)
                {
                    LogLine("ERROR: Failed to load stem " + std::to_string(i) + ": " + p[i]);
                    UnloadMusic();
                    return false;
                }
                g_stemLoaded[i] = true;
                ma_sound_set_looping(&g_stems[i], MA_TRUE);
                if (g_musicLpfReady) ma_node_attach_output_bus(&g_stems[i], 0, &g_musicLpf, 0);
                ma_sound_set_volume(&g_stems[i], 0.0f);
                ma_sound_set_pitch(&g_stems[i], std::clamp(cfg.pitch, 0.65f, 1.25f));
            }

            // Start all 3 stems together in lockstep
            for (int i = 0; i < 3; ++i) ma_sound_start(&g_stems[i]);

            g_stemMode = true;
            g_activeStemKey = ToLower(p[0] + "|" + p[1] + "|" + p[2]);
            g_stemStartTime = std::chrono::steady_clock::now();
            g_stemCurGain[0] = cfg.stemLowGain;
            g_stemCurGain[1] = cfg.stemMidGain;
            g_stemCurGain[2] = cfg.stemHighGain;
            g_activeLayerCfg = cfg;
            g_currentMode = mode;
            g_musicDynamicScale = initialDynScale;
            g_musicCurrentPitch = std::clamp(cfg.pitch, 0.65f, 1.25f);
            g_fadeOutWasWasted = false;
            g_fadeInActive = true;
            g_fadeInStart = g_stemStartTime;
            g_fadeInDurationMs = std::max(100, cfg.fadeInMs);

            if (cfg.muteGameMusic)
            {
                TurnOffCarRadioOnce();
                g_radioSecondOffPending = true;
                g_radioSecondOffAt = g_stemStartTime + std::chrono::milliseconds(1100);
                g_radioGraceUntil = g_stemStartTime + std::chrono::milliseconds(2200);
                g_userOverrodeRadio = false;
            }
            if (settings.logEvents)
                LogLine(std::string("MULTI-STEM START [") + ModeName(mode) + "] pack=" +
                        (stemDir.empty() ? std::string("custom") : fs::path(stemDir).filename().string()));
            return true;
        }

        std::string track = PickTrackFromPath(cfg.trackPath, ModeName(mode));
        if (track.empty())
        {
            LogLine(std::string("WARN: No audio file found for ") + ModeName(mode) + " path=" + cfg.trackPath);
            return false;
        }

        UnloadMusic();

        ma_uint32 flags = MA_SOUND_FLAG_STREAM | MA_SOUND_FLAG_NO_SPATIALIZATION;
        if (ma_sound_init_from_file(&g_engine, track.c_str(), flags, nullptr, nullptr, &g_musicA) != MA_SUCCESS)
        {
            LogLine("ERROR: Failed to open track: " + track);
            return false;
        }
        g_musicALoaded = true;
        g_activeVoice = 0;

        bool useXfade = (cfg.loopCrossfadeMs > 0);
        bool needSecondary = useXfade || settings.useTrackOutro;
        if (needSecondary)
        {
            if (ma_sound_init_from_file(&g_engine, track.c_str(), flags, nullptr, nullptr, &g_musicB) == MA_SUCCESS)
            {
                g_musicBLoaded = true;
                ma_sound_set_looping(&g_musicA, useXfade ? MA_FALSE : MA_TRUE);
                ma_sound_set_looping(&g_musicB, MA_FALSE);
            }
            else
            {
                ma_sound_set_looping(&g_musicA, MA_TRUE);
                useXfade = false;
            }
        }
        else
        {
            ma_sound_set_looping(&g_musicA, MA_TRUE);
        }

        // Always attach dynamic Music LPF node so Evading/Flashing-Stars LPF sweeps smoothly in real time
        double initCut = (cfg.lowPassHz > 0.0f) ? static_cast<double>(cfg.lowPassHz) : 18000.0;
        if (!g_musicLpfReady)
        {
            ma_lpf_node_config lcfg = ma_lpf_node_config_init(
                ma_engine_get_channels(&g_engine),
                ma_engine_get_sample_rate(&g_engine),
                initCut, 2);
            if (ma_lpf_node_init(ma_engine_get_node_graph(&g_engine), &lcfg, nullptr, &g_musicLpf) == MA_SUCCESS)
            {
                ma_node_attach_output_bus(&g_musicLpf, 0, ma_engine_get_endpoint(&g_engine), 0);
                g_musicLpfReady = true;
            }
        }
        if (g_musicLpfReady)
        {
            ma_lpf_config lc = ma_lpf_config_init(ma_format_f32, ma_engine_get_channels(&g_engine),
                ma_engine_get_sample_rate(&g_engine), initCut, 2);
            ma_lpf_node_reinit(&lc, &g_musicLpf);
            g_musicCurrentCutoff = static_cast<float>(initCut);
            ma_node_attach_output_bus(&g_musicA, 0, &g_musicLpf, 0);
            if (g_musicBLoaded) ma_node_attach_output_bus(&g_musicB, 0, &g_musicLpf, 0);
        }

        ma_uint32 sr = ma_engine_get_sample_rate(&g_engine);
        int startMs = cfg.loopStartMs;
        if (startMs == 0 && settings.useTrackOutro)
        {
            TrackAnalysis ta = AnalyzeTrackEndpoints(track);
            if (ta.valid && ta.trimStartMs > 0)
                startMs = ta.trimStartMs;
        }
        if (startMs > 0)
            ma_sound_seek_to_pcm_frame(&g_musicA, (static_cast<ma_uint64>(startMs) * sr) / 1000ULL);

        g_activeLayerCfg = cfg;
        g_activeTrackPath = track;
        g_currentMode = mode;
        g_computedLoopEndMs = cfg.loopEndMs;
        g_musicDynamicScale = initialDynScale;

        float targetVol = std::clamp(cfg.volume * GetEffectiveMusicMaster(settings) * g_musicDynamicScale, 0.0f, 1.0f);
        SetMusicVoiceVol(0, 0.0f);
        if (g_musicBLoaded) SetMusicVoiceVol(1, 0.0f);
        g_musicCurrentPitch = std::clamp(cfg.pitch, 0.65f, 1.25f);
        ma_sound_set_pitch(&g_musicA, g_musicCurrentPitch);
        if (g_musicBLoaded) ma_sound_set_pitch(&g_musicB, g_musicCurrentPitch);
        g_fadeOutWasWasted = false;

        g_fadeInActive = true;
        g_fadeInStart = std::chrono::steady_clock::now();
        g_fadeInDurationMs = std::max(100, cfg.fadeInMs);
        g_fadeInTargetVol = targetVol;

        if (ma_sound_start(&g_musicA) != MA_SUCCESS)
        {
            UnloadMusic();
            return false;
        }

        if (cfg.muteGameMusic)
        {
            // GTA V behavior: turn car radio to OFF natively (keeps radio wheel 100% unlocked)
            TurnOffCarRadioOnce();
            auto radioNow = std::chrono::steady_clock::now();
            g_radioSecondOffPending = true;
            g_radioSecondOffAt = radioNow + std::chrono::milliseconds(1100);
            g_radioGraceUntil = radioNow + std::chrono::milliseconds(2200);
            g_userOverrodeRadio = false;
        }

        if (settings.logEvents)
        {
            LogLine(std::string("MUSIC START [") + ModeName(mode) + "] track=" + fs::path(track).filename().string() +
                    " targetVol=" + std::to_string(targetVol) + " muteRadio=" + std::to_string(cfg.muteGameMusic));
        }
        return true;
    }

    void PauseAllAudio(bool pause)
    {
        for (ma_sound* s : { g_musicALoaded ? &g_musicA : nullptr, g_musicBLoaded ? &g_musicB : nullptr })
        {
            if (!s) continue;
            if (pause) ma_sound_stop(s);
            else if (s == ActiveMusicSound()) ma_sound_start(s);
        }
        if (g_stemMode)
        {
            for (int i = 0; i < 3; ++i)
            {
                if (!g_stemLoaded[i]) continue;
                if (pause) ma_sound_stop(&g_stems[i]);
                else ma_sound_start(&g_stems[i]);
            }
        }
        if (g_bedLoaded)
        {
            if (pause) ma_sound_stop(&g_bedSound);
            else ma_sound_start(&g_bedSound);
        }
        for (auto& os : g_oneShots)
        {
            if (!os.loaded) continue;
            if (pause) ma_sound_stop(&os.sound);
            else if (!ma_sound_at_end(&os.sound)) ma_sound_start(&os.sound);
        }
    }

    void EnsureCityBedLoaded(const AmbienceConfig& amb)
    {
        if (!g_engineReady || !amb.enabled) return;
        if (g_bedLoaded && g_loadedBedDir == amb.cityBedPath) return;
        if (g_bedLoaded) { ma_sound_uninit(&g_bedSound); g_bedLoaded = false; }
        std::string bedPath = PickTrackFromPath(amb.cityBedPath, "CITY_BED");
        if (bedPath.empty()) return;
        g_loadedBedDir = amb.cityBedPath;

        if (!g_bedLpfReady)
        {
            ma_lpf_node_config lcfg = ma_lpf_node_config_init(
                ma_engine_get_channels(&g_engine),
                ma_engine_get_sample_rate(&g_engine),
                18000.0, 2);
            if (ma_lpf_node_init(ma_engine_get_node_graph(&g_engine), &lcfg, nullptr, &g_bedLpf) == MA_SUCCESS)
            {
                ma_node_attach_output_bus(&g_bedLpf, 0, ma_engine_get_endpoint(&g_engine), 0);
                g_bedLpfReady = true;
            }
        }

        ma_uint32 flags = MA_SOUND_FLAG_STREAM | MA_SOUND_FLAG_NO_SPATIALIZATION;
        if (ma_sound_init_from_file(&g_engine, bedPath.c_str(), flags, nullptr, nullptr, &g_bedSound) == MA_SUCCESS)
        {
            ma_sound_set_looping(&g_bedSound, MA_TRUE);
            if (g_bedLpfReady) ma_node_attach_output_bus(&g_bedSound, 0, &g_bedLpf, 0);
            ma_sound_set_volume(&g_bedSound, 0.0f);
            ma_sound_start(&g_bedSound);
            g_bedLoaded = true;
            g_bedCurrentVol = 0.0f;
            LogLine("AMBIENCE BED loaded: " + fs::path(bedPath).filename().string());
        }
    }

    void UnloadAmbience()
    {
        if (g_bedLoaded) { ma_sound_uninit(&g_bedSound); g_bedLoaded = false; }
        for (auto& os : g_oneShots)
        {
            if (os.loaded) { ma_sound_uninit(&os.sound); os.loaded = false; }
        }
    }

    void PlaySpatialClipAt(const std::string& clip, bool enable3D, float sx, float sy, float sz, float finalVol)
    {
        int slot = -1;
        for (int i = 0; i < kOneShotPoolSize; ++i)
        {
            if (g_oneShots[i].loaded && ma_sound_at_end(&g_oneShots[i].sound))
            {
                ma_sound_uninit(&g_oneShots[i].sound);
                g_oneShots[i].loaded = false;
            }
            if (!g_oneShots[i].loaded && slot == -1)
                slot = i;
        }
        if (slot == -1) return;

        if (!g_oneShotLpfReady)
        {
            ma_lpf_node_config lcfg = ma_lpf_node_config_init(
                ma_engine_get_channels(&g_engine),
                ma_engine_get_sample_rate(&g_engine),
                16000.0, 2);
            if (ma_lpf_node_init(ma_engine_get_node_graph(&g_engine), &lcfg, nullptr, &g_oneShotLpf) == MA_SUCCESS)
            {
                ma_node_attach_output_bus(&g_oneShotLpf, 0, ma_engine_get_endpoint(&g_engine), 0);
                g_oneShotLpfReady = true;
            }
        }

        ma_uint32 flags = MA_SOUND_FLAG_DECODE | (enable3D ? 0u : MA_SOUND_FLAG_NO_SPATIALIZATION);
        if (ma_sound_init_from_file(&g_engine, clip.c_str(), flags, nullptr, nullptr, &g_oneShots[slot].sound) != MA_SUCCESS)
            return;

        if (g_oneShotLpfReady)
            ma_node_attach_output_bus(&g_oneShots[slot].sound, 0, &g_oneShotLpf, 0);

        if (enable3D)
        {
            ma_sound_set_position(&g_oneShots[slot].sound, sx, sz, -sy);
            ma_sound_set_min_distance(&g_oneShots[slot].sound, 45.0f);
            ma_sound_set_max_distance(&g_oneShots[slot].sound, 360.0f);
            ma_sound_set_rolloff(&g_oneShots[slot].sound, 0.85f);
        }

        g_oneShots[slot].baseVol = finalVol;
        ma_sound_set_volume(&g_oneShots[slot].sound, std::clamp(finalVol, 0.0f, 1.0f));
        ma_sound_start(&g_oneShots[slot].sound);
        g_oneShots[slot].loaded = true;
    }

    void SpawnSpatialOneShot(const Settings& s, const GameSnapshot& g, bool musicPlaying)
    {
        if (!g_engineReady || !s.ambience.enabled) return;

        // Weight categories by Borough + Time of Day (GTA V realism: mostly smooth distant traffic, rare sirens, very rare gun bursts)
        const auto& bw = s.ambience.borough[static_cast<int>(g.borough)];
        bool isNight = (g.hour >= 22 || g.hour < 6);
        float wTraffic = bw.traffic * (isNight ? 0.65f : 1.35f) * 2.4f;
        float wSirens  = bw.sirens  * (isNight ? 1.15f : 0.70f) * 0.65f;
        float wGuns    = bw.guns    * (isNight ? 1.30f : 0.30f) * 0.45f;

        // High altitude or open water/boat -> much fewer street gunshots/traffic
        if (g.z > 45.0f || g.inBoat)
        {
            wTraffic *= 0.25f;
            wGuns *= 0.10f;
            wSirens *= 0.50f;
        }

        float totalW = wTraffic + wSirens + wGuns;
        if (totalW <= 0.01f) return;

        std::uniform_real_distribution<float> u01(0.0f, 1.0f);
        float r = u01(g_rng) * totalW;
        std::string folder, catName;
        float catVol = 0.25f;
        bool isGunBurst = false;
        if (r < wTraffic)
        {
            folder = s.ambience.trafficPath;
            catName = "TRAFFIC";
            catVol = s.ambience.trafficVolume;
        }
        else if (r < wTraffic + wSirens)
        {
            folder = s.ambience.sirensPath;
            catName = "SIREN";
            catVol = s.ambience.sirensVolume;
        }
        else
        {
            folder = s.ambience.gunsPath;
            catName = "GUN";
            catVol = s.ambience.gunsVolume;
            isGunBurst = true;
        }

        std::string clip = PickTrackFromPath(folder, catName);
        if (clip.empty()) return;

        float angle = u01(g_rng) * 6.2831853f;
        float minD = isGunBurst ? std::max(s.ambience.minDistance, 180.0f) : s.ambience.minDistance;
        float maxD = isGunBurst ? std::max(s.ambience.maxDistance, 300.0f) : s.ambience.maxDistance;
        float dist = minD + u01(g_rng) * std::max(10.0f, maxD - minD);
        float sx = g.x + std::cos(angle) * dist;
        float sy = g.y + std::sin(angle) * dist;
        float sz = g.z + (u01(g_rng) - 0.5f) * 8.0f;

        float interiorScale = 1.0f - g.interiorBlend * (1.0f - s.ambience.interiorVolumeMult);
        float cabinScale = g.inClosedCar ? s.ambience.carCabinVolumeMult : 1.0f;
        float phoneScale = g.phoneOpen ? s.ambience.phoneDuckMult : 1.0f;
        float duckScale = musicPlaying ? s.ambience.duckDuringMusic : 1.0f;
        float finalVol = std::clamp(catVol * s.ambience.masterVolume * interiorScale * cabinScale * phoneScale * duckScale, 0.0f, 1.0f);

        PlaySpatialClipAt(clip, s.ambience.enable3D, sx, sy, sz, finalVol);

        // Realistic distant shootout burst (2-4 shots from the exact same far 3D point)
        if (isGunBurst)
        {
            std::uniform_int_distribution<int> shotsDist(1, 3);
            std::uniform_int_distribution<int> gapDist(150, 290);
            g_burstRemaining = shotsDist(g_rng);
            g_burstClipPath = clip;
            g_burstX = sx; g_burstY = sy; g_burstZ = sz;
            g_burstVol = finalVol;
            g_nextBurstShotAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(gapDist(g_rng));
        }
    }

    void WorkerLoop()
    {
        using clock = std::chrono::steady_clock;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

        if (ma_engine_init(nullptr, &g_engine) == MA_SUCCESS)
        {
            g_engineReady = true;
            LogLine("miniaudio initialized");
        }
        else
        {
            LogLine("ERROR: Failed to initialize miniaudio engine.");
            return;
        }

        // Pattern scan GTA IV 1.2.0.59 globals (retry briefly while game initializes)
        for (int attempt = 0; attempt < 25 && g_running.load(); ++attempt)
        {
            if (!g_pCutsceneState)
                if (auto* p = FindPattern("83 3D ? ? ? ? ? 75 ? 83 F8 ? 75 ? F3 0F 10 05 ? ? ? ? EB"))
                    g_pCutsceneState = *reinterpret_cast<uint32_t**>(p + 2);
            if (!g_pMenuActive)
                if (auto* p = FindPattern("80 3D ? ? ? ? ? 74 4B E8 ? ? ? ? 84 C0"))
                    g_pMenuActive = *reinterpret_cast<bool**>(p + 2);
            if (!g_pLoadscreenShown)
                if (auto* p = FindPattern("80 3D ? ? ? ? ? 53 56 8A FA"))
                    g_pLoadscreenShown = *reinterpret_cast<uint8_t**>(p + 2);
            if (!g_pMusicVolumePref)
            {
                if (auto* p = FindPattern("66 0F 6E 05 ? ? ? ? 83 3D ? ? ? ? 01"))
                    g_pMusicVolumePref = *reinterpret_cast<int32_t**>(p + 4);
                else if (auto* p2 = FindPattern("C7 05 ? ? ? ? 09 00 00 00 C7 05 ? ? ? ?"))
                    g_pMusicVolumePref = *reinterpret_cast<int32_t**>(p2 + 2);
            }
            if (!g_pPlayerInFocus || !g_ppPlayers)
            {
                if (auto* p = FindPattern("8B 44 24 04 85 C0 75 18 A1"))
                {
                    g_pPlayerInFocus = *reinterpret_cast<int32_t**>(p + 9);
                    g_ppPlayers = *reinterpret_cast<uintptr_t**>(p + 21);
                    g_offPlayerPed = *reinterpret_cast<uint32_t*>(p + 34);
                }
            }
            if (auto* pVeh = FindPattern("8B 44 24 04 85 C0 75 15 A1 ? ? ? ? 83 F8 FF 75 04 33 C0 EB 07"))
            {
                g_offInVehFlags = *reinterpret_cast<uint32_t*>(pVeh + 41);
                g_offPedVehicle = *reinterpret_cast<uint32_t*>(pVeh + 50);
            }
            if (!g_pInteriorBlend)
                if (auto* p = FindPattern("F3 0F 11 05 ? ? ? ? F3 0F 10 4F"))
                    g_pInteriorBlend = *reinterpret_cast<float**>(p + 4);
            if (!g_pRain)
                if (auto* p = FindPattern("F3 0F 11 05 ? ? ? ? E8 ? ? ? ? 84 C0 74 15 E8 ? ? ? ? 84 C0"))
                    g_pRain = *reinterpret_cast<float**>(p + 4);
            if (!g_pClockHours)
                if (auto* p = FindPattern("A3 ? ? ? ? 8B 44 24 ? A3 ? ? ? ? 8B 44 24 ? A3 ? ? ? ? A1"))
                    g_pClockHours = *reinterpret_cast<uint8_t**>(p + 1);
            if (!g_pRadioStationRaw)
                if (auto* p = FindPattern("A1 ? ? ? ? 83 F8 18 7C 06 B8 10 00 00 00 C3"))
                    g_pRadioStationRaw = *reinterpret_cast<int32_t**>(p + 1);
            if (!g_pPhoneDisplay)
                if (auto* p = FindPattern("C6 05 ? ? ? ? ? C6 05 ? ? ? ? ? C7 05 ? ? ? ? ? ? ? ? 8B 01"))
                    g_pPhoneDisplay = *reinterpret_cast<bool**>(p + 2);
            if (!g_pScriptConvObj)
                if (auto* p = FindPattern("B9 ? ? ? ? E8 ? ? ? ? 84 C0 74 11 B9 ? ? ? ? E8 ? ? ? ? 84 C0 75 03 B0 01 C3 32 C0 C3"))
                    g_pScriptConvObj = *reinterpret_cast<const uint8_t* const*>(p + 1);
            if (!g_pWantedHudIdx || !g_ppWantedHudArr)
            {
                if (auto* p = FindPattern("8B 0D ? ? ? ? 53 8B 0C 8D ? ? ? ? 32 DB"))
                {
                    g_pWantedHudIdx = *reinterpret_cast<int32_t**>(p + 2);
                    g_ppWantedHudArr = *reinterpret_cast<uintptr_t**>(p + 10);
                }
            }

            if (g_pCutsceneState && g_pMenuActive && g_pPlayerInFocus && g_ppPlayers && g_pMusicVolumePref)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }

        LogLine(std::string("Pattern scan: cs=") + (g_pCutsceneState ? "OK" : "MISS") +
                " menu=" + (g_pMenuActive ? "OK" : "MISS") +
                " load=" + (g_pLoadscreenShown ? "OK" : "MISS") +
                " players=" + (g_ppPlayers ? "OK" : "MISS") +
                " interior=" + (g_pInteriorBlend ? "OK" : "MISS") +
                " rain=" + (g_pRain ? "OK" : "MISS") +
                " clock=" + (g_pClockHours ? "OK" : "MISS") +
                " radio=" + (g_pRadioStationRaw ? "OK" : "MISS") +
                " phone=" + (g_pPhoneDisplay ? "OK" : "MISS") +
                " conv=" + (g_pScriptConvObj ? "OK" : "MISS") +
                " flash=" + (g_ppWantedHudArr ? "OK" : "MISS") +
                " musicVol=" + (g_pMusicVolumePref ? "OK" : "MISS"));

        bool prevReload = false, prevToggle = false;
        bool mutedByUser = false;
        bool wasPaused = false;
        bool wasMenuActive = false;
        clock::time_point pausedAt{};

        bool flightLatched = false;
        clock::time_point flightQualifyStart{};
        bool flightQualifying = false;

        int lastNonZeroWanted = 0;
        clock::time_point wantedClearTime{};
        bool wantedClearing = false;

        bool combatActive = false;
        std::vector<clock::time_point> shotBursts;
        clock::time_point lastShotBurstAt{};
        clock::time_point lastShotSeenAt{};

        auto nextOneShotAt = clock::now() + std::chrono::milliseconds(5000);
        float prevX = 0.0f, prevY = 0.0f, prevZ = 0.0f;
        bool hasPrevPos = false;
        auto prevPosTime = clock::now();
        float smoothedSpeed = 0.0f;

        int lastLoggedWanted = -1;
        bool lastLoggedVeh = false;
        clock::time_point musicRetryAfter{};
        clock::time_point bedRetryAfter{};

        while (g_running.load())
        {
            Settings s;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                s = g_settings;
            }

            if (auto* cd = g_coord.Data())
                InterlockedExchange(&cd->liveHeartbeat, static_cast<LONG>(GetTickCount()));

            bool focused = IsGameWindowFocused();

            // Hot-reload INI (F11) - also live-switches active track if Track= changed
            bool reloadDown = focused && ((GetAsyncKeyState(s.reloadKey) & 0x8000) != 0);
            if (reloadDown && !prevReload)
            {
                LogLine("Hot-reloading LibertyLiveAudio.ini (F11)...");
                LoadConfig();
                {
                    std::lock_guard<std::mutex> lock(g_mutex);
                    s = g_settings;
                }
                if (g_currentMode != MusicMode::None)
                {
                    LayerConfig refreshed{};
                    if (g_currentMode == MusicMode::WantedTier1) refreshed = s.wanted[0];
                    else if (g_currentMode == MusicMode::WantedTier2) refreshed = s.wanted[1];
                    else if (g_currentMode == MusicMode::WantedTier3) refreshed = s.wanted[2];
                    else if (g_currentMode == MusicMode::Combat) refreshed = s.combat;
                    else if (g_currentMode == MusicMode::Flight) refreshed = s.flight;
                    bool wantsStems = (!refreshed.stemLowPath.empty() && !refreshed.stemMidPath.empty() && !refreshed.stemHighPath.empty());
                    std::string refStemKey = wantsStems
                        ? ToLower(ResolvePath(refreshed.stemLowPath) + "|" + ResolvePath(refreshed.stemMidPath) + "|" + ResolvePath(refreshed.stemHighPath))
                        : std::string{};
                    bool trackChanged = (wantsStems != g_stemMode) ||
                        (wantsStems ? (refStemKey != g_activeStemKey) : (ToLower(ResolvePath(refreshed.trackPath)) != ToLower(g_activeTrackPath)));
                    if (!refreshed.enabled || trackChanged)
                        BeginMusicFadeOut(800, refreshed.enabled ? g_currentMode : MusicMode::None);
                    else
                        g_activeLayerCfg = refreshed;
                }
            }
            prevReload = reloadDown;

            // Live mute toggle (F12)
            bool toggleDown = focused && ((GetAsyncKeyState(s.toggleKey) & 0x8000) != 0);
            if (toggleDown && !prevToggle)
            {
                mutedByUser = !mutedByUser;
                LogLine(std::string("User mute toggle (F12): ") + (mutedByUser ? "MUTED" : "ACTIVE"));
                if (mutedByUser) SetGameMusicMuted(false);
            }
            prevToggle = toggleDown;

            GameSnapshot g = ReadGameSnapshot();
            auto now = clock::now();

            // Priority 1: Cutscene / CutsceneScoreIV (including LingerAfterEndMs)
            bool priority1Cutscene = g.inCutscene || g_coord.IsCutsceneScoreActive();

            // Pause Menu PREF_MUSIC_VOLUME protection (identical to CutsceneScoreIV)
            if (g.menuActive != wasMenuActive)
            {
                // Pause/resume active 3D world one-shots when opening/closing ESC menu (music stays softly muffled)
                for (auto& os : g_oneShots)
                {
                    if (!os.loaded) continue;
                    if (g.menuActive) ma_sound_stop(&os.sound);
                    else if (!ma_sound_at_end(&os.sound)) ma_sound_start(&os.sound);
                }
                if (g.menuActive)
                {
                    if (g_gameMusicMutedByUs || g_targetGameMusicVol >= 0)
                        RestoreGameMusicImmediate();
                }
                else if (!g_coord.IsCutsceneMutingRadio())
                {
                    int32_t newPref = -1;
                    if (g_pMusicVolumePref && SafeRead(g_pMusicVolumePref, newPref) && newPref >= 0 && newPref <= 10)
                    {
                        if (g_gameMusicMutedByUs)
                        {
                            g_savedGameMusicVol = newPref;
                            g_coord.SetSharedSavedMusicVol(newPref);
                            if (newPref > 0) { g_targetGameMusicVol = 0; g_lastRadioStep = now; }
                            else { g_gameMusicMutedByUs = false; g_targetGameMusicVol = -1; }
                        }
                        else if (g_targetGameMusicVol >= 0)
                        {
                            g_savedGameMusicVol = newPref;
                            g_targetGameMusicVol = -1;
                        }
                    }
                    // Prevent ESC Music Volume 0->9 slider toggle from waking car radio and tripping radio override
                    if (g_currentMode != MusicMode::None && g.inVehicle && !g_userOverrodeRadio && g_activeLayerCfg.muteGameMusic)
                    {
                        TurnOffCarRadioOnce();
                        g_radioSecondOffPending = true;
                        g_radioSecondOffAt = now + std::chrono::milliseconds(1100);
                        g_radioGraceUntil = now + std::chrono::milliseconds(2200);
                    }
                }
                wasMenuActive = g.menuActive;
            }

            // Savegame / Loading Screen guard: cleanly reset all open-world state so new saves start fresh
            if (g.loading)
            {
                if (g_currentMode != MusicMode::None || g_musicALoaded)
                {
                    LogLine("LOADING SCREEN DETECTED -> Resetting open-world audio state cleanly.");
                    UnloadMusic();
                }
                g_burstRemaining = 0;
                flightLatched = false;
                flightQualifying = false;
                lastNonZeroWanted = 0;
                wantedClearing = false;
                combatActive = false;
                shotBursts.clear();
                hasPrevPos = false;
                smoothedSpeed = 0.0f;
            }

            bool hardPause = !s.enabled || mutedByUser || g.loading || (s.pauseOnFocusLoss && !focused) || (g.menuActive && !s.pauseMenuMuffle);
            if (hardPause != wasPaused)
            {
                if (hardPause)
                {
                    pausedAt = now;
                }
                else
                {
                    auto pauseDur = now - pausedAt;
                    g_fadeInStart += pauseDur;
                    g_fadeOutStart += pauseDur;
                    g_xfadeStart += pauseDur;
                    g_nextBurstShotAt += pauseDur;
                    nextOneShotAt += pauseDur;
                    wantedClearTime += pauseDur;
                    flightQualifyStart += pauseDur;
                }
                PauseAllAudio(hardPause);
                wasPaused = hardPause;
            }

            if (!g.menuActive)
                UpdateGameMusicEase(now, false);

            if (hardPause || !g.valid)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(s.pollMs));
                continue;
            }

            // Update 3D audio listener to player position + heading
            if (s.ambience.enable3D)
            {
                ma_engine_listener_set_position(&g_engine, 0, g.x, g.z, -g.y);
                ma_engine_listener_set_direction(&g_engine, 0, g.fwdX, g.fwdZ, -g.fwdY);
                ma_engine_listener_set_world_up(&g_engine, 0, 0.0f, 1.0f, 0.0f);
            }

            if (s.logEvents && g.wantedLevel != lastLoggedWanted)
            {
                LogLine("STATE: WantedLevel " + std::to_string(lastLoggedWanted) + " -> " + std::to_string(g.wantedLevel) +
                        " (inVeh=" + std::to_string(g.inVehicle) + " cs=" + std::to_string(priority1Cutscene) + ")");
                lastLoggedWanted = g.wantedLevel;
            }
            if (s.logEvents && g.inVehicle != lastLoggedVeh)
            {
                LogLine("STATE: inVehicle -> " + std::to_string(g.inVehicle) + " (type=" + std::to_string(g.vehicleType) +
                        " radioOn=" + std::to_string(g.carRadioOn) + ")");
                lastLoggedVeh = g.inVehicle;
            }

            // Determine Flight state with hysteresis + enter delay
            if (g.inHeliOrPlane && g.z >= s.flight.minAltitudeZ)
            {
                if (!flightLatched)
                {
                    if (!flightQualifying) { flightQualifying = true; flightQualifyStart = now; }
                    else if (std::chrono::duration_cast<std::chrono::milliseconds>(now - flightQualifyStart).count() >= s.flight.enterDelayMs)
                        flightLatched = true;
                }
            }
            else if (!g.inHeliOrPlane || g.z < s.flight.exitAltitudeZ)
            {
                flightLatched = false;
                flightQualifying = false;
            }

            // Determine Wanted state with brief exit grace - IMMEDIATELY clear on Wasted/Busted so hospital never restarts
            int effectiveWanted = g.wantedLevel;
            if (g.isWastedOrBusted)
            {
                effectiveWanted = 0;
                lastNonZeroWanted = 0;
                wantedClearing = false;
                combatActive = false;
                shotBursts.clear();
                g_musicCooldownUntil = now + std::chrono::milliseconds(4500);
            }
            else if (g.wantedLevel > 0)
            {
                lastNonZeroWanted = g.wantedLevel;
                wantedClearing = false;
            }
            else if (lastNonZeroWanted > 0)
            {
                if (!wantedClearing) { wantedClearing = true; wantedClearTime = now; }
                auto sinceClear = std::chrono::duration_cast<std::chrono::milliseconds>(now - wantedClearTime).count();
                if (sinceClear < s.wantedExitDelayMs)
                    effectiveWanted = lastNonZeroWanted;
                else
                {
                    lastNonZeroWanted = 0;
                    wantedClearing = false;
                }
            }

            // Compute real-time player speed (m/s) for GTA V open-air wind rush
            if (hasPrevPos)
            {
                float dtSec = std::chrono::duration<float>(now - prevPosTime).count();
                if (dtSec > 0.005f && dtSec < 1.0f)
                {
                    float dx = g.x - prevX, dy = g.y - prevY, dz = g.z - prevZ;
                    float instSpeed = std::sqrt(dx * dx + dy * dy + dz * dz) / dtSec;
                    if (instSpeed < 120.0f) // ignore teleports/load jumps
                        smoothedSpeed += (instSpeed - smoothedSpeed) * 0.15f;
                }
            }
            prevX = g.x; prevY = g.y; prevZ = g.z;
            prevPosTime = now;
            hasPrevPos = true;
            g.speedMps = smoothedSpeed;

            // Universal Sustained-Combat Detector (covers all ~88 GTA IV missions with 0-star gunfights)
            if (s.combat.enabled && !priority1Cutscene && !g.isWastedOrBusted)
            {
                if (g.isShooting)
                {
                    lastShotSeenAt = now;
                    if (shotBursts.empty() || std::chrono::duration_cast<std::chrono::milliseconds>(now - lastShotBurstAt).count() >= 450)
                    {
                        shotBursts.push_back(now);
                        lastShotBurstAt = now;
                    }
                }
                // Prune bursts older than windowMs
                while (!shotBursts.empty() &&
                       std::chrono::duration_cast<std::chrono::milliseconds>(now - shotBursts.front()).count() > s.combat.windowMs)
                {
                    shotBursts.erase(shotBursts.begin());
                }
                if (!combatActive && static_cast<int>(shotBursts.size()) >= s.combat.minBursts)
                {
                    combatActive = true;
                }
                else if (combatActive &&
                         std::chrono::duration_cast<std::chrono::milliseconds>(now - lastShotSeenAt).count() >= s.combat.clearDelayMs)
                {
                    combatActive = false;
                    shotBursts.clear();
                }
            }
            else
            {
                combatActive = false;
                shotBursts.clear();
            }

            // STRICT PRIORITY HIERARCHY:
            //   1. Cutscene / Mission Score (CutsceneScoreIV + Linger + Escalation) or Wasted/Busted -> SILENCE
            //   2. Police / Wanted Score (1-2* / 3-4* / 5-6*, with Flashing-Stars Evading LPF)
            //   2.5 Universal Sustained Gunfight Score (0-star scripted mission shootouts)
            //   3. Flight / Helicopter Score
            //   4. Living World Ambience (3D spatial + cabin muffling + wind rush + phone duck)
            MusicMode desiredMode = MusicMode::None;
            if (!priority1Cutscene && !g.isWastedOrBusted)
            {
                if (effectiveWanted >= 5 && s.wanted[2].enabled) desiredMode = MusicMode::WantedTier3;
                else if (effectiveWanted >= 3 && s.wanted[1].enabled) desiredMode = MusicMode::WantedTier2;
                else if (effectiveWanted >= 1 && s.wanted[0].enabled) desiredMode = MusicMode::WantedTier1;
                else if (combatActive && s.combat.enabled) desiredMode = MusicMode::Combat;
                else if (flightLatched && s.flight.enabled) desiredMode = MusicMode::Flight;
            }

            // GTA V-style Native Car Radio Control (ZERO hardcoded keys, works on Mouse/Keyboard/Controller):
            // PREF_MUSIC_VOLUME stays untouched so GTA IV's radio wheel is ALWAYS unlocked.
            // Entering a vehicle during Wanted/Flight sets car radio to OFF (255) once;
            // if the player spins the radio wheel to ANY station -> score smoothly fades out
            // Turning radio OFF or exiting vehicle -> score smoothly fades back in
            if (!g.inVehicle)
            {
                if (g_userOverrodeRadio)
                {
                    g_userOverrodeRadio = false;
                    if (s.logEvents) LogLine("SMART RADIO: Exited vehicle -> resuming open-world score.");
                }
                g_radioSecondOffPending = false;
                g_wasInVeh = false;
            }
            else
            {
                if (!g_wasInVeh)
                {
                    g_wasInVeh = true;
                    g_userOverrodeRadio = false;
                    if (g_currentMode != MusicMode::None && g_activeLayerCfg.muteGameMusic)
                    {
                        TurnOffCarRadioOnce();
                        g_radioSecondOffPending = true;
                        g_radioSecondOffAt = now + std::chrono::milliseconds(1100);
                        g_radioGraceUntil = now + std::chrono::milliseconds(2200);
                        if (s.logEvents) LogLine("SMART RADIO: Entered vehicle during score -> car radio set to OFF (2-stage boot guard, wheel unlocked).");
                    }
                }
                else
                {
                    if (g_radioSecondOffPending && now >= g_radioSecondOffAt)
                    {
                        g_radioSecondOffPending = false;
                        if (g_currentMode != MusicMode::None && g_activeLayerCfg.muteGameMusic)
                            TurnOffCarRadioOnce();
                    }
                    if (now >= g_radioGraceUntil)
                    {
                        if (g.carRadioOn && !g_userOverrodeRadio)
                        {
                            g_userOverrodeRadio = true;
                            if (s.logEvents) LogLine("SMART RADIO: Player tuned radio -> smoothly yielding score.");
                        }
                        else if (!g.carRadioOn && g_userOverrodeRadio)
                        {
                            g_userOverrodeRadio = false;
                            if (s.logEvents) LogLine("SMART RADIO: Player turned radio OFF -> resuming tension score.");
                        }
                    }
                }
            }

            // Dynamic music scale: radio override, pause muffle, phone duck, evading, movement energy
            bool isWantedMode = (g_currentMode == MusicMode::WantedTier1 || g_currentMode == MusicMode::WantedTier2 || g_currentMode == MusicMode::WantedTier3);
            bool isEvading = isWantedMode && g.wantedFlashing;
            float targetDynScale = 1.0f;
            if (g_currentMode != MusicMode::None && g_userOverrodeRadio)
                targetDynScale = 0.0f;
            else
            {
                if (g_currentMode != MusicMode::None && g_activeLayerCfg.respectCarRadio && !g_activeLayerCfg.muteGameMusic && g.inVehicle && g.carRadioOn)
                    targetDynScale *= g_activeLayerCfg.carRadioDuckMult;
                if (g.menuActive && s.pauseMenuMuffle)
                    targetDynScale *= s.pauseMenuVolumeMult;
                else
                {
                    if (isEvading) targetDynScale *= s.evadingVolumeMult;
                    if (g.phoneOpen) targetDynScale *= s.phoneMusicDuckMult;
                    if (g.inConversation) targetDynScale *= s.dialogueMusicDuckMult;
                    // subtle movement energy coupling (calmer when stationary, fuller at chase speed)
                    if (isWantedMode && !isEvading)
                    {
                        float moveEnergy = 0.88f + std::clamp(g.speedMps / 28.0f, 0.0f, 1.0f) * 0.16f;
                        targetDynScale *= moveEnergy;
                    }
                }
            }
            g_musicDynamicScale += (targetDynScale - g_musicDynamicScale) * 0.10f;

            // Dynamic Pitch / Slow-Up
            if (g_currentMode != MusicMode::None)
            {
                float targetPitch = g_activeLayerCfg.pitch;
                if (g_fadeOutActive)
                {
                    if (g_fadeOutWasWasted) targetPitch = s.wastedFadePitch;
                    else if (g_pendingModeAfterFade == MusicMode::None && isWantedMode) targetPitch = s.escapeFadePitch;
                }
                else if (isEvading)
                {
                    targetPitch *= s.evadingPitchMult;
                }
                targetPitch = std::clamp(targetPitch, 0.55f, 1.25f);
                if (std::fabs(targetPitch - g_musicCurrentPitch) > 0.001f)
                {
                    float rate = g_fadeOutWasWasted ? 0.07f : 0.035f;
                    g_musicCurrentPitch += (targetPitch - g_musicCurrentPitch) * rate;
                    if (g_musicALoaded) ma_sound_set_pitch(&g_musicA, g_musicCurrentPitch);
                    if (g_musicBLoaded) ma_sound_set_pitch(&g_musicB, g_musicCurrentPitch);
                    if (g_stemMode)
                    {
                        for (int i = 0; i < 3; ++i)
                            if (g_stemLoaded[i]) ma_sound_set_pitch(&g_stems[i], g_musicCurrentPitch);
                    }
                }
            }

            // In-game Mix Glue LPF: sits music behind SFX, muffles in interiors, phone, evading, and ESC menu
            if (g_musicLpfReady && g_currentMode != MusicMode::None)
            {
                float baseCut = (g_activeLayerCfg.lowPassHz > 0.0f)
                    ? std::min(g_activeLayerCfg.lowPassHz, s.musicWorldLowPassHz)
                    : s.musicWorldLowPassHz;
                float intCut = baseCut * (1.0f - g.interiorBlend) + std::min(baseCut, s.interiorMusicLowPassHz) * g.interiorBlend;
                float targetMusicCut = intCut;
                if (g.menuActive && s.pauseMenuMuffle)
                    targetMusicCut = std::min(targetMusicCut, s.pauseMenuLowPassHz);
                else if (g_fadeOutActive && g_fadeOutWasWasted)
                    targetMusicCut = std::min(targetMusicCut, s.wastedLowPassHz);
                else
                {
                    if (isEvading) targetMusicCut = std::min(targetMusicCut, s.evadingLowPassHz);
                    if (g.phoneOpen) targetMusicCut = std::min(targetMusicCut, s.phoneMusicLowPassHz);
                    if (g.inConversation) targetMusicCut = std::min(targetMusicCut, s.dialogueMusicLowPassHz);
                }
                if (std::fabs(targetMusicCut - g_musicCurrentCutoff) > 30.0f)
                {
                    g_musicCurrentCutoff += (targetMusicCut - g_musicCurrentCutoff) * 0.12f;
                    ma_lpf_config lc = ma_lpf_config_init(ma_format_f32, ma_engine_get_channels(&g_engine),
                        ma_engine_get_sample_rate(&g_engine), static_cast<double>(g_musicCurrentCutoff), 2);
                    ma_lpf_node_reinit(&lc, &g_musicLpf);
                }
            }

            // Transition MusicMode smoothly (Same-track intensity morph OR Ease-Out -> Ease-In)
            if (desiredMode != g_currentMode)
            {
                // Check if desiredMode uses the exact same track -> GTA V-style seamless in-place stem escalation
                LayerConfig nextCfg{};
                bool hasNext = false;
                if (desiredMode == MusicMode::WantedTier1) { nextCfg = s.wanted[0]; hasNext = true; }
                else if (desiredMode == MusicMode::WantedTier2) { nextCfg = s.wanted[1]; hasNext = true; }
                else if (desiredMode == MusicMode::WantedTier3) { nextCfg = s.wanted[2]; hasNext = true; }
                else if (desiredMode == MusicMode::Combat) { nextCfg = s.combat; hasNext = true; }
                else if (desiredMode == MusicMode::Flight) { nextCfg = s.flight; hasNext = true; }

                std::string nextStemKey = (!nextCfg.stemLowPath.empty() && !nextCfg.stemMidPath.empty() && !nextCfg.stemHighPath.empty())
                    ? ToLower(ResolvePath(nextCfg.stemLowPath) + "|" + ResolvePath(nextCfg.stemMidPath) + "|" + ResolvePath(nextCfg.stemHighPath))
                    : std::string{};
                bool sameTrackMorph = (g_currentMode != MusicMode::None && hasNext && !g_fadeOutActive && (
                    (g_stemMode && !nextStemKey.empty() && nextStemKey == g_activeStemKey) ||
                    (g_stemMode && !nextCfg.stemPool.empty() && (desiredMode == MusicMode::WantedTier3 && g_currentMode == MusicMode::WantedTier2) &&
                        std::any_of(nextCfg.stemPool.begin(), nextCfg.stemPool.end(), [&](const StemPoolEntry& e) {
                            std::string d = ResolvePath(e.dir);
                            return ToLower(d + "\\stem_low_bass.wav|" + d + "\\stem_mid_pulse.wav|" + d + "\\stem_high_drums.wav") == g_activeStemKey;
                        })) ||
                    (!g_stemMode && !g_activeTrackPath.empty() && ToLower(ResolvePath(nextCfg.trackPath)) == ToLower(g_activeTrackPath))));

                if (sameTrackMorph)
                {
                    g_currentMode = desiredMode;
                    g_activeLayerCfg = nextCfg;
                    if (nextCfg.loopEndMs > 0) g_computedLoopEndMs = nextCfg.loopEndMs;
                    if (s.logEvents)
                        LogLine(std::string("MUSIC ESCALATE [") + ModeName(desiredMode) + "] (same track)");
                }
                else if (g_currentMode == MusicMode::None)
                {
                    bool urgentWanted = (desiredMode == MusicMode::WantedTier2 || desiredMode == MusicMode::WantedTier3 || desiredMode == MusicMode::Combat);
                    bool cooldownReady = urgentWanted || (now >= g_musicCooldownUntil);
                    if (cooldownReady && now >= musicRetryAfter)
                    {
                        float initScale = 1.0f;
                        if (hasNext && nextCfg.respectCarRadio && !nextCfg.muteGameMusic && g.inVehicle && g.carRadioOn)
                            initScale = nextCfg.carRadioDuckMult;
                        if (!StartMusicMode(desiredMode, s, g, initScale))
                            musicRetryAfter = now + std::chrono::seconds(3); // backoff against corrupt/missing file spam
                    }
                }
                else if (!g_fadeOutActive && !g_outroActive)
                {
                    bool cleanExitToNone = (desiredMode == MusicMode::None && !g.isWastedOrBusted && !priority1Cutscene);
                    if (cleanExitToNone && TryStartMusicOutro(s, now))
                    {
                        // Playing real track outro to completion
                    }
                    else
                    {
                        g_fadeOutWasWasted = g.isWastedOrBusted;
                        int outMs = g.isWastedOrBusted ? 1400 : (priority1Cutscene ? 850 : g_activeLayerCfg.fadeOutMs);
                        BeginMusicFadeOut(outMs, desiredMode);
                    }
                }
                else if (g_outroActive && (g.isWastedOrBusted || priority1Cutscene || desiredMode != MusicMode::None))
                {
                    // Interrupt outro immediately if a cutscene, death, or new wanted/flight tier begins
                    g_outroActive = false;
                    g_fadeOutWasWasted = g.isWastedOrBusted;
                    int outMs = g.isWastedOrBusted ? 1000 : 750;
                    BeginMusicFadeOut(outMs, desiredMode);
                }
                else if (g_fadeOutActive)
                {
                    // Update pending target while already fading out
                    if (g.isWastedOrBusted) g_fadeOutWasWasted = true;
                    g_pendingModeAfterFade = desiredMode;
                }
            }
            else if (g_fadeOutActive && desiredMode == g_currentMode && desiredMode != MusicMode::None)
            {
                // Desired mode came back while fading out -> smoothly resume
                g_fadeOutActive = false;
                g_fadeInActive = true;
                g_fadeInStart = now;
                g_fadeInDurationMs = 900;
                g_fadeInTargetVol = std::clamp(g_activeLayerCfg.volume * GetEffectiveMusicMaster(s) * g_musicDynamicScale, 0.0f, 1.0f);
                if (g_activeLayerCfg.muteGameMusic) SetGameMusicMuted(true);
            }

            // Smooth software Ease-In / Live Multi-Stem GTA V Mixing
            if (g_stemMode && !g_fadeOutActive)
            {
                float fadeInMult = 1.0f;
                if (g_fadeInActive)
                {
                    auto el = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_fadeInStart).count();
                    float p = std::clamp(static_cast<float>(el) / static_cast<float>(g_fadeInDurationMs), 0.0f, 1.0f);
                    fadeInMult = p * p * (3.0f - 2.0f * p);
                    if (p >= 1.0f) g_fadeInActive = false;
                }

                // Organic anti-fatigue breathing wave (~34s period) so long chases stay fresh and alive
                float secActive = std::chrono::duration<float>(now - g_stemStartTime).count();
                float breathMid = 0.88f + 0.12f * std::sin(secActive * 0.185f);
                float breathHi  = 0.78f + 0.22f * std::sin(secActive * 0.24f + 1.1f);
                float speedBoost = std::clamp((g.speedMps - 8.0f) / 25.0f, 0.0f, 0.40f);

                float tgt[3] = {
                    g_activeLayerCfg.stemLowGain,
                    isEvading ? (g_activeLayerCfg.stemMidGain * 0.18f) : (g_activeLayerCfg.stemMidGain * breathMid),
                    isEvading ? 0.0f : std::clamp((g_activeLayerCfg.stemHighGain + speedBoost * (g_activeLayerCfg.stemHighGain > 0.05f ? 0.6f : 0.0f)) * breathHi, 0.0f, 1.25f)
                };
                float baseVol = std::clamp(g_activeLayerCfg.volume * GetEffectiveMusicMaster(s) * g_musicDynamicScale * fadeInMult, 0.0f, 1.0f);
                for (int i = 0; i < 3; ++i)
                {
                    g_stemCurGain[i] += (tgt[i] - g_stemCurGain[i]) * 0.05f;
                    if (g_stemLoaded[i])
                        ma_sound_set_volume(&g_stems[i], std::clamp(baseVol * g_stemCurGain[i], 0.0f, 1.0f));
                }
            }
            else if (g_fadeInActive && !g_fadeOutActive)
            {
                auto el = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_fadeInStart).count();
                float p = std::clamp(static_cast<float>(el) / static_cast<float>(g_fadeInDurationMs), 0.0f, 1.0f);
                float eased = p * p * (3.0f - 2.0f * p);
                float curTarget = std::clamp(g_activeLayerCfg.volume * GetEffectiveMusicMaster(s) * g_musicDynamicScale, 0.0f, 1.0f);
                SetMusicVoiceVol(g_activeVoice, curTarget * eased);
                if (p >= 1.0f) g_fadeInActive = false;
            }
            else if (g_currentMode != MusicMode::None && !g_fadeOutActive && !g_xfadeActive)
            {
                // Smoothly morph live volume for tier escalation, evading duck, phone duck & radio override
                float targetLive = std::clamp(g_activeLayerCfg.volume * GetEffectiveMusicMaster(s) * g_musicDynamicScale, 0.0f, 1.0f);
                float nextVol = g_voiceVol[g_activeVoice] + (targetLive - g_voiceVol[g_activeVoice]) * 0.08f;
                SetMusicVoiceVol(g_activeVoice, nextVol);
            }

            // Smooth software Ease-Out (with GTA V staggered stem drop: Drums -> Mid -> Bass)
            if (g_fadeOutActive)
            {
                auto el = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_fadeOutStart).count();
                float p = std::clamp(static_cast<float>(el) / static_cast<float>(g_fadeOutDurationMs), 0.0f, 1.0f);
                float easedOut = 1.0f - (p * p * (3.0f - 2.0f * p));
                if (g_stemMode)
                {
                    // Staggered drop: High drops by p=0.45, Mid by p=0.72, Low dissolves all the way to p=1.0
                    float pHi  = std::clamp(p / 0.45f, 0.0f, 1.0f);
                    float pMid = std::clamp(p / 0.72f, 0.0f, 1.0f);
                    float e[3] = {
                        easedOut,
                        1.0f - (pMid * pMid * (3.0f - 2.0f * pMid)),
                        1.0f - (pHi  * pHi  * (3.0f - 2.0f * pHi))
                    };
                    for (int i = 0; i < 3; ++i)
                        if (g_stemLoaded[i]) ma_sound_set_volume(&g_stems[i], g_stemFadeStartVol[i] * e[i]);
                }
                else
                {
                    SetMusicVoiceVol(0, g_fadeOutStartVol[0] * easedOut);
                    SetMusicVoiceVol(1, g_fadeOutStartVol[1] * easedOut);
                }
                if (p >= 1.0f)
                {
                    MusicMode nextM = g_pendingModeAfterFade;
                    g_pendingModeAfterFade = MusicMode::None;
                    UnloadMusic();
                    if (nextM == MusicMode::None && s.musicCooldownMs > 0)
                        g_musicCooldownUntil = now + std::chrono::milliseconds(s.musicCooldownMs);
                    if (nextM != MusicMode::None && nextM == desiredMode)
                    {
                        float initScale = 1.0f;
                        LayerConfig nc{};
                        if (nextM == MusicMode::WantedTier1) nc = s.wanted[0];
                        else if (nextM == MusicMode::WantedTier2) nc = s.wanted[1];
                        else if (nextM == MusicMode::WantedTier3) nc = s.wanted[2];
                        else if (nextM == MusicMode::Combat) nc = s.combat;
                        else if (nextM == MusicMode::Flight) nc = s.flight;
                        if (nc.respectCarRadio && !nc.muteGameMusic && g.inVehicle && g.carRadioOn)
                            initScale = nc.carRadioDuckMult;
                        StartMusicMode(nextM, s, g, initScale);
                    }
                }
            }

            // Equal-Power Crossfade Loop (cos^2 + sin^2 = 1)
            if (g_xfadeActive && !g_fadeOutActive)
            {
                auto el = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_xfadeStart).count();
                float p = std::clamp(static_cast<float>(el) / static_cast<float>(g_xfadeDurationMs), 0.0f, 1.0f);
                constexpr float kHalfPi = 1.57079632679f;
                int prevIdx = (g_activeVoice == 0) ? 1 : 0;
                float curTarget = std::clamp(g_activeLayerCfg.volume * GetEffectiveMusicMaster(s) * g_musicDynamicScale, 0.0f, 1.0f);
                SetMusicVoiceVol(g_activeVoice, curTarget * std::sin(p * kHalfPi));
                SetMusicVoiceVol(prevIdx, g_xfadeFromVol * std::cos(p * kHalfPi));
                if (p >= 1.0f)
                {
                    if (ma_sound* prev = InactiveMusicSound()) ma_sound_stop(prev);
                    g_xfadeActive = false;
                }
            }

            // Monitor Auto-Outro natural completion (gentle 900ms tail at audioEndMs)
            if (g_outroActive && !g_fadeOutActive)
            {
                if (ma_sound* cur = ActiveMusicSound())
                {
                    ma_uint64 cursor = 0;
                    ma_sound_get_cursor_in_pcm_frames(cur, &cursor);
                    ma_uint32 sr = ma_engine_get_sample_rate(&g_engine);
                    int curMs = (sr > 0) ? static_cast<int>((cursor * 1000ULL) / sr) : 0;
                    if (ma_sound_at_end(cur) || (g_outroEndMs > 0 && curMs >= g_outroEndMs))
                    {
                        UnloadMusic();
                    }
                    else if (g_outroEndMs > 900 && curMs >= g_outroEndMs - 900)
                    {
                        BeginMusicFadeOut(900, MusicMode::None);
                    }
                }
                else
                {
                    UnloadMusic();
                }
            }

            // Trigger Dual-Voice Equal-Power Crossfade Loop with AutoLoopSeam
            if (g_currentMode != MusicMode::None && !g_fadeOutActive && !g_outroActive && !g_xfadeActive && g_musicBLoaded && g_activeLayerCfg.loopCrossfadeMs > 0)
            {
                if (ma_sound* cur = ActiveMusicSound())
                {
                    if (g_computedLoopEndMs == 0 && g_activeLayerCfg.autoLoopSeam)
                    {
                        int computed = ComputeAutoLoopEndMs(g_activeTrackPath, g_activeLayerCfg.loopStartMs, g_activeLayerCfg.loopCrossfadeMs);
                        if (computed > g_activeLayerCfg.loopStartMs + g_activeLayerCfg.loopCrossfadeMs)
                            g_computedLoopEndMs = computed;
                        else
                            g_activeLayerCfg.autoLoopSeam = false;
                    }
                    ma_uint64 cursor = 0, len = 0;
                    ma_sound_get_cursor_in_pcm_frames(cur, &cursor);
                    ma_sound_get_length_in_pcm_frames(cur, &len);
                    ma_uint32 sr = ma_engine_get_sample_rate(&g_engine);
                    ma_uint64 endFrame = (g_computedLoopEndMs > 0)
                        ? std::min(len, (static_cast<ma_uint64>(g_computedLoopEndMs) * sr) / 1000ULL)
                        : len;
                    ma_uint64 xfadeFrames = (static_cast<ma_uint64>(g_activeLayerCfg.loopCrossfadeMs) * sr) / 1000ULL;
                    if (endFrame > xfadeFrames && cursor >= (endFrame - xfadeFrames))
                    {
                        if (ma_sound* next = InactiveMusicSound())
                        {
                            ma_uint64 startFrame = (static_cast<ma_uint64>(g_activeLayerCfg.loopStartMs) * sr) / 1000ULL;
                            ma_sound_stop(next);
                            ma_sound_seek_to_pcm_frame(next, startFrame);
                            g_xfadeFromVol = g_voiceVol[g_activeVoice];
                            g_xfadeTargetVol = std::clamp(g_activeLayerCfg.volume * GetEffectiveMusicMaster(s) * g_musicDynamicScale, 0.0f, 1.0f);
                            g_xfadeDurationMs = g_activeLayerCfg.loopCrossfadeMs;
                            g_xfadeStart = now;
                            g_xfadeActive = true;
                            int nextIdx = (g_activeVoice == 0) ? 1 : 0;
                            SetMusicVoiceVol(nextIdx, 0.0f);
                            ma_sound_start(next);
                            g_activeVoice = nextIdx;
                        }
                    }
                }
            }

            // Priority 4: Liberty City Living Ambience (City Bed + 3D One-Shots)
            if (s.ambience.enabled)
            {
                if (!g_bedLoaded && now >= bedRetryAfter)
                {
                    EnsureCityBedLoaded(s.ambience);
                    if (!g_bedLoaded) bedRetryAfter = now + std::chrono::seconds(5);
                }
                else if (g_bedLoaded && g_loadedBedDir != s.ambience.cityBedPath)
                {
                    EnsureCityBedLoaded(s.ambience);
                }

                bool musicPlaying = (g_currentMode != MusicMode::None);
                float altFactor = 1.0f + std::clamp((g.z - 20.0f) / 70.0f, 0.0f, 1.0f) * (s.ambience.highAltitudeWindBoost - 1.0f);
                // GTA V Open-Air Speed Wind Rush (motorcycles, boats, helicopters, freefall)
                float speedFactor = 1.0f;
                if (!g.inClosedCar && g.interiorBlend < 0.25f)
                    speedFactor = 1.0f + std::clamp((g.speedMps - 14.0f) / 30.0f, 0.0f, 1.0f) * (s.ambience.speedWindBoost - 1.0f);
                float rainFactor = 1.0f + g.rain * (s.ambience.rainBedBoost - 1.0f);
                float intVolFactor = 1.0f - g.interiorBlend * (1.0f - s.ambience.interiorVolumeMult);
                float cabinVolFactor = g.inClosedCar ? s.ambience.carCabinVolumeMult : 1.0f;
                float phoneVolFactor = g.phoneOpen ? s.ambience.phoneDuckMult : 1.0f;
                float convVolFactor = g.inConversation ? 0.65f : 1.0f;
                float duckFactor = musicPlaying ? s.ambience.duckDuringMusic : 1.0f;
                // Mute city bed & skip new one-shots while ESC menu is open
                float menuBedMult = g.menuActive ? 0.0f : 1.0f;
                float targetBedVol = (priority1Cutscene || g.isWastedOrBusted) ? 0.0f
                    : std::clamp(s.ambience.cityBedVolume * s.ambience.masterVolume * altFactor * speedFactor * rainFactor * intVolFactor * cabinVolFactor * phoneVolFactor * convVolFactor * duckFactor * menuBedMult, 0.0f, 1.0f);

                // Smooth ease for city bed volume
                g_bedCurrentVol += (targetBedVol - g_bedCurrentVol) * 0.06f;
                if (g_bedLoaded) ma_sound_set_volume(&g_bedSound, g_bedCurrentVol);

                // Smooth dynamic Interior + Closed-Car Cabin + Night/Rain warmth Low-Pass Filter
                // Only reinit LPF node when cutoff actually changes (>40 Hz) -> saves 99.9% CPU
                bool isNightAmb = (g.hour >= 22 || g.hour < 6);
                float weatherCut = (isNightAmb || g.rain > 0.25f) ? 9500.0f : 16000.0f;
                float openCut = g.inClosedCar ? std::min(weatherCut, s.ambience.carCabinLowPassHz) : weatherCut;
                float targetCutoff = openCut * (1.0f - g.interiorBlend) + s.ambience.interiorLowPassHz * g.interiorBlend;
                if (g_bedLpfReady && std::fabs(targetCutoff - g_bedCurrentCutoff) > 40.0f)
                {
                    g_bedCurrentCutoff += (targetCutoff - g_bedCurrentCutoff) * 0.12f;
                    ma_lpf_config lc = ma_lpf_config_init(ma_format_f32, ma_engine_get_channels(&g_engine),
                        ma_engine_get_sample_rate(&g_engine), static_cast<double>(g_bedCurrentCutoff), 2);
                    ma_lpf_node_reinit(&lc, &g_bedLpf);
                }
                if (g_oneShotLpfReady && std::fabs(targetCutoff - g_oneShotCurrentCutoff) > 40.0f)
                {
                    g_oneShotCurrentCutoff += (targetCutoff - g_oneShotCurrentCutoff) * 0.12f;
                    ma_lpf_config lc = ma_lpf_config_init(ma_format_f32, ma_engine_get_channels(&g_engine),
                        ma_engine_get_sample_rate(&g_engine), static_cast<double>(g_oneShotCurrentCutoff), 2);
                    ma_lpf_node_reinit(&lc, &g_oneShotLpf);
                }

                // Process remaining shots in an active distant gunfight burst
                if (!priority1Cutscene && g_burstRemaining > 0 && now >= g_nextBurstShotAt)
                {
                    PlaySpatialClipAt(g_burstClipPath, s.ambience.enable3D, g_burstX, g_burstY, g_burstZ, g_burstVol * 0.92f);
                    --g_burstRemaining;
                    std::uniform_int_distribution<int> gapDist(140, 310);
                    g_nextBurstShotAt = now + std::chrono::milliseconds(gapDist(g_rng));
                }

                // Spawn 3D distant city events (smooth vehicle pass-bys, rare sirens, rare gunfight bursts)
                if (!priority1Cutscene && !g.menuActive && g_burstRemaining == 0 && now >= nextOneShotAt)
                {
                    SpawnSpatialOneShot(s, g, musicPlaying);
                    std::uniform_int_distribution<int> idist(s.ambience.minIntervalMs, s.ambience.maxIntervalMs);
                    nextOneShotAt = now + std::chrono::milliseconds(idist(g_rng));
                }
            }
            else if (g_bedLoaded)
            {
                UnloadAmbience();
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(s.pollMs));
        }

        UnloadMusic();
        UnloadAmbience();
        UpdateGameMusicEase(std::chrono::steady_clock::now(), true);
        if (g_musicLpfReady) { ma_lpf_node_uninit(&g_musicLpf, nullptr); g_musicLpfReady = false; }
        if (g_bedLpfReady) { ma_lpf_node_uninit(&g_bedLpf, nullptr); g_bedLpfReady = false; }
        if (g_oneShotLpfReady) { ma_lpf_node_uninit(&g_oneShotLpf, nullptr); g_oneShotLpfReady = false; }
        if (g_engineReady) { ma_engine_uninit(&g_engine); g_engineReady = false; }
    }
    HMODULE g_hModule = nullptr;
    std::atomic<bool> g_initialized{ false };

    bool IsUltimateASILoaderPresent()
    {
        for (const char* name : { "dinput8.dll", "dsound.dll", "xlive.dll", "vorbisFile.dll", "binkw32.dll" })
        {
            if (HMODULE h = GetModuleHandleA(name))
                if (GetProcAddress(h, "IsUltimateASILoader") != nullptr)
                    return true;
        }
        return false;
    }

    void StartPlugin()
    {
        bool expected = false;
        if (!g_initialized.compare_exchange_strong(expected, true))
            return;

        char path[MAX_PATH]{};
        GetModuleFileNameA(g_hModule, path, MAX_PATH);
        std::string fullPath(path);
        size_t pos = fullPath.find_last_of("\\/");
        g_baseDir = (pos != std::string::npos) ? fullPath.substr(0, pos) : ".";
        g_iniPath = g_baseDir + "\\LibertyLiveAudio.ini";
        g_logPath = g_baseDir + "\\LibertyLiveAudio.log";

        g_coord.Init();
        LogLine("LibertyLiveAudio 3.2 loaded");
        LoadConfig();

        g_running.store(true);
        g_worker = std::thread(WorkerLoop);
    }
}

extern "C" __declspec(dllexport) void InitializeASI()
{
    StartPlugin();
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
    if (ul_reason_for_call == DLL_PROCESS_ATTACH)
    {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
        if (!IsUltimateASILoaderPresent())
            StartPlugin();
    }
    else if (ul_reason_for_call == DLL_PROCESS_DETACH)
    {
        if (auto* cd = g_coord.Data())
            InterlockedExchange(&cd->liveMutedRadio, 0);
        RestoreGameMusicImmediate();
        g_running.store(false);
        if (lpReserved == nullptr && g_worker.joinable())
            g_worker.join();
        else if (g_worker.joinable())
            g_worker.detach();
        RestoreGameMusicImmediate();
        g_coord.Shutdown();
        LogLine("LibertyLiveAudio unloaded");
    }
    return TRUE;
}
