// vs_host.cpp - PC harness: simulates a live call by streaming a WAV file into
// the detector 10 ms at a time (VoiceShield.md F9, test tool TT01).
//
//   vs_host call.wav                state changes + final report
//   vs_host call.wav -v             also one line per evidence window
//   vs_host call.wav -s             one CSV line (for batch runs); -H prints its header
//   vs_host call.wav -w out.csv     per-window evidence, for calibrating the fusion (T24)
//   vs_host call.wav -c unknown     call context: unknown | intl | saved (prior, Framework 4.6)
//
// A stereo file is a two-sided call (left = caller, right = user, as from make_dialogs.py) and
// goes through the call layer (vs_call.h) with the conversation checks:
//   vs_host dialog.wav -e           also print each turn, reply gap, backchannel and interruption
//   vs_host dialog.wav -m           mix both sides into one stream (speakerphone, 13.5)
//   vs_host dialog.wav -1           caller side only (no conversation checks)
#include "voiceshield_rt.h"
#include "vs_call.h"
#include "wav_io.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct Run {
    bool quiet = false;
    float firstCaution = -1.0f;
    float firstAlert = -1.0f;
};

std::string reasons(const VSVerdict* v) {
    std::string s;
    for (int i = 0; i < 2; ++i) {
        if (v->reason[i] < 0) continue;
        if (!s.empty()) s += ", ";
        s += vs_check_name(v->reason[i]);
    }
    return s;
}

void onChange(const VSVerdict* v, void* user) {
    Run* run = static_cast<Run*>(user);
    if (v->state == VS_CAUTION && run->firstCaution < 0.0f) run->firstCaution = v->t_sec;
    if (v->state == VS_ALERT && run->firstAlert < 0.0f) run->firstAlert = v->t_sec;
    if (run->quiet) return;
    std::printf("[%6.2f s] %-13s S %.2f (window %+.2f)", static_cast<double>(v->t_sec),
                vs_state_name(v->state), static_cast<double>(v->cusum), static_cast<double>(v->window_llr));
    const std::string r = reasons(v);
    if (!r.empty()) std::printf("  (%s)", r.c_str());
    std::printf("\n");
}

void onEvent(VSCallEvent ev, int side, float t, float value, void*) {
    const char* who = side == VS_CALLER ? "caller" : "user";
    const double tt = static_cast<double>(t), vv = static_cast<double>(value);
    switch (ev) {
        case VS_EV_TURN:          std::printf("  %7.2f s  %-6s takes the floor\n", tt, who); break;
        case VS_EV_GAP:           std::printf("  %7.2f s  caller replies, gap %+.0f ms\n", tt, 1000.0 * vv); break;
        case VS_EV_BACKCHANNEL:   std::printf("  %7.2f s  %-6s backchannel (%.0f ms)\n", tt, who, 1000.0 * vv); break;
        case VS_EV_BARGE_YIELDED: std::printf("  %7.2f s  user interrupts, caller stops after %.0f ms\n", tt, 1000.0 * vv); break;
        case VS_EV_BARGE_IGNORED: std::printf("  %7.2f s  user interrupts, caller keeps talking\n", tt); break;
    }
}

const char* kShort[VS_NUM_CHECKS] = {"jitter_pct", "shimmer_pct", "kurtosis", "s_since_breath",
                                     "f2_jumps_pct", "pitch_dd_pct", "clean_pauses_pct",
                                     "turn_gap_sd_ms", "s_since_backchannel", "ignored_pct"};

double d(float x) { return static_cast<double>(x); }

}  // namespace

int main(int argc, char** argv) {
    bool verbose = false, summary = false, events = false, mix = false, callerOnly = false;
    const char* path = nullptr;
    const char* windowCsv = nullptr;
    const char* context = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "-v")) verbose = true;
        else if (!std::strcmp(argv[i], "-s")) summary = true;
        else if (!std::strcmp(argv[i], "-e")) events = true;
        else if (!std::strcmp(argv[i], "-m")) mix = true;
        else if (!std::strcmp(argv[i], "-1")) callerOnly = true;
        else if (!std::strcmp(argv[i], "-w") && i + 1 < argc) windowCsv = argv[++i];
        else if (!std::strcmp(argv[i], "-c") && i + 1 < argc) context = argv[++i];
        else if (!std::strcmp(argv[i], "-H")) {
            std::printf("file,final_state,first_caution_s,first_alert_s,final_cusum,max_cusum,windows");
            for (const char* k : kShort) std::printf(",%s", k);
            std::printf(",breaths,us_per_hop_mean,us_per_hop_max,duplex,caller_turns,user_turns,gaps,"
                        "gap_mean_ms,gap_sd_ms,backchannels,interruptions,ignored\n");
            return 0;
        } else path = argv[i];
    }
    if (!path) {
        std::fprintf(stderr, "usage: vs_host file.wav [-v] [-s] [-e] [-m | -1] [-w windows.csv] "
                             "[-c unknown|intl|saved] | -H\n");
        return 2;
    }

    std::vector<std::vector<int16_t>> ch;
    int fs = 0;
    std::string err;
    if (!readWavChannels(path, ch, fs, err)) {
        std::fprintf(stderr, "%s: %s\n", path, err.c_str());
        return 1;
    }
    if (fs != VS_FS) {
        std::fprintf(stderr, "%s: %d Hz; the detector needs %d Hz (ffmpeg -i in.wav -ar 8000 -ac 1 out.wav)\n",
                     path, fs, VS_FS);
        return 1;
    }
    if (ch.size() > 2) {
        std::fprintf(stderr, "%s: %zu channels; use mono (one side) or stereo (caller, user)\n", path, ch.size());
        return 1;
    }
    // caller stream, and the user stream if both sides are heard separately
    std::vector<int16_t> caller = ch[0], user;
    if (ch.size() == 2) {
        if (mix)
            for (size_t i = 0; i < caller.size(); ++i)
                caller[i] = static_cast<int16_t>((static_cast<int>(ch[0][i]) + ch[1][i]) / 2);
        else if (!callerOnly)
            user = ch[1];
    }
    const bool duplex = !user.empty();

    static VSCall call;
    Run run;
    run.quiet = summary;
    vs_call_init(&call, onChange, &run);
    if (events && !summary) vs_call_set_events(&call, onEvent, nullptr);
    VSDetector* det = vs_call_detector(&call);
    if (context) {
        const bool ok = !std::strcmp(context, "unknown") || !std::strcmp(context, "intl") ||
                        !std::strcmp(context, "saved");
        if (!ok) { std::fprintf(stderr, "-c must be unknown, intl or saved\n"); return 2; }
        vs_set_context(det, !std::strcmp(context, "unknown"), !std::strcmp(context, "intl"),
                       !std::strcmp(context, "saved"));
    }

    FILE* wf = windowCsv ? std::fopen(windowCsv, "w") : nullptr;
    if (windowCsv && !wf) { std::fprintf(stderr, "cannot write %s\n", windowCsv); return 1; }
    if (wf) {
        std::fprintf(wf, "file,window,t_s,llr,cusum,state");
        for (const char* k : kShort) std::fprintf(wf, ",%s,%s_ready,%s_susp,%s_contrib", k, k, k, k);
        std::fprintf(wf, "\n");
    }

    const size_t hops = caller.size() / VS_HOP;
    double totalUs = 0.0, maxUs = 0.0;
    float maxS = 0.0f;
    uint32_t seenWindows = 0;
    for (size_t h = 0; h < hops; ++h) {
        const auto t0 = std::chrono::steady_clock::now();
        vs_call_process_hop(&call, &caller[h * VS_HOP], duplex ? &user[h * VS_HOP] : nullptr);
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        totalUs += us;
        if (us > maxUs) maxUs = us;

        const VSVerdict* v = vs_verdict(det);
        if (v->windows == seenWindows) continue;
        seenWindows = v->windows;
        if (v->cusum > maxS) maxS = v->cusum;
        if (verbose) {
            std::printf("  window %2u  t=%5.1f s  l=%+5.2f  S=%5.2f  jit %.2f%%  shim %.2f%%  kurt %.1f  "
                        "breath %.1fs  f2j %.1f%%  pdd %.2f%%  clean %.0f%%",
                        v->windows, d(v->t_sec), d(v->window_llr), d(v->cusum), d(v->value[VS_CHK_JITTER]),
                        d(v->value[VS_CHK_SHIMMER]), d(v->value[VS_CHK_KURTOSIS]), d(v->value[VS_CHK_NO_BREATH]),
                        d(v->value[VS_CHK_FORMANT_JUMPS]), d(v->value[VS_CHK_PITCH_SMOOTH]),
                        d(v->value[VS_CHK_CLEAN_SILENCE]));
            if (duplex)
                std::printf("  gaps sd %.0f ms%s  no-bc %.1fs  ignored %.0f%%%s", d(v->value[VS_CHK_TURN_GAPS]),
                            v->ready[VS_CHK_TURN_GAPS] ? "" : " (not ready)", d(v->value[VS_CHK_NO_BACKCHANNEL]),
                            d(v->value[VS_CHK_IGNORES_BARGE_IN]), v->ready[VS_CHK_IGNORES_BARGE_IN] ? "" : " (not ready)");
            std::printf("\n");
        }
        if (wf) {
            std::fprintf(wf, "%s,%u,%.2f,%.4f,%.4f,%s", path, v->windows, d(v->t_sec), d(v->window_llr),
                         d(v->cusum), vs_state_name(v->state));
            for (int c = 0; c < VS_NUM_CHECKS; ++c)
                std::fprintf(wf, ",%.4f,%u,%.4f,%.4f", d(v->value[c]), v->ready[c], d(v->susp[c]),
                             d(v->window_contrib[c]));
            std::fprintf(wf, "\n");
        }
    }
    if (wf) std::fclose(wf);

    const VSVerdict* v = vs_verdict(det);
    const VSCallStats* cs = vs_call_stats(&call);
    float callValue[VS_NUM_CHECKS];
    vs_call_values(det, callValue);
    const double meanUs = hops ? totalUs / static_cast<double>(hops) : 0.0;

    if (summary) {
        std::printf("%s,%s,%.2f,%.2f,%.3f,%.3f,%u", path, vs_state_name(v->state), d(run.firstCaution),
                    d(run.firstAlert), d(v->cusum), d(maxS), v->windows);
        for (int c = 0; c < VS_NUM_CHECKS; ++c) std::printf(",%.3f", d(callValue[c]));
        std::printf(",%u,%.1f,%.1f", det->breaths, meanUs, maxUs);
        std::printf(",%d,%u,%u,%u,%.0f,%.0f,%u,%u,%u\n", duplex ? 1 : 0, cs->turns[VS_CALLER], cs->turns[VS_USER],
                    cs->gaps, d(cs->gap_mean_ms), d(cs->gap_sd_ms), cs->backchannels, cs->interruptions, cs->ignored);
        return 0;
    }

    std::printf("\n%s: %.1f s of audio, %.1f s voiced, %u evidence windows, %u breaths\n", path,
                static_cast<double>(caller.size()) / VS_FS, d(v->voiced_sec), v->windows, det->breaths);
    std::printf("Input: %s\n", duplex ? "both sides (left = caller, right = user)"
                                      : ch.size() == 2 ? (mix ? "both sides mixed into one stream (speakerphone)"
                                                              : "caller side only")
                                                       : "one stream");
    std::printf("Final state: %s (S %.2f, highest %.2f; alert at %.1f, caution at %.1f)\n",
                vs_state_name(v->state), d(v->cusum), d(maxS), d(det->fusion.h_alert), d(det->fusion.h_caution));
    std::printf("First CAUTION: %s   First ALERT: %s\n",
                run.firstCaution >= 0 ? (std::to_string(run.firstCaution).substr(0, 5) + " s").c_str() : "-",
                run.firstAlert >= 0 ? (std::to_string(run.firstAlert).substr(0, 5) + " s").c_str() : "-");
    std::printf("\n  %-27s %12s %14s\n", "check", "whole call", "behind S now");
    const int shown = duplex ? VS_NUM_CHECKS : VS_FIRST_CONV_CHECK;
    for (int c = 0; c < shown; ++c)
        std::printf("  %-27s %12.2f %14.2f\n", vs_check_name(c), d(callValue[c]), d(v->run_contrib[c]));
    if (duplex) {
        std::printf("\nConversation: %u caller turns, %u user turns\n", cs->turns[VS_CALLER], cs->turns[VS_USER]);
        std::printf("  reply gaps: %u, mean %.0f ms, spread %.0f ms%s\n", cs->gaps, d(cs->gap_mean_ms),
                    d(cs->gap_sd_ms), cs->gaps >= 6 ? "" : " (scored from 6 gaps)");
        std::printf("  caller backchannels: %u; user speech since the last one %.1f s\n", cs->backchannels,
                    d(cs->listen_s));
        std::printf("  user interruptions: %u (caller stopped %u, kept talking %u)\n", cs->interruptions,
                    cs->yielded, cs->ignored);
    }
    std::printf("\nProcessing: %.1f us per 10 ms hop on average, %.1f us worst (%.2f%% of real time)\n",
                meanUs, maxUs, meanUs / 100.0);
    std::printf("Detector state: %u bytes; with the call layer %u bytes\n",
                static_cast<unsigned>(sizeof(VSDetector)), static_cast<unsigned>(sizeof(VSCall)));
    return 0;
}
