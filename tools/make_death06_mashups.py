import os
import wave
import numpy as np
from scipy.signal import butter, sosfilt, stft, istft
from scipy.ndimage import median_filter

GTA_DIR = r"C:\Program Files (x86)\Steam\steamapps\common\Grand Theft Auto IV\GTAIV"
TRACKS_DIR = os.path.join(GTA_DIR, "plugins", "CutsceneScore", "tracks")
OUT_DIR = r"C:\Users\abdullah\.gemini\antigravity\scratch\LibertyLiveAudio\previews\death06_mashups"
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
    x = np.nan_to_num(x, nan=0.0, posinf=0.0, neginf=0.0)
    x = np.tanh(x * 1.1) * 0.90
    pcm = (np.clip(x, -0.96, 0.96) * 32767.0).astype(np.int16)
    with wave.open(path, "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(pcm.tobytes())


def filt_stereo(x, sos):
    return np.stack([sosfilt(sos, x[:, 0]), sosfilt(sos, x[:, 1])], axis=1).astype(np.float32)


def resample_stereo(x, ratio):
    n_out = int(round(len(x) / float(ratio)))
    pos = np.linspace(0.0, float(len(x) - 2), n_out, dtype=np.float64)
    idx = np.arange(len(x), dtype=np.float64)
    return np.stack([np.interp(pos, idx, x[:, 0]), np.interp(pos, idx, x[:, 1])], axis=1).astype(np.float32)


def extract_clean_beat(x, sr):
    """Extract punchy percussive + low-end groove from death_06.wav so it blends cleanly with ANY key!"""
    out = np.zeros_like(x)
    for c in range(2):
        _, _, Z = stft(x[:, c], fs=sr, nperseg=2048, noverlap=1536)
        mag = np.abs(Z)
        H = median_filter(mag, size=(1, 17))
        P = median_filter(mag, size=(17, 1))
        P_mask = (P ** 2) / (H ** 2 + P ** 2 + 1e-10)
        _, p = istft(Z * P_mask, fs=sr, nperseg=2048, noverlap=1536)
        out[:, c] = p[: len(x)]
    # Keep warm punchy beat + subtle original low-end (<160 Hz)
    low_orig = filt_stereo(x, butter(3, 160.0 / (sr * 0.5), btype="low", output="sos"))
    beat = filt_stereo(out, butter(2, 5200.0 / (sr * 0.5), btype="low", output="sos"))
    return beat * 1.25 + low_orig * 0.55


def make_seamless_loop(x, sr, start_s=2.0, end_s=33.0, xfade_s=2.5):
    s0, s1, xf = int(start_s * sr), min(len(x), int(end_s * sr)), int(xfade_s * sr)
    t = np.linspace(0.0, np.pi * 0.5, xf, dtype=np.float32)[:, None]
    seam = x[s1 - xf : s1] * np.cos(t) + x[s0 : s0 + xf] * np.sin(t)
    return np.concatenate([x[s0 + xf : s1 - xf], seam], axis=0)


def ramp(t_arr, t0, t1, v0, v1):
    u = np.clip((t_arr - t0) / max(1e-5, t1 - t0), 0.0, 1.0)
    return v0 + (v1 - v0) * (u * u * (3.0 - 2.0 * u))


def build_mashup(out_name, base_track, base_start_s, beat_loop, sr, beat_tempo_ratio=1.0, base_gain=0.85, beat_gain=0.95, dur_s=72.0):
    base, bsr = read_wav_stereo(os.path.join(TRACKS_DIR, base_track))
    if bsr != sr:
        base = resample_stereo(base, bsr / float(sr))

    n = int(dur_s * sr)
    b0 = int(base_start_s * sr)
    if b0 + n > len(base):
        base = np.concatenate([base, base], axis=0)
    b_seg = base[b0 : b0 + n].copy()

    # Warm gentle carving on base (<110 Hz slightly tamed so death_06 kick breathes cleanly!)
    nyq = sr * 0.5
    b_seg = filt_stereo(b_seg, butter(2, 4800.0 / nyq, btype="low", output="sos"))
    b_rms = float(np.sqrt(np.mean(b_seg ** 2))) + 1e-9
    b_seg *= (0.11 / b_rms) * base_gain

    # Tempo-adjust & tile death_06 beat
    bt = resample_stereo(beat_loop, beat_tempo_ratio) if abs(beat_tempo_ratio - 1.0) > 0.005 else beat_loop
    reps = int(np.ceil(n / float(len(bt)))) + 1
    bt_tile = np.tile(bt, (reps, 1))[:n]
    bt_rms = float(np.sqrt(np.mean(bt_tile ** 2))) + 1e-9
    bt_tile *= (0.11 / bt_rms) * beat_gain

    # Dynamic arrangement (72s):
    #   0-8s:   Intro (soundtrack builds, beat enters gently)
    #   8-32s:  Full Chase Groove (soundtrack + death_06 beat locked!)
    #   32-46s: Ear-Resting Breakdown (beat drops to 20% muffled heartbeat, soundtrack shines!)
    #   46-72s: Full Climax Return!
    t = np.linspace(0.0, dur_s, n, dtype=np.float32)
    bt_env = ramp(t, 3.0, 9.0, 0.15, 1.0)
    brk = ramp(t, 30.0, 34.0, 0.0, 1.0) * (1.0 - ramp(t, 44.0, 48.0, 0.0, 1.0))
    bt_env = bt_env * (1.0 - 0.82 * brk)
    base_env = 0.88 + 0.22 * brk

    mix = b_seg * base_env[:, None] + bt_tile * bt_env[:, None]
    fi, fo = int(2.0 * sr), int(3.5 * sr)
    mix[:fi] *= np.linspace(0.0, 1.0, fi, dtype=np.float32)[:, None]
    mix[-fo:] *= np.linspace(1.0, 0.0, fo, dtype=np.float32)[:, None]

    out_p = os.path.join(OUT_DIR, out_name)
    write_wav_stereo(out_p, mix, sr)
    print(f"OK {out_name} ({dur_s:.0f}s)")


def main():
    d6, sr = read_wav_stereo(os.path.join(TRACKS_DIR, "death_06.wav"))
    d6_beat = extract_clean_beat(d6, sr)
    d6_loop = make_seamless_loop(d6_beat, sr, start_s=2.0, end_s=33.0, xfade_s=2.5)

    # 1) death_06 Beat x iv_menu_streamed (Dark Liberty City Night Pursuit!)
    build_mashup("mashup_1_death06_x_menu_streamed.wav", "iv_menu_streamed.wav", 20.0, d6_loop, sr,
                 beat_tempo_ratio=1.02, base_gain=0.95, beat_gain=0.95, dur_s=72.0)

    # 2) death_06 Beat x Philip Glass Pruit Igoe (Epic Heist Chase!)
    build_mashup("mashup_2_death06_x_pruitigoe.wav", "journey_pruitigoe.wav", 15.0, d6_loop, sr,
                 beat_tempo_ratio=1.016, base_gain=0.90, beat_gain=0.92, dur_s=72.0)

    # 3) death_06 Beat x Soviet Connection (loading_tune — GTA IV Main Theme Chase Remix!)
    build_mashup("mashup_3_death06_x_loading_tune.wav", "loading_tune.wav", 18.0, d6_loop, sr,
                 beat_tempo_ratio=0.99, base_gain=0.88, beat_gain=0.90, dur_s=72.0)


if __name__ == "__main__":
    main()
