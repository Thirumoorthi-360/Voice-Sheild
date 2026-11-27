"""Real voices vs clones: does each VoiceShield check tell them apart? (test tool TT05, T16/T17)

    py -3.11 tools\\compare_voices.py --human <8 kHz folder> --clone <8 kHz folder> --out <report.md>
                                      [--label xtts] [--codecs g711u,amrnb_12k2,...]

Pairs the files by passage (p01 ... p10), runs both through every phone codec of
rt/run_codec_tests.py (clean first), runs the detector (`vs_host -s`) on each, and reports
per check and per codec:
  - the mean of the real and the cloned recordings;
  - the effect size d = (real - clone) / pooled standard deviation, with a 95% bootstrap
    interval (2,000 resamples);
  - whether it separates them the way the check expects (the interval excludes 0 with
    the expected sign: real voices higher on "too regular / too steady / too smooth" checks).
It also counts the verdicts (LIKELY HUMAN / CAUTION / ALERT) and the highest score per group.
Writes the report (.md) and every detector row (.csv next to it).

With about ten passages per group this is a first look: wide intervals are expected.
"""
import argparse
import csv
import os
import shutil
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "rt"))
import run_codec_tests as rct  # noqa: E402

# check column -> (label, +1 if real voices should read higher, -1 if lower)
CHECKS = {
    "jitter_pct":          ("pitch too regular (jitter %)", +1),
    "shimmer_pct":         ("loudness too steady (shimmer %)", +1),
    "kurtosis":            ("residual not pulse-like (kurtosis)", +1),
    "pitch_dd_pct":        ("pitch contour too smooth (%)", +1),
    "f2_jumps_pct":        ("formant jumps (%)", -1),
    "s_since_breath":      ("no breathing (s since breath)", -1),
    "clean_pauses_pct":    ("unnaturally clean silence (%)", -1),
}
BOOT = 2000


def cohen_d(a, b):
    a, b = np.asarray(a, float), np.asarray(b, float)
    sp = np.sqrt(((len(a) - 1) * a.var(ddof=1) + (len(b) - 1) * b.var(ddof=1)) / (len(a) + len(b) - 2))
    return (a.mean() - b.mean()) / sp if sp > 0 else 0.0


def boot_ci(a, b, rng):
    a, b = np.asarray(a, float), np.asarray(b, float)
    ds = [cohen_d(rng.choice(a, len(a)), rng.choice(b, len(b))) for _ in range(BOOT)]
    return np.percentile(ds, [2.5, 97.5])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--human", required=True)
    ap.add_argument("--clone", required=True)
    ap.add_argument("--out", required=True, help="report .md (a .csv of all rows is written next to it)")
    ap.add_argument("--label", default="clone")
    ap.add_argument("--codecs", default="g711u,amrnb_12k2,amrnb_4k75,amrwb_12k65,opus_16k")
    ap.add_argument("--host", default=os.path.join(HERE, "..", "rt", "vs_host.exe" if os.name == "nt" else "vs_host"))
    args = ap.parse_args()
    ffmpeg = shutil.which("ffmpeg") or sys.exit("ffmpeg not found on PATH")
    codecs = ["clean", *args.codecs.split(",")]

    names = sorted(set(os.listdir(args.human)) & set(os.listdir(args.clone)))
    names = [n for n in names if n.startswith("p") and n.endswith(".wav")]
    if not names:
        sys.exit("no passages in both folders")

    rows = []
    for group, folder in (("real", args.human), (args.label, args.clone)):
        cdir = os.path.join(folder, "codec")
        os.makedirs(cdir, exist_ok=True)
        for n in names:
            src = os.path.join(folder, n)
            for c in codecs:
                wav = src if c == "clean" else rct.through_codec(ffmpeg, src, c, cdir)
                r = rct.detect(args.host, wav)
                r.update(group=group, passage=n[:-4], codec=c)
                rows.append(r)
        print(f"{group}: {len(names)} passages x {len(codecs)} conditions done", flush=True)

    rng = np.random.default_rng(7)
    lines = [f"# Real voices vs {args.label} clones: does each check tell them apart?", "",
             f"Passages: {', '.join(n[:-4] for n in names)} ({len(names)} per group). "
             f"Real: `{args.human}`. Clones: `{args.clone}`.", "",
             "d = (real - clone) / pooled SD, with a 95% bootstrap interval. **Separates** = the interval "
             "excludes 0 in the direction the check expects. Small groups: a first look only.", ""]
    for c in codecs:
        sub = [r for r in rows if r["codec"] == c]
        lines += [f"## {c}", "", "| Check | Real mean | Clone mean | d | 95% interval | Separates? |",
                  "|---|---|---|---|---|---|"]
        for key, (label, sign) in CHECKS.items():
            a = [float(r[key]) for r in sub if r["group"] == "real"]
            b = [float(r[key]) for r in sub if r["group"] != "real"]
            d = cohen_d(a, b)
            lo, hi = boot_ci(a, b, rng)
            ok = (lo > 0) if sign > 0 else (hi < 0)
            wrong = (hi < 0) if sign > 0 else (lo > 0)
            verdict = "**yes**" if ok else ("no: opposite way" if wrong else "no")
            lines.append(f"| {label} | {np.mean(a):.2f} | {np.mean(b):.2f} | {d:+.2f} | {lo:+.2f} to {hi:+.2f} | {verdict} |")
        for g in ("real", args.label):
            states = [r["final_state"] for r in sub if r["group"] == g]
            smax = max(float(r["max_cusum"]) for r in sub if r["group"] == g)
            counts = ", ".join(f"{s} {states.count(s)}" for s in ("LIKELY HUMAN", "CAUTION", "ALERT") if states.count(s))
            lines.append(f"\nVerdicts, {g}: {counts}; highest score {smax:.2f} (ALERT at 4).")
        lines.append("")

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    csv_path = os.path.splitext(args.out)[0] + ".csv"
    with open(csv_path, "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=["group", "passage", "codec", *[k for k in rows[0] if k not in ("group", "passage", "codec")]])
        w.writeheader()
        w.writerows(rows)
    print("wrote", args.out, "and", csv_path)


if __name__ == "__main__":
    main()
