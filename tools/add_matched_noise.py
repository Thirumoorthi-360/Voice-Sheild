"""Give each clone the background noise of the real recording of the same passage.

    py -3.11 tools\\add_matched_noise.py --clone <folder of clone WAVs> --human <folder of real originals>
                                         --out <folder>

The real recordings carry room noise; the clones are digitally clean. Noise alone changes
several checks (shimmer, silence, breaths), so without this step a difference could come
from the noise, not from the voice. For every pNN.wav clone:
  1. takes the quietest 20% of 10 ms frames of the real recording pNN.* (its background noise);
  2. scales it so the clone gets the same signal-to-noise ratio as the real recording;
  3. adds it (looped from a random start) and writes pNN.wav at 48 kHz to --out.
Then run tools\\match_recording_path.py on --out, so the noise also goes through the codec.
"""
import argparse
import glob
import os
import subprocess

import numpy as np
from scipy.io import wavfile
from scipy.signal import resample_poly

RATE = 48000
HOP = RATE // 100


def decode(path):
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-ac", "1", "-ar", str(RATE), "-f", "f32le",
                          "-acodec", "pcm_f32le", "-"], capture_output=True, check=True).stdout
    return np.frombuffer(raw, dtype=np.float32).astype(np.float64)


def frames_db(x):
    n = len(x) // HOP
    return 10 * np.log10(np.mean(x[: n * HOP].reshape(n, HOP) ** 2, axis=1) + 1e-12)


def speech_level(x):
    db = frames_db(x)
    floor = np.percentile(db, 10)
    p = 10 ** (db[db > floor + 15] / 10)
    return 10 * np.log10(np.mean(p)) if len(p) else floor


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--clone", required=True)
    ap.add_argument("--human", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    rng = np.random.default_rng(11)

    for clone_path in sorted(glob.glob(os.path.join(args.clone, "p??.wav"))):
        key = os.path.basename(clone_path)[:3]
        real = [p for p in glob.glob(os.path.join(args.human, key + ".*")) if not p.endswith(".wav")]
        if not real:
            print(f"{key}: no real recording, skipped")
            continue
        r = decode(real[0])
        db = frames_db(r)
        quiet = np.flatnonzero(db <= np.percentile(db, 20))
        noise = np.concatenate([r[i * HOP:(i + 1) * HOP] for i in quiet])
        noise -= noise.mean()
        snr = speech_level(r) - 10 * np.log10(np.mean(noise ** 2) + 1e-12)

        fs, c = wavfile.read(clone_path)
        c = c.astype(np.float64) / 32768.0
        c = resample_poly(c, RATE, fs) if fs != RATE else c
        target = speech_level(c) - snr                     # noise power that gives the same SNR
        noise *= 10 ** ((target - 10 * np.log10(np.mean(noise ** 2) + 1e-12)) / 20)
        reps = int(np.ceil(len(c) / len(noise))) + 1
        start = rng.integers(len(noise))
        n = np.tile(noise, reps)[start:start + len(c)]
        y = np.clip(c + n, -1.0, 1.0)
        out = os.path.join(args.out, key + ".wav")
        wavfile.write(out, RATE, np.round(y * 32767).astype(np.int16))
        print(f"{key}: noise from {os.path.basename(real[0])} ({len(quiet) / 100:.1f} s of quiet frames), "
              f"SNR {snr:.1f} dB -> {out}")


if __name__ == "__main__":
    main()
