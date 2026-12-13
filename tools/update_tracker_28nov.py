"""Add the 27-28 Nov 2026 real-voice test (T16, T17, TT05, TT10) to the tracker.

    py -3.11 tools\\update_tracker_28nov.py [workbook]

Applies on top of the filled-in tracker (default D:\\VoiceShield\\tracker\\VoiceShield_Project_Split_updated.xlsx), in
place. Running it twice is harmless.
"""
import sys

from openpyxl import load_workbook

PATH = sys.argv[1] if len(sys.argv) > 1 else r"D:\VoiceShield\tracker\VoiceShield_Project_Split_updated.xlsx"
wb = load_workbook(PATH)


def set_row(ws, key, updates):
    for row in ws.iter_rows(min_row=2):
        if row[0].value == key:
            for col, val in updates.items():
                ws[f"{col}{row[0].row}"].value = val
            return
    raise KeyError(key)


ex = wb["Executable"]          # K Notes
set_row(ex, "E04", {"K": "Built 21 Nov 2026: 1.5 s voiced windows, slow-check increments, offset c, prior as S0, "
                         "CUSUM (CAUTION 2, ALERT 4). 28 Nov: with these placeholder weights and thresholds no "
                         "XTTS-v2 clone was caught (T16); they must be learned from real data (T24)."})

tt = wb["Test Tools"]          # C File / source, G Status, I Notes
set_row(tt, "TT05", {"C": "tools/compare_voices.py (+ prepare_recordings.py, match_recording_path.py, "
                          "add_matched_noise.py)",
                     "G": "Built",
                     "I": "Built 28 Nov 2026: real vs clone per check and per codec, effect size d with 95% "
                          "bootstrap interval, verdict counts. EER, time to alert and false alerts per hour "
                          "not built yet."})
set_row(tt, "TT10", {"I": "27-28 Nov 2026: spk01 read p01-p10 (p01-p04 phone recorder, p05-p10 voice notes) and "
                          "a voice sample; spk02 read p05-p10 (consent form pending). XTTS-v2 clones of spk01 "
                          "(tools/xtts). Data in D:\\VoiceShield\\data (not on GitHub). Still to collect: more "
                          "speakers, a second tool (voice changer), real calls."})

tc = wb["Test Cases"]          # G Tools, I Result so far, J Status
set_row(tc, "T16", {"G": "TT01, TT05, TT10, tools/xtts",
                    "I": "28 Nov, 1 speaker vs 10 XTTS-v2 clones (same recording path and room noise): no clone "
                         "caught (all LIKELY HUMAN, S 0), no false alerts. Separate in the expected direction: "
                         "shimmer d +5.8 (13.6% vs 8.9%), pitch contour d +3.4, jitter d +1.1 (1.56% vs 1.38%). "
                         "Opposite way: kurtosis d -4.0, formant jumps d +3.2. Clean silence: only without noise. "
                         "Needs more speakers and a second tool.",
                    "J": "In progress"})
set_row(tc, "T17", {"I": "28 Nov, same speaker and clones through G.711, AMR-NB 12.2k and 4.75k, AMR-WB, Opus 16k: "
                         "shimmer separates through every codec (d +4.2 to +6.2), pitch contour too (d +1.5 to "
                         "+3.2), jitter except through AMR-WB. No clone caught through any codec. EVS not tested.",
                    "J": "In progress"})
set_row(tc, "T32", {"I": "First look (1 speaker, 1 tool): shimmer is the strongest candidate (same sign, large d "
                         "on every codec). A second real speaker (10.4% shimmer) lies inside the clones' range.",
                    "J": "In progress"})

ov = wb["Overview"]
text = ov["A2"].value or ""
if "28 Nov" not in text:
    ov["A2"].value = text + (" Updated 28 Nov 2026: first real-voice test (one speaker vs XTTS-v2 clones, T16-T17): "
                             "no false alerts, no clone caught yet.")

wb.calculation.fullCalcOnLoad = True
try:
    wb.save(PATH)
except PermissionError:
    raise SystemExit("NOT SAVED: the workbook is open in Excel. Close it and run this script again.")

wb2 = load_workbook(PATH)
for sheet, key, col in (("Test Cases", "T16", "J"), ("Test Cases", "T17", "J"), ("Test Cases", "T32", "J"),
                        ("Test Tools", "TT05", "G")):
    ws = wb2[sheet]
    r = next(c.row for c in ws["A"] if c.value == key)
    print(sheet, key, ws[f"{col}{r}"].value)
print("validations:", [len(wb2[s].data_validations.dataValidation) for s in ("Executable", "Test Tools", "Test Cases")],
      "cond. formats:", [len(wb2[s].conditional_formatting) for s in ("Executable", "Test Tools", "Test Cases")])
