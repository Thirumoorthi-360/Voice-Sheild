#!/usr/bin/env python3
"""Generate simulated two-sided calls for the VoiceShield call layer (test tool TT07).

    python make_dialogs.py [--out DIR] [--seed N] [--dur SECONDS] [--only a,b]

Each call is a stereo 8 kHz WAV as the user's device hears it: left = the caller (after the
network delay), right = the user's microphone. NAME.truth.txt lists what was scripted: each
caller reply gap as the device sees it, each caller backchannel, and each user interruption
with the caller's reaction, so the call layer's measurements can be checked (test T40).

Callers (the same script seed, different behaviour):
  dlg_genuine              human voice and timing: replies 0.2 s +- 0.35 s after the user, plus
                           the network round trip; backchannels; usually stops when interrupted
  dlg_genuine_jitter       the same on a jittery line (the round trip varies +-100 ms per turn)
  dlg_bot_cascaded         bot voice, cascaded agent (speech recognition -> LLM -> TTS): replies
                           0.95 s +- 0.06 s, no backchannels, talks over interruptions
  dlg_bot_cascaded_jitter  the same on a jittery line
  dlg_bot_fast             bot voice, low-latency speech-to-speech agent: replies 0.25 s +- 0.04 s,
                           no backchannels, stops 0.1-0.18 s after an interruption (too soon to
                           count: the call layer can't tell that from the end of a sentence)
  dlg_adv_cascaded         adversarial bot voice (jitter and shimmer added) with cascaded timing
  dlg_adv_fast             adversarial bot voice with low-latency timing
The bots' pauses carry codec comfort noise, as on a real phone line.

Like make_test_calls.py these are circular: the timing is built from the same model the
conversation checks look for. They test the code, not whether the checks work on real calls.
"""
import argparse
import math
import os

import numpy as np
from scipy.io import wavfile

import make_test_calls as mtc
from make_test_calls import FS, PROFILES, VOWELS

RTT = 0.30                      # network round trip, s (constant part)
NET_JITTER = 0.10               # per-turn spread of the round trip on a jittery line, s

# reply: (mean, sd, low, high) of the caller's reaction time tau, s; the device sees tau + RTT.
# backchannel: seconds of user speech between backchannels (None = never).
# yield_s: how soon the caller stops when the user talks over it (None = keeps talking).
TIMING = {
    "human":    dict(reply=(0.20, 0.35, -0.40, 1.80), backchannel=(3.0, 7.0), yield_s=(0.3, 1.0), ignore_p=0.1),
    "cascaded": dict(reply=(0.95, 0.06, 0.75, 1.20), backchannel=None, yield_s=None, ignore_p=1.0),
    "fast":     dict(reply=(0.25, 0.04, 0.15, 0.40), backchannel=None, yield_s=(0.10, 0.18), ignore_p=0.0),
}
VOICES = {
    "human": PROFILES["human_like"],
    "bot": PROFILES["bot_codec_noise"],
    "adversarial": dict(PROFILES["bot_adversarial"], background="comfort"),
}
CALLS = {
    "dlg_genuine":             ("human", "human", 0.0),
    "dlg_genuine_jitter":      ("human", "human", NET_JITTER),
    "dlg_bot_cascaded":        ("bot", "cascaded", 0.0),
    "dlg_bot_cascaded_jitter": ("bot", "cascaded", NET_JITTER),
    "dlg_bot_fast":            ("bot", "fast", 0.0),
    "dlg_adv_cascaded":        ("adversarial", "cascaded", 0.0),
    "dlg_adv_fast":            ("adversarial", "fast", 0.0),
}
USER_PITCH = 1.6                # the user speaks higher, so the two sides are easy to tell apart
VOWEL_NAMES = list(VOWELS)


def make_phrase(rng, t, plen):
    """One phrase of syllables from t, about plen seconds (as make_test_calls.make_plan)."""
    end = t + plen
    syl, fric = [], []
    s = t
    while True:
        d = min(rng.uniform(0.12, 0.26), end - s)
        syl.append([s, s + d, str(rng.choice(VOWEL_NAMES)), False])
        s += d
        if s >= end - 0.25:
            break
        r = rng.random()
        if r < 0.30:
            fd = rng.uniform(0.04, 0.09)
            fric.append((s, s + fd))
            s += fd
        elif r < 0.55:
            s += rng.uniform(0.02, 0.05)
        else:
            syl[-1][3] = True
    return dict(t0=t, t1=syl[-1][1], syl=syl, fric=fric,
                base=rng.uniform(108.0, 125.0), phase=rng.uniform(0, 2 * math.pi))


def make_turn(rng, t, n, last_len=None):
    """n phrases with breathing pauses between them; last_len sets the last phrase's length."""
    phrases = []
    for i in range(n):
        plen = rng.uniform(*last_len) if (last_len and i == n - 1) else rng.uniform(1.4, 3.2)
        phrases.append(make_phrase(rng, t, plen))
        t = phrases[-1]["t1"] + rng.uniform(0.40, 0.85)
    return phrases


def backchannel_phrase(rng, t, dur):
    return dict(t0=t, t1=t + dur, syl=[[t, t + dur, str(rng.choice(["oh", "aa", "eh"])), False]], fric=[],
                base=rng.uniform(108.0, 125.0), phase=rng.uniform(0, 2 * math.pi))


def truncate(p, tc):
    """The phrase cut at time tc (the caller stops talking)."""
    syl = [list(s) for s in p["syl"] if s[0] < tc - 0.04]
    if not syl:
        return None
    syl[-1][1] = min(syl[-1][1], tc)
    syl[-1][3] = False
    fric = [(a, b) for a, b in p["fric"] if b <= syl[-1][1]]
    return dict(p, syl=syl, fric=fric, t1=syl[-1][1])


def clipped_normal(rng, mu, sd, lo, hi):
    return float(np.clip(rng.normal(mu, sd), lo, hi))


def script(rng, timing, jitter, dur):
    """The conversation: caller and user phrases on the device's timeline, and the truth."""
    tm = TIMING[timing]
    caller, user, truth = [], [], []

    first = make_phrase(rng, 0.5, rng.uniform(0.6, 0.9))        # the user answers: "Hello?"
    user.append(first)
    user_end = first["t1"]
    while True:
        rtt = max(0.1, RTT + jitter * rng.standard_normal())
        gap = clipped_normal(rng, *tm["reply"]) + rtt            # what the device sees
        start = user_end + gap
        if start > dur - 8.0:
            break
        n = int(rng.integers(1, 4))
        barge = n >= 2 and rng.random() < 0.5
        turn = make_turn(rng, start, n, last_len=(3.2, 3.6) if barge else None)
        if turn[-1]["t1"] > dur - 1.0:
            break
        truth.append(("gap", start, gap))
        user_next = None
        if barge:                                                # the user talks over the last phrase
            bp = turn[-1]
            tb = bp["t0"] + rng.uniform(0.4, 0.7)
            up = make_phrase(rng, tb, rng.uniform(2.6, 3.4))
            user.append(up)
            stops = tm["yield_s"] is not None and rng.random() >= tm["ignore_p"]
            if stops:
                cut = truncate(bp, tb + rng.uniform(*tm["yield_s"]))
                turn[-1] = cut
                truth.append(("barge", tb, "yielded", cut["t1"] - tb))
                caller.extend(turn)
                user_end = up["t1"]                              # the caller replies to the interruption
                continue
            truth.append(("barge", tb, "ignored", 0.0))
            user_next = up["t1"] + rng.uniform(0.4, 0.8)
        caller.extend(turn)
        caller_end = turn[-1]["t1"]

        ustart = caller_end + clipped_normal(rng, 0.30, 0.25, -0.10, 1.20)
        if user_next is not None:
            ustart = max(ustart, user_next)
        n_user = int(rng.integers(3, 6)) if rng.random() < 0.4 else int(rng.integers(1, 3))
        uturn = make_turn(rng, ustart, n_user)
        if uturn[-1]["t1"] > dur - 4.0:
            break
        user.extend(uturn)
        user_end = uturn[-1]["t1"]

        if tm["backchannel"]:                                    # "mm" while the user talks
            pauses = [(a["t1"], b["t0"]) for a, b in zip(uturn, uturn[1:])]
            t = ustart + 1.5 + rng.uniform(0.5, 3.0)
            while t < user_end - 1.2:
                bd = rng.uniform(0.25, 0.45)
                bs = t
                for a, b in pauses:
                    if a - 0.3 <= t <= b and b - a - 0.1 >= bd:
                        bs = a + (b - a - bd) / 2                # in the user's breathing pause
                        break
                if bs + bd > user_end - 1.0:
                    break
                caller.append(backchannel_phrase(rng, bs, bd))
                truth.append(("backchannel", bs, bd))
                t = bs + bd + rng.uniform(*tm["backchannel"])

    caller.sort(key=lambda p: p["t0"])
    user.sort(key=lambda p: p["t0"])
    for p in user:
        p["base"] *= USER_PITCH
    return caller, user, sorted(truth, key=lambda e: e[1])


def track(name, prof, phrases, dur, seed):
    rng = np.random.default_rng(seed + 7)
    noise = mtc.shaped_noise(rng, int(dur * FS), (2400.0, 3700.0), 1.0)    # fricatives
    pcm, _, breaths = mtc.make_call(name, prof, phrases, dur, seed, noise)
    return pcm, breaths


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=".", help="output folder (default: current folder)")
    ap.add_argument("--seed", type=int, default=7, help="script seed; same seed = same calls")
    ap.add_argument("--dur", type=float, default=120.0, help="call length in seconds")
    ap.add_argument("--only", help="comma-separated subset of: " + ", ".join(CALLS))
    args = ap.parse_args()
    wanted = args.only.split(",") if args.only else list(CALLS)

    os.makedirs(args.out, exist_ok=True)
    print(f"script seed {args.seed}: {args.dur:.0f} s two-sided calls (left = caller, right = user)")
    for i, (name, (voice, timing, jitter)) in enumerate(CALLS.items()):
        if name not in wanted:
            continue
        rng = np.random.default_rng(args.seed * 1000 + 17)       # same script seed for every call
        caller, user, truth = script(rng, timing, jitter, args.dur)
        seed = args.seed * 100 + 50 + i
        left, breaths = track(name, VOICES[voice], caller, args.dur, seed)
        right, _ = track(name + "_user", PROFILES["human_like"], user, args.dur, seed + 1000)
        wavfile.write(os.path.join(args.out, name + ".wav"), FS, np.stack([left, right], axis=1))

        gaps = [e[2] for e in truth if e[0] == "gap"]
        barges = [e for e in truth if e[0] == "barge"]
        with open(os.path.join(args.out, name + ".truth.txt"), "w") as f:
            f.write(f"# {name}: voice {voice}, timing {timing}, round trip {RTT:.2f} s, "
                    f"jitter {jitter * 1000:.0f} ms (make_dialogs.py, seed {args.seed})\n")
            f.write("# gap <caller start s> <gap s> | backchannel <start s> <length s> | "
                    "barge <user start s> yielded <delay s> | barge <user start s> ignored 0\n")
            for e in truth:
                f.write(f"{e[0]} {e[1]:.3f} " + (f"{e[2]} {e[3]:.3f}" if e[0] == "barge" else f"{e[2]:.3f}") + "\n")
        print(f"  {name}.wav: {len(gaps)} replies (gap mean {1000 * np.mean(gaps):.0f} ms, "
              f"spread {1000 * np.std(gaps, ddof=1):.0f} ms), "
              f"{sum(e[0] == 'backchannel' for e in truth)} backchannels, {len(barges)} interruptions "
              f"({sum(e[2] == 'ignored' for e in barges)} talked over), {breaths} caller breaths")


if __name__ == "__main__":
    main()
