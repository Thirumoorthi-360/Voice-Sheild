// test_fusion.cpp - tests for the per-window fusion and CUSUM (E04): T20, T21, T22, T23.
//
//   test_fusion <calls_dir> [more_genuine.wav ...]
//
// Needs bot_clean.wav, human_like.wav and takeover.wav from make_test_calls.py in calls_dir.
// Extra genuine calls (e.g. longer human-like calls with other seeds) widen T20.
// These run on simulated calls, so they test the logic, not detection accuracy.
#include "voiceshield_rt.h"
#include "wav_io.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int g_failed = 0;

void check(bool ok, const char* test, const std::string& what) {
    std::printf("%s  %-4s %s\n", ok ? "PASS" : "FAIL", test, what.c_str());
    if (!ok) ++g_failed;
}

std::string fmt(const char* f, double a, double b = 0.0, double c = 0.0) {
    char buf[256];
    std::snprintf(buf, sizeof buf, f, a, b, c);
    return buf;
}

std::vector<int16_t> load(const std::string& path) {
    std::vector<int16_t> pcm;
    int fs = 0;
    std::string err;
    if (!readWav(path.c_str(), pcm, fs, err) || fs != VS_FS) {
        std::fprintf(stderr, "cannot use %s: %s\n", path.c_str(), err.empty() ? "not 8 kHz" : err.c_str());
        std::exit(2);
    }
    return pcm;
}

struct Window { float t, llr, S; VSState state; float contrib[VS_NUM_CHECKS]; };

struct Result {
    std::vector<Window> windows;
    VSVerdict last{};
    float maxS = 0.0f;
    float firstAlert = -1.0f;
};

// Streams pcm through a fresh detector. ctx: 0 none, 1 unknown number, 2 saved contact.
Result run(const std::vector<int16_t>& pcm, const VSFusion* fusion = nullptr, int ctx = 0) {
    static VSDetector det;
    vs_init(&det, nullptr, nullptr);
    if (fusion) vs_set_fusion(&det, fusion);
    if (ctx) vs_set_context(&det, ctx == 1, 0, ctx == 2);
    Result r;
    uint32_t seen = 0;
    for (size_t h = 0; h + VS_HOP <= pcm.size(); h += VS_HOP) {
        vs_process_hop(&det, &pcm[h]);
        const VSVerdict* v = vs_verdict(&det);
        if (v->windows == seen) continue;
        seen = v->windows;
        Window w{v->t_sec, v->window_llr, v->cusum, v->state, {}};
        for (int c = 0; c < VS_NUM_CHECKS; ++c) w.contrib[c] = v->window_contrib[c];
        r.windows.push_back(w);
        if (v->cusum > r.maxS) r.maxS = v->cusum;
        if (v->state == VS_ALERT && r.firstAlert < 0.0f) r.firstAlert = v->t_sec;
    }
    r.last = *vs_verdict(&det);
    return r;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: test_fusion <calls_dir> [more_genuine.wav ...]\n");
        return 2;
    }
    const std::string dir = argv[1];
    const auto bot = load(dir + "/bot_clean.wav");
    const auto human = load(dir + "/human_like.wav");
    const auto takeover = load(dir + "/takeover.wav");
    std::vector<std::pair<std::string, std::vector<int16_t>>> genuine = {{"human_like.wav", human}};
    for (int i = 2; i < argc; ++i) genuine.emplace_back(argv[i], load(argv[i]));
    const VSFusion& def = *vs_default_fusion();

    // Basic: the clean bot alerts, the human-like call does not
    const Result rb = run(bot), rh = run(human);
    check(rb.last.state == VS_ALERT, "base", fmt("clean bot reaches ALERT (first at %.1f s, highest S %.2f)",
                                                rb.firstAlert, rb.maxS));
    check(rh.last.state != VS_ALERT, "base", fmt("human-like call does not alert (highest S %.2f)", rh.maxS));

    // T21: slow checks add only changes, so their increments sum to w * final suspicion (counted once)
    for (const Result* r : {&rb, &rh}) {
        for (int c : {VS_CHK_NO_BREATH, VS_CHK_CLEAN_SILENCE}) {
            double sum = 0.0;
            for (const Window& w : r->windows) sum += w.contrib[c];
            const double once = static_cast<double>(def.weight[c] * r->last.susp[c]);
            check(std::fabs(sum - once) < 1e-3, "T21",
                  std::string(r == &rb ? "bot: " : "human: ") + vs_check_name(c) +
                      fmt(" increments sum to %.4f = w*s %.4f", sum, once));
        }
    }

    // T20: genuine calls stay below the alert threshold; without the offset c they would not
    VSFusion noOffset = def;
    noOffset.offset_c = 0.0f;
    bool anyBugAlert = false;
    for (const auto& g : genuine) {
        const Result r = run(g.second);
        check(r.last.state != VS_ALERT && r.maxS < def.h_alert, "T20",
              g.first + fmt(": no alert, highest S %.2f below h %.1f", r.maxS, def.h_alert));
        if (run(g.second, &noOffset).last.state == VS_ALERT) anyBugAlert = true;
    }
    check(anyBugAlert, "T20", "with c = 0 a genuine call alerts (the bug the offset prevents)");

    // T22: genuine first half, then the clean bot; alert only after the switch, within 20 s
    size_t sw = 0;
    while (sw < takeover.size() && sw < human.size() && takeover[sw] == human[sw]) ++sw;
    const float tSwitch = static_cast<float>(sw) / VS_FS;
    const Result rt = run(takeover);
    float beforeMax = 0.0f;
    for (const Window& w : rt.windows)
        if (w.t < tSwitch && w.S > beforeMax) beforeMax = w.S;
    check(beforeMax < def.h_alert, "T22", fmt("before the switch at %.1f s: highest S %.2f, no alert",
                                             tSwitch, beforeMax));
    check(rt.firstAlert > tSwitch && rt.firstAlert - tSwitch <= 20.0f, "T22",
          fmt("ALERT %.1f s after the switch (target 20 s)", rt.firstAlert - tSwitch));

    // T23: the prior is the starting value only
    {
        static VSDetector det;
        vs_init(&det, nullptr, nullptr);
        vs_set_context(&det, 1, 0, 0);
        check(std::fabs(vs_verdict(&det)->cusum - def.w_unknown) < 1e-6f, "T23",
              fmt("unknown number: S0 = %.2f", vs_verdict(&det)->cusum));
        vs_init(&det, nullptr, nullptr);
        vs_set_context(&det, 0, 0, 1);
        check(vs_verdict(&det)->cusum == 0.0f, "T23", "saved contact: S0 = 0 (cannot go below zero)");
        vs_init(&det, nullptr, nullptr);
        size_t h = 0;
        while (vs_verdict(&det)->windows == 0 && h + VS_HOP <= bot.size()) { vs_process_hop(&det, &bot[h]); h += VS_HOP; }
        const float before = vs_verdict(&det)->cusum;
        const int rc = vs_set_context(&det, 1, 1, 0);
        check(rc == -1 && vs_verdict(&det)->cusum == before, "T23",
              "after the first window: context refused, S unchanged");
    }
    {
        const Result plain = run(human), withPrior = run(human, nullptr, 1);
        float maxDiff = 0.0f;
        for (size_t i = 0; i < plain.windows.size() && i < withPrior.windows.size(); ++i)
            maxDiff = std::fmax(maxDiff, withPrior.windows[i].S - plain.windows[i].S);
        check(maxDiff <= def.w_unknown + 1e-4f, "T23",
              fmt("prior never re-added: S with prior exceeds S without by at most %.2f (prior %.2f)",
                  maxDiff, def.w_unknown));
    }

    std::printf("\n%s: %d failed\n", g_failed ? "FAILED" : "ALL PASSED", g_failed);
    return g_failed ? 1 : 0;
}
