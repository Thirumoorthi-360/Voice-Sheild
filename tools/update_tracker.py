"""Update D:\\VoiceShield\\tracker\\VoiceShield_Project_Split.xlsx with the results of the 21 Nov 2026 build."""
from copy import copy

from openpyxl import load_workbook

import sys

PATH = r"D:\VoiceShield\tracker\VoiceShield_Project_Split.xlsx"
OUT = sys.argv[1] if len(sys.argv) > 1 else PATH      # optional: write the result to another file
wb = load_workbook(PATH)

def set_row(ws, key, updates):
    for row in ws.iter_rows(min_row=2):
        if row[0].value == key:
            for col, val in updates.items():
                ws[f"{col}{row[0].row}"].value = val
            return
    raise KeyError(key)

ex = wb["Executable"]          # C File(s), G Status, K Notes
set_row(ex, "E01", {"G": "Next", "K": "Source not on this computer; rebuild from VoiceShield.md Parts A-E."})
set_row(ex, "E02", {"G": "Built - not run on board",
                    "K": "Rebuilt 21 Nov 2026 in D:\\VoiceShield\\code\\rt. 6.3 KB code (Cortex-M4F, GCC 15.2), "
                         "6.3 KB state, no heap. Thresholds and weights are initial values."})
set_row(ex, "E03", {"C": "firmware/nucleo_f446re (PlatformIO, bare-metal CMSIS)",
                    "D": "Nucleo-F446RE (Cortex-M4F, 168 MHz)",
                    "G": "Built - not run on board",
                    "K": "Built 21 Nov 2026: mic (ADC+DMA ping-pong, 15.7 KB flash, 8.6 KB RAM) and replay builds; "
                         "DWT cycles, overruns, LED, vibration pin, serial log. Not flashed yet."})
set_row(ex, "E04", {"G": "Built - not run on board",
                    "K": "Built 21 Nov 2026: 1.5 s voiced windows, slow-check increments, offset c, prior as S0, "
                         "CUSUM (CAUTION 2, ALERT 4). Weights, c and h are placeholders until T24."})

tt = wb["Test Tools"]          # C File / source, G Status, I Notes
set_row(tt, "TT01", {"G": "Built", "I": "Rebuilt 21 Nov 2026 (D:\\VoiceShield\\code\\rt)."})
set_row(tt, "TT02", {"G": "Built", "I": "Rebuilt; pulses placed at fractional times on a 32 kHz grid."})
set_row(tt, "TT08", {"C": "firmware/nucleo_f446re/src/main.cpp", "G": "Built - not run on board",
                     "I": "Replay build measures cycles per hop on a clip in flash, without a microphone."})
set_row(tt, "TT03", {"C": "rt/run_codec_tests.py + ffmpeg (pcm_mulaw, pcm_alaw, libopencore_amrnb incl. DTX, "
                          "libvo_amrwbenc, libopus)",
                     "G": "Built", "I": "Packet loss not covered yet."})

tc = wb["Test Cases"]          # I Result so far, J Status
set_row(tc, "T08", {"I": "CUSUM build: CAUTION 4.2 s, ALERT 8.8 s (jitter 0.27%, shimmer 3.9%). "
                         "Doc build: ALERT 12.0 s.",
                    "J": "Passed"})
set_row(tc, "T09", {"I": "CUSUM build: ALERT 8.9 s; 2 false breaths from the simulated comfort noise. "
                         "Doc build: CAUTION only.",
                    "J": "Passed"})
set_row(tc, "T10", {"I": "CUSUM build: evades (highest S 1.56 vs h 4). The old fusion's ALERT at 23 s came only "
                         "from re-counting no-breath and clean-silence evidence. Doc build: evaded.",
                    "J": "Failed"})
set_row(tc, "T11", {"I": "No false alert (highest S 0.31), but jitter 0.70% sits on the 0.70% threshold.",
                    "J": "Passed"})
set_row(tc, "T20", {"I": "6 genuine sims (25 s + 5 x 60 s): highest S 1.14 vs h 4. With c = 0 a genuine call alerts.",
                    "J": "Passed"})
set_row(tc, "T21", {"I": "Slow-check increments sum to w x final suspicion (bot and human-like) within 1e-3.",
                    "J": "Passed"})
set_row(tc, "T22", {"I": "Switch at 13.4 s: no alert before (highest S 0.31); ALERT 7.8 s after. "
                         "Through AMR-NB 12.2k: CAUTION only.",
                    "J": "Passed"})
set_row(tc, "T23", {"I": "Unknown number S0 = 1.0; saved contact S0 = 0; refused after the first window; "
                         "never re-added.",
                    "J": "Passed"})
set_row(tc, "T13", {"I": "36-53 us per hop on average (about 0.4% of real time), rebuilt detector.", "J": "Passed"})
set_row(tc, "T14", {"I": "GCC 15.2 -O2: M4F 6,274 B code, M55 6,742 B; state 6,348 B; no double maths. "
                         "A55 not built (no AArch64 compiler here).",
                    "J": "Passed"})
set_row(tc, "T15", {"I": "Bot jitter 0.27% clean -> 0.43% AMR-NB 12.2k, 0.46% AMR-WB, 0.78% AMR-NB 4.75k "
                         "(then judged likely human). Adversarial bot: CAUTION only after AMR/Opus. "
                         "Human-like: no false alerts.",
                    "J": "Open issue"})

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

def has_id(ws, key):
    return any(row[0].value == key for row in ws.iter_rows(min_row=2))

# E01 and the portability work (VoiceShield must run on any Arm device)
set_row(ex, "E01", {"G": "Built", "K": "Built 21 Nov 2026 as D:\\VoiceShield\\code\\lpc.cpp; lpc selftest passes T01-T07."})
if not has_id(ex, "E16"):
    append_row(ex, ["E16", "Port layer + Arm Linux port", "firmware/common (vs_app, vs_port.h), firmware/linux",
                    "Any Arm device: one port file per board; Linux port for Cortex-A",
                    "Board-independent app loop; a port supplies audio hops, a counter, LED, vibration and a log.",
                    "README: Supported Arm devices", "Built", None, "E02, E04",
                    "=COUNTIF('Test Cases'!$E$2:$E$200,A{r})",
                    "Linux port reads 8 kHz PCM on stdin (arecord). AArch64 not compiled here yet."])
if not has_id(ex, "E17"):
    append_row(ex, ["E17", "Fixed-point detector for FPU-less cores", "rt/ (new Q15/Q31 build)",
                    "Cortex-M0+, M3, M23", "Same checks in fixed point, so cores without an FPU run in real time.",
                    "README: Supported Arm devices", "Planned", 6, "E02",
                    "=COUNTIF('Test Cases'!$E$2:$E$200,A{r})",
                    "Float build compiles for these cores but emulates every float operation; estimated 5-15x too slow."])

t_results = {
    "T01": "Rebuilt engine: F1-F3 within 42 Hz (worst 'oo' F2 870 -> 828), matching the doc table within 2 Hz.",
    "T02": "100.0, 120.3, 149.5, 219.2 Hz (max error 0.8 Hz).",
    "T03": "'aa' ZCR 0.087 voiced; white noise ZCR 0.492 unvoiced.",
    "T04": "Every frame stable; R0 x prod(1 - k^2) matches Ep to 6.4e-16.",
    "T05": "Finite output; 38/38 hiss frames unvoiced, 116/116 vowel frames voiced.",
    "T06": "Levinson 1.1111, -0.3889, Ep 0.3056; LPCC 1.1111 0.2284 0.0251; resonator 0.0808 1.8959 -0.9767.",
}
for key, text in t_results.items():
    set_row(tc, key, {"I": text, "J": "Passed"})
set_row(tc, "T07", {"I": "48 -> 16 kHz: 3 kHz tone +0.00 dB, 9 kHz tone -52.0 dB.", "J": "Passed"})
if not has_id(tc, "T36"):
    append_row(tc, ["T36", "Arm core matrix", "Build", "Detector compiles for M0+, M3, M4F, M7, M23, M33, M55, M85, A7, A53.",
                    "E16", '=IFERROR(INDEX(Executable!$B$2:$B$200,MATCH(E{r},Executable!$A$2:$A$200,0)),"")',
                    "tools/arm_matrix.ps1", "Builds on every core; FPU use reported",
                    "6.7-8.0 KB code on all ten; M0+, M3, M23 emulate floating point. AArch64 not built.",
                    "Passed", None, "README: Supported Arm devices"])
if not has_id(tc, "T37"):
    append_row(tc, ["T37", "Linux port matches the host", "Build", "Same detector results through the port layer and stdin PCM.",
                    "E16", '=IFERROR(INDEX(Executable!$B$2:$B$200,MATCH(E{r},Executable!$A$2:$A$200,0)),"")',
                    "firmware/linux/vs_live + ffmpeg pipe", "Same states and times as vs_host",
                    "Clean bot: CAUTION 4.21 s, ALERT 8.79 s (as vs_host); human-like: no alert.",
                    "Passed", None, "README: Supported Arm devices"])

# E17: fixed-point profiles
set_row(ex, "E17", {"C": "rt/voiceshield_rt.cpp with -DVS_FIXED=1 (and -DVS_LITE=1)",
                    "G": "Built - not run on board",
                    "K": "Built 21 Nov 2026: integer signal path, 4.3 KB state; matches float closely on the "
                         "simulated calls. Measure with the F446RE replay_*_soft builds."})
if not has_id(tc, "T38"):
    append_row(tc, ["T38", "Fixed-point profiles match float", "Build",
                    "Fixed and fixed+lite builds against the float reference on the simulated calls.",
                    "E17", '=IFERROR(INDEX(Executable!$B$2:$B$200,MATCH(E{r},Executable!$A$2:$A$200,0)),"")',
                    "build.ps1 (three profiles), test_fusion", "Same verdicts; fusion tests pass for every profile",
                    "Fixed: clean bot ALERT 8.76 s vs 8.79 s, jitter 0.270% vs 0.267%. Lite alerts sooner "
                    "(6.4 s) because the offset shrinks without formant tracking.",
                    "Passed", None, "README: Build profiles"])
if not has_id(tc, "T39"):
    append_row(tc, ["T39", "Cycles per hop without an FPU", "Hardware",
                    "replay_fixed_soft / replay_lite_soft on the F446RE (FPU unused) as an M3-class stand-in.",
                    "E17", '=IFERROR(INDEX(Executable!$B$2:$B$200,MATCH(E{r},Executable!$A$2:$A$200,0)),"")',
                    "Nucleo-F446RE, serial log", "Well under 1.68 M cycles per 10 ms", "",
                    "Not started", 5, "README: Build profiles"])

ov = wb["Overview"]
ov["A2"].value = ("Built from VoiceShield.md and VoiceShield_Framework.md (revised 20 Nov 2026). Updated 21 Nov 2026: "
                  "E01-E04, E16 and E17 and test tools TT01-TT03 are built in D:\\VoiceShield, and the results shown "
                  "come from that build. All runs are on simulated calls; nothing has run on a board yet.")

wb.calculation.fullCalcOnLoad = True
try:
    wb.save(OUT)
except PermissionError:
    raise SystemExit("NOT SAVED: the workbook is open in Excel. Close it and run this script again.")

# read back what changed
wb2 = load_workbook(OUT)
for sheet, col in (("Executable", "G"), ("Test Tools", "G"), ("Test Cases", "J")):
    ws = wb2[sheet]
    print(sheet, {ws[f"A{r}"].value: ws[f"{col}{r}"].value for r in range(2, ws.max_row + 1)})
print("formula check:", wb2["Overview"]["B17"].value, "|", wb2["Test Cases"]["F2"].value)
print("validations:", [len(wb2[s].data_validations.dataValidation) for s in ("Executable", "Test Tools", "Test Cases")],
      "cond. formats:", [len(wb2[s].conditional_formatting) for s in ("Executable", "Test Tools", "Test Cases")])
