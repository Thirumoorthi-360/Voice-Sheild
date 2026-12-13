"""Combine the real-vs-clone results of several speakers (output of compare_voices.py).

    py -3.11 tools\\pool_speakers.py --run spk01=<rows.csv> --run spk03=<rows.csv> ... --out <report.md>

For every codec and check:
  - d per speaker (real vs that speaker's own clones) with a 95% bootstrap interval, and how many
    speakers it separates in the expected direction;
  - d over all speakers pooled;
  - how well ONE fixed threshold separates real from cloned recordings over all speakers
    (best balanced accuracy), against a threshold set per speaker (mean of the per-speaker best).
    A large gap means the check needs a per-person baseline rather than a global threshold.
Also counts the verdicts. Writes the report (.md) and the per-speaker d values (.csv next to it).
"""
import argparse
import csv
import os

import numpy as np

CHECKS = {
    "shimmer_pct":      ("Shimmer (%)", +1),
    "pitch_dd_pct":     ("Pitch contour (%)", +1),
    "jitter_pct":       ("Jitter (%)", +1),
    "s_since_breath":   ("No breathing (s)", -1),
    "clean_pauses_pct": ("Clean silence (%)", -1),
    "f2_jumps_pct":     ("F2 jumps (%)", -1),
    "kurtosis":         ("Kurtosis", +1),
}
CODECS = ["clean", "g711u", "amrnb_12k2", "amrnb_4k75", "amrwb_12k65", "opus_16k"]
BOOT = 2000


def cohen_d(a, b):
    a, b = np.asarray(a, float), np.asarray(b, float)
    sp = np.sqrt(((len(a) - 1) * a.var(ddof=1) + (len(b) - 1) * b.var(ddof=1)) / (len(a) + len(b) - 2))
    return (a.mean() - b.mean()) / sp if sp > 0 else 0.0


def boot_ci(a, b, rng):
    a, b = np.asarray(a, float), np.asarray(b, float)
    ds = [cohen_d(rng.choice(a, len(a)), rng.choice(b, len(b))) for _ in range(BOOT)]
    return np.percentile(ds, [2.5, 97.5])


def best_balanced_accuracy(real, clone, sign):
    """Best balanced accuracy of 'clone if value is on the suspicious side of t' over all t."""
    real, clone = np.asarray(real, float), np.asarray(clone, float)
    best = 0.5
    for t in np.unique(np.concatenate([real, clone])):
        if sign > 0:      # suspicious when low
            tpr, tnr = np.mean(clone <= t), np.mean(real > t)
        else:             # suspicious when high
            tpr, tnr = np.mean(clone >= t), np.mean(real < t)
        best = max(best, (tpr + tnr) / 2)
    return best


def balanced_accuracy(score_real, score_clone, t):
    return (np.mean(np.asarray(score_clone) > t) + np.mean(np.asarray(score_real) <= t)) / 2


def fit_logistic(x, y, l2=1.0, steps=3000, lr=0.1):
    """Plain L2-regularised logistic regression by gradient descent (x already standardised)."""
    w, b = np.zeros(x.shape[1]), 0.0
    for _ in range(steps):
        p = 1 / (1 + np.exp(-(x @ w + b)))
        w -= lr * (x.T @ (p - y) / len(y) + l2 * w / len(y))
        b -= lr * np.mean(p - y)
    return w, b


def held_out_speaker(rows, spks, codec, baseline):
    """Leave one speaker out: learn on the others, test on the held-out speaker.

    Features are the seven checks per recording. With baseline=True each recording is first
    expressed relative to the same speaker's OTHER real recordings (z-score against the real
    passages that are not this passage), as a per-person voice profile would allow.
    Returns the mean balanced accuracy per single check (direction and threshold learned) and
    for a logistic regression over all seven.
    """
    keys = list(CHECKS)
    data = {}
    for s in spks:
        sub = [r for r in rows[s] if r["codec"] == codec]
        real = {r["passage"]: np.array([float(r[k]) for k in keys]) for r in sub if r["group"] == "real"}
        clone = {r["passage"]: np.array([float(r[k]) for k in keys]) for r in sub if r["group"] != "real"}
        x, y = [], []
        for p in sorted(real):
            ref = np.array([v for q, v in real.items() if q != p])
            for v, lab in ((real[p], 0), (clone[p], 1)):
                x.append((v - ref.mean(0)) / (ref.std(0, ddof=1) + 1e-9) if baseline else v)
                y.append(lab)
        data[s] = (np.array(x), np.array(y))
    single = {k: [] for k in keys}
    logit = []
    for held in spks:
        xtr = np.vstack([data[s][0] for s in spks if s != held])
        ytr = np.concatenate([data[s][1] for s in spks if s != held])
        xte, yte = data[held]
        for j, k in enumerate(keys):
            best, best_rule = -1, None
            for sgn in (1, -1):
                v = sgn * xtr[:, j]
                for t in np.unique(v):
                    acc = balanced_accuracy(v[ytr == 0], v[ytr == 1], t)
                    if acc > best:
                        best, best_rule = acc, (sgn, t)
            sgn, t = best_rule
            v = sgn * xte[:, j]
            single[k].append(balanced_accuracy(v[yte == 0], v[yte == 1], t))
        mu, sd = xtr.mean(0), xtr.std(0) + 1e-9
        w, b = fit_logistic((xtr - mu) / sd, ytr)
        z = (xte - mu) / sd @ w + b
        logit.append(balanced_accuracy(z[yte == 0], z[yte == 1], 0.0))
    return {k: float(np.mean(v)) for k, v in single.items()}, float(np.mean(logit)), logit


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--run", action="append", required=True, help="speaker=compare_voices rows .csv")
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    rows = {}
    for r in a.run:
        spk, path = r.split("=", 1)
        with open(path, encoding="utf-8") as f:
            rows[spk] = list(csv.DictReader(f))
    spks = list(rows)
    rng = np.random.default_rng(7)
    out_rows = []
    n_pairs = {s: len({r["passage"] for r in rows[s] if r["group"] == "real"}) for s in spks}
    lines = ["# Real voices vs XTTS-v2 clones, several speakers", "",
             "Speakers and passages: " + ", ".join(f"{s} ({n_pairs[s]})" for s in spks) +
             f"; {sum(n_pairs.values())} real and {sum(n_pairs.values())} cloned recordings per channel.",
             "Each clone has the recording codec and room noise of the matching real recording.", "",
             "Per-speaker d = (real - clone) / pooled SD within that speaker; sign flipped so that a positive "
             "value always means the check separates in the direction it assumes. **n sep** = speakers whose "
             "95% bootstrap interval excludes 0 in that direction (opp = the other way). Pooled d mixes all "
             "speakers. One threshold = best balanced accuracy of a single threshold over all speakers, in the "
             "assumed direction; either way = the same with the direction free (as a learned weight could flip "
             "it); per speaker = mean of the best balanced accuracy with a threshold set for each speaker "
             "(assumed direction; optimistic with about ten recordings each).", ""]
    for c in CODECS:
        lines += [f"## {c}", "",
                  "| Check | " + " | ".join(spks) + " | n sep | pooled d | one threshold | either way | per speaker |",
                  "|---|" + "---|" * len(spks) + "---|---|---|---|---|"]
        for key, (label, sign) in CHECKS.items():
            cells, sep, opp, accs = [], 0, 0, []
            all_r, all_c = [], []
            for s in spks:
                sub = [r for r in rows[s] if r["codec"] == c]
                re_ = [float(r[key]) for r in sub if r["group"] == "real"]
                cl_ = [float(r[key]) for r in sub if r["group"] != "real"]
                d = sign * cohen_d(re_, cl_)
                lo, hi = sorted(sign * x for x in boot_ci(re_, cl_, rng))
                sep += lo > 0
                opp += hi < 0
                cells.append(f"{d:+.1f}" + ("*" if lo > 0 else ("°" if hi < 0 else "")))
                accs.append(best_balanced_accuracy(re_, cl_, sign))
                all_r += re_
                all_c += cl_
                out_rows.append({"codec": c, "check": label, "speaker": s, "d": round(d, 3), "lo": round(lo, 3),
                                 "hi": round(hi, 3), "real_mean": round(np.mean(re_), 3),
                                 "clone_mean": round(np.mean(cl_), 3)})
            pooled = sign * cohen_d(all_r, all_c)
            one = best_balanced_accuracy(all_r, all_c, sign)
            either = max(one, best_balanced_accuracy(all_r, all_c, -sign))
            lines.append(f"| {label} | " + " | ".join(cells) +
                         f" | {sep}/{len(spks)}" + (f" ({opp} opp)" if opp else "") +
                         f" | {pooled:+.1f} | {one:.2f} | {either:.2f} | {np.mean(accs):.2f} |")
        for g in ("real", "clone"):
            states = [r["final_state"] for s in spks for r in rows[s]
                      if r["codec"] == c and (r["group"] == "real") == (g == "real")]
            counts = ", ".join(f"{k} {states.count(k)}" for k in ("LIKELY HUMAN", "CAUTION", "ALERT") if states.count(k))
            lines.append(f"\nVerdicts, {g}: {counts}.")
        lines += ["", "\\* separates as assumed (interval excludes 0); ° separates the opposite way.", ""]
        lines += ["Held-out speaker test (learn direction, threshold or weights on the other speakers, "
                  "test on this one; mean balanced accuracy over the held-out speakers, 0.50 = chance):", "",
                  "| Features | " + " | ".join(CHECKS[k][0] for k in CHECKS) + " | all seven (logistic) | per held-out speaker |",
                  "|---|" + "---|" * len(CHECKS) + "---|---|"]
        for baseline, name in ((False, "raw values"), (True, "relative to own real voice")):
            single, mean_logit, per = held_out_speaker(rows, spks, c, baseline)
            lines.append(f"| {name} | " + " | ".join(f"{single[k]:.2f}" for k in CHECKS) +
                         f" | **{mean_logit:.2f}** | " + ", ".join(f"{s} {v:.2f}" for s, v in zip(spks, per)) + " |")
            out_rows.append({"codec": c, "check": f"held-out logistic ({name})", "speaker": "all",
                             "d": round(mean_logit, 3), "lo": "", "hi": "", "real_mean": "", "clone_mean": ""})
        lines.append("")
    with open(a.out, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    csv_path = os.path.splitext(a.out)[0] + ".csv"
    with open(csv_path, "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=list(out_rows[0]))
        w.writeheader()
        w.writerows(out_rows)
    print("wrote", a.out, "and", csv_path)


if __name__ == "__main__":
    main()
