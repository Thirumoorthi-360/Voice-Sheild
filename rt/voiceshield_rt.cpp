/* voiceshield_rt.cpp - VoiceShield live detector (VoiceShield.md, Part F).
 *
 * Every 10 ms (F2): pre-emphasis, Hamming window, autocorrelation,
 * Levinson-Durbin, residual, residual pitch search, voicing decision.
 * On voiced hops: Layer 1 (jitter, shimmer, residual kurtosis, formant jumps)
 * and Layer 2 (pitch micro-prosody). Pauses feed the breath and silence checks.
 * After each 1.5 s of voiced speech: per-window evidence l_t, CUSUM S_t and the alert
 * states (VoiceShield_Framework.md 5-6, VoiceShield.md 13.1). The conversation checks
 * (Framework 4.5) are measured by the call layer (vs_call.cpp) and enter here as slow checks.
 *
 * Uses only logf, expf, cosf, atan2f, sqrtf, fabsf, memmove and memset.
 */
#include "voiceshield_rt.h"

#include <math.h>
#include <string.h>

namespace {

/* ---- constants: initial values from VoiceShield.md, to be calibrated ---- */
constexpr float kPi      = 3.14159265f;
constexpr float kDb      = 4.34294482f;          /* 10 / ln(10) */
constexpr float kPreEmph = 0.97f;
constexpr float kHopSec  = (float)VS_HOP / VS_FS;

#if VS_FIXED
/* Q formats: speech Q15; pre-emphasised frame and residual Q15 of half the float value. */
constexpr int32_t kPreEmphQ15 = 31785;                 /* 0.97 */
constexpr int32_t kLpB0 = 3199, kLpA1 = 30894, kLpA2 = 10923;   /* 1 kHz Butterworth, Q15 */
constexpr float   kQ30 = 1.0f / 1073741824.0f;         /* (Q15)^2 -> float units */
constexpr float   kRScale = 4.0f * kQ30;               /* frame is halved: R x 4 */
inline int16_t sat16(int64_t v) { return v > 32767 ? (int16_t)32767 : (v < -32768 ? (int16_t)-32768 : (int16_t)v); }
#endif

/* voicing and levels (F2) */
constexpr float kSpeechAboveFloor = 6.0f;
constexpr float kVoicedAboveFloor = 10.0f;
constexpr float kMaxZcr           = 0.30f;
constexpr float kMinStrength      = 0.35f;
constexpr float kFloorStartDb     = -50.0f;
constexpr float kFloorRiseDb      = 2.0f * kHopSec;   /* 2 dB/s */
constexpr float kVoiceLevelRate   = 0.02f;
constexpr float kOctaveRatio      = 0.85f;            /* prefer a shorter lag this close to the best */

/* glottal cycles (F3) */
constexpr int   kMatchSearch  = 3;                    /* +-3 samples around the rough period */
constexpr float kMatchMinCorr = 0.5f;
constexpr int   kMaxCyclesPerHop = 8;
constexpr float kMaxPeriodFactor = 1.3f;
constexpr float kMaxAmpFactor    = 1.6f;

/* pauses, breaths, silence (F3, F4) */
constexpr uint32_t kPauseMinHops     = 15;            /* 150 ms */
constexpr uint32_t kBreathMinHops    = 8;             /* 80 ms  */
constexpr float    kBreathAboveFloor = 4.0f;
constexpr float    kBreathBelowVoice = 12.0f;
constexpr float    kBreathMinRangeDb = 6.0f;
constexpr uint32_t kPauseEdgeHops    = 3;             /* skipped at each end of a pause */
constexpr uint32_t kPauseMinInterior = 5;
constexpr float    kDigitalSilenceDb = -80.0f;
constexpr float    kConstantLevelDb  = 0.3f;

/* formants (F3) */
constexpr int   kDkWarmIters  = 8;
constexpr int   kDkColdIters  = 40;
constexpr float kMaxFormantBw = 700.0f;
constexpr float kF2JumpHz     = 600.0f;

/* evidence windows and fusion (Framework 5-6) */
constexpr uint32_t kMinCycles = 30;                   /* per window */
constexpr uint32_t kMinHops   = 50;                   /* per window */
constexpr uint32_t kMinPauses = 2;
constexpr float kReasonMin  = 0.3f;

/* suspicion s = sigmoid((threshold - value) / scale); sign flipped for "too high" checks.
 * Fast checks are scored on each window's data alone. Slow checks (breathing, silence)
 * need more than one window, so each window adds only the change in their suspicion. */
struct CheckSpec { float threshold, scale; bool tooHigh, slow; };
constexpr CheckSpec kChecks[VS_NUM_CHECKS] = {
    {  0.70f, 0.10f, false, false },  /* jitter, DDP %                     */
    {  7.00f, 1.00f, false, false },  /* shimmer, DDP %                    */
    {  5.00f, 1.00f, false, false },  /* residual kurtosis                 */
    { 15.00f, 2.00f, true,  true  },  /* s of speech since the last breath */
    { 15.00f, 3.00f, true,  false },  /* % of voiced hops with an F2 jump  */
    {  2.50f, 0.50f, false, false },  /* pitch 2nd difference, %           */
    { 50.00f, 10.0f, true,  true  },  /* % of pauses that are too clean    */
    /* conversation (Framework 4.5), all slow; set by the call layer */
    { 200.0f, 40.0f, false, true  },  /* spread of turn gaps sigma_g, ms: people ~300-400,
                                         a pipeline ~50-150 plus network jitter            */
    { 20.00f, 4.00f, true,  true  },  /* s of user speech since the caller's last backchannel */
    { 50.00f, 10.0f, true,  true  },  /* % of the user's interruptions talked over          */
};

/* Placeholders until learned (T24): the VoiceShield.md F5 weights, and c = minus half the
 * fast-check weight, so a window whose fast checks all sit at 0.5 adds nothing.
 * Conversation weights are kept modest (Framework 4.5): low-latency agents already reply
 * close to human timing, and some people rarely backchannel on the phone. */
constexpr VSFusion kDefaultFusion = {
    { 2.0f, 1.5f, 1.0f, 1.0f, 0.5f, 0.5f, 0.5f, 1.0f, 0.75f, 0.75f },
    -2.75f,          /* offset_c  */
    4.0f,            /* h_alert   */
    2.0f,            /* h_caution */
    1.0f, 1.0f, 1.0f /* w_unknown, w_international, w_saved */
};

inline float sigmoid(float x) {
    if (x > 30.0f) x = 30.0f;
    else if (x < -30.0f) x = -30.0f;
    return 1.0f / (1.0f + expf(-x));
}

inline float toDb(float meanSquare) { return kDb * logf(meanSquare + 1e-12f); }

/* Drops the oldest n samples of buf and returns where the n newest go. */
template <typename T> inline T* shiftLeft(T* buf, int len, int n) {
    memmove(buf, buf + n, sizeof(T) * (size_t)(len - n));
    return buf + len - n;
}

inline float mag(float v) { return fabsf(v); }
inline int32_t mag(int16_t v) { return v < 0 ? -(int32_t)v : (int32_t)v; }

inline VSComplex cmul(VSComplex a, VSComplex b) {
    return VSComplex{ a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re };
}

inline bool finiteSmall(float x) { return x == x && x < 4.0f && x > -4.0f; }

/* Parabolic peak offset for samples y0, y1 (peak), y2; in [-0.5, 0.5]. */
inline float parabolicOffset(float y0, float y1, float y2) {
    float den = y0 - 2.0f * y1 + y2;
    if (den >= 0.0f) return 0.0f;
    float d = 0.5f * (y0 - y2) / den;
    if (d > 0.5f) d = 0.5f;
    if (d < -0.5f) d = -0.5f;
    return d;
}

/* C2-C4: Hamming window, autocorrelation R(0..p), Levinson-Durbin. Returns Ep (0 if silent). */
__attribute__((noinline)) float lpcAnalyze(const vs_sample_t* frame, const vs_sample_t* win, float* a) {
    float R[VS_ORDER + 1];
#if VS_FIXED
    int16_t w[VS_FRAME];                 /* integer window and 64-bit sums, then float for Levinson */
    for (int n = 0; n < VS_FRAME; ++n) w[n] = (int16_t)(((int32_t)frame[n] * win[n]) >> 15);
    for (int k = 0; k <= VS_ORDER; ++k) {
        int64_t s = 0;
        for (int n = 0; n + k < VS_FRAME; ++n) s += (int32_t)w[n] * w[n + k];
        R[k] = (float)s * kRScale;
    }
#else
    float w[VS_FRAME];
    for (int n = 0; n < VS_FRAME; ++n) w[n] = frame[n] * win[n];
    for (int k = 0; k <= VS_ORDER; ++k) {
        float s = 0.0f;
        for (int n = 0; n + k < VS_FRAME; ++n) s += w[n] * w[n + k];
        R[k] = s;
    }
#endif
    for (int k = 0; k <= VS_ORDER; ++k) a[k] = 0.0f;
    if (R[0] < 1e-10f) return 0.0f;

    R[0] *= 1.0001f;                     /* -40 dB white-noise correction keeps float32 stable */
    float E = R[0];
    float prev[VS_ORDER + 1];
    for (int i = 1; i <= VS_ORDER; ++i) {
        float g = R[i];
        for (int j = 1; j < i; ++j) g -= a[j] * R[i - j];
        float k = g / E;
        if (k >= 1.0f || k <= -1.0f) break;          /* numerically unstable: keep order i-1 */
        for (int j = 1; j < i; ++j) prev[j] = a[j];
        for (int j = 1; j < i; ++j) a[j] = prev[j] - k * prev[i - j];
        a[i] = k;
        E *= (1.0f - k * k);
    }
    return E;
}

#if !VS_FIXED
/* D3 on the residual: normalised autocorrelation over the last 40 ms, sub-sample lag.
 * e is the residual low-passed at 1 kHz (kept in the state): raw residual pulses are
 * narrower than a sample, so their peaks fall between integer lags and the search jumps
 * to double periods. */
__attribute__((noinline)) void pitchSearch(const float* e, float* lagOut, float* strengthOut) {
    const int N = VS_PITCH_WIN;
    constexpr int kLags = VS_MAX_LAG - VS_MIN_LAG + 1;

    float total = 0.0f;
    for (int n = 0; n < N; ++n) total += e[n] * e[n];
    *lagOut = 0.0f;
    *strengthOut = 0.0f;
    if (total < 1e-12f) return;

    /* energies of the two overlapping parts, updated as the lag grows */
    float head = 0.0f, tail = 0.0f;
    for (int n = 0; n < VS_MIN_LAG; ++n) head += e[n] * e[n];
    for (int n = N - VS_MIN_LAG; n < N; ++n) tail += e[n] * e[n];

    float r[kLags];
    int best = 0;
    for (int L = VS_MIN_LAG; L <= VS_MAX_LAG; ++L) {
        float num = 0.0f;
        for (int n = L; n < N; ++n) num += e[n] * e[n - L];
        float e0 = total - head, e1 = total - tail;
        float den = sqrtf((e0 > 0.0f ? e0 : 0.0f) * (e1 > 0.0f ? e1 : 0.0f)) + 1e-12f;
        r[L - VS_MIN_LAG] = num / den;
        if (r[L - VS_MIN_LAG] > r[best]) best = L - VS_MIN_LAG;
        head += e[L] * e[L];
        tail += e[N - 1 - L] * e[N - 1 - L];
    }

    /* octave check: prefer the shortest local peak nearly as strong as the best */
    const float rb = r[best];
    for (int i = 1; i < best; ++i) {
        if (r[i] >= kOctaveRatio * rb && r[i] >= r[i - 1] && r[i] >= r[i + 1]) { best = i; break; }
    }
    float delta = (best > 0 && best < kLags - 1) ? parabolicOffset(r[best - 1], r[best], r[best + 1]) : 0.0f;
    *lagOut = (float)(VS_MIN_LAG + best) + delta;
    *strengthOut = r[best];
}
#else
/* Normalised correlation of e at one lag, from 32-bit integer sums. */
float corrAt(const int16_t* e, int N, int L) {
    int32_t num = 0, e0 = 0, e1 = 0;
    for (int n = L; n < N; ++n) {
        num += (int32_t)e[n] * e[n - L];
        e0 += (int32_t)e[n] * e[n];
        e1 += (int32_t)e[n - L] * e[n - L];
    }
    return (float)num / (sqrtf((float)e0 * (float)e1) + 1e-12f);
}

/* Shortest local peak nearly as strong as the best (octave check), as in the float build. */
int pickPeak(const float* r, int n) {
    int best = 0;
    for (int i = 1; i < n; ++i) if (r[i] > r[best]) best = i;
    const float rb = r[best];
    for (int i = 1; i < best; ++i)
        if (r[i] >= kOctaveRatio * rb && r[i] >= r[i - 1] && r[i] >= r[i + 1]) return i;
    return best;
}

/* D3, integer version. The window is scaled to its own peak (block floating point) so every
 * sample fits 11 bits and the 32-bit sums cannot overflow (320 x 2^22 < 2^31). */
__attribute__((noinline)) void pitchSearch(const int16_t* lp, float* lagOut, float* strengthOut) {
    const int N = VS_PITCH_WIN;
    *lagOut = 0.0f;
    *strengthOut = 0.0f;
    int32_t mx = 0;
    for (int n = 0; n < N; ++n) if (mag(lp[n]) > mx) mx = mag(lp[n]);
    if (mx == 0) return;
    int down = 0, up = 0;
    while ((mx >> down) >= 2048) ++down;
    while (down == 0 && up < 8 && (mx << (up + 1)) < 2048) ++up;
    int16_t e[VS_PITCH_WIN];
    for (int n = 0; n < N; ++n) e[n] = (int16_t)(down ? lp[n] >> down : lp[n] * (1 << up));

#if VS_LITE
    /* coarse search on every second sample (the residual is already low-passed at 1 kHz),
     * then refine at full rate around twice the coarse lag */
    constexpr int kMinC = VS_MIN_LAG / 2, kMaxC = VS_MAX_LAG / 2 + 1, kLagsC = kMaxC - kMinC + 1;
    int16_t c[VS_PITCH_WIN / 2];
    for (int m = 0; m < N / 2; ++m) c[m] = e[2 * m];
    float rc[kLagsC];
    for (int L = kMinC; L <= kMaxC; ++L) rc[L - kMinC] = corrAt(c, N / 2, L);
    const int coarse = 2 * (kMinC + pickPeak(rc, kLagsC));
    float rf[7];
    int bestL = 0;
    for (int i = 0; i < 7; ++i) {
        const int L = coarse - 3 + i;
        rf[i] = (L >= VS_MIN_LAG && L <= VS_MAX_LAG) ? corrAt(e, N, L) : -1.0f;
        if (rf[i] > rf[bestL]) bestL = i;
    }
    const float delta = (bestL > 0 && bestL < 6) ? parabolicOffset(rf[bestL - 1], rf[bestL], rf[bestL + 1]) : 0.0f;
    *lagOut = (float)(coarse - 3 + bestL) + delta;
    *strengthOut = rf[bestL];
#else
    constexpr int kLags = VS_MAX_LAG - VS_MIN_LAG + 1;
    float r[kLags];
    for (int L = VS_MIN_LAG; L <= VS_MAX_LAG; ++L) r[L - VS_MIN_LAG] = corrAt(e, N, L);
    const int best = pickPeak(r, kLags);
    const float delta = (best > 0 && best < kLags - 1) ? parabolicOffset(r[best - 1], r[best], r[best + 1]) : 0.0f;
    *lagOut = (float)(VS_MIN_LAG + best) + delta;
    *strengthOut = r[best];
#endif
}
#endif

#if !VS_FIXED
/* Normalised correlation of x[a .. a+W) with x[b .. b+W). */
float ncc(const float* x, int a, int b, int W) {
    float sxy = 0.0f, sxx = 0.0f, syy = 0.0f;
    for (int i = 0; i < W; ++i) {
        sxy += x[a + i] * x[b + i];
        sxx += x[a + i] * x[a + i];
        syy += x[b + i] * x[b + i];
    }
    return sxy / sqrtf(sxx * syy + 1e-20f);
}

/* Mean square of x[s .. s+n) in float units (full scale = 1). */
float meanSquare(const float* x, int s, int n) {
    float e = 0.0f;
    for (int i = 0; i < n; ++i) e += x[s + i] * x[s + i];
    return e / (float)n;
}
#else
/* Integer version: full 16-bit samples, 64-bit sums. */
float ncc(const int16_t* x, int a, int b, int W) {
    int64_t sxy = 0, sxx = 0, syy = 0;
    for (int i = 0; i < W; ++i) {
        const int32_t p = x[a + i], q = x[b + i];
        sxy += p * q;
        sxx += p * p;
        syy += q * q;
    }
    return (float)sxy / sqrtf((float)sxx * (float)syy + 1e-20f);
}

float meanSquare(const int16_t* x, int s, int n) {
    int64_t e = 0;
    for (int i = 0; i < n; ++i) e += (int32_t)x[s + i] * x[s + i];
    return (float)e * kQ30 / (float)n;
}
#endif

#ifdef VS_TRACE
}  // namespace
extern "C" void vs_trace_cycle(uint32_t hop, float rel, float T, float A, float corr, int chain);
namespace {
float g_lastCorr = 0.0f;
#endif

/* F3 waveform matching: the period of the cycle whose glottal closure is at bs, and its RMS.
 * The window starts a quarter period before the closure and ends well before the next one,
 * so each measured period belongs to one cycle instead of blending two neighbours. */
template <typename S>
bool matchPeriod(const S* x, int bs, float roughLag, float* T, float* rms) {
    const int P = (int)(roughLag + 0.5f);
    const int s = bs - P / 4;
    if (s < 0) return false;
    float c[2 * kMatchSearch + 1];
    int bestI = 0;
    for (int i = 0; i <= 2 * kMatchSearch; ++i) {
        c[i] = ncc(x, s, s + P - kMatchSearch + i, P);
        if (c[i] > c[bestI]) bestI = i;
    }
#ifdef VS_TRACE
    g_lastCorr = c[bestI];
#endif
    if (c[bestI] < kMatchMinCorr) return false;                 /* not periodic here */
    if (bestI == 0 || bestI == 2 * kMatchSearch) return false;  /* peak outside the search range */
    *T = (float)(P - kMatchSearch + bestI) + parabolicOffset(c[bestI - 1], c[bestI], c[bestI + 1]);
    *rms = sqrtf(meanSquare(x, s, (int)(*T + 0.5f)));
    return true;
}

/* Ratio of the larger to the smaller of two positive values. */
inline float ratio(float a, float b) { return a > b ? a / b : b / a; }

/* F3: residual peak -> first cycle start; then cycle by cycle with waveform matching.
 * Each cycle is searched around the previous cycle's period, so a double-period pitch
 * estimate on one hop cannot break the chain. */
void trackPulses(VSDetector* d) {
    if (!d->cyc_ok) {
        const int P = (int)(d->lag + 0.5f);
        const int hi = VS_RES_LEN - 2 * P - kMatchSearch - 1;   /* room for two cycles after it */
        const int lo = hi - P;
        if (lo < 0) return;
        int best = lo;
        for (int i = lo + 1; i < hi; ++i)
            if (mag(d->res[i]) > mag(d->res[best])) best = i;
        d->cyc_rel = (float)(best - VS_RES_LEN);
        d->cyc_ok = 1;
        d->chain_n = 0;
    }
    for (int guard = 0; guard < kMaxCyclesPerHop && d->cyc_ok; ++guard) {
        const float rough = d->chain_n >= 1 ? d->T1 : d->lag;
        const int P = (int)(rough + 0.5f);
        if (P < VS_MIN_LAG || P > VS_MAX_LAG) { d->cyc_ok = 0; d->chain_n = 0; break; }
        const float b = (float)VS_RAW_LEN + d->cyc_rel;
        if (b < 0.0f) { d->cyc_ok = 0; d->chain_n = 0; break; }
        const int bs = (int)(b + 0.5f);
        if (bs + 2 * P + kMatchSearch + 1 > VS_RAW_LEN) break;  /* wait for more audio */
        float T, A;
        if (!matchPeriod(d->raw, bs, rough, &T, &A) || A <= 0.0f) {
            d->cyc_ok = 0;
            d->chain_n = 0;
            break;
        }
#ifdef VS_TRACE
        vs_trace_cycle(d->hops, d->cyc_rel, T, A, g_lastCorr, d->chain_n);
#endif
        if (d->chain_n >= 2) {             /* DDP: second differences, relative to this cycle */
            /* skip triplets outside the usual measurement limits (period x1.3, amplitude x1.6) */
            if (ratio(T, d->T1) <= kMaxPeriodFactor && ratio(d->T1, d->T2) <= kMaxPeriodFactor &&
                ratio(A, d->A1) <= kMaxAmpFactor && ratio(d->A1, d->A2) <= kMaxAmpFactor) {
                d->jit_sum  += fabsf(T - 2.0f * d->T1 + d->T2) / T;
                d->shim_sum += fabsf(A - 2.0f * d->A1 + d->A2) / A;
                d->ddp_n++;
            }
        } else {
            d->chain_n++;
        }
        d->T2 = d->T1; d->T1 = T;
        d->A2 = d->A1; d->A1 = A;
        d->cyc_rel += T;
    }
}

#if VS_FIXED
/* Kurtosis of the last 30 ms of residual, integer version: deviations scaled to 11 bits so
 * d^2 fits 32 bits and the sum of d^4 fits 64 bits. */
float residualKurtosis(const int16_t* res) {
    const int16_t* e = res + (VS_RES_LEN - VS_FRAME);
    int32_t sum = 0;
    for (int n = 0; n < VS_FRAME; ++n) sum += e[n];
    const int32_t mean = sum / VS_FRAME;
    int32_t mx = 0;
    for (int n = 0; n < VS_FRAME; ++n) {
        const int32_t dv = e[n] - mean;
        if ((dv < 0 ? -dv : dv) > mx) mx = dv < 0 ? -dv : dv;
    }
    if (mx == 0) return 0.0f;
    int sh = 0;
    while ((mx >> sh) >= 2048) ++sh;
    int64_t m2 = 0, m4 = 0;
    for (int n = 0; n < VS_FRAME; ++n) {
        const int32_t dv = (e[n] - mean) >> sh;
        const int32_t q = dv * dv;
        m2 += q;
        m4 += (int64_t)q * q;
    }
    if (m2 == 0) return 0.0f;
    const float k = (float)m4 * (float)VS_FRAME / ((float)m2 * (float)m2);
    return k > 100.0f ? 100.0f : k;
}
#else
/* Kurtosis of the last 30 ms of residual. */
float residualKurtosis(const float* res) {
    const float* e = res + (VS_RES_LEN - VS_FRAME);
    float mean = 0.0f;
    for (int n = 0; n < VS_FRAME; ++n) mean += e[n];
    mean /= (float)VS_FRAME;
    float m2 = 0.0f, m4 = 0.0f;
    for (int n = 0; n < VS_FRAME; ++n) {
        float v = (e[n] - mean) * (e[n] - mean);
        m2 += v;
        m4 += v * v;
    }
    m2 /= (float)VS_FRAME;
    m4 /= (float)VS_FRAME;
    if (m2 <= 1e-20f) return 0.0f;
    float k = m4 / (m2 * m2);
    return k > 100.0f ? 100.0f : k;
}
#endif

#if !VS_LITE
/* C7-C8: roots of A(z) by warm-started Durand-Kerner, then F2. Returns 0 if not found. */
float trackF2(VSDetector* d) {
    VSComplex* z = d->roots;
    int iters = d->f2_prev_ok ? kDkWarmIters : 2 * kDkWarmIters;
    if (!d->roots_ok) {
        const VSComplex base = { 0.4f, 0.9f };
        z[0] = VSComplex{ 1.0f, 0.0f };
        for (int i = 1; i < VS_ORDER; ++i) z[i] = cmul(z[i - 1], base);
        iters = kDkColdIters;
    }
    for (int it = 0; it < iters; ++it) {
        for (int i = 0; i < VS_ORDER; ++i) {
            VSComplex v = { 1.0f, 0.0f };                       /* P(z) by Horner's rule */
            for (int k = 1; k <= VS_ORDER; ++k) { v = cmul(v, z[i]); v.re -= d->a[k]; }
            VSComplex den = { 1.0f, 0.0f };
            for (int j = 0; j < VS_ORDER; ++j)
                if (j != i) den = cmul(den, VSComplex{ z[i].re - z[j].re, z[i].im - z[j].im });
            const float dd = den.re * den.re + den.im * den.im;
            if (dd < 1e-30f) { z[i].re += 1e-3f; z[i].im += 1e-3f; continue; }
            z[i].re -= (v.re * den.re + v.im * den.im) / dd;
            z[i].im -= (v.im * den.re - v.re * den.im) / dd;
        }
    }
    for (int i = 0; i < VS_ORDER; ++i) {
        if (!finiteSmall(z[i].re) || !finiteSmall(z[i].im)) { d->roots_ok = 0; return 0.0f; }
    }
    d->roots_ok = 1;

    float f1 = 1e9f, f2 = 1e9f;                                  /* two lowest formants */
    for (int i = 0; i < VS_ORDER; ++i) {
        if (z[i].im <= 0.0f) continue;
        const float r = sqrtf(z[i].re * z[i].re + z[i].im * z[i].im);
        if (r >= 1.0f || r <= 0.0f) continue;
        const float F = atan2f(z[i].im, z[i].re) * (float)VS_FS / (2.0f * kPi);
        const float B = -(float)VS_FS / kPi * logf(r);
        if (F <= 90.0f || F >= (float)VS_FS / 2.0f - 50.0f || B >= kMaxFormantBw) continue;
        if (F < f1) { f2 = f1; f1 = F; }
        else if (F < f2) { f2 = F; }
    }
    return f2 < 1e8f ? f2 : 0.0f;
}
#endif

inline float suspicion(int c, float value) {
    const CheckSpec& s = kChecks[c];
    const float x = (s.threshold - value) / s.scale;
    return sigmoid(s.tooHigh ? -x : x);
}

/* Whole-call values, or (with the window-start totals) one window's values. */
void checkValues(const VSDetector* d, bool windowOnly, float* value, uint8_t* ready) {
    const uint32_t ddp = d->ddp_n - (windowOnly ? d->ws_ddp_n : 0u);
    const uint32_t kn = d->kurt_n - (windowOnly ? d->ws_kurt_n : 0u);
    const uint32_t pn = d->pd_n - (windowOnly ? d->ws_pd_n : 0u);
    const uint32_t fn = d->f2_n - (windowOnly ? d->ws_f2_n : 0u);
    const uint32_t fj = d->f2_jumps - (windowOnly ? d->ws_f2_jumps : 0u);
    const float jit = d->jit_sum - (windowOnly ? d->ws_jit : 0.0f);
    const float shim = d->shim_sum - (windowOnly ? d->ws_shim : 0.0f);
    const float kurt = d->kurt_sum - (windowOnly ? d->ws_kurt : 0.0f);
    const float pd = d->pd_sum - (windowOnly ? d->ws_pd : 0.0f);

    ready[VS_CHK_JITTER] = ddp >= kMinCycles;
    value[VS_CHK_JITTER] = ddp ? 100.0f * jit / (float)ddp : 0.0f;
    ready[VS_CHK_SHIMMER] = ddp >= kMinCycles;
    value[VS_CHK_SHIMMER] = ddp ? 100.0f * shim / (float)ddp : 0.0f;
    ready[VS_CHK_KURTOSIS] = kn >= kMinHops;
    value[VS_CHK_KURTOSIS] = kn ? kurt / (float)kn : 0.0f;
    ready[VS_CHK_FORMANT_JUMPS] = fn >= kMinHops;
    value[VS_CHK_FORMANT_JUMPS] = fn ? 100.0f * (float)fj / (float)fn : 0.0f;
    ready[VS_CHK_PITCH_SMOOTH] = pn >= kMinHops;
    value[VS_CHK_PITCH_SMOOTH] = pn ? 100.0f * pd / (float)pn : 0.0f;
    /* slow checks always use the running values */
    ready[VS_CHK_NO_BREATH] = 1;
    value[VS_CHK_NO_BREATH] = d->speech_since_breath;
    ready[VS_CHK_CLEAN_SILENCE] = d->pauses_total >= kMinPauses;
    value[VS_CHK_CLEAN_SILENCE] =
        d->pauses_total ? 100.0f * (float)d->pauses_clean / (float)d->pauses_total : 0.0f;
    for (int k = 0; k < VS_NUM_CONV_CHECKS; ++k) {      /* from the call layer, running values */
        ready[VS_FIRST_CONV_CHECK + k] = d->conv_ready[k];
        value[VS_FIRST_CONV_CHECK + k] = d->conv_value[k];
    }
}

/* Framework 6: close an evidence window, add l_t to the CUSUM, update the state. */
void closeWindow(VSDetector* d) {
    VSVerdict* v = &d->verdict;
    const VSFusion& f = d->fusion;
    v->t_sec = (float)d->hops * kHopSec;
    v->voiced_sec = (float)d->voiced_hops * kHopSec;
    v->windows++;
    checkValues(d, true, v->value, v->ready);

    float fastW = 0.0f, readyW = 0.0f, llr = 0.0f;
    for (int c = 0; c < VS_NUM_CHECKS; ++c) {
        v->susp[c] = v->ready[c] ? suspicion(c, v->value[c]) : 0.0f;
        float contrib;
        if (kChecks[c].slow) {                 /* change since the last window only */
            contrib = f.weight[c] * (v->susp[c] - d->slow_prev[c]);
            d->slow_prev[c] = v->susp[c];
        } else {
            fastW += f.weight[c];
            if (v->ready[c]) readyW += f.weight[c];
            contrib = f.weight[c] * v->susp[c];
        }
        v->window_contrib[c] = contrib;
        llr += contrib;
    }
    if (fastW > 0.0f) llr += f.offset_c * readyW / fastW;   /* no data, no offset */
    v->window_llr = llr;

    /* the next window starts from today's totals */
    d->win_voiced = 0;
    d->ws_jit = d->jit_sum;     d->ws_shim = d->shim_sum;   d->ws_ddp_n = d->ddp_n;
    d->ws_kurt = d->kurt_sum;   d->ws_kurt_n = d->kurt_n;
    d->ws_pd = d->pd_sum;       d->ws_pd_n = d->pd_n;
    d->ws_f2_n = d->f2_n;       d->ws_f2_jumps = d->f2_jumps;

    /* CUSUM: S_t = max(0, S_t-1 + l_t). The prior entered once, as S_0. */
    d->prior_locked = 1;
    const float S = v->cusum + llr;
    if (S <= 0.0f) {
        v->cusum = 0.0f;
        for (int c = 0; c < VS_NUM_CHECKS; ++c) v->run_contrib[c] = 0.0f;
    } else {
        v->cusum = S;
        for (int c = 0; c < VS_NUM_CHECKS; ++c) v->run_contrib[c] += v->window_contrib[c];
    }

    v->reason[0] = v->reason[1] = -1;          /* top two checks behind the current S_t */
    for (int c = 0; c < VS_NUM_CHECKS; ++c) {
        const float x = v->run_contrib[c];
        if (x <= kReasonMin) continue;
        if (v->reason[0] < 0 || x > v->run_contrib[v->reason[0]]) {
            v->reason[1] = v->reason[0];
            v->reason[0] = (int8_t)c;
        } else if (v->reason[1] < 0 || x > v->run_contrib[v->reason[1]]) {
            v->reason[1] = (int8_t)c;
        }
    }

    const VSState prev = v->state;
    if (v->state != VS_ALERT) {                /* ALERT latches for the rest of the call */
        if (v->cusum >= f.h_alert) v->state = VS_ALERT;
        else if (v->cusum >= f.h_caution) v->state = VS_CAUTION;
        else v->state = VS_LIKELY_HUMAN;
    }
    if (v->state != prev && d->cb) d->cb(v, d->user);
}

/* Pauses: breath detection (F3) and silence cleanliness (F4).
 * The 10 ms levels of the last VS_PAUSE_RING hops of a pause are kept (0.01 dB steps).
 * When voicing resumes, the interior of the pause (3 hops trimmed at each end) is scored.
 * A breath must rise at least 4 dB above the pause's own quietest level, so flat comfort
 * noise does not count as a breath. */
void trackPauses(VSDetector* d, bool voiced, float eHopDb) {
    if (!voiced) {
        float c = eHopDb * 100.0f;
        if (c < -32000.0f) c = -32000.0f;
        if (c > 32000.0f) c = 32000.0f;
        d->pz_cdb[d->pause_hops % VS_PAUSE_RING] = (int16_t)c;
        d->pause_hops++;
        return;
    }
    const uint32_t n = d->pause_hops;
    d->pause_hops = 0;
    if (n < kPauseMinHops) return;
    d->hop.pause_ended = 1;

    uint32_t lo = n > VS_PAUSE_RING ? n - VS_PAUSE_RING : 0;
    if (lo < kPauseEdgeHops) lo = kPauseEdgeHops;
    const uint32_t hi = n - kPauseEdgeHops;
    if (hi <= lo || hi - lo < kPauseMinInterior) return;

    float mn = 1e9f, sum = 0.0f, sq = 0.0f;
    for (uint32_t k = lo; k < hi; ++k) {
        const float e = 0.01f * (float)d->pz_cdb[k % VS_PAUSE_RING];
        if (e < mn) mn = e;
        sum += e;
        sq += e * e;
    }
    const float cnt = (float)(hi - lo);
    const float mean = sum / cnt;
    const float var = sq / cnt - mean * mean;
    const float sd = sqrtf(var > 0.0f ? var : 0.0f);
    d->pauses_total++;
    if (mean < kDigitalSilenceDb || sd < kConstantLevelDb) d->pauses_clean++;

    if (!d->voiced_db_ok) return;
    uint32_t breathy = 0;
    float bLo = 1e9f, bHi = -1e9f;
    for (uint32_t k = lo; k < hi; ++k) {
        const float e = 0.01f * (float)d->pz_cdb[k % VS_PAUSE_RING];
        if (e >= mn + kBreathAboveFloor && e <= d->voiced_db - kBreathBelowVoice) {
            ++breathy;
            if (e < bLo) bLo = e;
            if (e > bHi) bHi = e;
        }
    }
    /* a breath rises and falls; a flat plateau (comfort noise) does not */
    if (breathy >= kBreathMinHops && bHi - bLo >= kBreathMinRangeDb) {
        d->hop.breath = 1;
        d->breaths++;
        d->speech_since_breath = 0.0f;
    }
}

}  // namespace

extern "C" {

void vs_init(VSDetector* d, VSAlertFn on_change, void* user) {
    memset(d, 0, sizeof(*d));
    for (int n = 0; n < VS_FRAME; ++n) {
        const float w = 0.54f - 0.46f * cosf(2.0f * kPi * (float)n / (float)(VS_FRAME - 1));
#if VS_FIXED
        d->window[n] = (int16_t)(32767.0f * w + 0.5f);
#else
        d->window[n] = w;
#endif
    }
    d->floor_db = kFloorStartDb;
    d->fusion = kDefaultFusion;
    d->verdict.state = VS_LISTENING;
    d->verdict.reason[0] = d->verdict.reason[1] = -1;
    d->cb = on_change;
    d->user = user;
}

void vs_process_hop(VSDetector* d, const int16_t* pcm) {
    /* 1. input and pre-emphasis, written straight into the history buffers */
    vs_sample_t* xr = shiftLeft(d->raw, VS_RAW_LEN, VS_HOP);
    vs_sample_t* xf = shiftLeft(d->frame, VS_FRAME, VS_HOP);
#if VS_FIXED
    int64_t ehq = 0;
    for (int i = 0; i < VS_HOP; ++i) {
        const int32_t x = pcm[i];
        xr[i] = pcm[i];
        ehq += x * x;
        /* (x - 0.97 x_prev) / 2 in Q15: the difference of two Q30 terms stays below 2^31 */
        xf[i] = (int16_t)((x * 32768 - kPreEmphQ15 * d->pre_last) >> 16);
        d->pre_last = pcm[i];
    }
    const float eh = (float)ehq * kQ30;
#else
    float eh = 0.0f;
    for (int i = 0; i < VS_HOP; ++i) {
        const float x = (float)pcm[i] * (1.0f / 32768.0f);
        xr[i] = x;
        eh += x * x;
        xf[i] = x - kPreEmph * d->pre_last;
        d->pre_last = x;
    }
#endif
    d->hops++;
    d->cyc_rel -= (float)VS_HOP;
    d->hop = VSHopInfo{};

    /* energy (10 ms and 30 ms) and zero-crossing rate */
    const float eHopDb = toDb(eh / (float)VS_HOP);
    const vs_sample_t* fr = d->raw + (VS_RAW_LEN - VS_FRAME);
    int crossings = 0;
    for (int n = 1; n < VS_FRAME; ++n)
        if ((fr[n] >= 0) != (fr[n - 1] >= 0)) ++crossings;
    const float eFrameDb = toDb(meanSquare(fr, 0, VS_FRAME));
    const float zcr = (float)crossings / (float)VS_FRAME;

    /* adaptive noise floor: down at once, up 2 dB/s */
    if (eHopDb < d->floor_db) d->floor_db = eHopDb;
    else d->floor_db += kFloorRiseDb;

    /* 2-4. LPC, residual of the new samples, and a running 1 kHz low-pass of the residual
     *      (2nd-order Butterworth at 8 kHz) for the pitch search */
    lpcAnalyze(d->frame, d->window, d->a);
    vs_sample_t* er = shiftLeft(d->res, VS_RES_LEN, VS_HOP);
    vs_sample_t* el = shiftLeft(d->res_lp, VS_PITCH_WIN, VS_HOP);
#if VS_FIXED
    {
        /* predictor weights in the largest Q format that keeps every product below 2^30 */
        float amax = 0.0f;
        for (int k = 1; k <= VS_ORDER; ++k) if (fabsf(d->a[k]) > amax) amax = fabsf(d->a[k]);
        int qs = 11;
        while (qs > 0 && amax * (float)(1 << qs) >= 32767.0f) --qs;
        int32_t aq[VS_ORDER + 1];
        for (int k = 1; k <= VS_ORDER; ++k) {
            const float v = d->a[k] * (float)(1 << qs);
            aq[k] = (int32_t)(v + (v >= 0.0f ? 0.5f : -0.5f));
        }
        for (int i = 0; i < VS_HOP; ++i) {
            const int n = VS_FRAME - VS_HOP + i;
            int64_t acc = (int64_t)d->frame[n] * (1 << qs);
            for (int k = 1; k <= VS_ORDER; ++k) acc -= (int64_t)(aq[k] * d->frame[n - k]);
            const int32_t e = sat16(acc >> qs);
            er[i] = (int16_t)e;
            const int64_t y = ((int64_t)kLpB0 * (e + 2 * d->lp_x1 + d->lp_x2) + (int64_t)kLpA1 * d->lp_y1 -
                               (int64_t)kLpA2 * d->lp_y2) >> 15;
            d->lp_x2 = d->lp_x1; d->lp_x1 = e;
            d->lp_y2 = d->lp_y1; d->lp_y1 = sat16(y);
            el[i] = (int16_t)d->lp_y1;
        }
    }
#else
    for (int i = 0; i < VS_HOP; ++i) {
        const int n = VS_FRAME - VS_HOP + i;
        float pred = 0.0f;
        for (int k = 1; k <= VS_ORDER; ++k) pred += d->a[k] * d->frame[n - k];
        const float e = d->frame[n] - pred;
        er[i] = e;
        const float y = 0.0976311f * (e + 2.0f * d->lp_x1 + d->lp_x2) + 0.9428090f * d->lp_y1 -
                        0.3333333f * d->lp_y2;
        d->lp_x2 = d->lp_x1; d->lp_x1 = e;
        d->lp_y2 = d->lp_y1; d->lp_y1 = y;
        el[i] = y;
    }
#endif

    /* 5-6. pitch and voicing */
    const bool loud = eFrameDb > d->floor_db + kVoicedAboveFloor;
    d->lag = 0.0f;
    d->strength = 0.0f;
    if (loud) pitchSearch(d->res_lp, &d->lag, &d->strength);
    const bool speech = eHopDb > d->floor_db + kSpeechAboveFloor;
    const bool voiced = loud && zcr < kMaxZcr && d->strength > kMinStrength && d->lag > 0.0f;

    /* 7. Layer 1 and Layer 2 measurements */
    float f2 = 0.0f;
    if (voiced) {
        d->voiced_hops++;
        d->win_voiced++;
        if (!d->voiced_db_ok) { d->voiced_db = eFrameDb; d->voiced_db_ok = 1; }
        else d->voiced_db += kVoiceLevelRate * (eFrameDb - d->voiced_db);

        const float f0 = (float)VS_FS / d->lag;
        if (d->f0_n >= 2) {                                   /* pitch micro-prosody */
            float dd = fabsf(f0 - 2.0f * d->f0_1 + d->f0_2) / f0;
            d->pd_sum += dd > 0.1f ? 0.1f : dd;
            d->pd_n++;
        } else {
            d->f0_n++;
        }
        d->f0_2 = d->f0_1;
        d->f0_1 = f0;

        trackPulses(d);
        d->kurt_sum += residualKurtosis(d->res);
        d->kurt_n++;

#if !VS_LITE
        f2 = trackF2(d);                                  /* Lite: no formant tracking */
#endif
        if (f2 > 0.0f) {
            if (d->f2_prev_ok) {
                d->f2_n++;
                if (fabsf(f2 - d->f2_prev) > kF2JumpHz) d->f2_jumps++;
            }
            d->f2_prev = f2;
            d->f2_prev_ok = 1;
        } else {
            d->f2_prev_ok = 0;
        }
    } else {
        d->cyc_ok = 0;
        d->chain_n = 0;
        d->f0_n = 0;
        d->f2_prev_ok = 0;
    }
    trackPauses(d, voiced, eHopDb);
    if (speech) d->speech_since_breath += kHopSec;

    d->hop.energy_db = eHopDb;
    d->hop.floor_db = d->floor_db;
    d->hop.f0_hz = voiced ? (float)VS_FS / d->lag : 0.0f;
    d->hop.pitch_strength = d->strength;
    d->hop.f2_hz = f2;
    d->hop.speech = speech;
    d->hop.voiced = voiced;

    /* 8. after 1.5 s of voiced speech: close the evidence window, update the CUSUM */
    if (d->win_voiced >= VS_WINDOW_HOPS) closeWindow(d);
}

int vs_set_context(VSDetector* d, int unknown_number, int international, int saved_contact) {
    if (d->prior_locked) return -1;
    const VSFusion& f = d->fusion;
    const float pi0 = (unknown_number ? f.w_unknown : 0.0f) + (international ? f.w_international : 0.0f) -
                      (saved_contact ? f.w_saved : 0.0f);
    d->verdict.prior = pi0 > 0.0f ? pi0 : 0.0f;   /* a spoofable saved number cannot push below 0 */
    d->verdict.cusum = d->verdict.prior;
    return 0;
}

int vs_set_conversation(VSDetector* d, int check, float value, int ready) {
    if (check < VS_FIRST_CONV_CHECK || check >= VS_NUM_CHECKS) return -1;
    d->conv_value[check - VS_FIRST_CONV_CHECK] = value;
    d->conv_ready[check - VS_FIRST_CONV_CHECK] = ready ? 1 : 0;
    return 0;
}

const VSFusion* vs_default_fusion(void) { return &kDefaultFusion; }

void vs_set_fusion(VSDetector* d, const VSFusion* f) { d->fusion = *f; }

void vs_call_values(const VSDetector* d, float out[VS_NUM_CHECKS]) {
    uint8_t ready[VS_NUM_CHECKS];
    checkValues(d, false, out, ready);
}

const VSVerdict* vs_verdict(const VSDetector* d) { return &d->verdict; }
const VSHopInfo* vs_hop_info(const VSDetector* d) { return &d->hop; }

const char* vs_state_name(VSState s) {
    switch (s) {
        case VS_LISTENING:    return "LISTENING";
        case VS_LIKELY_HUMAN: return "LIKELY HUMAN";
        case VS_CAUTION:      return "CAUTION";
        case VS_ALERT:        return "ALERT";
    }
    return "?";
}

const char* vs_check_name(int check) {
    static const char* const kNames[VS_NUM_CHECKS] = {
        "pitch too regular", "loudness too steady", "residual not pulse-like", "no breathing",
        "formant jumps", "pitch contour too smooth", "unnaturally clean silence",
        "replies too regular", "no backchannels", "talks over the user",
    };
    return (check >= 0 && check < VS_NUM_CHECKS) ? kNames[check] : "?";
}

}  // extern "C"
