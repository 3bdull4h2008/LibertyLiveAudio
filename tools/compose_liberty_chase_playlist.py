import os
import wave
import numpy as np
from scipy.signal import butter, sosfilt

GTA_DIR = r"C:\Program Files (x86)\Steam\steamapps\common\Grand Theft Auto IV\GTAIV"
TRACKS_DIR = os.path.join(GTA_DIR, "plugins", "CutsceneScore", "tracks")
PLAYLIST_DIR = os.path.join(GTA_DIR, "plugins", "LibertyLiveAudio", "chase_playlist")
os.makedirs(PLAYLIST_DIR, exist_ok=True)

SR = 44100


def write_wav_stereo(path, x, sr=SR):
    x = np.nan_to_num(x, nan=0.0, posinf=0.0, neginf=0.0)
    # Warm soft-clip mastering limiter (analog tape warmth, zero harsh digital clipping)
    x = np.tanh(x * 1.15) * 0.88
    pcm = (np.clip(x, -0.96, 0.96) * 32767.0).astype(np.int16)
    with wave.open(path, "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(pcm.tobytes())


def filt_stereo(x, sos):
    return np.stack([sosfilt(sos, x[:, 0]), sosfilt(sos, x[:, 1])], axis=1).astype(np.float32)


def midi_to_hz(m):
    return 440.0 * (2.0 ** ((m - 69.0) / 12.0))


def synth_kick(dur_s=0.35, f_start=125.0, f_end=42.0, punch=1.0):
    n = int(dur_s * SR)
    t = np.linspace(0.0, dur_s, n, dtype=np.float64)
    freq = f_end + (f_start - f_end) * np.exp(-t * 28.0)
    phase = 2.0 * np.pi * np.cumsum(freq) / SR
    env = np.exp(-t * 9.5) * (1.0 - np.exp(-t * 400.0))
    body = np.sin(phase) * env
    # Subtle warm click (low-passed so never harsh)
    click = np.sin(2.0 * np.pi * 650.0 * t) * np.exp(-t * 90.0) * 0.18 * punch
    k = np.tanh((body + click) * 1.6) * 0.85
    return np.stack([k, k], axis=1).astype(np.float32)


def synth_snare(dur_s=0.22, tone_hz=185.0, rng=None):
    if rng is None:
        rng = np.random.default_rng(42)
    n = int(dur_s * SR)
    t = np.linspace(0.0, dur_s, n, dtype=np.float64)
    noise = rng.standard_normal(n).astype(np.float32)
    # Warm bandpass snare wire (never piercing!)
    sos = butter(2, [450.0 / (SR * 0.5), 3200.0 / (SR * 0.5)], btype="band", output="sos")
    n_filt = sosfilt(sos, noise) * np.exp(-t * 18.0)
    body = np.sin(2.0 * np.pi * tone_hz * t) * np.exp(-t * 26.0) * 0.55
    s = (n_filt * 0.65 + body) * (1.0 - np.exp(-t * 500.0))
    return np.stack([s * 0.95, s * 1.0], axis=1).astype(np.float32)


def synth_hat(dur_s=0.07, open_hat=False, rng=None):
    if rng is None:
        rng = np.random.default_rng(99)
    n = int((0.18 if open_hat else dur_s) * SR)
    t = np.linspace(0.0, n / float(SR), n, dtype=np.float64)
    noise = rng.standard_normal(n).astype(np.float32)
    # Soft warm hat (3.5k-7.5kHz, never sharp 10k+ hiss!)
    sos = butter(2, [3400.0 / (SR * 0.5), 7200.0 / (SR * 0.5)], btype="band", output="sos")
    h = sosfilt(sos, noise) * np.exp(-t * (16.0 if open_hat else 55.0))
    return np.stack([h * 0.85, h * 1.0], axis=1).astype(np.float32)


def synth_tom(dur_s=0.45, f_start=95.0, f_end=58.0):
    n = int(dur_s * SR)
    t = np.linspace(0.0, dur_s, n, dtype=np.float64)
    freq = f_end + (f_start - f_end) * np.exp(-t * 14.0)
    phase = 2.0 * np.pi * np.cumsum(freq) / SR
    env = np.exp(-t * 6.5) * (1.0 - np.exp(-t * 300.0))
    y = np.tanh(np.sin(phase) * env * 1.4) * 0.7
    return np.stack([y, y], axis=1).astype(np.float32)


def synth_bass_note(midi_note, dur_s, cutoff_hz=520.0, drive=1.5):
    n = int(dur_s * SR)
    t = np.linspace(0.0, dur_s, n, dtype=np.float64)
    f0 = midi_to_hz(midi_note)
    # Warm analog saw + sub sine
    saw = 2.0 * ((t * f0) % 1.0) - 1.0
    saw2 = 2.0 * ((t * f0 * 1.004) % 1.0) - 1.0
    sub = np.sin(2.0 * np.pi * (f0 * 0.5) * t)
    raw = (saw * 0.35 + saw2 * 0.35 + sub * 0.65).astype(np.float32)
    sos = butter(3, min(cutoff_hz, SR * 0.4) / (SR * 0.5), btype="low", output="sos")
    y = sosfilt(sos, raw)
    # Punchy pluck/sustain envelope
    atk = min(int(0.012 * SR), n // 4)
    rel = min(int(0.06 * SR), n // 3)
    env = np.ones(n, dtype=np.float32)
    env[:atk] = np.linspace(0.0, 1.0, atk, dtype=np.float32)
    env[-rel:] = np.linspace(1.0, 0.0, rel, dtype=np.float32)
    env *= (0.55 + 0.45 * np.exp(-t * 5.0)).astype(np.float32)
    y = np.tanh(y * env * drive) * 0.65
    return np.stack([y, y], axis=1).astype(np.float32)


def synth_dark_pad(midi_notes, dur_s, cutoff_hz=950.0):
    n = int(dur_s * SR)
    t = np.linspace(0.0, dur_s, n, dtype=np.float64)
    pad_l = np.zeros(n, dtype=np.float64)
    pad_r = np.zeros(n, dtype=np.float64)
    for idx, m in enumerate(midi_notes):
        f = midi_to_hz(m)
        # Detuned stereo lush dark synth pad
        for det, pan in [(-0.005, 0.35), (0.0, 0.5), (0.005, 0.65)]:
            w = np.sin(2.0 * np.pi * f * (1.0 + det) * t) + 0.35 * np.sin(4.0 * np.pi * f * (1.0 + det) * t)
            pad_l += w * (1.0 - pan)
            pad_r += w * pan
    pad = np.stack([pad_l, pad_r], axis=1).astype(np.float32) / (len(midi_notes) * 3.0)
    sos = butter(2, cutoff_hz / (SR * 0.5), btype="low", output="sos")
    pad = filt_stereo(pad, sos)
    fi = min(int(0.8 * SR), n // 3)
    fo = min(int(1.2 * SR), n // 3)
    pad[:fi] *= np.linspace(0.0, 1.0, fi, dtype=np.float32)[:, None]
    pad[-fo:] *= np.linspace(1.0, 0.0, fo, dtype=np.float32)[:, None]
    return pad * 0.55


def add_stereo_delay(x, delay_s=0.375, wet=0.22):
    d = int(delay_s * SR)
    if d >= len(x):
        return x
    out = x.copy()
    out[d:, 0] += x[:-d, 1] * wet
    out[d:, 1] += x[:-d, 0] * (wet * 0.85)
    return out


def place(buf, clip, pos):
    if pos < 0 or pos >= len(buf):
        return
    end = min(len(buf), pos + len(clip))
    buf[pos:end] += clip[: end - pos]


def render_track(filename, bpm, bars_total, chords, bass_pattern, drum_style, seed=1):
    rng = np.random.default_rng(seed)
    beat_s = 60.0 / bpm
    step_s = beat_s / 4.0  # 16th note
    bar_s = beat_s * 4.0
    total_s = bars_total * bar_s
    buf = np.zeros((int(total_s * SR) + SR, 2), dtype=np.float32)

    kick = synth_kick(f_start=120.0 if drum_style != "siege" else 135.0, f_end=40.0)
    snare = synth_snare(tone_hz=175.0 if drum_style != "siege" else 155.0, rng=rng)
    hat_c = synth_hat(open_hat=False, rng=rng)
    hat_o = synth_hat(open_hat=True, rng=rng)
    tom_lo = synth_tom(f_start=92.0, f_end=52.0)
    tom_hi = synth_tom(f_start=128.0, f_end=78.0)

    # 4-section arrangement (Intro -> Chase A -> Ear-Resting Breakdown -> Climax Chase B!)
    # e.g., for 48 bars: 0-8 Intro, 8-24 Drive A, 24-32 Breakdown, 32-48 Drive B
    b_intro = bars_total // 6
    b_brk_start = bars_total // 2
    b_brk_end = b_brk_start + (bars_total // 6)

    for bar in range(bars_total):
        bar_pos = int(bar * bar_s * SR)
        ch_idx = (bar // 2) % len(chords)
        root_midi, chord_notes = chords[ch_idx]

        is_intro = (bar < b_intro)
        is_brk = (b_brk_start <= bar < b_brk_end)
        is_climax = (bar >= b_brk_end)

        # 1) Dark atmospheric pad every 2 bars (louder in Intro & Breakdown for emotional soul!)
        if bar % 2 == 0:
            pad_cut = 1100.0 if (is_brk or is_climax) else 800.0
            pad_gain = 0.58 if is_brk else (0.44 if is_intro else 0.36)
            pad = synth_dark_pad(chord_notes, bar_s * 2.15, cutoff_hz=pad_cut) * pad_gain
            place(buf, pad, bar_pos)

        # 2) Driving bassline (deep warm pulse throughout; softer & deeper in Breakdown!)
        bass_cut = 320.0 if is_brk else (680.0 if is_climax else 520.0)
        bass_gain = 0.48 if is_brk else (0.68 if is_climax else 0.58)
        for step, offset in bass_pattern:
            if is_brk and step not in (0, 8):
                continue
            sp = bar_pos + int(step * step_s * SR)
            bn = synth_bass_note(root_midi + offset, step_s * (3.6 if is_brk else 1.7), cutoff_hz=bass_cut) * bass_gain
            place(buf, bn, sp)

        # 3) Drums & Toms (ZERO drums in Intro/Breakdown except warm deep heartbeat tom!)
        if is_intro or is_brk:
            if bar % 2 == 1 or is_brk:
                place(buf, tom_lo * 0.38, bar_pos)
                place(buf, tom_lo * 0.25, bar_pos + int(6 * step_s * SR))
            continue

        # Active Chase Drums!
        for step in range(16):
            sp = bar_pos + int(step * step_s * SR)
            if drum_style == "night":
                if step in (0, 6, 10) or (is_climax and step == 14):
                    place(buf, kick * (0.68 if step == 0 else 0.52), sp)
                if step in (4, 12):
                    place(buf, snare * 0.42, sp)
                if step % 2 == 0:
                    place(buf, (hat_o if step == 14 and is_climax else hat_c) * (0.16 if is_climax else 0.11), sp)
            elif drum_style == "siege":
                if step in (0, 3, 8, 11):
                    place(buf, kick * 0.72, sp)
                if step in (4, 12):
                    place(buf, snare * 0.48, sp)
                if step in (6, 14) and is_climax:
                    place(buf, tom_hi * 0.40, sp)
                if step % 2 == 0:
                    place(buf, hat_c * 0.14, sp)
            else:  # "escape" breakbeat
                if step in (0, 7, 10):
                    place(buf, kick * 0.70, sp)
                if step in (4, 12) or (is_climax and step == 15):
                    place(buf, snare * (0.46 if step in (4, 12) else 0.24), sp)
                if step in (2, 6, 10, 14):
                    place(buf, hat_c * 0.15, sp)
                if is_climax and step == 13:
                    place(buf, tom_lo * 0.38, sp)

    # Trim to exact bars_total, apply warm studio bus EQ & stereo dub space
    buf = buf[: int(total_s * SR)]
    buf = add_stereo_delay(buf, delay_s=step_s * 3.0, wet=0.14)
    # Warm mastering shelf: cut any harshness > 5.5kHz so it NEVER fatigues ears!
    buf = filt_stereo(buf, butter(2, 5800.0 / (SR * 0.5), btype="low", output="sos"))

    # Normalize RMS cleanly + smooth start/end fades
    rms = float(np.sqrt(np.mean(buf ** 2))) + 1e-9
    buf = buf * (0.16 / rms)
    fi = int(1.8 * SR)
    fo = int(3.0 * SR)
    buf[:fi] *= np.linspace(0.0, 1.0, fi, dtype=np.float32)[:, None]
    buf[-fo:] *= np.linspace(1.0, 0.0, fo, dtype=np.float32)[:, None]

    out_path = os.path.join(PLAYLIST_DIR, filename)
    write_wav_stereo(out_path, buf, SR)
    print(f"OK {filename} ({total_s:.1f}s @ {bpm} BPM)")


def main():
    # Track 1: Liberty Night Pursuit (108 BPM, D Minor: Dm -> Bb -> C -> Am)
    render_track(
        "01_liberty_night_pursuit.wav",
        bpm=108.0,
        bars_total=48,
        chords=[
            (38, [50, 53, 57, 62]),  # Dm
            (34, [46, 50, 53, 58]),  # Bb
            (36, [48, 52, 55, 60]),  # C
            (33, [45, 48, 52, 57]),  # Am
        ],
        bass_pattern=[(0, 0), (3, 0), (6, 3), (8, 0), (11, 5), (14, 3)],
        drum_style="night",
        seed=11,
    )

    # Track 2: NOOSE Blockade Suite (116 BPM, C Minor: Cm -> Ab -> Fm -> G)
    render_track(
        "02_noose_blockade_suite.wav",
        bpm=116.0,
        bars_total=48,
        chords=[
            (36, [48, 51, 55, 60]),  # Cm
            (32, [44, 48, 51, 56]),  # Ab
            (41, [53, 56, 60, 65]),  # Fm
            (43, [55, 58, 62, 67]),  # Gm
        ],
        bass_pattern=[(0, 0), (2, 0), (6, 0), (8, 3), (10, 0), (14, -2)],
        drum_style="siege",
        seed=22,
    )

    # Track 3: Broker Escape Groove (112 BPM, A Minor: Am -> F -> Dm -> Em)
    render_track(
        "03_broker_escape_groove.wav",
        bpm=112.0,
        bars_total=48,
        chords=[
            (33, [45, 48, 52, 57]),  # Am
            (41, [53, 57, 60, 65]),  # F
            (38, [50, 53, 57, 62]),  # Dm
            (40, [52, 55, 59, 64]),  # Em
        ],
        bass_pattern=[(0, 0), (4, 7), (7, 5), (10, 3), (12, 0), (14, -2)],
        drum_style="escape",
        seed=33,
    )


if __name__ == "__main__":
    main()
