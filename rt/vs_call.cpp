/* vs_call.cpp - VoiceShield call layer (VoiceShield_Framework.md 4.5, 10; executable part E06).
 *
 * Every 10 ms, for each side: energy -> voice activity -> talk spurts (a 200 ms hangover joins
 * syllables and short gaps). A spurt of 0.8 s or more is turn speech. A shorter spurt made
 * while the other side holds the floor is a backchannel if the other side spoke during it or
 * carries on within 1 s after it; otherwise it starts a turn. From the turns:
 *   reply gaps:      caller turn start - end of the user's turn, when the caller was silent in
 *                    between (so a caller who talked over the user's turn gives no gap)
 *   backchannels:    the caller's backchannels reset a clock of the user's turn speech
 *   interruptions:   the user starts talking while the caller holds the floor; the outcome is
 *                    "yielded" if the caller stops 0.25-2 s later while the user is still
 *                    talking, "ignored" if both are still talking at 2 s, otherwise not counted
 *                    (a stop within 0.25 s may just be the end of the caller's sentence)
 * The three values go to the detector as slow conversation checks (vs_set_conversation).
 *
 * Uses only logf and sqrtf. Integer energy sums, so the cost is the same with VS_FIXED.
 */
#include "vs_call.h"

#include <math.h>
#include <string.h>

namespace {

constexpr float kHopSec = (float)VS_HOP / VS_FS;

/* voice activity (initial values, to be calibrated) */
constexpr float kFloorStartDb     = -50.0f;
constexpr float kFloorRiseDb      = 2.0f * kHopSec;   /* 2 dB/s, as in the detector          */
constexpr float kSpeechAboveFloor = 6.0f;
constexpr float kLevelAboveFloor  = 15.0f;            /* hops that update the speech level   */
constexpr float kLevelAttack      = 0.2f;
constexpr float kLevelDecay       = 0.01f;
constexpr float kBelowLevelDb     = 12.0f;            /* quieter than this is not speech:
                                                         breaths sit about 16 dB below voice */
constexpr float kLevelWindowDb    = 20.0f;            /* only hops this close to the level move it,
                                                         so long pauses cannot drag it down   */
constexpr float kDigitalSilenceDb = -90.0f;           /* no signal: ignored by the floor, else
                                                         one silent hop makes comfort noise
                                                         look 60 dB above the floor           */

/* turns, in hops (10 ms) */
constexpr uint32_t kHang        = 20;    /* 200 ms of quiet ends a spurt                      */
constexpr uint32_t kMinActive   = 5;     /* spurts with less speech than 50 ms are noise      */
constexpr uint32_t kBcMax       = 80;    /* spurts of 0.8 s or more are turn speech           */
constexpr uint32_t kBcContext   = 100;   /* a backchannel comes within 1 s of the other's speech */
constexpr uint32_t kBcResume    = 100;   /* ... and the other side carries on within 1 s      */
constexpr uint32_t kListenLead  = 150;   /* no backchannel expected in a turn's first 1.5 s   */
constexpr uint32_t kIgnoreHops  = 200;   /* talking 2 s over the user = ignored               */
constexpr uint32_t kBargeQuiet  = 10;    /* the caller counts as talking through 100 ms gaps  */
constexpr uint32_t kMinYield    = 25;    /* stopping within 0.25 s may just be the end of its
                                            sentence: not counted (so instant stops, the other
                                            extreme in Framework 4.5, are not scored either)  */
constexpr int32_t  kMaxOverlap  = 150;   /* reply gaps outside -1.5 .. +4 s are not replies   */
constexpr int32_t  kMaxGap      = 400;

/* readiness of the conversation checks */
constexpr uint32_t kMinGaps   = 6;       /* Framework 4.5: score sigma_g after 6 or more gaps */
constexpr uint32_t kMinBarges = 2;

inline float sec(uint32_t hops) { return (float)hops * kHopSec; }

void emit(VSCall* c, VSCallEvent ev, int side, float t, float value) {
    if (c->ev) c->ev(ev, side, t, value, c->ev_user);
}

/* Energy of one hop -> speech or not. Updates the side's noise floor and speech level. */
bool voiceActive(VSTalk* a, const int16_t* pcm) {
    int64_t s = 0;
    for (int i = 0; i < VS_HOP; ++i) s += (int32_t)pcm[i] * pcm[i];
    const float db = 4.34294482f * logf((float)s * (1.0f / (1073741824.0f * (float)VS_HOP)) + 1e-12f);
    if (db < kDigitalSilenceDb) return false;
    if (db < a->floor_db) a->floor_db = db;
    else a->floor_db += kFloorRiseDb;
    if (db > a->floor_db + kLevelAboveFloor) {
        if (!a->level_ok) { a->level_db = db; a->level_ok = 1; }
        else if (db > a->level_db - kLevelWindowDb)
            a->level_db += (db > a->level_db ? kLevelAttack : kLevelDecay) * (db - a->level_db);
    }
    return db > a->floor_db + kSpeechAboveFloor && (!a->level_ok || db > a->level_db - kBelowLevelDb);
}

void recordGap(VSCall* c, uint32_t s, uint32_t userEnd, bool prevHave, uint32_t prevEnd) {
    if (prevHave && prevEnd > userEnd) return;     /* the caller talked after the user's turn */
    const int32_t g = (int32_t)s - (int32_t)userEnd;
    if (g < -kMaxOverlap || g > kMaxGap) return;
    const float gs = (float)g * kHopSec;
    c->gap_n++;
    const float d = gs - c->gap_mean;               /* Welford: stable mean and variance */
    c->gap_mean += d / (float)c->gap_n;
    c->gap_m2 += d * (gs - c->gap_mean);
    emit(c, VS_EV_GAP, VS_CALLER, sec(s), gs);
}

/* Side x takes the floor with a turn that started at hop s. */
void turnBegins(VSCall* c, int x, uint32_t s, bool prevHave, uint32_t prevEnd) {
    if (c->floor == x) return;
    if (x == VS_CALLER && c->floor == VS_USER) {
        const VSTalk& u = c->side[VS_USER];
        if (u.on && u.start < s) {                  /* the user is still talking: wait for the end */
            c->gap_pending = 1;
            c->gap_s = s;
            c->gap_prev_have = prevHave ? 1 : 0;
            c->gap_prev = prevEnd;
        } else if (c->have_turn_end[VS_USER]) {
            recordGap(c, s, c->turn_end[VS_USER], prevHave, prevEnd);
        }
    }
    if (x == VS_USER) c->user_turn_start = s;
    c->floor = (int8_t)x;
    c->turns[x]++;
    emit(c, VS_EV_TURN, x, sec(s), sec(s));
}

void turnEnds(VSCall* c, int x, uint32_t e) {
    c->turn_end[x] = e;
    c->have_turn_end[x] = 1;
}

void backchannel(VSCall* c, int x, uint32_t s, uint32_t e) {
    if (x == VS_CALLER) {
        c->bc_n++;
        c->listen = 0.0f;
    }
    emit(c, VS_EV_BACKCHANNEL, x, sec(s), sec(e - s));
}

void resolvePending(VSCall* c, int p, bool isBackchannel) {
    c->pend[p] = 0;
    if (isBackchannel) {
        backchannel(c, p, c->pend_s[p], c->pend_e[p]);
    } else {
        turnBegins(c, p, c->pend_s[p], c->pend_prev_have[p] != 0, c->pend_prev[p]);
        turnEnds(c, p, c->pend_e[p]);
    }
}

void spurtStarts(VSCall* c, int x, uint32_t t) {
    VSTalk& a = c->side[x];
    const int y = 1 - x;
    a.on = 1;
    a.start = t;
    a.active_hops = 0;
    a.overlapped = 0;
    a.promoted = 0;
    a.prev_have = a.have_end;
    a.prev_end = a.end;
    if (c->pend[y] && c->floor == x) resolvePending(c, y, true);   /* x carried on: y's was a backchannel */
    if (c->pend[x]) resolvePending(c, x, false);                    /* x spoke again first: it took a turn */

    const VSTalk& ca = c->side[VS_CALLER];
    if (x == VS_USER && !c->barge && ca.on && t - ca.last <= kBargeQuiet &&
        (c->floor == VS_CALLER || ca.promoted)) {
        c->barge = 1;                                                /* the user talks over the caller */
        c->barge_t = t;
    }
}

void spurtEnds(VSCall* c, int x) {
    VSTalk& a = c->side[x];
    const int y = 1 - x;
    a.on = 0;
    if (a.active_hops < kMinActive) return;                         /* a click or a noise burst */
    a.end = a.last + 1;
    a.have_end = 1;
    if (x == VS_USER && c->gap_pending) {
        c->gap_pending = 0;
        recordGap(c, c->gap_s, a.end, c->gap_prev_have != 0, c->gap_prev);
    }
    if (a.promoted) { turnEnds(c, x, a.end); return; }

    if (c->floor == y) {                                             /* short, in the other's turn */
        const VSTalk& b = c->side[y];
        if (a.overlapped || b.on) { backchannel(c, x, a.start, a.end); return; }
        if (b.have_end && b.end + kBcContext >= a.start) {          /* wait: does y carry on? */
            c->pend[x] = 1;
            c->pend_s[x] = a.start;
            c->pend_e[x] = a.end;
            c->pend_prev_have[x] = a.prev_have;
            c->pend_prev[x] = a.prev_end;
            return;
        }
    }
    turnBegins(c, x, a.start, a.prev_have != 0, a.prev_end);
    turnEnds(c, x, a.end);
}

void updateSide(VSCall* c, int x, uint32_t t) {
    VSTalk& a = c->side[x];
    if (a.active) {
        if (!a.on) spurtStarts(c, x, t);
        a.last = t;
        a.active_hops++;
        if (c->side[1 - x].active) a.overlapped = 1;
        if (!a.promoted && a.active_hops >= kMinActive && t + 1 - a.start >= kBcMax) {
            a.promoted = 1;
            turnBegins(c, x, a.start, a.prev_have != 0, a.prev_end);
        }
    } else if (a.on && t - a.last >= kHang) {
        spurtEnds(c, x);
    }
}

/* Outcome of a user interruption (Framework 4.5: p_ignore). */
void updateBarge(VSCall* c, uint32_t t) {
    if (!c->barge) return;
    const VSTalk& ca = c->side[VS_CALLER];
    const VSTalk& us = c->side[VS_USER];
    const uint32_t mark = c->barge_t + kIgnoreHops;
    int outcome = 0;                                    /* 1 yielded, 2 ignored, -1 unclear */
    if (!ca.on) {                                       /* the caller has stopped */
        if (ca.end < c->barge_t + kMinYield) outcome = -1;
        else if (ca.end < mark) outcome = (us.on || us.end >= ca.end) ? 1 : -1;
        else outcome = (us.on || us.end >= mark) ? 2 : -1;
    } else if (!us.on) {                                /* the user stopped first */
        outcome = us.end >= mark ? 2 : -1;
    } else if (t >= mark + kHang) {                     /* both still talking well past 2 s */
        outcome = 2;
    }
    if (!outcome) return;
    c->barge = 0;
    if (outcome == 1) {
        c->yielded++;
        emit(c, VS_EV_BARGE_YIELDED, VS_CALLER, sec(c->barge_t), sec(ca.end - c->barge_t));
    } else if (outcome == 2) {
        c->ignored++;
        emit(c, VS_EV_BARGE_IGNORED, VS_CALLER, sec(c->barge_t), 0.0f);
    }
}

void updateStats(VSCall* c) {
    VSCallStats& s = c->stats;
    s.duplex = c->duplex;
    s.turns[0] = c->turns[0];
    s.turns[1] = c->turns[1];
    s.gaps = c->gap_n;
    s.gap_mean_ms = 1000.0f * c->gap_mean;
    const float var = c->gap_n >= 2 ? c->gap_m2 / (float)(c->gap_n - 1) : 0.0f;
    s.gap_sd_ms = 1000.0f * sqrtf(var > 0.0f ? var : 0.0f);
    s.backchannels = c->bc_n;
    s.listen_s = c->listen;
    s.yielded = c->yielded;
    s.ignored = c->ignored;
    s.interruptions = c->yielded + c->ignored;
}

}  // namespace

extern "C" {

void vs_call_init(VSCall* c, VSAlertFn on_change, void* user) {
    memset(c, 0, sizeof(*c));
    vs_init(&c->det, on_change, user);
    for (VSTalk& a : c->side) a.floor_db = kFloorStartDb;
    c->floor = -1;
}

void vs_call_set_events(VSCall* c, VSCallEventFn fn, void* user) {
    c->ev = fn;
    c->ev_user = user;
}

void vs_call_process_hop(VSCall* c, const int16_t* caller, const int16_t* user) {
    static const int16_t kSilence[VS_HOP] = {0};
    if (user) c->duplex = 1;
    if (c->duplex) {
        const uint32_t t = c->hops;
        c->side[VS_CALLER].active = voiceActive(&c->side[VS_CALLER], caller) ? 1 : 0;
        c->side[VS_USER].active = voiceActive(&c->side[VS_USER], user ? user : kSilence) ? 1 : 0;

        for (int p = 0; p < 2; ++p)                     /* nobody carried on: it was a turn */
            if (c->pend[p] && t > c->pend_e[p] + kBcResume) resolvePending(c, p, false);
        updateSide(c, VS_CALLER, t);
        updateSide(c, VS_USER, t);
        updateBarge(c, t);

        const VSTalk& us = c->side[VS_USER];
        const VSTalk& ca = c->side[VS_CALLER];
        if (c->floor == VS_USER && us.active && t >= c->user_turn_start + kListenLead &&
            !(ca.on && ca.promoted))                    /* not while both are fighting for the floor */
            c->listen += kHopSec;

        updateStats(c);
        const VSCallStats& s = c->stats;
        vs_set_conversation(&c->det, VS_CHK_TURN_GAPS, s.gap_sd_ms, s.gaps >= kMinGaps);
        vs_set_conversation(&c->det, VS_CHK_NO_BACKCHANNEL, s.listen_s, 1);
        vs_set_conversation(&c->det, VS_CHK_IGNORES_BARGE_IN,
                            s.interruptions ? 100.0f * (float)s.ignored / (float)s.interruptions : 0.0f,
                            s.interruptions >= kMinBarges);
    }
    c->hops++;
    vs_process_hop(&c->det, caller);
}

VSDetector* vs_call_detector(VSCall* c) { return &c->det; }

const VSCallStats* vs_call_stats(VSCall* c) {
    updateStats(c);
    return &c->stats;
}

}  // extern "C"
