// vs_app.cpp - the board-independent VoiceShield application loop (E03).
// Uses only the detector API and the port layer (vs_port.h); no printf, no heap.
#include "vs_app.h"

#include <math.h>
#include <stdint.h>

#include "voiceshield_rt.h"
#include "vs_port.h"

namespace {

constexpr uint32_t kVibeCaution = 20;     // hops (200 ms)
constexpr uint32_t kVibeAlert = 100;      // hops (1 s)

VSDetector g_det;
volatile bool g_changed = false;
volatile uint32_t g_vibe = 0;

struct Line {                              // a small text buffer instead of printf
    char b[200];
    int n = 0;
    Line() { b[0] = 0; }
    void s(const char* x) { while (*x && n < 198) b[n++] = *x++; b[n] = 0; }
    void c(char ch) { if (n < 198) { b[n++] = ch; b[n] = 0; } }
    void u(uint32_t v) {
        char t[10];
        int k = 0;
        do { t[k++] = static_cast<char>('0' + v % 10u); v /= 10u; } while (v);
        while (k) c(t[--k]);
    }
    void fix(float x, int decimals, bool plus = false) {
        if (x < 0.0f) c('-');
        else if (plus) c('+');
        uint32_t scale = 1;
        for (int i = 0; i < decimals; ++i) scale *= 10u;
        const uint32_t v = static_cast<uint32_t>(fabsf(x) * static_cast<float>(scale) + 0.5f);
        u(v / scale);
        if (!decimals) return;
        c('.');
        for (uint32_t d = scale / 10u, f = v % scale; d; d /= 10u) c(static_cast<char>('0' + (f / d) % 10u));
    }
    void load(uint32_t ticks) {
        fix(100.0f * static_cast<float>(ticks) / static_cast<float>(port_cycles_per_hop()), 1);
        c('%');
    }
};

void onChange(const VSVerdict* v, void*) {    // runs inside vs_process_hop: keep it short
    g_changed = true;
    if (v->state == VS_CAUTION) g_vibe = kVibeCaution;
    else if (v->state == VS_ALERT) g_vibe = kVibeAlert;
}

void outputs(VSState s, uint32_t tick) {      // tick = hops (10 ms)
    bool on = false;
    switch (s) {
        case VS_LISTENING:    on = (tick % 100u) < 50u; break;   // 1 Hz blink
        case VS_LIKELY_HUMAN: on = (tick % 200u) < 5u;  break;   // short blip every 2 s
        case VS_CAUTION:      on = (tick % 50u) < 25u;  break;   // 2 Hz blink
        case VS_ALERT:        on = true;                break;   // steady
    }
    port_led(on);
    if (g_vibe) { port_vibe(1); g_vibe = g_vibe - 1; }
    else port_vibe(0);
}

}  // namespace

int vs_app_run(const char* banner) {
    port_init();
    {
        Line l;
        l.s("\r\n");
        l.s(banner);
        l.s(", detector state ");
        l.u(sizeof(VSDetector));
        l.s(" bytes\r\n");
        port_puts(l.b);
    }
    port_audio_start();

    for (;;) {
        vs_init(&g_det, onChange, nullptr);
        uint32_t tick = 0, seen = 0, winTicks = 0, winHops = 0, winMax = 0, allMax = 0;
        uint64_t allTicks = 0;
        const int16_t* pcm;
        while ((pcm = port_wait_hop()) != nullptr) {
            const uint32_t c0 = port_cycles();
            vs_process_hop(&g_det, pcm);
            const uint32_t used = port_cycles() - c0;

            winTicks += used;
            ++winHops;
            if (used > winMax) winMax = used;
            if (used > allMax) allMax = used;
            allTicks += used;
            const VSVerdict* v = vs_verdict(&g_det);
            outputs(v->state, ++tick);

            if (g_changed) {
                g_changed = false;
                Line l;
                l.s(">> ");
                l.s(vs_state_name(v->state));
                l.s(" at ");
                l.fix(v->t_sec, 2);
                l.s(" s");
                for (int r = 0; r < 2; ++r) {
                    if (v->reason[r] < 0) continue;
                    l.s(r ? ", " : "  (");
                    l.s(vs_check_name(v->reason[r]));
                }
                if (v->reason[0] >= 0) l.c(')');
                l.s("\r\n");
                port_puts(l.b);
            }
            if (v->windows != seen) {                 // one line per evidence window
                seen = v->windows;
                Line l;
                l.s("win ");
                l.u(v->windows);
                l.s("  t ");
                l.fix(v->t_sec, 2);
                l.s(" s  l ");
                l.fix(v->window_llr, 2, true);
                l.s("  S ");
                l.fix(v->cusum, 2);
                l.s("  ");
                l.s(vs_state_name(v->state));
                l.s("  per hop avg ");
                l.u(winTicks / winHops);
                l.s(" (");
                l.load(winTicks / winHops);
                l.s(") max ");
                l.u(winMax);
                l.s(" (");
                l.load(winMax);
                l.s(")  overruns ");
                l.u(port_overruns());
                l.s("\r\n");
                port_puts(l.b);
                winTicks = winHops = winMax = 0;
            }
        }

        Line l;                                        // input ended: one summary line
        const VSVerdict* v = vs_verdict(&g_det);
        l.s("== end: ");
        l.s(vs_state_name(v->state));
        l.s(" after ");
        l.fix(static_cast<float>(tick) * 0.01f, 1);
        l.s(" s, per hop avg ");
        const uint32_t avg = tick ? static_cast<uint32_t>(allTicks / tick) : 0u;
        l.u(avg);
        l.s(" (");
        l.load(avg);
        l.s(") max ");
        l.u(allMax);
        l.s(" (");
        l.load(allMax);
        l.s("), overruns ");
        l.u(port_overruns());
        l.s("\r\n\r\n");
        port_puts(l.b);
        if (!port_restart()) return 0;
    }
}
