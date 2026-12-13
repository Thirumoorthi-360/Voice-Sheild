"""Work out which passage each unlabelled recording is, without speech recognition.

    <python with librosa> tools\\identify_passages.py --ref <name>=<folder> [--ref ...]
                                                     [--unknown <folder> ...] [--validate]

Every reference folder holds recordings named after their passage (p01 ... p10, any case, any
extension; "P01.m4a", "p01.wav" and "p01.wav.mp4" all work). Each recording is cut to its speech,
turned into normalised MFCC frames, and compared with every reference recording by dynamic time
warping (DTW); the cost is averaged over the reference speakers. The same text gives a lower
alignment cost than a different text, even across speakers.

--validate   for each reference speaker, label its recordings using only the other references and
             report how many come out right (checks the method before trusting it).
--unknown    label each file in the folder; prints the best passage, its margin over the second
             best, and a one-to-one assignment (each passage used at most once, Hungarian method).
"""
import argparse
import os
import re
import subprocess

import librosa
import numpy as np
from scipy.optimize import linear_sum_assignment

SR = 8000
HOP = 160           # 20 ms
FULL = False
NAME = re.compile(r"^(p\d{2}|sample|enrol)\b", re.IGNORECASE)       # sample = enrol (the voice sample)
AUDIO = (".wav", ".m4a", ".mp3", ".mp4", ".ogg", ".opus", ".aac", ".flac")


def decode(path):
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-ac", "1", "-ar", str(SR), "-f", "f32le",
                          "-acodec", "pcm_f32le", "-"], capture_output=True, check=True).stdout
    return np.frombuffer(raw, dtype=np.float32).astype(np.float64)


def features(path):
    x = decode(path)
    x, _ = librosa.effects.trim(x, top_db=35, frame_length=400, hop_length=HOP)
    m = librosa.feature.mfcc(y=x, sr=SR, n_mfcc=14, n_fft=256, win_length=200, hop_length=HOP,
                             n_mels=26, fmin=100, fmax=3800)[1:]           # drop c0 (loudness)
    e = librosa.feature.rms(y=x, frame_length=200, hop_length=HOP)[0]
    m = m[:, e > 10 ** (-40 / 20) * e.max()]                             # keep frames with speech
    m = (m - m.mean(axis=1, keepdims=True)) / (m.std(axis=1, keepdims=True) + 1e-9)
    return m


def cost(a, b):
    d, wp = librosa.sequence.dtw(X=a, Y=b, metric="euclidean", backtrack=True)
    return d[-1, -1] / len(wp)


def load_folder(folder, labelled):
    out = {}
    for f in sorted(os.listdir(folder)):
        if not f.lower().endswith(AUDIO):
            continue
        m = NAME.match(f)
        if labelled and not m:
            continue
        key = m.group(1).lower().replace("sample", "enrol") if (labelled and m) else f
        out[key] = features(os.path.join(folder, f))
    return out


def score(feats, refs):
    """Matrix files x passages of mean DTW cost over the reference speakers that have the passage."""
    passages = sorted({p for r in refs.values() for p in r})
    names = list(feats)
    c = np.full((len(names), len(passages)), np.nan)
    for i, n in enumerate(names):
        for j, p in enumerate(passages):
            v = [cost(feats[n], r[p]) for r in refs.values() if p in r]
            c[i, j] = np.mean(v)
    return names, passages, c


def report(names, passages, c, truth=None):
    rows, cols = linear_sum_assignment(c)
    assign = {names[r]: passages[k] for r, k in zip(rows, cols)}
    right = 0
    for i, n in enumerate(names):
        order = np.argsort(c[i])
        best, second = passages[order[0]], passages[order[1]]
        margin = c[i, order[1]] - c[i, order[0]]
        mark = ""
        if truth is not None:
            ok = truth[n] == assign[n]
            right += ok
            mark = "  ok" if ok else f"  WRONG (is {truth[n]})"
        print(f"  {n:<28} best {best} (next {second}, margin {margin:.3f})  assigned {assign[n]}{mark}")
        if FULL:
            print("      " + "  ".join(f"{passages[k]} {c[i, k]:.3f}" for k in order))
    if truth is not None:
        print(f"  -> {right} of {len(names)} right")
    return assign


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ref", action="append", required=True, help="name=folder of labelled recordings")
    ap.add_argument("--unknown", action="append", default=[])
    ap.add_argument("--validate", action="store_true")
    ap.add_argument("--full", action="store_true", help="also print every passage's cost, best first")
    a = ap.parse_args()
    global FULL
    FULL = a.full
    refs = {}
    for r in a.ref:
        name, folder = r.split("=", 1)
        refs[name] = load_folder(folder, labelled=True)
        print(f"reference {name}: {len(refs[name])} recordings")
    if a.validate:
        for held in refs:
            others = {k: v for k, v in refs.items() if k != held}
            print(f"\nvalidate {held} against {', '.join(others)}:")
            names, passages, c = score(refs[held], others)
            report(names, passages, c, truth={n: n for n in names})
    for folder in a.unknown:
        print(f"\nunknown {folder}:")
        feats = load_folder(folder, labelled=False)
        names, passages, c = score(feats, refs)
        report(names, passages, c)


if __name__ == "__main__":
    main()
