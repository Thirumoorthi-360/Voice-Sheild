/* vs_call.h - VoiceShield call layer: both sides of a call (VoiceShield_Framework.md 4.5, 10).
 *
 * Feed 10 ms of the caller's audio and 10 ms of the user's audio per call:
 *
 *   static VSCall call;                              // the detector + about 200 bytes, static
 *   vs_call_init(&call, on_change, NULL);
 *   vs_call_process_hop(&call, caller80, user80);    // user80 = NULL if both sides are mixed
 *
 * The caller's audio goes through the voice detector (voiceshield_rt.h) as before. Voice
 * activity on both sides gives three conversation checks, which enter the detector's CUSUM as
 * slow checks, so each piece of evidence counts once:
 *   - replies too regular: the spread sigma_g of the caller's reply gaps after a user turn,
 *     once there are 6 or more. A constant network delay shifts every gap by the same amount
 *     and leaves sigma_g unchanged (Framework 4.5); network jitter adds to it.
 *   - no backchannels: seconds of user speech (after the first 1.5 s of each user turn) since
 *     the caller last made a short sound like "mm" or "haan" while the user kept the floor.
 *   - talks over the user: the share of the user's interruptions where the caller kept
 *     talking for 2 s or more, once there are 2 or more.
 * With user80 = NULL (speakerphone: both sides mixed in one stream) they stay off (13.5).
 *
 * Streaming, no heap, no audio kept. All thresholds and timings are placeholders until they
 * are calibrated on real two-sided calls.
 */
#ifndef VS_CALL_H
#define VS_CALL_H

#include <stdint.h>

#include "voiceshield_rt.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { VS_CALLER = 0, VS_USER = 1 };

typedef enum {
    VS_EV_TURN = 0,          /* side took the floor; value = when its turn started, s        */
    VS_EV_GAP,               /* caller replied after a user turn; value = the gap, s          */
    VS_EV_BACKCHANNEL,       /* side made a short sound in the other's turn; value = length, s */
    VS_EV_BARGE_YIELDED,     /* the user interrupted and the caller stopped; value = delay, s */
    VS_EV_BARGE_IGNORED      /* the user interrupted and the caller kept talking 2 s or more  */
} VSCallEvent;

/* Optional, for logs and tests. t_sec is the call time the event is about (value = details). */
typedef void (*VSCallEventFn)(VSCallEvent ev, int side, float t_sec, float value, void* user);

/* Voice activity and talk spurts of one side. Treat as private. */
typedef struct {
    float    floor_db, level_db;     /* adaptive noise floor; speech level (peak-following) */
    uint8_t  level_ok;
    uint8_t  active;                 /* this 10 ms is speech                              */
    uint8_t  on;                     /* inside a talk spurt, including the 200 ms hangover */
    uint8_t  overlapped;             /* the other side spoke during this spurt            */
    uint8_t  promoted;               /* long enough to be a turn, not a backchannel       */
    uint8_t  have_end, prev_have;
    uint32_t start, last, active_hops;   /* hops: first and latest speech in the spurt   */
    uint32_t end, prev_end;          /* end of the last finished spurt / of the one before */
} VSTalk;

typedef struct {
    uint8_t  duplex;                 /* user audio has been supplied                      */
    uint32_t turns[2];               /* times each side took the floor                    */
    uint32_t gaps;                   /* caller reply gaps measured                        */
    float    gap_mean_ms, gap_sd_ms;
    uint32_t backchannels;           /* caller backchannels during user turns             */
    float    listen_s;               /* user speech since the caller's last backchannel   */
    uint32_t interruptions;          /* user interruptions with a clear outcome           */
    uint32_t yielded, ignored;
} VSCallStats;

/* Call state. Treat every field as private. */
typedef struct VSCall {
    VSDetector det;                  /* the caller's voice detector                       */
    VSTalk     side[2];              /* VS_CALLER, VS_USER                                */
    uint32_t   hops;
    uint8_t    duplex;
    int8_t     floor;                /* who holds the turn: -1 nobody yet, or a side       */
    uint8_t    have_turn_end[2];
    uint32_t   turn_end[2];          /* end of each side's latest turn speech             */
    uint32_t   user_turn_start;

    /* a short spurt waiting to see whether the other side carries on (backchannel) */
    uint8_t    pend[2], pend_prev_have[2];
    uint32_t   pend_s[2], pend_e[2], pend_prev[2];

    /* the caller took the floor while the user was still talking: gap known when the user stops */
    uint8_t    gap_pending, gap_prev_have;
    uint32_t   gap_s, gap_prev;

    uint8_t    barge;                /* the user is talking over the caller               */
    uint32_t   barge_t;

    uint32_t   gap_n;                /* reply gaps: running mean and sum of squares (Welford), s */
    float      gap_mean, gap_m2;
    float      listen;               /* s */
    uint32_t   bc_n, yielded, ignored, turns[2];

    VSCallEventFn ev;
    void*      ev_user;
    VSCallStats stats;
} VSCall;

void               vs_call_init(VSCall* c, VSAlertFn on_change, void* user);
void               vs_call_set_events(VSCall* c, VSCallEventFn fn, void* user);
/* caller: VS_HOP samples of the caller. user: VS_HOP samples of the user's microphone, or NULL. */
void               vs_call_process_hop(VSCall* c, const int16_t* caller, const int16_t* user);
VSDetector*        vs_call_detector(VSCall* c);      /* for vs_set_context, vs_set_fusion, vs_verdict */
const VSCallStats* vs_call_stats(VSCall* c);

#ifdef __cplusplus
}
#endif

#endif /* VS_CALL_H */
