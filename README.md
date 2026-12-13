# VoiceShield

A live, on-device detector that flags likely AI-cloned voices during a phone call. It runs on
8 kHz call audio 10 ms at a time, keeps no audio beyond 70 ms, and fits a Cortex-M4F.

Design documents: `VoiceShield.md` and `VoiceShield_Framework.md`, kept outside the repo in
`D:\VoiceShield\docs\design\`. Work split and tracker: `D:\VoiceShield\tracker\VoiceShield_Project_Split_updated.xlsx`.

> **Status (13 Dec 2026):** the detector core with per-window fusion and CUSUM, the host harness,
> the simulated call generator, the codec tests and the fusion tests are built and run on a PC,
> with the call layer's conversation checks (E06) and a generator of two-sided calls (TT07).
> **New: the real-voice test with five speakers** against XTTS-v2 clones: no false alerts, but
> no clone caught, and several checks point the opposite way to the design's assumption. With
> learned weights the checks still separate real from cloned speech of a held-out speaker
> (balanced accuracy 0.73, or 0.88 relative to the speaker's own voice; see "Real-voice test
> with five speakers"). Nothing has been tested on real two-sided calls or a board. The fusion
> weights, offset c and thresholds h are placeholders until they are learned from real data (T24).

## Layout

| Path | Part | What it is |
|---|---|---|
| `rt/voiceshield_rt.h`, `rt/voiceshield_rt.cpp` | E02, E04 | Live detector: streaming, no heap, float32; per-window evidence and CUSUM |
| `rt/vs_call.h`, `rt/vs_call.cpp` | E06 | Call layer: both sides of the call, turn tracking, conversation checks (turn-gap spread, backchannels, interruptions) |
| `rt/vs_host.cpp`, `rt/wav_io.h` | TT01 | PC harness: streams a WAV file into the detector 10 ms at a time; a stereo file is a two-sided call |
| `rt/make_test_calls.py` | TT02 | Simulated calls: clean bot, bot + comfort noise, adversarial bot, human-like, takeover |
| `rt/make_dialogs.py` | TT07 | Simulated two-sided calls (caller left, user right) with a script of every gap, backchannel and interruption |
| `rt/run_codec_tests.py` | TT03 | Test T15: calls through G.711, AMR-NB (with and without DTX), AMR-WB, Opus, then the detector |
| `rt/tests/test_fusion.cpp` | | Tests T20-T23: no drift on genuine calls, evidence counted once, mid-call takeover, prior once |
| `rt/tests/test_call.cpp` | | Call layer tests: T40 (measures match the script), T28, T21, T20 and T41 on two-sided calls |
| `rt/library.json` | | Lets PlatformIO build `voiceshield_rt.cpp` as a library |
| `lpc.cpp` | E01 | LPC learning engine (Parts A-E): `synth`, `custom`, `analyze` and `selftest` (T01-T07) |
| `firmware/common/` | E03 | Board-independent app loop (`vs_app.cpp`) and the port interface (`vs_port.h`) |
| `firmware/nucleo_f446re/` | E03, TT08 | Port: Nucleo-F446RE, ADC + DMA ping-pong mic input or a replay clip, DWT cycles, LED, vibration, serial log |
| `firmware/linux/` | E03 | Port: Arm Linux / Cortex-A boards and PCs, 8 kHz PCM on stdin |
| `tools/arm_matrix.ps1` | T14 | Compiles the detector for ten Arm cores and reports size and hardware/software floating point |
| `tools/prepare_recordings.py` | TT10 | Real-voice test: sorts recordings, makes 8 kHz analysis copies at one speech level, reports quality |
| `tools/match_recording_path.py`, `tools/add_matched_noise.py` | TT10 | Give each clone the recording codec and the room noise of the matching real recording |
| `tools/compare_voices.py` | TT05 | Real vs clone per check and per codec: effect sizes with bootstrap intervals, verdicts (T16, T17) |
| `tools/pool_speakers.py` | TT05 | Combines several speakers: per-speaker effect sizes, one global vs per-speaker thresholds, held-out-speaker accuracy (raw and relative to the speaker's own voice) |
| `tools/identify_passages.py` | TT10 | Finds which passage an unnamed recording is (MFCC + DTW against labelled recordings), with a self-check |
| `tools/xtts/` | TT10 | Install XTTS-v2 on Windows (CPU) and clone the test passages from a voice sample |
| `build.ps1` | | Build and run everything on Windows |

Built from the call layer: E06 (conversation checks). The call-context prior (E09) is in the
detector (`vs_set_context`). Not built yet: E05 (capture front end with both sides on separate
lines), E07 (contact profiles), E08 (graded breath rate), E10 (attack-type hint), E11 (companion
display). The board integration lives in `firmware/` instead of the `rt/vs_arm_example.cpp`
named in VoiceShield.md, and the firmware still feeds one stream (no call layer yet).

## Supported Arm devices

The detector and the app loop are plain C++ with no heap and no OS. A device needs one port file
implementing `firmware/common/vs_port.h`: a 10 ms audio hop, a counter, an LED, a vibration
output and a text log. Two ports exist: bare-metal Cortex-M (`nucleo_f446re`) and Arm Linux
(`linux`, e.g. a Raspberry Pi: `arecord -q -f S16_LE -r 8000 -c 1 -t raw | ./vs_live`).

Detector code size from `tools\arm_matrix.ps1` (GCC 15.2, -O2):

| Core | Detector code | Call layer code | Floating point |
|---|---|---|---|
| Cortex-M0+, M3, M23 (no FPU) | 7.6-8.2 KB | 2.8-3.0 KB | **software** (emulated) |
| Cortex-M4F, M7, M33 | 6.9 KB | 2.8 KB | hardware |
| Cortex-M55, M85 (Helium) | 7.5 KB | 2.8 KB | hardware |
| Cortex-A7, A53 (32-bit) | 8.0 KB | 3.5 KB | hardware |

All of them need about 7.9 KB of RAM for the detector state (plus 228 bytes with the call
layer) and 1.3 KB of stack. Not covered yet:
AArch64 (64-bit Cortex-A) needs an aarch64 compiler, which is not installed here; the Linux port
is meant to be built on the board itself.

### Build profiles for cores without an FPU (E17)

Set one profile for every file of a build:

| Profile | Flags | For | Detector RAM | Code (M0+ / M3) |
|---|---|---|---|---|
| float | (default) | cores with an FPU | 7.9 KB | 8.2 / 7.6 KB |
| fixed | `-DVS_FIXED=1` | Cortex-M3, M23 | 4.4 KB | 9.1 / 7.8 KB |
| fixed + lite | `-DVS_FIXED=1 -DVS_LITE=1` | Cortex-M0+, smallest parts | 4.4 KB | 8.1 / 6.7 KB |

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

## Call layer: both sides of the call (E06)

When the device hears the caller and the user on separate lines (a wired tap or a headset chip,
Framework 10), `vs_call.cpp` adds three conversation checks (Framework 4.5). They enter the
same CUSUM as **slow checks**: each window adds only the change in their suspicion, so their
evidence counts once (T21).

```c
static VSCall call;                              // the detector + 228 bytes
vs_call_init(&call, on_change, NULL);
vs_call_process_hop(&call, caller80, user80);    // every 10 ms; user80 = NULL if the sides are mixed
```

How it reads the conversation:

- **Voice activity** on each side: energy against an adaptive noise floor and a peak-following
  speech level (breaths sit about 16 dB below voice and do not count). Digital silence is left
  out of the floor, otherwise codec comfort noise looks 60 dB above it.
- **Talk spurts** with a 200 ms hangover. A spurt of 0.8 s or more is turn speech. A shorter one
  made while the other side holds the floor is a **backchannel** if the other side spoke during
  it or carries on within 1 s; otherwise it starts a turn.

| Check | Value | Suspicious when (placeholder) | Weight |
|---|---|---|---|
| Replies too regular | Spread sigma_g of the caller's reply gaps after a user turn; scored from 6 gaps | below 200 ms | 1.0 |
| No backchannels | Seconds of user speech since the caller's last backchannel, not counting the first 1.5 s of each user turn | above 20 s | 0.75 |
| Talks over the user | Share of the user's interruptions where the caller kept talking 2 s or more; scored from 2 | above 50% | 0.75 |

- **sigma_g, not CV** (13.2): a constant network delay shifts every gap by the same amount, so
  sigma_g doesn't change (T28 adds 300 ms: mean +300 ms, spread unchanged). Network jitter does
  add to it: the cascaded bot reads 63 ms on a steady line and 171 ms on a line that varies by
  ±100 ms.
- A reply gap counts only if the caller was silent since the user's turn ended, so a caller who
  talked straight through the user's turn gives no gap.
- **Interruptions:** the user starts talking while the caller holds the floor. "Kept talking"
  means both are still talking 2 s later; "stopped" means the caller stops 0.25-2 s later.
  Stopping within 0.25 s is not counted, because it may just be the end of the caller's
  sentence. So the other extreme in Framework 4.5, a bot that stops at once, is not scored.
- **Speakerphone:** with `user80 = NULL`, or with both sides mixed into one stream, the
  conversation checks stay off and the detector works exactly as before (T41).

`vs_host` runs a stereo WAV (left = caller, right = user) through the call layer; `-e` prints
every turn, reply gap, backchannel and interruption, `-m` mixes both sides into one stream, and
`-1` uses the caller side only.

## Build and run

Windows (g++, Python 3.11 with numpy and scipy; Arm GNU toolchain and ffmpeg for the options):

```powershell
.\build.ps1                 # host build, simulated calls (one- and two-sided), all the tests
.\build.ps1 -Arm -Codecs    # plus the Arm core matrix and the codec tests
rt\vs_host.exe rt\calls\bot_clean.wav -v    # one call, with one line per evidence window
rt\vs_host.exe rt\calls\dialogs\dlg_genuine.wav -e    # a two-sided call, with every turn and gap
```

Linux or macOS:

```bash
cd rt && g++ -O2 -std=c++17 vs_host.cpp vs_call.cpp voiceshield_rt.cpp -o vs_host
python3 make_test_calls.py --out calls && ./vs_host calls/bot_clean.wav
python3 make_dialogs.py --out calls/dialogs && ./vs_host calls/dialogs/dlg_genuine.wav -e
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

### Two-sided calls (call layer; 120 s, seed 7, placeholder fusion)

From `make_dialogs.py`. The round trip is 300 ms; "jittery" varies it by ±100 ms per turn.

| Call | Reply-gap spread | Caller backchannels | Interruptions talked over | Voice only (caller side) | Both sides |
|---|---|---|---|---|---|
| Genuine | 372 ms | 4 | 2 of 6 | Likely human (highest S 0.7) | Likely human (0.7) |
| Genuine, jittery line | 390 ms | 4 | 2 of 6 | Likely human (1.4) | Likely human (1.4) |
| Bot, cascaded agent | 63 ms | 0 | 3 of 3 | ALERT 10.3 s | ALERT 10.3 s |
| Bot, cascaded, jittery line | 171 ms | 0 | 3 of 3 | ALERT 10.4 s | ALERT 10.4 s |
| Bot, low-latency agent | 58 ms | 0 | not scored (stops within 0.25 s) | ALERT 13.0 s | ALERT 13.0 s |
| Adversarial voice, cascaded | 64 ms | 0 | 3 of 3 | Likely human (1.3) | **Likely human (1.8): evades** |
| Adversarial voice, low-latency | 59 ms | 0 | not scored | ALERT 74.5 s | ALERT 61.4 s |

- The call layer found every scripted reply gap (worst error 17 ms), every backchannel and every
  interruption it should count, with no extra ones (T40).
- The conversation checks add up to +2.3 on the bots, but the **adversarial voice with cascaded
  timing still evades**. Its evidence arrives at different times (the gap spread after the 6th
  reply, the backchannel clock gradually, interruptions one by one). In between, its
  human-looking voice windows pull S back towards 0, so S peaks at 1.8 against h = 4. Whether
  it is caught is a question for the learned weights (T24), not something to tune by hand on
  simulated calls.
- **Speakerphone** (both sides mixed into one stream, `-m`): the clean bot's ALERT moves from
  10.3 s to 29.6 s, the adversarial low-latency bot is no longer caught, and genuine calls stay
  below S 0.9. This supports the wired tap over the speakerphone demo (13.5).
- Fixed-point profiles: all call tests pass. Fixed + lite reaches ALERT on both adversarial bots
  from the voice alone (41.6 s and 47.8 s), as on the one-sided calls (E17: its offset is smaller).

Resources: 36-53 us per 10 ms hop on a PC (about 0.4% of real time); 6,948 bytes of code for
Cortex-M4F (GCC 15.2, -O2), plus 2,860 bytes for the call layer; 7,916 bytes of detector state,
plus 228 bytes for the call layer; about 1.3 KB of stack at the deepest point (`lpcAnalyze`,
measured with -fstack-usage); no double-precision maths. The complete Nucleo-F446RE mic
firmware (detector only) is 21.0 KB of flash and 8.8 KB of RAM. Cycle counts on a real board
(T33) are not measured yet.

## Real-voice test with five speakers (T16, T17; 13 Dec 2026)

Five consenting speakers (spk01 from the first test below, plus spk03, spk04, spk05 and spk22)
read the same phone-style passages on their own phones (AAC, MP3 or Opus; SNR about 17-64 dB).
XTTS-v2 cloned each passage from the speaker's voice sample only: 48 passages in all (spk04
sent no separate sample, so its p01 became the sample and is left out; spk05 skipped p01).
As before, each clone got the codec, bitrate and room noise of the matching real recording,
then both went through six channels. Recordings stay off GitHub.

- **No clone caught, no false alert:** 288 of 288 clone runs and 288 of 288 real runs ended
  LIKELY HUMAN.
- **The first speaker's pattern does not generalise.** Clean channel, speakers whose 95%
  interval of d separates as assumed / the opposite way:

  | Check | As assumed | Opposite | Real means | Clone means |
  |---|---|---|---|---|
  | Shimmer | 4 | 1 | 8.8-14.3% | 6.2-13.5% |
  | Pitch contour | 2 | 2 | 1.3-2.4% | 1.5-2.3% |
  | Jitter | 1 | 4 | 0.91-1.56% | 1.14-1.60% |
  | No breathing | 0 | 1 | | |
  | Clean silence | 0 | 2 | | |
  | F2 jumps | 1 | 3 | 3.3-10.0% | 4.5-6.0% |
  | Kurtosis | 0 | 4 | 7.5-12.7 | 9.9-13.8 |

  XTTS-v2 clones are not "too regular": their jitter is above that of four of the five
  speakers, their residual is more pulse-like and their formants steadier.
- **People differ more than real differs from clone.** One shimmer threshold for all speakers
  reaches a balanced accuracy of 0.61; a threshold per speaker, 0.86.
- **Learned weights work on a new person; a per-person baseline works better.** Leave one
  speaker out, learn on the other four (logistic regression over the seven checks, per
  recording):

  | Channel | Raw values | Relative to the speaker's own real voice |
  |---|---|---|
  | Clean | 0.73 | 0.88 |
  | G.711 | 0.76 | 0.89 |
  | AMR-NB 12.2k | 0.73 | 0.74 |
  | AMR-NB 4.75k | 0.60 | 0.69 |
  | AMR-WB 12.65k | 0.73 | 0.85 |
  | Opus 16k | 0.75 | 0.91 |

  "Relative" = each recording against the same speaker's other real recordings, as a stored
  profile of a known contact's voice would allow (E07). That baseline came from the same phone
  and session, so these numbers are optimistic.
- **Limits:** one cloning tool, about ten 20-48 s recordings per speaker, statistics per
  recording (not yet per window through the CUSUM). The learned signs of jitter and kurtosis
  may be specific to XTTS-v2.

```powershell
# label unnamed files by passage (checks itself on the labelled speakers first)
<xtts-venv python> tools\identify_passages.py --ref spk01=<labelled folder> --ref spk03=<labelled folder> --validate --unknown <folder>
# per speaker: prepare, clone, matched noise and codec, compare (as in the first test below), then combine
py -3.11 tools\pool_speakers.py --run spk01=<rows.csv> --run spk03=<rows.csv> ... --out report.md
```

## First real-voice test, one speaker (T16, T17; 28 Nov 2026)

The five-speaker test above shows that the pattern found here (shimmer, pitch contour and
jitter all separating as assumed) holds for this speaker only.

One consenting speaker read 10 phone-style passages; XTTS-v2 (CPU, default settings) cloned
the same 10 passages from a separate 36 s voice sample. For a fair comparison each clone got
the recording codec and the room noise of the matching real recording, then both went
through clean, G.711, AMR-NB 12.2k and 4.75k, AMR-WB and Opus 16k. Recordings stay off GitHub.

- **No clone was caught:** 60 of 60 clone runs LIKELY HUMAN (and 60 of 60 real runs, no false
  alerts). The placeholder thresholds come from simulated bots with almost no wobble.
- **Real and cloned still differ, in the expected direction, through every codec:** shimmer
  (effect size d 4-6; 13.6% real vs 8.9% clone, clean), pitch contour (d 1.5-3.4) and jitter
  (d about 1, except through AMR-WB). Clone jitter (about 1.4%) is far above the 0.70% threshold.
- **Opposite to the design's assumption for this tool:** residual kurtosis (clone more
  pulse-like) and formant jumps (clone steadier).
- **Clean silence separated only while the clones had no background noise;** with matched noise
  it vanishes.
- A second real speaker's shimmer (10.4%) lies inside the clones' range: thresholds need
  several speakers and learned weights (T24), or per-person profiles (E07).

```powershell
py -3.11 tools\prepare_recordings.py D:\recordings\spk01 --group human --speaker spk01
D:\VoiceShield\cloning_tool\xtts-venv\Scripts\python.exe tools\xtts\make_xtts_clones.py --speaker spk01
py -3.11 tools\add_matched_noise.py --clone <clones> --human <real originals> --out <noisy>
py -3.11 tools\match_recording_path.py --clone <noisy> --human <real originals> --out <matched>
py -3.11 tools\compare_voices.py --human <8 kHz real> --clone <8 kHz clones> --out report.md
```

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
   (T16, T17). **Five speakers done by 13 Dec** with XTTS-v2 (see above); next, more speakers
   and a second tool of a different kind (a voice changer). For the call layer: consented two-sided
   calls with each side recorded separately, against at least one cascaded and one
   low-latency agent, with steady and jittery delay (Framework 9.1, T28). `vs_host` takes them
   directly as stereo WAVs (left = caller, right = user).
2. Choose the capture path (wired tap or speakerphone). It now also decides whether the
   conversation checks are available at all: a speakerphone mixes both sides.
3. Learn the weights, c and h from per-window data (`vs_host -w`) of genuine and cloned calls
   from the chosen path (T24-T26), including the three conversation weights. The five-speaker
   test says the signs must be learned too, and that a per-contact voice profile (E07) is worth
   building.
4. Flash the replay build to a Nucleo-F446RE and record the cycles per hop (T33); then the mic
   build with a mic module, checking overruns stay at 0 (T34).
5. A board port with two audio inputs (E05), so the firmware can run the call layer.
