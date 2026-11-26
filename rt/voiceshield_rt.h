/* voiceshield_rt.h - VoiceShield live detector (VoiceShield.md, Part F).
 *
 * Feed 10 ms of 8 kHz, 16-bit mono call audio per call to vs_process_hop().
 * Streaming, no heap, float32 only, no audio kept beyond 70 ms of history.
 *
 *   static VSDetector det;              // about 6 KB, static
 *   vs_init(&det, on_change, NULL);
 *   vs_process_hop(&det, pcm80);        // every 10 ms, from the audio loop
 *
 * Thresholds and weights are initial values (VoiceShield.md F3-F5). They must
 * be calibrated on real calls before any accuracy claim.
 */
#ifndef VOICESHIELD_RT_H
#define VOICESHIELD_RT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Stream format (F1) */
#define VS_FS         8000   /* sample rate, Hz                        */
#define VS_HOP        80     /* 10 ms: samples per vs_process_hop()    */
#define VS_FRAME      240    /* 30 ms LPC frame                        */
#define VS_ORDER      10     /* LPC order, p = fs/1000 + 2             */
#define VS_PITCH_WIN  320    /* 40 ms pitch window                     */
#define VS_MIN_LAG    20     /* 400 Hz                                 */
#define VS_MAX_LAG    133    /* 60 Hz                                  */
#define VS_WINDOW_HOPS 150   /* evidence window: 1.5 s of voiced speech */
#define VS_RES_LEN    400    /* residual history                       */
#define VS_RAW_LEN    560    /* 70 ms of speech for period matching    */
#define VS_PAUSE_RING 100    /* last 1 s of a pause, for breath checks */

/* Build profiles (set the same value for every file, e.g. -DVS_FIXED=1):
 *   default        float32 signal path, for cores with an FPU (Cortex-M4F/M7/M33/M55/M85, Cortex-A)
 *   VS_FIXED=1     16-bit integer signal path, float only for low-rate maths; for FPU-less cores
 *   VS_LITE=1      with VS_FIXED: decimated pitch search, no formant tracking (Cortex-M0+/M23) */
#ifndef VS_FIXED
#define VS_FIXED 0
#endif
#ifndef VS_LITE
#define VS_LITE 0
#endif
#if VS_LITE && !VS_FIXED
#error "VS_LITE=1 needs VS_FIXED=1"
#endif
#if VS_FIXED
typedef int16_t vs_sample_t;         /* Q15 */
#else
typedef float vs_sample_t;
#endif

typedef enum {
    VS_LISTENING = 0,        /* less than 2 s of voiced speech so far  */
    VS_LIKELY_HUMAN,
    VS_CAUTION,
    VS_ALERT                 /* latched for the rest of the call       */
} VSState;

typedef enum {
    VS_CHK_JITTER = 0,       /* pitch too regular: DDP jitter, %              */
    VS_CHK_SHIMMER,          /* loudness too steady: DDP shimmer, %           */
    VS_CHK_KURTOSIS,         /* residual not pulse-like: mean kurtosis        */
    VS_CHK_NO_BREATH,        /* no breathing: s of speech since last breath   */
    VS_CHK_FORMANT_JUMPS,    /* formant jumps: % of voiced hops               */
    VS_CHK_PITCH_SMOOTH,     /* pitch contour too smooth: 2nd difference, %   */
    VS_CHK_CLEAN_SILENCE,    /* unnaturally clean silence: % of pauses        */
    /* conversation checks (Framework 4.5): filled in by the call layer (vs_call.h), which
     * hears both sides of the call; without it they stay not ready and add nothing */
    VS_CHK_TURN_GAPS,        /* replies too regular: spread of turn gaps, ms           */
    VS_CHK_NO_BACKCHANNEL,   /* no backchannels: s of user speech since the last one  */
    VS_CHK_IGNORES_BARGE_IN, /* talks over the user: % of interruptions ignored       */
    VS_NUM_CHECKS
} VSCheck;
#define VS_FIRST_CONV_CHECK VS_CHK_TURN_GAPS
#define VS_NUM_CONV_CHECKS  (VS_NUM_CHECKS - VS_FIRST_CONV_CHECK)

/* Updated each time an evidence window closes (Framework 6). */
typedef struct {
    float    t_sec;                  /* call time when the window closed               */
    float    voiced_sec;             /* voiced speech so far                           */
    uint32_t windows;                /* evidence windows closed so far                 */
    float    value[VS_NUM_CHECKS];   /* this window's value (fast checks) or the running
                                        value (slow checks: breath, silence, conversation) */
    float    susp[VS_NUM_CHECKS];    /* suspicion 0..1 (0 when not ready)              */
    uint8_t  ready[VS_NUM_CHECKS];
    float    window_contrib[VS_NUM_CHECKS]; /* evidence each check added in this window */
    float    run_contrib[VS_NUM_CHECKS];    /* ... summed since the CUSUM was last at 0 */
    float    window_llr;             /* l_t = c_eff + sum of window_contrib            */
    float    cusum;                  /* S_t = max(0, S_t-1 + l_t)                      */
    float    prior;                  /* S_0 from the call context                      */
    VSState  state;
    int8_t   reason[2];              /* top two checks in run_contrib, -1 = none       */
} VSVerdict;

/* Fusion settings (Framework 5-6). The defaults are placeholders until they are learned
 * from per-window data of genuine and cloned calls (test T24). */
typedef struct {
    float weight[VS_NUM_CHECKS];     /* w_k                                         */
    float offset_c;                  /* per-window offset c < 0, scaled by the share
                                        of fast-check weight that was ready          */
    float h_alert;                   /* CUSUM threshold for ALERT (latched)          */
    float h_caution;                 /* CUSUM threshold for CAUTION                  */
    float w_unknown;                 /* call-context prior terms (Framework 4.6)     */
    float w_international;
    float w_saved;
} VSFusion;

/* Per-hop outputs, for logging and for the call layer (Framework 11). */
typedef struct {
    float   energy_db;               /* energy of this 10 ms, dBFS               */
    float   floor_db;                /* adaptive noise floor, dBFS               */
    float   f0_hz;                   /* pitch, 0 if unvoiced                     */
    float   pitch_strength;          /* normalised residual autocorrelation      */
    float   f2_hz;                   /* second formant, 0 if not tracked         */
    uint8_t speech;                  /* 6 dB above the floor                     */
    uint8_t voiced;
    uint8_t pause_ended;             /* a pause of 150 ms or more ended here     */
    uint8_t breath;                  /* ... and it looked like a breath          */
} VSHopInfo;

/* Called only when the state changes. */
typedef void (*VSAlertFn)(const VSVerdict* v, void* user);

typedef struct { float re, im; } VSComplex;

/* Detector state. Treat every field as private. */
typedef struct VSDetector {
    /* buffers, newest sample at the end */
    vs_sample_t window[VS_FRAME];      /* Hamming table                           */
    vs_sample_t raw[VS_RAW_LEN];       /* speech, for period matching             */
    vs_sample_t frame[VS_FRAME];       /* pre-emphasised speech (halved if fixed) */
    vs_sample_t res[VS_RES_LEN];       /* LPC residual                            */
    vs_sample_t res_lp[VS_PITCH_WIN];  /* residual low-passed at 1 kHz, for pitch */
#if VS_FIXED
    int32_t lp_x1, lp_x2, lp_y1, lp_y2;
#else
    float lp_x1, lp_x2, lp_y1, lp_y2;
#endif
    float a[VS_ORDER + 1];             /* predictor weights a[1..p]               */
    vs_sample_t pre_last;              /* last input sample, for pre-emphasis     */

    /* levels and voicing */
    uint32_t hops;
    uint32_t voiced_hops;
    float    floor_db;
    float    voiced_db;
    uint8_t  voiced_db_ok;
    float    lag;
    float    strength;

    /* pitch contour (Layer 2) */
    float    f0_1, f0_2;
    uint8_t  f0_n;
    float    pd_sum;
    uint32_t pd_n;

    /* glottal cycles: jitter and shimmer (Layer 1) */
    float    cyc_rel;                /* last cycle start, samples before "now" (< 0) */
    uint8_t  cyc_ok;
    uint8_t  chain_n;
    float    T1, T2, A1, A2;         /* previous two periods and cycle RMS values */
    float    jit_sum, shim_sum;      /* sums of per-cycle relative 2nd differences */
    uint32_t ddp_n;

    /* residual kurtosis */
    float    kurt_sum;
    uint32_t kurt_n;

    /* pauses, breaths, silence */
    uint32_t pause_hops;
    int16_t  pz_cdb[VS_PAUSE_RING];  /* 10 ms levels in the pause, 0.01 dB steps */
    uint32_t pauses_total, pauses_clean, breaths;
    float    speech_since_breath;    /* s */

    /* formants */
    VSComplex roots[VS_ORDER];
    uint8_t   roots_ok;
    float     f2_prev;
    uint8_t   f2_prev_ok;
    uint32_t  f2_n, f2_jumps;

    /* evidence windows: running totals when the current window started */
    uint32_t  win_voiced;
    float     ws_jit, ws_shim, ws_kurt, ws_pd;
    uint32_t  ws_ddp_n, ws_kurt_n, ws_pd_n, ws_f2_n, ws_f2_jumps;
    float     slow_prev[VS_NUM_CHECKS];     /* slow-check suspicion at the last window */

    /* conversation checks, set by the call layer */
    float     conv_value[VS_NUM_CONV_CHECKS];
    uint8_t   conv_ready[VS_NUM_CONV_CHECKS];

    /* fusion and alert state */
    VSFusion  fusion;
    uint8_t   prior_locked;                 /* the context can no longer be changed */
    VSVerdict verdict;
    VSHopInfo hop;
    VSAlertFn cb;
    void*     user;
} VSDetector;

void             vs_init(VSDetector* d, VSAlertFn on_change, void* user);
void             vs_process_hop(VSDetector* d, const int16_t* pcm);   /* VS_HOP samples */

/* Optional, before the call: the call-context prior, applied once as S_0 = max(0, pi_0)
 * with pi_0 = w_unknown*unknown + w_international*international - w_saved*saved.
 * Returns 0, or -1 once the first evidence window has closed (the prior is then fixed). */
int              vs_set_context(VSDetector* d, int unknown_number, int international, int saved_contact);
const VSFusion*  vs_default_fusion(void);
void             vs_set_fusion(VSDetector* d, const VSFusion* f);   /* call before the audio */

/* Called by the call layer (vs_call.h) every hop: the running value of one conversation check
 * (VS_CHK_TURN_GAPS ... VS_CHK_IGNORES_BARGE_IN). They are slow checks: each evidence window
 * adds only the change in their suspicion. Returns -1 for any other check. */
int              vs_set_conversation(VSDetector* d, int check, float value, int ready);

/* Whole-call values of each check, for reports (the verdict holds per-window values). */
void             vs_call_values(const VSDetector* d, float out[VS_NUM_CHECKS]);

const VSVerdict* vs_verdict(const VSDetector* d);
const VSHopInfo* vs_hop_info(const VSDetector* d);
const char*      vs_state_name(VSState s);
const char*      vs_check_name(int check);

#ifdef __cplusplus
}
#endif

#endif /* VOICESHIELD_RT_H */
