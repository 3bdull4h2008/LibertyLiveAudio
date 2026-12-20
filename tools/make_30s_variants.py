import os
import wave
import numpy as np
from scipy.signal import butter, sosfilt

GTA_DIR = r"C:\Program Files (x86)\Steam\steamapps\common\Grand Theft Auto IV\GTAIV"
TRACKS_DIR = os.path.join(GTA_DIR, "plugins", "CutsceneScore", "tracks")
OUT_DIR = r"C:\Users\abdullah\.gemini\antigravity\scratch\LibertyLiveAudio\previews\30s_variants"
os.makedirs(OUT_DIR, exist_ok=True)


def read_wav_stereo(path):
    with wave.open(path, "rb") as wf:
        ch, sr = wf.getnchannels(), wf.getframerate()
        x = np.frombuffer(wf.readframes(wf.getnframes()), dtype=np.int16).astype(np.float32) / 32768.0
    if ch == 1:
        x = np.stack([x, x], axis=1)
    else:
        x = x.reshape(-1, ch)[:, :2]
    return x, sr


def write_wav_stereo(path, x, sr):
    x = np.clip(np.nan_to_num(x), -0.95, 0.95)
    pcm = (x * 32767.0).astype(np.int16)
    with wave.open(path, "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(pcm.tobytes())


def filt_stereo(x, sos):
    return np.stack([sosfilt(sos, x[:, 0]), sosfilt(sos, x[:, 1])], axis=1).astype(np.float32)


def resample_pitch(x, pitch):
    n_out = int(len(x) / float(pitch))
    pos = np.linspace(0.0, float(len(x) - 2), n_out, dtype=np.float64)
    idx = np.arange(len(x), dtype=np.float64)
    return np.stack([np.interp(pos, idx, x[:, 0]), np.interp(pos, idx, x[:, 1])], axis=1).astype(np.float32)


def make_loop(x, sr, start_s=3.0, end_s=25.1, xfade_s=2.5):
    s0, s1, xf = int(start_s * sr), int(end_s * sr), int(xfade_s * sr)
    t = np.linspace(0.0, np.pi * 0.5, xf, dtype=np.float32)[:, None]
    seam = x[s1 - xf : s1] * np.cos(t) + x[s0 : s0 + xf] * np.sin(t)
    return np.concatenate([x[s0 + xf : s1 - xf], seam], axis=0)


def de_harsh_warm(x, sr):
    """Remove ear-fatiguing 2.2-5.5kHz harshness & boost warm chest sub-bass."""
    nyq = sr * 0.5
    # Split into low (<180Hz), warm-mid (180-2000Hz), harsh-band (2000-5800Hz), air (>5800Hz)
    low = filt_stereo(x, butter(3, 180.0 / nyq, btype="low", output="sos"))
    mid = filt_stereo(x, butter(3, [180.0 / nyq, 2000.0 / nyq], btype="band", output="sos"))
    harsh = filt_stereo(x, butter(3, [2000.0 / nyq, 5800.0 / nyq], btype="band", output="sos"))
    air = filt_stereo(x, butter(2, 5800.0 / nyq, btype="high", output="sos"))
    y = low * 1.45 + mid * 0.92 + harsh * 0.38 + air * 0.45
    return y


def add_subtle_cinema_space(x, sr, wet=0.18):
    out = x.copy()
    for d_s, g, swap in [(0.047, 0.35, True), (0.093, 0.24, False), (0.157, 0.15, True)]:
        d = int(d_s * sr)
        if d < len(x):
            src = x[:-d, ::-1] if swap else x[:-d]
            out[d:] += src * (g * wet)
    return out


def normalize_rms(x, target_rms=0.14):
    rms = float(np.sqrt(np.mean(x ** 2))) + 1e-9
    return np.clip(x * (target_rms / rms), -0.88, 0.88)


def main():
    cd, sr = read_wav_stereo(os.path.join(TRACKS_DIR, "iv_30sec_countdown.wav"))
    menu, msr = read_wav_stereo(os.path.join(TRACKS_DIR, "iv_menu_streamed.wav"))
    if msr != sr:
        n_m = int(round(len(menu) * sr / float(msr)))
        ti = np.arange(len(menu), dtype=np.float64)
        to = np.linspace(0.0, float(len(menu) - 1), n_m, dtype=np.float64)
        menu = np.stack([np.interp(to, ti, menu[:, 0]), np.interp(to, ti, menu[:, 1])], axis=1).astype(np.float32)

    loop = make_loop(cd, sr)
    two_loops = np.concatenate([loop, loop], axis=0)

    # -------------------------------------------------------------------------
    # VARIANT 1: Warm De-Harshed Cinema Mix (natural tempo, zero ear fatigue!)
    # -------------------------------------------------------------------------
    v1 = add_subtle_cinema_space(de_harsh_warm(two_loops[: int(32.0 * sr)], sr), sr, wet=0.20)
    v1 = normalize_rms(v1, 0.14)
    v1[: int(1.5 * sr)] *= np.linspace(0, 1, int(1.5 * sr), dtype=np.float32)[:, None]
    v1[-int(2.5 * sr) :] *= np.linspace(1, 0, int(2.5 * sr), dtype=np.float32)[:, None]
    write_wav_stereo(os.path.join(OUT_DIR, "variant_1_warm_deharsh_cinema.wav"), v1, sr)
    print("OK variant_1_warm_deharsh_cinema.wav (32s)")

    # -------------------------------------------------------------------------
    # VARIANT 2: Heavy Dark Slowed 0.88x + Deep Bass (Nolan/Zimmer siege weight!)
    # -------------------------------------------------------------------------
    v2_src = resample_pitch(two_loops, 0.88)[: int(34.0 * sr)]
    v2 = de_harsh_warm(v2_src, sr)
    v2 = filt_stereo(v2, butter(2, 3600.0 / (sr * 0.5), btype="low", output="sos"))
    v2 = add_subtle_cinema_space(v2, sr, wet=0.24)
    v2 = normalize_rms(v2, 0.14)
    v2[: int(1.8 * sr)] *= np.linspace(0, 1, int(1.8 * sr), dtype=np.float32)[:, None]
    v2[-int(2.5 * sr) :] *= np.linspace(1, 0, int(2.5 * sr), dtype=np.float32)[:, None]
    write_wav_stereo(os.path.join(OUT_DIR, "variant_2_heavy_dark_slow_088.wav"), v2, sr)
    print("OK variant_2_heavy_dark_slow_088.wav (34s)")

    # -------------------------------------------------------------------------
    # VARIANT 3: 60s Structured Remake with Ear-Resting Breakdown + iv_menu_streamed!
    #   0-18s: Warm Pulse -> 18-36s: Deep Muffled Breakdown + iv_menu_streamed -> 36-60s: Swelling Climax!
    # -------------------------------------------------------------------------
    n60 = int(60.0 * sr)
    three_loops = np.concatenate([loop, loop, loop, loop], axis=0)[:n60]
    cd_warm = add_subtle_cinema_space(de_harsh_warm(three_loops, sr), sr, wet=0.18)
    cd_muff = filt_stereo(cd_warm, butter(3, 620.0 / (sr * 0.5), btype="low", output="sos")) * 0.85

    menu_seg = menu[int(15.0 * sr) : int(15.0 * sr) + n60].copy()
    menu_warm = filt_stereo(menu_seg, butter(2, 1800.0 / (sr * 0.5), btype="low", output="sos"))

    t = np.linspace(0.0, 60.0, n60, dtype=np.float32)

    def ramp(t_arr, t0, t1, v0, v1):
        u = np.clip((t_arr - t0) / max(1e-5, t1 - t0), 0.0, 1.0)
        return v0 + (v1 - v0) * (u * u * (3.0 - 2.0 * u))

    # Breakdown envelope (1.0 during 19s..35s, 0.0 outside)
    brk = ramp(t, 16.5, 20.0, 0.0, 1.0) * (1.0 - ramp(t, 33.5, 38.0, 0.0, 1.0))
    # Build-up boost in Section 3 (38s..55s)
    climax = ramp(t, 36.0, 44.0, 0.88, 1.12)
    v3 = (cd_warm * (1.0 - brk)[:, None] * climax[:, None]) + (cd_muff * brk[:, None]) + (menu_warm * (0.20 + 0.65 * brk)[:, None])
    v3 = normalize_rms(v3, 0.14)
    v3[: int(2.0 * sr)] *= np.linspace(0, 1, int(2.0 * sr), dtype=np.float32)[:, None]
    v3[-int(3.5 * sr) :] *= np.linspace(1, 0, int(3.5 * sr), dtype=np.float32)[:, None]
    write_wav_stereo(os.path.join(OUT_DIR, "variant_3_60s_remake_with_breakdown.wav"), v3, sr)
    print("OK variant_3_60s_remake_with_breakdown.wav (60s)")

    # -------------------------------------------------------------------------
    # VARIANT 4: Moody Underground Dub-Echo Night Tension (1800 Hz LPF + rhythmic echo!)
    # -------------------------------------------------------------------------
    v4_base = resample_pitch(two_loops, 0.94)[: int(32.0 * sr)]
    v4 = filt_stereo(de_harsh_warm(v4_base, sr), butter(3, 1800.0 / (sr * 0.5), btype="low", output="sos"))
    # Rhythmic stereo dub echo (0.375s & 0.75s)
    v4_dub = v4.copy()
    d1, d2 = int(0.375 * sr), int(0.75 * sr)
    v4_dub[d1:, 0] += v4[:-d1, 1] * 0.28
    v4_dub[d1:, 1] += v4[:-d1, 0] * 0.24
    v4_dub[d2:, 0] += v4[:-d2, 0] * 0.14
    v4_dub[d2:, 1] += v4[:-d2, 1] * 0.14
    v4_dub = normalize_rms(v4_dub, 0.135)
    v4_dub[: int(1.8 * sr)] *= np.linspace(0, 1, int(1.8 * sr), dtype=np.float32)[:, None]
    v4_dub[-int(2.5 * sr) :] *= np.linspace(1, 0, int(2.5 * sr), dtype=np.float32)[:, None]
    write_wav_stereo(os.path.join(OUT_DIR, "variant_4_moody_night_dub_echo.wav"), v4_dub, sr)
    print("OK variant_4_moody_night_dub_echo.wav (32s)")


if __name__ == "__main__":
    main()
