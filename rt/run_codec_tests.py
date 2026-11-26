#!/usr/bin/env python3
"""Test T15: run the simulated calls through real phone codecs, then through the detector.

    python run_codec_tests.py [--calls DIR] [--host PATH]

For every .wav in DIR (default: calls) and every codec below, encodes and decodes the
call with ffmpeg, writes the result to DIR/codec/, runs `vs_host -s` on it and prints one
table row. The "clean" row is the original file. Needs ffmpeg with libopencore_amrnb,
libvo_amrwbenc and libopus (VoiceShield.md 13.4). EVS is not covered: ffmpeg has no EVS
encoder, so it needs the 3GPP reference code.
"""
import argparse
import csv
import io
import os
import shutil
import subprocess
import sys

# name: (encoder arguments, container extension, encode sample rate)
CODECS = {
    "g711u":      (["-c:a", "pcm_mulaw"], "wav", 8000),
    "g711a":      (["-c:a", "pcm_alaw"], "wav", 8000),
    "amrnb_12k2": (["-c:a", "libopencore_amrnb", "-b:a", "12.2k"], "amr", 8000),
    "amrnb_4k75": (["-c:a", "libopencore_amrnb", "-b:a", "4.75k"], "amr", 8000),
    "amrnb_12k2_dtx": (["-c:a", "libopencore_amrnb", "-b:a", "12.2k", "-dtx", "1"], "amr", 8000),
    "amrwb_12k65": (["-c:a", "libvo_amrwbenc", "-b:a", "12.65k"], "amr", 16000),
    "opus_16k":   (["-c:a", "libopus", "-b:a", "16k", "-application", "voip"], "ogg", 8000),
}

COLUMNS = ["final_state", "first_caution_s", "first_alert_s", "jitter_pct", "shimmer_pct",
           "kurtosis", "breaths", "clean_pauses_pct", "pitch_dd_pct"]


def run(cmd):
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode != 0:
        raise RuntimeError(f"{cmd[0]} failed: {p.stderr.strip()[-400:]}")
    return p.stdout


def through_codec(ffmpeg, src, codec, out_dir):
    args, ext, rate = CODECS[codec]
    base = os.path.splitext(os.path.basename(src))[0]
    coded = os.path.join(out_dir, f"{base}_{codec}.{ext}")
    decoded = os.path.join(out_dir, f"{base}_{codec}.wav")
    if ext == "wav":       # G.711 in a WAV container: decode to a separate name
        coded = os.path.join(out_dir, f"{base}_{codec}_coded.wav")
    run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-i", src, "-ac", "1", "-ar", str(rate),
         *args, coded])
    run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-i", coded, "-ac", "1", "-ar", "8000",
         "-c:a", "pcm_s16le", decoded])
    return decoded


def detect(host, wav):
    header = run([host, "-H"])
    row = next(csv.DictReader(io.StringIO(header + run([host, wav, "-s"]))))
    return row


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--calls", default=os.path.join(here, "calls"))
    ap.add_argument("--host", default=os.path.join(here, "vs_host.exe" if os.name == "nt" else "vs_host"))
    ap.add_argument("--csv", help="also write all rows to this CSV file")
    ap.add_argument("--codecs", help="comma-separated subset of: " + ", ".join(CODECS))
    args = ap.parse_args()
    codecs = args.codecs.split(",") if args.codecs else list(CODECS)
    unknown = [c for c in codecs if c not in CODECS]
    if unknown:
        sys.exit("unknown codec(s): " + ", ".join(unknown))

    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        sys.exit("ffmpeg not found on PATH")
    out_dir = os.path.join(args.calls, "codec")
    os.makedirs(out_dir, exist_ok=True)

    calls = sorted(f for f in os.listdir(args.calls) if f.endswith(".wav"))
    rows = []
    print(f"{'call':<17}{'codec':<16}{'state':<14}{'CAUTION':>8}{'ALERT':>8}{'jitter%':>9}{'shimmer%':>9}"
          f"{'breaths':>8}{'clean%':>8}")
    for name in calls:
        src = os.path.join(args.calls, name)
        for codec in ["clean", *codecs]:
            wav = src if codec == "clean" else through_codec(ffmpeg, src, codec, out_dir)
            r = detect(args.host, wav)
            r["call"], r["codec"] = name[:-4], codec
            rows.append(r)
            t = lambda k: "-" if float(r[k]) < 0 else f"{float(r[k]):.1f}"
            print(f"{name[:-4]:<17}{codec:<16}{r['final_state']:<14}{t('first_caution_s'):>8}{t('first_alert_s'):>8}"
                  f"{float(r['jitter_pct']):>9.2f}{float(r['shimmer_pct']):>9.2f}{r['breaths']:>8}"
                  f"{float(r['clean_pauses_pct']):>8.0f}")
        print()
    if args.csv:
        with open(args.csv, "w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=["call", "codec", *[k for k in rows[0] if k not in ("call", "codec")]])
            w.writeheader()
            w.writerows(rows)


if __name__ == "__main__":
    main()
