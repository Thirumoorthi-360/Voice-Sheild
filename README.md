# VoiceShield

A live, on-device detector that flags likely AI-cloned voices during a phone call. It runs on
8 kHz call audio 10 ms at a time, keeps no audio beyond 70 ms, and fits a Cortex-M4F.

Design documents: `VoiceShield.md` and `VoiceShield_Framework.md` (currently in `Downloads`).
Work split and tracker: `D:\VoiceShield_Project_Split.xlsx`.

> **Status (21 Nov 2026):** the detector core with per-window fusion and CUSUM, the host harness,
> the simulated call generator, the codec tests and the fusion tests are built and run on a PC.
> Nothing has been tested on real voices, real clones or a board. The simulated calls are
> circular (built from the model the checks look for), so the results below test the code, not
> whether the method works. The fusion weights, offset c and thresholds h are placeholders until
> they are learned from real data (T24).

## Layout

| Path | Part | What it is |
|---|---|---|
| `rt/voiceshield_rt.h`, `rt/voiceshield_rt.cpp` | E02, E04 | Live detector: streaming, no heap, float32; per-window evidence and CUSUM |
| `rt/vs_host.cpp`, `rt/wav_io.h` | TT01 | PC harness: streams a WAV file into the detector 10 ms at a time |
| `rt/make_test_calls.py` | TT02 | Simulated calls: clean bot, bot + comfort noise, adversarial bot, human-like, takeover |
| `rt/run_codec_tests.py` | TT03 | Test T15: calls through G.711, AMR-NB (with and without DTX), AMR-WB, Opus, then the detector |
| `rt/tests/test_fusion.cpp` | | Tests T20-T23: no drift on genuine calls, evidence counted once, mid-call takeover, prior once |
| `rt/library.json` | | Lets PlatformIO build `voiceshield_rt.cpp` as a library |
| `lpc.cpp` | E01 | LPC learning engine (Parts A-E): `synth`, `custom`, `analyze` and `selftest` (T01-T07) |
| `firmware/common/` | E03 | Board-independent app loop (`vs_app.cpp`) and the port interface (`vs_port.h`) |
| `firmware/nucleo_f446re/` | E03, TT08 | Port: Nucleo-F446RE, ADC + DMA ping-pong mic input or a replay clip, DWT cycles, LED, vibration, serial log |
| `firmware/linux/` | E03 | Port: Arm Linux / Cortex-A boards and PCs, 8 kHz PCM on stdin |
| `tools/arm_matrix.ps1` | T14 | Compiles the detector for ten Arm cores and reports size and hardware/software floating point |
| `build.ps1` | | Build and run everything on Windows |

Not built yet: the call layer (E05-E11). The board integration lives in `firmware/` instead of
the `rt/vs_arm_example.cpp` named in VoiceShield.md.

## Supported Arm devices

The detector and the app loop are plain C++ with no heap and no OS. A device needs one port file
implementing `firmware/common/vs_port.h`: a 10 ms audio hop, a counter, an LED, a vibration
output and a text log. Two ports exist: bare-metal Cortex-M (`nucleo_f446re`) and Arm Linux
(`linux`, e.g. a Raspberry Pi: `arecord -q -f S16_LE -r 8000 -c 1 -t raw | ./vs_live`).

Detector code size from `tools\arm_matrix.ps1` (GCC 15.2, -O2):

| Core | Code | Floating point |
|---|---|---|
| Cortex-M0+, M3, M23 (no FPU) | 7.4-8.0 KB | **software** (emulated) |
| Cortex-M4F, M7, M33 | 6.7-6.8 KB | hardware |
| Cortex-M55, M85 (Helium) | 7.2 KB | hardware |
| Cortex-A7, A53 (32-bit) | 7.7-7.8 KB | hardware |

All of them need about 7.8 KB of RAM for the detector state and 1.3 KB of stack. Not covered yet:
AArch64 (64-bit Cortex-A) needs an aarch64 compiler, which is not installed here; the Linux port
is meant to be built on the board itself.

### Build profiles for cores without an FPU (E17)

Set one profile for every file of a build:

| Profile | Flags | For | Detector RAM | Code (M0+ / M3) |
|---|---|---|---|---|
| float | (default) | cores with an FPU | 7.8 KB | 8.0 / 7.4 KB |
| fixed | `-DVS_FIXED=1` | Cortex-M3, M23 | 4.3 KB | 8.9 / 7.6 KB |
| fixed + lite | `-DVS_FIXED=1 -DVS_LITE=1` | Cortex-M0+, smallest parts | 4.3 KB | 7.8 / 6.5 KB |

- **fixed:** the per-sample path (pre-emphasis, window, autocorrelation, residual, low-pass,
  pitch search, cycle matching, kurtosis, energy) runs in 16-bit integers with 32/64-bit sums.
  The pitch search scales each window to its own peak so its 32-bit sums cannot overflow; cycle
  matching keeps full 16-bit precision with 64-bit sums. Only low-rate maths stays in float
  (Levinson, dB, normalisations, fusion): a few hundred emulated operations per hop instead of
  about 70,000.
- **lite:** also searches pitch on the residual decimated by 2 and refines at full rate (about
  4x less work in the costliest step), and drops formant tracking (its root finder is
  float-heavy and the formant-jump check had the lowest weight and no separation).

On the simulated calls the fixed profile matches the float reference closely (clean bot ALERT at
8.76 s vs 8.79 s; jitter 0.270% vs 0.267%; human-like 0.704% vs 0.705%), and all fusion tests pass
for every profile. Lite alerts sooner (clean bot 6.4 s; adversarial bot reaches CAUTION) because
the per-window offset shrinks when formant tracking is off, so each profile needs its own learned
weights (T24). On a PC, lite takes 16-21 us per hop against 37-47 us for the others.

**Not measured yet: real cycles on an FPU-less core.** The F446RE builds `replay_fixed_soft`,
`replay_lite_soft` and `replay_float_soft` run with the FPU unused (0 FPU instructions in the
image, against 1,262 in `replay`), so their serial log gives cycles per hop for a Cortex-M3-class
core without an FPU. A Cortex-M0+ board (for example an RP2040) needs its own port.

## Running on a Nucleo-F446RE (E03)

Bare-metal CMSIS, Cortex-M4F at 168 MHz, built with PlatformIO (GCC 12.3). Two builds:

| Build | Input | Use |
|---|---|---|
| `replay` | 12 s clip in flash (default: the start of `bot_clean.wav`), paced at 100 Hz | Cycles per hop on speech (T33) with no extra hardware; should reach ALERT at about 8.8 s, as on the PC |
| `mic` | Analog mic module on A0 (PA0), sampled at 8 kHz by TIM2 + ADC1 + DMA2 | Live input, overruns (T34), demo (T35) |

```powershell
cd firmware\nucleo_f446re
py -3.11 tools\wav_to_header.py ..\..\rt\calls\bot_clean.wav      # replay clip
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -e replay -t upload
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" device monitor   # 460800 baud
```

Mic wiring: module VCC to 3V3, GND to GND, OUT to A0. Use a module whose output is biased at
about half the supply (MAX9814, MAX4466); the firmware removes the bias. A vibration motor or
buzzer on D12 (PA6) needs a transistor driver. LD2 shows the state: slow blink = listening,
short blip every 2 s = likely human, 2 Hz blink = caution, steady = alert.

The serial log prints one line per evidence window, with the CUSUM and the measured cycles per
hop (average and worst, and as a share of the 1.68 M cycles in 10 ms), plus the overrun count.
Nothing has been run on a board yet.

## How the decision works (E04)

Every 1.5 s of voiced speech closes an evidence window (Framework 6):

- **Fast checks** (jitter, shimmer, kurtosis, formant jumps, pitch contour) are scored on that
  window's data only.
- **Slow checks** (breathing, clean silence) need more than one window, so each window adds only
  the change in their suspicion. Over a call their increments sum to w x final suspicion: each
  piece of evidence counts once.
- **l_t = c_eff + sum of contributions**, where the offset c < 0 is scaled by the share of
  fast-check weight that had enough data. Without c every l_t would be >= 0 and every call would
  eventually alert (test T20 shows this).
- **CUSUM:** S_t = max(0, S_t-1 + l_t). CAUTION at S >= 2, ALERT at S >= 4 (latched).
- **Call-context prior:** `vs_set_context()` before the call sets S_0 = max(0, pi_0) once.
- **Reasons** are the two checks that added most to S since it was last at 0.
- Weights, c and h live in `VSFusion` (`vs_set_fusion()`), ready to be replaced by learned values.
  `vs_host -w windows.csv` writes the per-window data needed to learn them.

## Build and run

Windows (g++, Python 3.11 with numpy and scipy; Arm GNU toolchain and ffmpeg for the options):

```powershell
.\build.ps1                 # host build, simulated calls, four test runs
.\build.ps1 -Arm -Codecs    # plus Cortex-M4F/M55 cross-compile and the codec tests
rt\vs_host.exe rt\calls\bot_clean.wav -v    # one call, with one line per second
```

Linux or macOS:

```bash
cd rt && g++ -O2 -std=c++17 vs_host.cpp voiceshield_rt.cpp -o vs_host
python3 make_test_calls.py --out calls && ./vs_host calls/bot_clean.wav
```

Any other recording must be 8 kHz, 16-bit: `ffmpeg -i in.wav -ar 8000 -ac 1 -c:a pcm_s16le out.wav`.

## LPC learning engine (E01)

`lpc selftest` passes T01-T07: formants of five synthesised vowels within 42 Hz of the built
values (matching VoiceShield.md section 10 to within 2 Hz), pitch within 0.8 Hz, voicing, filter
stability, the vocoder (38/38 hiss frames unvoiced, 116/116 vowel frames voiced), the worked
examples, and the resampler (a 9 kHz tone is attenuated by 52 dB going from 48 kHz to 16 kHz,
confirming the cutoff fix from VoiceShield.md 13.7).

## Results so far (simulated calls, 25 s, seed 7, placeholder fusion)

| Call | Jitter (DDP) | Shimmer (DDP) | Verdict |
|---|---|---|---|
| Bot, clean | 0.27% | 3.9% | CAUTION 4.2 s, ALERT 8.8 s |
| Bot + comfort noise | 0.27% | 3.9% | CAUTION 4.2 s, ALERT 8.9 s |
| Adversarial bot (jitter and shimmer added) | 0.56% | 8.1% | **Likely human: evades** (highest S 1.56) |
| Human-like | 0.70% | 8.2% | Likely human, highest S 0.31 |
| Takeover: human-like, then the clean bot at 13.4 s | | | No alert before the switch; ALERT 7.8 s after it |

Five more genuine calls of 60 s (seeds 11-15) never alerted; highest S 1.14 against h = 4.

The adversarial bot reached ALERT at 23 s under the old fusion only because the no-breathing and
clean-silence clues were re-added every 250 ms. Counted once, they add at most 1.5, and its
jitter and shimmer windows look human. Catching it needs stronger independent checks or learned
weights (VoiceShield.md 13.3, 13.6).

Through codecs (T15), the perfect bot's measured jitter rises to 0.43% (AMR-NB 12.2k), 0.46%
(AMR-WB 12.65k) and 0.78% (AMR-NB 4.75k). At 4.75k neither bot is caught. AMR-NB 12.2k delays
the clean bot's ALERT to 14.8 s and turns the takeover's ALERT into CAUTION. The human-like call
raised no false alert through any codec.

Resources: 36-53 us per 10 ms hop on a PC (about 0.4% of real time); 6,770 bytes of code for
Cortex-M4F (GCC 15.2, -O2); 7,824 bytes of detector state; about 1.3 KB of stack at the deepest
point (`lpcAnalyze`, measured with -fstack-usage); no double-precision maths. The complete
Nucleo-F446RE mic firmware is 20.9 KB of flash and 8.7 KB of RAM. Cycle counts on a real board
(T33) are not measured yet.

## Changes from VoiceShield.md Part F

Found while testing this build; worth folding back into the document:

1. **Pitch search on a low-passed residual.** LPC residual pulses are narrower than one sample
   at 8 kHz, so the raw autocorrelation peak falls between integer lags and the search jumped to
   double periods. A 1 kHz low-pass before the search fixed it.
2. **Cycle-to-cycle period tracking.** Each cycle is matched around the previous cycle's period,
   with the window starting a quarter period before the glottal closure. Triplets with a period
   change above x1.3 or an amplitude change above x1.6 are left out. This brought the perfect
   bot's jitter from 1.91% to 0.27%.
3. **Breath rule.** A breath must rise at least 4 dB above the pause's own quietest level and
   span at least 6 dB. Without this, flat comfort noise counted as breathing and removed the
   "no breathing" clue as well as the silence clue.
4. **Pitch-contour check does not separate.** It reads 0.25-0.41% on every call, far below the
   2.5% threshold, so it adds suspicion to humans and bots alike. Its threshold needs real data.
5. **Per-window fusion and CUSUM replace the smoothed score.** `VS_EVAL_HOPS` and the 0.45 /
   0.70 score thresholds are gone; the verdict now carries `window_llr`, `cusum` and the
   per-check contributions (VoiceShield.md 13.1).

## Next steps

Revised order from VoiceShield.md 13.8:

1. Real clones of consenting speakers and matched human recordings, clean and through codecs
   (T16, T17). The codec runner is ready for them.
2. Choose the capture path (wired tap or speakerphone).
3. Learn the weights, c and h from per-window data (`vs_host -w`) of genuine and cloned calls
   from the chosen path (T24-T26).
4. Flash the replay build to a Nucleo-F446RE and record the cycles per hop (T33); then the mic
   build with a mic module, checking overruns stay at 0 (T34).
