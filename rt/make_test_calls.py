#!/usr/bin/env python3
"""Generate simulated 8 kHz test calls for VoiceShield (VoiceShield.md F9, test tool TT02).

    python make_test_calls.py [--out DIR] [--seed N] [--dur SECONDS]

Writes four calls that share the same "script" (phrase and syllable timing):
  bot_clean.wav        perfectly regular source, digital silence in pauses, no breaths
  bot_codec_noise.wav  the same bot, with codec comfort noise in the pauses
  bot_adversarial.wav  a bot with jitter and shimmer added on purpose, no breaths
  human_like.wav       jitter, shimmer, micro-prosody, breaths and room noise

Glottal pulses are placed at fractional times on a 32 kHz grid and band-limited
down to 8 kHz, so pulse timing adds no whole-sample (fake) jitter.

These calls are circular: the human-like call is built from the same model the
checks look for. They test the code, not whether the method works on real voices.
"""
import argparse
import math
import os

import numpy as np
from scipy.io import wavfile
from scipy.signal import butter, resample_poly, sosfilt

FS = 8000
OS = 4                      # synthesise the source at 32 kHz
FSH = FS * OS
BLOCK = 40                  # retune the vocal tract every 5 ms

# Peterson & Barney adult male formants (VoiceShield.md B5); F4 fixed below 4 kHz
VOWELS = {
    "aa": (730.0, 1090.0, 2440.0),
    "ee": (270.0, 2290.0, 3010.0),
    "eh": (530.0, 1840.0, 2480.0),
    "oh": (570.0, 840.0, 2410.0),
    "oo": (300.0, 870.0, 2240.0),
}
F4 = 3300.0
BANDWIDTHS = (60.0, 90.0, 150.0, 250.0)

VOICED_RMS = 10 ** (-20 / 20)          # voiced speech at -20 dBFS
FRIC_RMS = VOICED_RMS * 10 ** (-12 / 20)
BREATH_RMS = 10 ** (-38 / 20)
COMFORT_RMS = 10 ** (-60 / 20)
ROOM_RMS = 10 ** (-58 / 20)

# jitter / shimmer: relative std of each period / cycle amplitude; micro: std of f0 micro-prosody
PROFILES = {
    "bot_clean":       dict(jitter=0.0,   shimmer=0.0,   micro=0.0,   breaths=False, background="silence"),
    "bot_codec_noise": dict(jitter=0.0,   shimmer=0.0,   micro=0.0,   breaths=False, background="comfort"),
    "bot_adversarial": dict(jitter=0.005, shimmer=0.035, micro=0.0,   breaths=False, background="silence"),
    "human_like":      dict(jitter=0.005, shimmer=0.035, micro=0.012, breaths=True,  background="room"),
}


def make_plan(rng, dur):
    """Phrases of syllables, with fricatives and short gaps between some syllables."""
    phrases = []
    t = 0.3
    while True:
        plen = rng.uniform(1.4, 3.2)
        if t + plen > dur - 0.4:
            break
        end = t + plen
        syl, fric = [], []
        s = t
        while True:
            d = min(rng.uniform(0.12, 0.26), end - s)
            syl.append([s, s + d, str(rng.choice(list(VOWELS))), False])
            s += d
            if s >= end - 0.25:          # leave room for one more syllable after a gap
                break
            r = rng.random()
            if r < 0.30:
                fd = rng.uniform(0.04, 0.09)
                fric.append((s, s + fd))
                s += fd
            elif r < 0.55:
                s += rng.uniform(0.02, 0.05)
            else:
                syl[-1][3] = True        # voicing runs on into the next syllable
        phrases.append(dict(t0=t, t1=syl[-1][1], syl=syl, fric=fric,
                            base=rng.uniform(108.0, 125.0), phase=rng.uniform(0, 2 * math.pi)))
        t = syl[-1][1] + rng.uniform(0.40, 0.85)
    return phrases


def voiced_spans(phrase):
    spans, start = [], None
    for s0, s1, _, joined in phrase["syl"]:
        if start is None:
            start = s0
        if not joined:
            spans.append((start, s1))
            start = None
    return spans


def rosenberg(tau):
    """Rosenberg glottal pulse (VoiceShield.md B2), tau = position in the period, 0..1."""
    g = np.zeros_like(tau)
    m = tau < 0.40
    g[m] = 0.5 * (1 - np.cos(np.pi * tau[m] / 0.40))
    m = (tau >= 0.40) & (tau < 0.56)
    g[m] = np.cos(np.pi * (tau[m] - 0.40) / 0.32)
    return g


def micro_prosody(rng, dur, std):
    """Band-limited (3-12 Hz) random f0 wobble, sampled at 1 kHz."""
    n = int(dur * 1000) + 1
    if std <= 0:
        return np.zeros(n)
    sos = butter(2, [3.0, 12.0], btype="band", fs=1000, output="sos")
    w = sosfilt(sos, rng.standard_normal(n + 2000))[2000:]
    return w / np.std(w) * std


def glottal_source(phrases, dur, prof, rng):
    n_hi = int(dur * FSH)
    u = np.zeros(n_hi)
    micro = micro_prosody(rng, dur, prof["micro"])
    for p in phrases:
        centres = [0.5 * (s0 + s1) for s0, s1, _, _ in p["syl"]]
        gains = rng.uniform(0.75, 1.0, len(centres))
        for a, b in voiced_spans(p):
            t = a
            while t < b:
                x = (t - p["t0"]) / max(p["t1"] - p["t0"], 1e-3)
                f0 = p["base"] * (1 + 0.06 * math.sin(2 * math.pi * 0.6 * (t - p["t0"]) + p["phase"]))
                f0 *= (1 - 0.10 * x) * (1 + micro[min(int(t * 1000), len(micro) - 1)])
                T = (1.0 / f0) * (1 + prof["jitter"] * rng.standard_normal())
                ramp = min(1.0, (t - a) / 0.02, (b - t) / 0.02)
                env = 0.5 - 0.5 * math.cos(math.pi * max(ramp, 0.0))
                amp = env * np.interp(t, centres, gains) * (1 + prof["shimmer"] * rng.standard_normal())
                n0 = math.ceil(t * FSH)
                n1 = min(math.floor((t + 0.56 * T) * FSH), n_hi - 1)
                if n1 >= n0:
                    idx = np.arange(n0, n1 + 1)
                    u[idx] += amp * rosenberg((idx / FSH - t) / T)
                t += T
    u = np.diff(u, prepend=0.0)                       # lip radiation
    return resample_poly(u, 1, OS)[: int(dur * FS)]   # band-limit to 8 kHz


def formant_tracks(phrases, n):
    pts_t, pts_f = [], []
    for p in phrases:
        syl = p["syl"]
        for i, (s0, s1, v, joined) in enumerate(syl):
            fv = VOWELS[v] + (F4,)
            fn = VOWELS[syl[i + 1][2]] + (F4,) if joined and i + 1 < len(syl) else fv
            for t, f in ((s0, fv), (s0 + 0.55 * (s1 - s0), fv), (s1, fn)):
                pts_t.append(t)
                pts_f.append(f)
    pts_t = np.array(pts_t)
    pts_f = np.array(pts_f)
    order = np.argsort(pts_t, kind="stable")
    tb = (np.arange(0, n, BLOCK) + BLOCK / 2) / FS
    return np.stack([np.interp(tb, pts_t[order], pts_f[order, k]) for k in range(4)], axis=1)


def vocal_tract(src, tracks):
    """Cascade of 2-pole resonators (VoiceShield.md B4-B5, B7), retuned every 5 ms."""
    out = np.empty_like(src)
    y1 = [0.0] * 4
    y2 = [0.0] * 4
    for b, freqs in enumerate(tracks):
        coefs = []
        for F, B in zip(freqs, BANDWIDTHS):
            r = math.exp(-math.pi * B / FS)
            c1 = 2 * r * math.cos(2 * math.pi * F / FS)
            c2 = -r * r
            coefs.append((1 - c1 - c2, c1, c2))
        for n in range(b * BLOCK, min((b + 1) * BLOCK, len(src))):
            s = src[n]
            for i, (g, c1, c2) in enumerate(coefs):
                y = g * s + c1 * y1[i] + c2 * y2[i]
                y2[i] = y1[i]
                y1[i] = y
                s = y
            out[n] = s
    return out


def span_mask(spans, n, pad=0.0):
    m = np.zeros(n, bool)
    for a, b in spans:
        m[max(0, int((a - pad) * FS)): min(n, int((b + pad) * FS))] = True
    return m


def shaped_noise(rng, n, band, rms):
    sos = butter(2, band, btype="band" if isinstance(band, tuple) else "low", fs=FS, output="sos")
    w = sosfilt(sos, rng.standard_normal(n + 800))[800:]
    return w / (np.sqrt(np.mean(w ** 2)) + 1e-12) * rms


def hann_env(n):
    return 0.5 - 0.5 * np.cos(2 * np.pi * (np.arange(n) + 0.5) / n)


def make_call(name, prof, phrases, dur, seed, script_noise):
    rng = np.random.default_rng(seed)
    n = int(dur * FS)
    x = vocal_tract(glottal_source(phrases, dur, prof, rng), formant_tracks(phrases, n))

    voiced = span_mask([s for p in phrases for s in voiced_spans(p)], n)
    x *= VOICED_RMS / (np.sqrt(np.mean(x[voiced] ** 2)) + 1e-12)

    fric = np.zeros(n)                                 # fricatives: same noise in every call
    for p in phrases:
        for a, b in p["fric"]:
            i0, i1 = int(a * FS), int(b * FS)
            fric[i0:i1] = script_noise[i0:i1] * hann_env(i1 - i0) ** 0.5
    x += fric * FRIC_RMS / (np.sqrt(np.mean(script_noise ** 2)) + 1e-12)

    breaths = 0
    if prof["breaths"]:
        since = 0.0
        for p, q in zip(phrases, phrases[1:]):
            since += p["t1"] - p["t0"]
            gap = q["t0"] - p["t1"]
            if gap >= 0.45 and (rng.random() < 0.7 or since > 6.0):
                bd = min(rng.uniform(0.25, 0.40), gap - 0.12)
                i0 = int((p["t1"] + (gap - bd) / 2) * FS)
                k = int(bd * FS)
                x[i0:i0 + k] += shaped_noise(rng, k, (300.0, 2500.0), BREATH_RMS * 1.22) * hann_env(k)
                breaths += 1
                since = 0.0

    if prof["background"] == "comfort":
        speech = span_mask([(p["t0"], p["t1"]) for p in phrases], n, pad=0.03)
        x[~speech] += shaped_noise(rng, n, 3400.0, COMFORT_RMS)[~speech]
    elif prof["background"] == "room":
        x += shaped_noise(rng, n, 1500.0, ROOM_RMS * 0.9) + rng.standard_normal(n) * ROOM_RMS * 0.4

    pcm = np.clip(np.round(x * 32767), -32768, 32767).astype(np.int16)
    return pcm, float(voiced.sum()) / FS, breaths


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=".", help="output folder (default: current folder)")
    ap.add_argument("--seed", type=int, default=7, help="script seed; same seed = same calls")
    ap.add_argument("--dur", type=float, default=25.0, help="call length in seconds")
    ap.add_argument("--only", help="comma-separated subset of: " + ", ".join(PROFILES))
    args = ap.parse_args()
    wanted = args.only.split(",") if args.only else list(PROFILES)

    os.makedirs(args.out, exist_ok=True)
    script_rng = np.random.default_rng(args.seed)
    phrases = make_plan(script_rng, args.dur)
    script_noise = shaped_noise(script_rng, int(args.dur * FS), (2400.0, 3700.0), 1.0)

    print(f"script seed {args.seed}: {len(phrases)} phrases in {args.dur:.0f} s")
    made = {}
    for i, (name, prof) in enumerate(PROFILES.items()):
        if name not in wanted:
            continue
        pcm, voiced_s, breaths = make_call(name, prof, phrases, args.dur, args.seed * 100 + i, script_noise)
        made[name] = pcm
        path = os.path.join(args.out, name + ".wav")
        wavfile.write(path, FS, pcm)
        print(f"  {path}: {voiced_s:.1f} s voiced, {breaths} breaths")

    # Test T22: the genuine speaker until a phrase boundary after half-way, then the clean bot
    later = [p for p in phrases if p["t0"] > args.dur / 2]
    if later and "human_like" in made and "bot_clean" in made:
        n_sw = int((later[0]["t0"] - 0.05) * FS)
        path = os.path.join(args.out, "takeover.wav")
        wavfile.write(path, FS, np.concatenate([made["human_like"][:n_sw], made["bot_clean"][n_sw:]]))
        print(f"  {path}: human-like until {n_sw / FS:.1f} s, then the clean bot")


if __name__ == "__main__":
    main()
