"""Make XTTS-v2 clones of the VoiceShield passages (real-voice test, T16/T17).

    D:\\VoiceShield\\cloning_tool\\xtts-venv\\Scripts\\python.exe make_xtts_clones.py [--speaker spk01] [--only p01,p02]

Voice sample: D:\\VoiceShield\\data\\reference\\<speaker>\\enrol.wav only (never the test recordings).
Texts:        D:\\VoiceShield\\data\\passages\\pNN.txt
Output:       D:\\VoiceShield\\data\\clone\\xtts\\<speaker>\\pNN.wav (24 kHz) and NOTES.txt
Default XTTS-v2 settings, English, CPU. Model files are kept in D:\\VoiceShield\\cloning_tool\\tts_models.
The XTTS-v2 model is under the Coqui Public Model License: non-commercial use only.
"""
import os

os.environ.setdefault("TTS_HOME", r"D:\VoiceShield\cloning_tool\tts_models")
os.environ.setdefault("HF_HOME", r"D:\VoiceShield\cloning_tool\hf_home")
os.environ.setdefault("COQUI_TOS_AGREED", "1")   # CPML, non-commercial: this research test

import argparse
import datetime
import platform
import time

import torch
import TTS
from TTS.api import TTS as Synth

DATA = r"D:\VoiceShield\data"
MODEL = "tts_models/multilingual/multi-dataset/xtts_v2"
SEED = 1234


def wav_seconds(path):
    import wave
    with wave.open(path) as w:
        return w.getnframes() / w.getframerate()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--speaker", default="spk01")
    ap.add_argument("--only", help="comma-separated passages, e.g. p01,p02 (default: p01-p10)")
    args = ap.parse_args()
    passages = args.only.split(",") if args.only else [f"p{i:02d}" for i in range(1, 11)]

    enrol = os.path.join(DATA, "reference", args.speaker, "enrol.wav")
    out_dir = os.path.join(DATA, "clone", "xtts", args.speaker)
    os.makedirs(out_dir, exist_ok=True)

    t0 = time.time()
    synth = Synth(MODEL).to("cpu")
    load_s = time.time() - t0
    print(f"model loaded in {load_s:.0f} s; torch threads {torch.get_num_threads()}", flush=True)

    log = []
    for p in passages:
        text = open(os.path.join(DATA, "passages", p + ".txt"), encoding="utf-8").read().strip()
        out = os.path.join(out_dir, p + ".wav")
        torch.manual_seed(SEED)
        t = time.time()
        synth.tts_to_file(text=text, speaker_wav=enrol, language="en", file_path=out, split_sentences=True)
        took, dur = time.time() - t, wav_seconds(out)
        log.append(f"{p}: {dur:.1f} s of audio in {took:.0f} s ({took / dur:.1f}x real time)")
        print(log[-1], flush=True)

    notes = os.path.join(out_dir, "NOTES.txt")       # one block per run, added to the end
    with open(notes, "a", encoding="utf-8") as f:
        f.write(("\n" if os.path.getsize(notes) else "") if os.path.exists(notes) else "")
        f.write(f"Tool: XTTS-v2 ({MODEL}) via coqui-tts {TTS.__version__}, torch {torch.__version__}\n"
                f"Licence: Coqui Public Model License (non-commercial use)\n"
                f"Run: {datetime.datetime.now():%Y-%m-%d %H:%M} on this laptop, CPU only "
                f"({platform.processor() or platform.machine()}, {torch.get_num_threads()} threads)\n"
                f"Voice sample: reference\\{args.speaker}\\enrol.wav only; text: passages\\pNN.txt; "
                f"language en; default settings; split_sentences=True; torch seed {SEED} per passage\n"
                f"Output: 24 kHz mono WAV, not edited\n\n" + "\n".join(log) + "\n")
    print("done:", out_dir)


if __name__ == "__main__":
    main()
