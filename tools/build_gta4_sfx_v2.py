import os
import io
import contextlib
import shutil
import subprocess
import wave
import numpy as np
from scipy.signal import butter, sosfilt
from pyrpfiv import RPFParser

GTA_DIR = r"C:\Program Files (x86)\Steam\steamapps\common\Grand Theft Auto IV\GTAIV"
EXE_PATH = os.path.join(GTA_DIR, "GTAIV.exe")
VGM_PATH = r"C:\Users\abdullah\.gemini\antigravity\scratch\CutsceneScoreIV\vgmstream\vgmstream-cli.exe"
BANK_DIR = r"C:\Users\abdullah\.gemini\antigravity\scratch\LibertyLiveAudio\extracted_banks"
VEH_BANK_DIR = r"C:\Users\abdullah\.gemini\antigravity\scratch\LibertyLiveAudio\extracted_vehicles"
WORK_DIR = r"C:\Users\abdullah\.gemini\antigravity\scratch\LibertyLiveAudio\decoded_v2"
OUT_ROOT = os.path.join(GTA_DIR, "plugins", "LibertyLiveAudio", "sfx_v2")

os.makedirs(VEH_BANK_DIR, exist_ok=True)
os.makedirs(WORK_DIR, exist_ok=True)

# Clean old SFX folders so ZERO harsh v1.0 files remain!
for sub in ("distant_sirens", "distant_guns", "distant_traffic", "city_bed"):
    d = os.path.join(OUT_ROOT, sub)
    if os.path.exists(d):
        shutil.rmtree(d)
    os.makedirs(d, exist_ok=True)


def decode_stream(ivaud_path, stream_idx, out_wav):
    res = subprocess.run(
        [VGM_PATH, "-s", str(stream_idx), "-o", out_wav, ivaud_path],
        capture_output=True,
        text=True,
    )
    return res.returncode == 0 and os.path.exists(out_wav)


def read_wav_mono(path):
    with wave.open(path, "rb") as wf:
        ch = wf.getnchannels()
        sr = wf.getframerate()
        sw = wf.getsampwidth()
        frames = wf.readframes(wf.getnframes())
    if sw != 2 or len(frames) == 0:
        return None, 0
    x = np.frombuffer(frames, dtype=np.int16).astype(np.float32) / 32768.0
    if ch > 1:
        x = x.reshape(-1, ch).mean(axis=1)
    return x, sr


def write_wav_mono(path, x, sr):
    x = np.nan_to_num(x, nan=0.0, posinf=0.0, neginf=0.0)
    x = np.clip(x, -0.95, 0.95)
    pcm = (x * 32767.0).astype(np.int16)
    with wave.open(path, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(pcm.tobytes())


def butter_band(x, sr, low_hz, high_hz, order=3):
    nyq = sr * 0.5
    hi = min(high_hz, nyq * 0.85)
    lo = max(25.0, min(low_hz, hi * 0.5))
    sos = butter(order, [lo / nyq, hi / nyq], btype="band", output="sos")
    return sosfilt(sos, x).astype(np.float32)


def butter_low(x, sr, cutoff_hz, order=3):
    nyq = sr * 0.5
    c = min(cutoff_hz, nyq * 0.85)
    sos = butter(order, c / nyq, btype="low", output="sos")
    return sosfilt(sos, x).astype(np.float32)


def add_city_canyon_reverb(y, sr, wet=0.35):
    pad = int(sr * 1.4)
    out = np.zeros(len(y) + pad, dtype=np.float32)
    out[: len(y)] += y
    taps = [
        (0.09, 0.34), (0.17, 0.28), (0.29, 0.21),
        (0.43, 0.15), (0.61, 0.10), (0.85, 0.06),
    ]
    for delay_s, g in taps:
        d = int(sr * delay_s)
        if d < pad:
            out[d : d + len(y)] += y * (g * wet)
    return out


def make_distant_vehicle_passby(x, sr, target_sec=11.0, cutoff_hz=720.0, doppler_start=1.12, doppler_end=0.86, target_rms=0.055):
    """Turn a genuine GTA IV engine loop into a silky GTA V-style distant pass-by/rev swell."""
    # Trim edges and tile smoothly with crossfade to target_sec
    trim = min(int(sr * 0.04), len(x) // 10)
    if len(x) > 2 * trim + 512:
        x = x[trim:-trim]
    xf = min(int(sr * 0.08), len(x) // 4)
    if xf < 32 or len(x) < 256:
        return None
    t = np.linspace(0.0, np.pi * 0.5, xf, dtype=np.float32)
    seam = x[-xf:] * np.cos(t) + x[:xf] * np.sin(t)
    unit = np.concatenate([x[xf:-xf], seam])
    if len(unit) < 128:
        return None

    # Build slightly longer buffer for pitch-sweep resampling
    total_out = int(sr * target_sec)
    raw_len = int(total_out * 1.35)
    reps = max(2, int(np.ceil(raw_len / len(unit))))
    tiled = np.tile(unit, reps)

    # Smooth acceleration + Doppler pitch curve (rev up slightly, shift gear, pass by & fade)
    u = np.linspace(0.0, 1.0, total_out, dtype=np.float32)
    # Realistic 2-gear distant acceleration + Doppler drop
    pitch = doppler_start + 0.14 * np.sin(u * np.pi * 1.2) - (doppler_start - doppler_end) * (u ** 1.6)
    pos = np.cumsum(pitch)
    pos = np.clip(pos, 0.0, len(tiled) - 2.0)
    swept = np.interp(pos, np.arange(len(tiled), dtype=np.float32), tiled).astype(np.float32)

    # Heavy distance air-absorption filter (warm, NEVER sharp/buzzy!)
    y = butter_band(swept, sr, 90.0, cutoff_hz, order=3)

    # Smooth bell-curve swell (3.5s fade in -> gentle crest -> 4.5s dissolve)
    env = np.maximum(0.0, np.sin(u * np.pi)) ** 1.85
    y = y * env

    # Subtle urban canyon reflection
    y = add_city_canyon_reverb(y, sr, wet=0.28)
    y = butter_low(y, sr, cutoff_hz * 1.05, order=2)

    # Smooth end fade
    fo = min(int(sr * 1.0), len(y) // 4)
    y[-fo:] *= np.linspace(1.0, 0.0, fo, dtype=np.float32)

    rms = float(np.sqrt(np.mean(y ** 2))) + 1e-9
    y = y * (target_rms / rms)
    return np.clip(y, -0.45, 0.45)


def make_seamless_bed(x, sr, low_hz=45.0, high_hz=420.0, target_rms=0.055, target_sec=18.0):
    y = butter_band(x, sr, low_hz, high_hz, order=2)
    trim = min(int(sr * 0.15), len(y) // 10)
    if len(y) > 2 * trim + sr:
        y = y[trim:-trim]
    xf = min(int(sr * 1.0), len(y) // 3)
    if xf < 64:
        return None
    t = np.linspace(0.0, np.pi * 0.5, xf, dtype=np.float32)
    seam = y[-xf:] * np.cos(t) + y[:xf] * np.sin(t)
    unit = np.concatenate([y[xf:-xf], seam])
    if len(unit) < sr // 2:
        return None
    reps = max(1, int(np.ceil((target_sec * sr) / len(unit))))
    bed = np.tile(unit, reps)[: int(target_sec * sr)]
    rms = float(np.sqrt(np.mean(bed ** 2))) + 1e-9
    bed = bed * (target_rms / rms)
    return np.clip(bed, -0.40, 0.40)


def build_all():
    # ------------------------------------------------------------------
    # 1) GENUINE GTA IV DISTANT VEHICLE PASS-BYS (from streamed_vehicles.rpf!)
    # ------------------------------------------------------------------
    veh_rpf = os.path.join(GTA_DIR, "pc", "audio", "sfx", "streamed_vehicles.rpf")
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        parser = RPFParser(rpf_filename=veh_rpf, gtaiv_exe_path=EXE_PATH)

    want_vehs = [
        ("SUPERCAR_1", 11.5, 760.0, 1.15, 0.85),
        ("1000_RACEBIKE", 10.5, 820.0, 1.18, 0.84),
        ("600_STREETBIKE", 10.0, 780.0, 1.16, 0.86),
        ("MUSCLE_CAR_1", 12.0, 620.0, 1.08, 0.88),
        ("MUSCLE_CAR_2", 11.0, 640.0, 1.10, 0.86),
        ("FAST_1", 10.5, 740.0, 1.14, 0.86),
        ("FAST_2", 11.5, 710.0, 1.12, 0.85),
        ("V8_LUXURY_1", 12.0, 600.0, 1.06, 0.88),
        ("CHOPPER_1", 12.5, 580.0, 1.05, 0.88),
        ("RALLY_RACER", 10.0, 760.0, 1.14, 0.85),
    ]
    want_map = {w[0]: w for w in want_vehs}

    veh_count = 0
    with open(veh_rpf, "rb") as f:
        for e in parser.entries:
            if e.get("type") == "file" and e["name"] in want_map:
                name, dur_s, cut_hz, d_st, d_en = want_map[e["name"]]
                f.seek(e["offset"])
                ivp = os.path.join(VEH_BANK_DIR, name.lower() + ".ivaud")
                with open(ivp, "wb") as out:
                    out.write(f.read(e["size"]))
                # Pick first clean stream (usually stream 1 or 2 is idle/mid engine loop)
                for s_idx in (2, 1, 3, 4):
                    tmp_w = os.path.join(WORK_DIR, f"veh_{name}_{s_idx}.wav")
                    if not decode_stream(ivp, s_idx, tmp_w):
                        continue
                    x, sr = read_wav_mono(tmp_w)
                    if x is not None and len(x) >= int(sr * 0.35):
                        proc = make_distant_vehicle_passby(x, sr, dur_s, cut_hz, d_st, d_en, target_rms=0.052)
                        if proc is not None:
                            veh_count += 1
                            out_p = os.path.join(OUT_ROOT, "distant_traffic", f"iv_passby_{veh_count:02d}_{name.lower()}.wav")
                            write_wav_mono(out_p, proc, sr)
                            break

    # Also add 3 deep, velvety distant GTA IV subway/elevated train rumbles
    train_ivaud = os.path.join(BANK_DIR, "train.ivaud")
    train_count = 0
    for idx in [2, 7, 10]:
        tmp_w = os.path.join(WORK_DIR, f"train_{idx}.wav")
        if not decode_stream(train_ivaud, idx, tmp_w):
            continue
        x, sr = read_wav_mono(tmp_w)
        if x is None or len(x) < int(sr * 1.2):
            continue
        proc = make_distant_vehicle_passby(x, sr, target_sec=9.5, cutoff_hz=460.0, doppler_start=1.02, doppler_end=0.95, target_rms=0.048)
        if proc is not None:
            train_count += 1
            write_wav_mono(os.path.join(OUT_ROOT, "distant_traffic", f"iv_train_rumble_{train_count:02d}.wav"), proc, sr)
    print(f"Created {veh_count} smooth GTA IV distant vehicle pass-bys + {train_count} distant train rumbles.")

    # ------------------------------------------------------------------
    # 2) VELVETY DISTANT GTA IV SIRENS (heavily muffled, slow Doppler fade!)
    # ------------------------------------------------------------------
    horns_ivaud = os.path.join(BANK_DIR, "horns.ivaud")
    tmp_siren = os.path.join(WORK_DIR, "siren_base.wav")
    siren_count = 0
    if decode_stream(horns_ivaud, 1, tmp_siren):
        x, sr = read_wav_mono(tmp_siren)
        if x is not None and len(x) > sr * 2:
            # Tile twice for a smooth ~10s distant siren drift!
            x2 = np.concatenate([x, x])
            for cut, wet, rms_t, rate in [
                (780.0, 0.48, 0.042, 1.00),
                (650.0, 0.55, 0.036, 0.95),
                (580.0, 0.60, 0.032, 1.04),
            ]:
                n_out = int(len(x2) / rate)
                xp = np.linspace(0, len(x2) - 1, n_out, dtype=np.float32)
                xv = np.interp(xp, np.arange(len(x2), dtype=np.float32), x2).astype(np.float32)
                u = np.linspace(0.0, 1.0, len(xv), dtype=np.float32)
                xv = xv * (np.maximum(0.0, np.sin(u * np.pi)) ** 1.6)
                y = butter_band(xv, sr, 180.0, cut, order=3)
                y = add_city_canyon_reverb(y, sr, wet=wet)
                y = butter_low(y, sr, cut * 1.05, order=2)
                rms = float(np.sqrt(np.mean(y ** 2))) + 1e-9
                y = y * (rms_t / rms)
                siren_count += 1
                write_wav_mono(os.path.join(OUT_ROOT, "distant_sirens", f"iv_siren_far_{siren_count:02d}.wav"), y, sr)
    print(f"Created {siren_count} velvety distant GTA IV sirens.")

    # ------------------------------------------------------------------
    # 3) ULTRA-MUFFLED DISTANT GTA IV GUNSHOTS (300m air absorption -> crisp thump, zero harshness!)
    # ------------------------------------------------------------------
    weap_ivaud = os.path.join(BANK_DIR, "weapons.ivaud")
    gun_candidates = [4, 6, 11, 12, 18, 19, 28, 34, 47, 58]
    gun_count = 0
    for idx in gun_candidates:
        tmp_w = os.path.join(WORK_DIR, f"weap_{idx}.wav")
        if not decode_stream(weap_ivaud, idx, tmp_w):
            continue
        x, sr = read_wav_mono(tmp_w)
        if x is None or len(x) < int(sr * 0.4):
            continue
        # Keep first 1.2s of raw shot, then apply heavy 300m air-absorption LPF (580 Hz) + urban canyon tail!
        x = x[: int(sr * 1.2)]
        peak = float(np.max(np.abs(x)))
        rms = float(np.sqrt(np.mean(x ** 2))) + 1e-9
        if peak / rms < 4.5 or peak < 0.2:
            continue
        y = butter_band(x, sr, 75.0, 620.0, order=3)
        y = add_city_canyon_reverb(y, sr, wet=0.55)
        y = butter_low(y, sr, 600.0, order=2)
        # Soft attack (12ms) removes harsh close-up transient crack -> sounds 300m away!
        fi = min(int(sr * 0.012), len(y) // 8)
        fo = min(int(sr * 0.40), len(y) // 3)
        y[:fi] *= np.linspace(0.0, 1.0, fi, dtype=np.float32)
        y[-fo:] *= np.linspace(1.0, 0.0, fo, dtype=np.float32)
        pk = float(np.max(np.abs(y))) + 1e-9
        y = y * (0.28 / pk)
        gun_count += 1
        write_wav_mono(os.path.join(OUT_ROOT, "distant_guns", f"iv_gun_far_{gun_count:02d}.wav"), y, sr)
        if gun_count >= 8:
            break
    print(f"Created {gun_count} ultra-muffled 300m GTA IV distant gunshots.")

    # ------------------------------------------------------------------
    # 4) WARM, VELVETY GTA IV CITY / WIND BED (consistent 180-360 Hz warmth!)
    # ------------------------------------------------------------------
    rain_ivaud = os.path.join(BANK_DIR, "rain.ivaud")
    bed_count = 0
    for idx in [31, 2]:
        tmp_w = os.path.join(WORK_DIR, f"rain_{idx}.wav")
        if not decode_stream(rain_ivaud, idx, tmp_w):
            continue
        x, sr = read_wav_mono(tmp_w)
        if x is None or len(x) < int(sr * 3.5):
            continue
        bed = make_seamless_bed(x, sr, low_hz=45.0, high_hz=380.0, target_rms=0.050, target_sec=18.0)
        if bed is not None:
            bed_count += 1
            write_wav_mono(os.path.join(OUT_ROOT, "city_bed", f"iv_urban_bed_{bed_count:02d}.wav"), bed, sr)
    print(f"Created {bed_count} warm velvety GTA IV city/wind beds.")


if __name__ == "__main__":
    build_all()
