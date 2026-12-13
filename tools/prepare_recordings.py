"""Prepare recordings for the VoiceShield real-voice test (T16, T17).

    py -3.11 tools\\prepare_recordings.py <source folder> --group human --speaker spk01
                                          [--data D:\\VoiceShield\\data]

For every recording in the source folder named after a passage (p01 ... p10, or enrol; any
extension, e.g. "p01.wav.mp4"):

1. copies the original into the data folder under a clean name
   (data\\<group>\\<speaker>\\p01.m4a; enrol goes to data\\reference\\<speaker>\\);
2. writes the analysis copy: 8 kHz, mono, 16-bit, every file at the same speech level
   (-26 dBFS), in data\\work\\8k\\<group>\\<speaker>\\p01.wav (enrol: a 24 kHz copy,
   data\\reference\\<speaker>\\enrol.wav, for the cloning tools);
3. prints a quality report: length, codec, speech level, noise floor, SNR, peak, clipping,
   and the silence before and after the speech.

The originals are never changed. Only linear gain and resampling are applied, so pitch
and amplitude ratios (jitter, shimmer) are untouched. Needs ffmpeg and ffprobe on PATH.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
from fractions import Fraction

import numpy as np
from scipy.io import wavfile
from scipy.signal import resample_poly

DECODE_RATE = 48000
TARGET_DB = -26.0           # speech level of every analysis copy
PEAK_LIMIT_DB = -1.0        # never raise a file so far that it clips
NAME = re.compile(r"^(p\d{2}|enrol|sample)\b", re.IGNORECASE)     # "sample" = the voice sample (enrol)


def probe(path):
    out = subprocess.run(["ffprobe", "-v", "error", "-show_entries",
                          "stream=codec_type,codec_name,sample_rate,channels:format=bit_rate",
                          "-of", "json", path], capture_output=True, text=True, check=True).stdout
    j = json.loads(out)
    a = next((s for s in j["streams"] if s.get("codec_type") == "audio"), {})
    kbps = round(int(j["format"].get("bit_rate", 0)) / 1000)
    return f"{a.get('codec_name', '?')} {a.get('channels', '?')}ch {kbps} kbps"


def decode(path):
    """Mono float32 at DECODE_RATE (channels averaged)."""
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-ac", "1", "-ar", str(DECODE_RATE),
                          "-f", "f32le", "-acodec", "pcm_f32le", "-"], capture_output=True, check=True).stdout
    return np.frombuffer(raw, dtype=np.float32).astype(np.float64)


def resample(x, rate):
    f = Fraction(rate, DECODE_RATE).limit_denominator(1000)
    return resample_poly(x, f.numerator, f.denominator)


def levels(x, rate):
    """Per-10 ms levels: noise floor (10th percentile), speech level (power mean of frames
    15 dB or more above the floor), and the first and last speech frame."""
    hop = rate // 100
    n = len(x) // hop
    p = np.mean(x[: n * hop].reshape(n, hop) ** 2, axis=1) + 1e-12
    db = 10 * np.log10(p)
    floor = np.percentile(db, 10)
    speech = db > floor + 15
    if not speech.any():
        return floor, floor, 0.0, 0.0
    level = 10 * np.log10(np.mean(p[speech]))
    idx = np.flatnonzero(speech)
    return floor, level, idx[0] / 100, (n - 1 - idx[-1]) / 100


def write_wav(path, x, rate):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    wavfile.write(path, rate, np.clip(np.round(x * 32767), -32768, 32767).astype(np.int16))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("src", help="folder with the recordings")
    ap.add_argument("--group", required=True, help="human, or clone\\<tool>")
    ap.add_argument("--speaker", required=True, help="speaker code, e.g. spk01")
    ap.add_argument("--data", default=r"D:\VoiceShield\data")
    ap.add_argument("--analysis", help="folder for the 8 kHz copies (default: data\\work\\8k\\<group>\\<speaker>)")
    args = ap.parse_args()

    files = sorted(f for f in os.listdir(args.src) if NAME.match(f) and os.path.isfile(os.path.join(args.src, f)))
    if not files:
        raise SystemExit(f"no p01..p10 or enrol recordings in {args.src}")
    print(f"{'file':<18}{'codec':<20}{'length':>8}{'speech':>9}{'floor':>8}{'SNR':>6}{'peak':>7}"
          f"{'clip%':>7}{'lead':>6}{'tail':>6}{'gain':>7}  -> analysis copy")
    for f in files:
        src = os.path.join(args.src, f)
        key = NAME.match(f).group(1).lower()
        key = "enrol" if key == "sample" else key
        ext = os.path.splitext(f)[1].lower()
        ext = ".m4a" if ext == ".mp4" else ext                  # audio-only MP4 = m4a
        is_enrol = key == "enrol"
        keep_dir = os.path.join(args.data, "reference" if is_enrol else args.group, args.speaker)
        os.makedirs(keep_dir, exist_ok=True)
        kept = os.path.join(keep_dir, key + ext)
        if not os.path.exists(kept):
            shutil.copy2(src, kept)

        x = decode(src)
        peak = 20 * np.log10(np.max(np.abs(x)) + 1e-12)
        clip = 100.0 * np.mean(np.abs(x) >= 0.999)
        rate = 24000 if is_enrol else 8000
        y = resample(x, rate)
        floor, level, lead, tail = levels(y, rate)
        gain = min(TARGET_DB - level, PEAK_LIMIT_DB - peak)
        y *= 10 ** (gain / 20)
        analysis = args.analysis or os.path.join(args.data, "work", "8k", args.group, args.speaker)
        out = (os.path.join(args.data, "reference", args.speaker, "enrol.wav") if is_enrol else
               os.path.join(analysis, key + ".wav"))
        write_wav(out, y, rate)
        print(f"{f:<18}{probe(src):<20}{len(x) / DECODE_RATE:>7.1f}s{level:>8.1f}{floor:>8.1f}{level - floor:>6.0f}"
              f"{peak:>7.1f}{clip:>7.2f}{lead:>5.1f}s{tail:>5.1f}s{gain:>+7.1f}  {os.path.relpath(out, args.data)}")
    print("levels in dBFS; SNR = speech level - noise floor; gain = applied to reach "
          f"{TARGET_DB:.0f} dBFS speech (capped at {PEAK_LIMIT_DB:.0f} dBFS peak)")


if __name__ == "__main__":
    main()
