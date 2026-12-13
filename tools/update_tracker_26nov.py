"""Add the 26 Nov 2026 work (call layer E06, test tools TT06-TT07, tests T40-T41) to the tracker.

    py -3.11 tools\\update_tracker_26nov.py [workbook]

Applies on top of the filled-in tracker (default D:\\VoiceShield\\tracker\\VoiceShield_Project_Split_updated.xlsx, as
written by update_tracker.py), in place, so nothing already in it is lost. Running it twice is
harmless: rows are set, not added again.
"""
import sys
from copy import copy

from openpyxl import load_workbook

PATH = sys.argv[1] if len(sys.argv) > 1 else r"D:\VoiceShield\tracker\VoiceShield_Project_Split_updated.xlsx"
wb = load_workbook(PATH)


def find(ws, key):
    for row in ws.iter_rows(min_row=2):
        if row[0].value == key:
            return row[0].row
    return None


def set_row(ws, key, updates):
    r = find(ws, key)
    if r is None:
        raise KeyError(key)
    for col, val in updates.items():
        ws[f"{col}{r}"].value = val


def append_row(ws, values):
    """Add a row styled like the last one; '{r}' in a value becomes the new row number."""
    last = ws.max_row
    r = last + 1
    for col, v in enumerate(values, start=1):
        src, dst = ws.cell(row=last, column=col), ws.cell(row=r, column=col)
        dst.value = v.replace("{r}", str(r)) if isinstance(v, str) else v
        dst.font, dst.fill, dst.border = copy(src.font), copy(src.fill), copy(src.border)
        dst.alignment, dst.number_format = copy(src.alignment), src.number_format
    ws.auto_filter.ref = f"A1:{ws.cell(row=1, column=ws.max_column).column_letter}{r}"


def add_or_set(ws, values):
    r = find(ws, values[0])
    if r is None:
        append_row(ws, values)
    else:
        for col, v in enumerate(values, start=1):
            ws.cell(row=r, column=col).value = v.replace("{r}", str(r)) if isinstance(v, str) else v


COMPONENT = '=IFERROR(INDEX(Executable!$B$2:$B$200,MATCH(E{r},Executable!$A$2:$A$200,0)),"")'

ex = wb["Executable"]          # C File(s), G Status, K Notes
set_row(ex, "E02", {"K": "Rebuilt 21 Nov 2026 in D:\\VoiceShield\\code\\rt. 26 Nov: 6.9 KB code (Cortex-M4F, GCC 15.2), "
                         "7.9 KB state, no heap; three conversation checks added, set by the call layer (E06). "
                         "Thresholds and weights are initial values."})
set_row(ex, "E06", {"C": "rt/vs_call.h, rt/vs_call.cpp (call layer)",
                    "G": "Built - not run on board",
                    "K": "Built 26 Nov 2026: voice activity and turns on both sides; reply-gap spread (from 6 gaps), "
                         "caller backchannels, interruptions talked over (from 2), fed to the CUSUM as slow checks. "
                         "Off when the sides are mixed (speakerphone). 2.9 KB code, 228 B RAM (Cortex-M4F). "
                         "Weights are placeholders. The firmware still feeds one stream (needs E05)."})
set_row(ex, "E09", {"C": "rt/voiceshield_rt.cpp (vs_set_context)",
                    "G": "Built - not run on board",
                    "K": "Built 21 Nov 2026 with E04: S0 = max(0, pi0), applied once (T23 passed). Still needs "
                         "caller-ID information from the device, which an earbud may not have."})

tt = wb["Test Tools"]          # C File / source, F Used by tests, G Status, I Notes
set_row(tt, "TT01", {"I": "Rebuilt 21 Nov 2026 (D:\\VoiceShield\\code\\rt). 26 Nov: a stereo WAV is a two-sided call "
                          "through the call layer (-e events, -m both sides mixed, -1 caller side only)."})
set_row(tt, "TT06", {"C": "rt/make_dialogs.py (network model)", "G": "Built",
                     "I": "Built 26 Nov 2026 inside TT07: 300 ms round trip, steady or varying +-100 ms per turn. "
                          "Packet loss not covered."})
set_row(tt, "TT07", {"C": "rt/make_dialogs.py", "F": "T22, T28, T30, T40, T41", "G": "Built",
                     "I": "Built 26 Nov 2026: seven 120 s stereo calls (caller left, user right): genuine, cascaded "
                          "bot, low-latency bot and adversarial voice, steady and jittery lines, each with a truth "
                          "file of every gap, backchannel and interruption. Not simulated yet: attack B (voice "
                          "changer) and stressed genuine callers."})

tc = wb["Test Cases"]          # G Tools, I Result so far, J Status
set_row(tc, "T10", {"I": "CUSUM build: evades (highest S 1.56 vs h 4). The old fusion's ALERT at 23 s came only "
                         "from re-counting no-breath and clean-silence evidence. Doc build: evaded. "
                         "26 Nov, two-sided calls: still evades with cascaded timing (highest S 1.8); with "
                         "low-latency timing ALERT at 61.4 s (74.5 s from the voice alone)."})
set_row(tc, "T14", {"I": "GCC 15.2 -O2 (26 Nov): M4F 6,948 B code (+2,860 B call layer), M55 7,512 B; state "
                         "7,916 B (+228 B call layer); no double maths. A55 not built (no AArch64 compiler here)."})
set_row(tc, "T20", {"I": "6 genuine sims (25 s + 5 x 60 s): highest S 1.14 vs h 4. With c = 0 a genuine call "
                         "alerts. 26 Nov: two-sided genuine calls (steady and jittery line): highest S 0.73 and 1.41."})
set_row(tc, "T21", {"I": "Slow-check increments sum to w x final suspicion (bot and human-like) within 1e-3. "
                         "26 Nov: the three conversation checks too (two-sided genuine and cascaded-bot calls)."})
set_row(tc, "T28", {"G": "TT06, TT07, tests/test_call.cpp",
                    "I": "Simulated two-sided calls (26 Nov): spread 372 / 390 ms genuine (steady / jittery line) "
                         "vs 63 / 171 ms cascaded bot and 58 ms low-latency bot. +300 ms constant delay: mean "
                         "+300 ms, spread unchanged. Circular: the timing is built from the model.",
                    "J": "Passed"})
set_row(tc, "T36", {"I": "26 Nov: detector 6.9-8.2 KB code on all ten, call layer 2.8-3.5 KB; M0+, M3, M23 "
                         "emulate floating point. AArch64 not built."})
set_row(tc, "T38", {"I": "Fixed: clean bot ALERT 8.76 s vs 8.79 s, jitter 0.270% vs 0.267%. Lite alerts sooner "
                         "(6.4 s) because the offset shrinks without formant tracking. 26 Nov: the call layer "
                         "tests (T40, T41) pass for every profile too."})
add_or_set(tc, ["T40", "Call layer measures the script", "Logic",
                "Reply gaps, caller backchannels and user interruptions measured by the call layer against the "
                "generator's script, on seven two-sided calls.",
                "E06", COMPONENT, "TT07, tests/test_call.cpp",
                "Every scripted gap (within 60 ms), backchannel and countable interruption found; none extra",
                "All seven calls: every gap found (worst error 20 ms), every backchannel and countable "
                "interruption, none extra; float, fixed and fixed+lite.",
                "Passed", None, "Framework 4.5"])
add_or_set(tc, ["T41", "Conversation checks off without both sides", "Logic",
                "Caller side only: same as the detector alone, window for window. Both sides mixed "
                "(speakerphone): conversation checks never ready, add nothing.",
                "E06", COMPONENT, "TT07, tests/test_call.cpp",
                "Identical windows; zero conversation evidence when mixed",
                "Passed on the genuine and cascaded-bot calls. Mixed audio delays the clean bot's ALERT "
                "from 10.3 s to 29.6 s.",
                "Passed", None, "VoiceShield.md 13.5; Framework 10"])

ov = wb["Overview"]
ov["A2"].value = ("Built from VoiceShield.md and VoiceShield_Framework.md (revised 20 Nov 2026). Updated 21 Nov 2026: "
                  "E01-E04, E16 and E17 and test tools TT01-TT03 are built in D:\\VoiceShield. Updated 26 Nov 2026: "
                  "the call layer's conversation checks (E06) and the two-sided call generator (TT06-TT07), tests "
                  "T40-T41. All runs are on simulated calls; nothing has run on a board yet.")

wb.calculation.fullCalcOnLoad = True
try:
    wb.save(PATH)
except PermissionError:
    raise SystemExit("NOT SAVED: the workbook is open in Excel. Close it and run this script again.")

wb2 = load_workbook(PATH)
for sheet, col in (("Executable", "G"), ("Test Tools", "G"), ("Test Cases", "J")):
    ws = wb2[sheet]
    print(sheet, {ws[f"A{r}"].value: ws[f"{col}{r}"].value for r in range(2, ws.max_row + 1)})
print("formula check:", wb2["Test Cases"]["F41"].value, "|", wb2["Test Cases"]["F42"].value)
print("validations:", [len(wb2[s].data_validations.dataValidation) for s in ("Executable", "Test Tools", "Test Cases")],
      "cond. formats:", [len(wb2[s].conditional_formatting) for s in ("Executable", "Test Tools", "Test Cases")])
