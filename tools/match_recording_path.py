"""Give each clone the same recording path as the real recording of the same passage.

    py -3.11 tools\\match_recording_path.py --clone <folder of clone WAVs> --human <folder of real originals>
                                            --out <folder>

For every pNN.wav clone, looks at the real recording pNN.* (codec, bitrate, sample rate,
channels, via ffprobe) and re-encodes the clone the same way with ffmpeg:
  AAC (phone recorder)  -> pNN.m4a, same bitrate, rate and channels
  Opus (voice note)     -> pNN.ogg, same bitrate, mono
  MP3 (some recorders)  -> pNN.mp3, same bitrate, rate and channels
Then compare the clones and the real recordings after the same path, so the recording
codec is not mistaken for a difference between real and cloned voices.
Run tools\\prepare_recordings.py on --out afterwards to make the 8 kHz analysis copies.
"""
import argparse
import glob
import json
import os
import subprocess
import sys


def probe(path):
    out = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "a:0", "-show_entries",
                          "stream=codec_name,sample_rate,channels,bit_rate:format=bit_rate", "-of", "json", path],
                         capture_output=True, text=True, check=True).stdout
    j = json.loads(out)
    s = j["streams"][0]
    kbps = int(s.get("bit_rate") or j["format"].get("bit_rate") or 0) // 1000
    return s["codec_name"], int(s["sample_rate"]), int(s["channels"]), kbps


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--clone", required=True)
    ap.add_argument("--human", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)

    for clone in sorted(glob.glob(os.path.join(args.clone, "p??.wav"))):
        key = os.path.basename(clone)[:3]
        real = [p for p in glob.glob(os.path.join(args.human, key + ".*")) if not p.endswith(".wav")]
        if not real:
            print(f"{key}: no real recording to match, skipped")
            continue
        codec, rate, ch, kbps = probe(real[0])
        if codec == "aac":
            enc, ext = ["-c:a", "aac", "-b:a", f"{kbps}k", "-ar", str(rate), "-ac", str(ch)], "m4a"
        elif codec == "opus":
            enc, ext = ["-c:a", "libopus", "-b:a", f"{kbps}k", "-application", "voip", "-ac", "1"], "ogg"
        elif codec == "mp3":
            enc, ext = ["-c:a", "libmp3lame", "-b:a", f"{kbps}k", "-ar", str(rate), "-ac", str(ch)], "mp3"
        else:
            sys.exit(f"{key}: real recording codec {codec} not handled")
        out = os.path.join(args.out, f"{key}.{ext}")
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", clone, *enc, out], check=True)
        print(f"{key}: like {os.path.basename(real[0])} ({codec}, {kbps} kbps, {rate} Hz, {ch} ch) -> {out}")


if __name__ == "__main__":
    main()
