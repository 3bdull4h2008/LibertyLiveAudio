import os
import wave
import numpy as np
from scipy.signal import stft, istft, butter, sosfilt
from scipy.ndimage import median_filter

GTA_DIR = r"C:\Program Files (x86)\Steam\steamapps\common\Grand Theft Auto IV\GTAIV"
TRACK_IN = os.path.join(GTA_DIR, "plugins", "CutsceneScore", "tracks", "iv_30sec_countdown.wav")
STEM_DIR = os.path.join(GTA_DIR, "plugins", "LibertyLiveAudio", "stems", "iv_chase")
PREV_DIR = r"C:\Users\abdullah\.gemini\antigravity\scratch\LibertyLiveAudio\previews"
os.makedirs(STEM_DIR, exist_ok=True)
os.makedirs(PREV_DIR, exist_ok=True)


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
    x = np.clip(np.nan_to_num(x), -0.96, 0.96)
    pcm = (x * 32767.0).astype(np.int16)
    with wave.open(path, "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(pcm.tobytes())


def hpss_channel(x, sr):
    """Studio-clean Harmonic / Percussive Source Separation via STFT median filtering."""
    nperseg = 2048
    noverlap = 1536
    f, t, Z = stft(x, fs=sr, nperseg=nperseg, noverlap=noverlap)
    mag = np.abs(Z)
    # Horizontal median -> harmonic/sustained; Vertical median -> percussive/drums!
    H_mag = median_filter(mag, size=(1, 17))
    P_mag = median_filter(mag, size=(17, 1))
    eps = 1e-10
    p_pow = 2.0
    H_mask = (H_mag ** p_pow) / (H_mag ** p_pow + P_mag ** p_pow + eps)
    P_mask = (P_mag ** p_pow) / (H_mag ** p_pow + P_mag ** p_pow + eps)

    _, harm = istft(Z * H_mask, fs=sr, nperseg=nperseg, noverlap=noverlap)
    _, perc = istft(Z * P_mask, fs=sr, nperseg=nperseg, noverlap=noverlap)
    return harm[: len(x)].astype(np.float32), perc[: len(x)].astype(np.float32)


def make_seamless_loop(x, sr, start_s=3.0, end_s=25.1, xfade_s=2.5):
    s0 = int(start_s * sr)
    s1 = int(end_s * sr)
    xf = int(xfade_s * sr)
    body = x[s0 + xf : s1 - xf]
    tail = x[s1 - xf : s1]
    head = x[s0 : s0 + xf]
    t = np.linspace(0.0, np.pi * 0.5, xf, dtype=np.float32)[:, None]
    seam = tail * np.cos(t) + head * np.sin(t)
    return np.concatenate([body, seam], axis=0)


def build_stems():
    x, sr = read_wav_stereo(TRACK_IN)
    # First create the exact seamless beat-locked loop unit so all 3 stems are 100% sample-identical length!
    loop = make_seamless_loop(x, sr, start_s=3.0, end_s=25.1, xfade_s=2.5)
    print(f"Base seamless loop: {len(loop)/sr:.2f}s @ {sr}Hz")

    # Separate Harmonic vs Percussive on both L and R channels
    hL, pL = hpss_channel(loop[:, 0], sr)
    hR, pR = hpss_channel(loop[:, 1], sr)
    harm = np.stack([hL, hR], axis=1)
    perc = np.stack([pL, pR], axis=1)

    nyq = sr * 0.5
    # Stem 1 (LOW / BASS & DARK PAD): Sub-bass + warm dark harmonic foundation (< 320 Hz)
    sos_low = butter(3, 320.0 / nyq, btype="low", output="sos")
    stem_low = np.stack([sosfilt(sos_low, harm[:, 0]), sosfilt(sos_low, harm[:, 1])], axis=1).astype(np.float32)
    # Add gentle low-end percussive thump (< 140 Hz) so bass feels alive even when hiding
    sos_sub = butter(2, 140.0 / nyq, btype="low", output="sos")
    sub_thump = np.stack([sosfilt(sos_sub, perc[:, 0]), sosfilt(sos_sub, perc[:, 1])], axis=1).astype(np.float32)
    stem_low = stem_low * 1.15 + sub_thump * 0.45

    # Stem 2 (MID / DRIVING PULSE & TENSION): Mid-high harmonic melody/pulse (> 260 Hz) + mid percussive groove (140..1400 Hz)
    sos_m_hi = butter(3, 260.0 / nyq, btype="high", output="sos")
    harm_mid = np.stack([sosfilt(sos_m_hi, harm[:, 0]), sosfilt(sos_m_hi, harm[:, 1])], axis=1).astype(np.float32)
    sos_p_mid = butter(3, [140.0 / nyq, 1400.0 / nyq], btype="band", output="sos")
    perc_mid = np.stack([sosfilt(sos_p_mid, perc[:, 0]), sosfilt(sos_p_mid, perc[:, 1])], axis=1).astype(np.float32)
    stem_mid = harm_mid * 0.95 + perc_mid * 0.85

    # Stem 3 (HIGH / SIEGE DRUMS & ADRENALINE): Crisp high percussion (> 1100 Hz) + aggressive attack transients!
    sos_p_hi = butter(3, 1100.0 / nyq, btype="high", output="sos")
    stem_high = np.stack([sosfilt(sos_p_hi, perc[:, 0]), sosfilt(sos_p_hi, perc[:, 1])], axis=1).astype(np.float32) * 1.20

    p_low = os.path.join(STEM_DIR, "stem_low_bass.wav")
    p_mid = os.path.join(STEM_DIR, "stem_mid_pulse.wav")
    p_high = os.path.join(STEM_DIR, "stem_high_drums.wav")
    write_wav_stereo(p_low, stem_low, sr)
    write_wav_stereo(p_mid, stem_mid, sr)
    write_wav_stereo(p_high, stem_high, sr)
    print("OK wrote 3 synchronized GTA IV stems to", STEM_DIR)

    # Render a 32s GTA V Multi-Stem Showcase Preview:
    #   0-8s:   Hiding / Evading (ONLY Stem 1 Bass/Pad!)
    #   8-16s:  3-4* Pursuit     (Stem 1 + Stem 2 Mid Pulse fades in!)
    #   16-24s: 5-6* Siege!      (Stem 1 + Stem 2 + Stem 3 High Drums slam in!)
    #   24-32s: Escaping!        (Staggered drop: Drums -> Mid -> Bass dissolves!)
    tile_low = np.concatenate([stem_low, stem_low], axis=0)
    tile_mid = np.concatenate([stem_mid, stem_mid], axis=0)
    tile_hi  = np.concatenate([stem_high, stem_high], axis=0)
    n = int(32.0 * sr)
    t = np.linspace(0.0, 32.0, n, dtype=np.float32)

    def ramp(t_arr, t0, t1, v0, v1):
        u = np.clip((t_arr - t0) / max(1e-5, t1 - t0), 0.0, 1.0)
        s = u * u * (3.0 - 2.0 * u)
        return v0 + (v1 - v0) * s

    g_low = ramp(t, 0.0, 1.5, 0.0, 0.85) * (1.0 - ramp(t, 27.5, 32.0, 0.0, 1.0))
    g_mid = ramp(t, 7.5, 10.0, 0.0, 0.90) * (1.0 - ramp(t, 25.5, 29.0, 0.0, 1.0))
    g_hi  = ramp(t, 15.5, 17.5, 0.0, 1.00) * (1.0 - ramp(t, 24.0, 26.5, 0.0, 1.0))

    mix = tile_low[:n] * g_low[:, None] + tile_mid[:n] * g_mid[:, None] + tile_hi[:n] * g_hi[:, None]
    out_prev = os.path.join(PREV_DIR, "demo_3_gtav_multistem_layers.wav")
    write_wav_stereo(out_prev, mix * 0.70, sr)
    print(f"OK wrote {out_prev} (32.0s)")


if __name__ == "__main__":
    build_stems()
