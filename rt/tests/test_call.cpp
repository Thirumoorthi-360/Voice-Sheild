// test_call.cpp - tests for the call layer (E06) on two-sided simulated calls (TT07):
// T36, T28, T21, T20 and T37, then a table of what the conversation checks add.
//
//   test_call <dialogs_dir>
//
// Needs the dlg_*.wav and dlg_*.truth.txt files from make_dialogs.py. They are simulated and
// circular (the timing is built from the model the checks look for), so these test the logic,
// not whether the conversation checks work on real calls.
#include "voiceshield_rt.h"
#include "vs_call.h"
#include "wav_io.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int g_failed = 0;

void check(bool ok, const char* test, const std::string& what) {
    std::printf("%s  %-4s %s\n", ok ? "PASS" : "FAIL", test, what.c_str());
    if (!ok) ++g_failed;
}

std::string fmt(const char* f, double a = 0.0, double b = 0.0, double c = 0.0, double e = 0.0) {
    char buf[256];
    std::snprintf(buf, sizeof buf, f, a, b, c, e);
    return buf;
}

struct Ev { int type; float t, v; };                       // type: VSCallEvent, or barge outcome

struct Truth {
    std::vector<Ev> gaps, backchannels, barges;            // barges: type 1 yielded, 2 ignored
};

Truth loadTruth(const std::string& path) {
    std::ifstream f(path);
    if (!f) { std::fprintf(stderr, "cannot read %s\n", path.c_str()); std::exit(2); }
    Truth tr;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream s(line);
        std::string kind, outcome;
        float t = 0.0f, v = 0.0f;
        s >> kind >> t;
        if (kind == "gap") { s >> v; tr.gaps.push_back({VS_EV_GAP, t, v}); }
        else if (kind == "backchannel") { s >> v; tr.backchannels.push_back({VS_EV_BACKCHANNEL, t, v}); }
        else if (kind == "barge") { s >> outcome >> v; tr.barges.push_back({outcome == "ignored" ? 2 : 1, t, v}); }
    }
    return tr;
}

struct Stereo { std::vector<int16_t> caller, user; };

Stereo loadStereo(const std::string& path) {
    std::vector<std::vector<int16_t>> ch;
    int fs = 0;
    std::string err;
    if (!readWavChannels(path.c_str(), ch, fs, err) || fs != VS_FS || ch.size() != 2) {
        std::fprintf(stderr, "cannot use %s: %s\n", path.c_str(), err.empty() ? "need 8 kHz stereo" : err.c_str());
        std::exit(2);
    }
    return {ch[0], ch[1]};
}

struct Window { float t, llr, S; float contrib[VS_NUM_CHECKS]; };

struct Result {
    std::vector<Ev> gaps, backchannels, barges;
    std::vector<Window> windows;
    VSVerdict last{};
    VSCallStats stats{};
    float maxS = 0.0f, firstAlert = -1.0f;
};

void onEvent(VSCallEvent ev, int side, float t, float value, void* user) {
    Result* r = static_cast<Result*>(user);
    if (ev == VS_EV_GAP) r->gaps.push_back({ev, t, value});
    else if (ev == VS_EV_BACKCHANNEL && side == VS_CALLER) r->backchannels.push_back({ev, t, value});
    else if (ev == VS_EV_BARGE_YIELDED) r->barges.push_back({1, t, value});
    else if (ev == VS_EV_BARGE_IGNORED) r->barges.push_back({2, t, value});
}

// mode: 0 both sides, 1 caller only (user = NULL), 2 both mixed into one stream (speakerphone)
Result run(const Stereo& a, int mode = 0) {
    static VSCall call;
    Result r;
    vs_call_init(&call, nullptr, nullptr);
    vs_call_set_events(&call, onEvent, &r);
    const VSDetector* det = vs_call_detector(&call);
    std::vector<int16_t> mixed;
    if (mode == 2) {
        mixed.resize(a.caller.size());
        for (size_t i = 0; i < mixed.size(); ++i)
            mixed[i] = static_cast<int16_t>((static_cast<int>(a.caller[i]) + a.user[i]) / 2);
    }
    const std::vector<int16_t>& in = mode == 2 ? mixed : a.caller;
    uint32_t seen = 0;
    for (size_t h = 0; h + VS_HOP <= in.size(); h += VS_HOP) {
        vs_call_process_hop(&call, &in[h], mode == 0 ? &a.user[h] : nullptr);
        const VSVerdict* v = vs_verdict(det);
        if (v->windows == seen) continue;
        seen = v->windows;
        Window w{v->t_sec, v->window_llr, v->cusum, {}};
        for (int c = 0; c < VS_NUM_CHECKS; ++c) w.contrib[c] = v->window_contrib[c];
        r.windows.push_back(w);
        if (v->cusum > r.maxS) r.maxS = v->cusum;
        if (v->state == VS_ALERT && r.firstAlert < 0.0f) r.firstAlert = v->t_sec;
    }
    r.last = *vs_verdict(det);
    r.stats = *vs_call_stats(&call);
    return r;
}

// The plain voice detector on one stream, for comparison (T37).
std::vector<float> plainLlrs(const std::vector<int16_t>& pcm) {
    static VSDetector det;
    vs_init(&det, nullptr, nullptr);
    std::vector<float> out;
    uint32_t seen = 0;
    for (size_t h = 0; h + VS_HOP <= pcm.size(); h += VS_HOP) {
        vs_process_hop(&det, &pcm[h]);
        if (vs_verdict(&det)->windows == seen) continue;
        seen = vs_verdict(&det)->windows;
        out.push_back(vs_verdict(&det)->window_llr);
    }
    return out;
}

// Matches scripted events to measured ones by time. Returns {matched, extra measured}; a match
// also needs the value within tolVal and the same type (outcome).
struct Match { int matched = 0, extra = 0; float worstT = 0.0f, worstV = 0.0f; };

Match matchEvents(const std::vector<Ev>& truth, const std::vector<Ev>& got, float tolT, float tolVal) {
    Match m;
    std::vector<bool> used(got.size(), false);
    for (const Ev& e : truth) {
        for (size_t i = 0; i < got.size(); ++i) {
            if (used[i] || got[i].type != e.type || std::fabs(got[i].t - e.t) > tolT) continue;
            if (std::fabs(got[i].v - e.v) > tolVal) continue;
            used[i] = true;
            ++m.matched;
            m.worstT = std::fmax(m.worstT, std::fabs(got[i].t - e.t));
            m.worstV = std::fmax(m.worstV, std::fabs(got[i].v - e.v));
            break;
        }
    }
    for (bool u : used) if (!u) ++m.extra;
    return m;
}

const char* kDialogs[] = {"dlg_genuine", "dlg_genuine_jitter", "dlg_bot_cascaded", "dlg_bot_cascaded_jitter",
                          "dlg_bot_fast", "dlg_adv_cascaded", "dlg_adv_fast"};

bool isGenuine(const std::string& n) { return n.rfind("dlg_genuine", 0) == 0; }

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: test_call <dialogs_dir>\n");
        return 2;
    }
    const std::string dir = argv[1];
    const VSFusion& def = *vs_default_fusion();
    const float minYield = 0.25f;                          // shorter stops are not counted (vs_call.cpp)

    struct Row { std::string name; Result duplex, callerOnly, mixed; };
    std::vector<Row> rows;
    for (const char* name : kDialogs) {
        const Stereo a = loadStereo(dir + "/" + name + ".wav");
        Truth tr = loadTruth(dir + "/" + name + ".truth.txt");
        Row row{name, run(a, 0), run(a, 1), run(a, 2)};
        const Result& r = row.duplex;

        // T36: the call layer measures what the script did
        const Match g = matchEvents(tr.gaps, r.gaps, 0.10f, 0.06f);
        check(g.matched == static_cast<int>(tr.gaps.size()) && g.extra == 0, "T36",
              std::string(name) + fmt(": reply gaps %.0f of %.0f found, %.0f extra (worst error %.0f ms)",
                                      g.matched, static_cast<double>(tr.gaps.size()), g.extra, 1000.0 * g.worstV));
        const Match b = matchEvents(tr.backchannels, r.backchannels, 0.10f, 0.08f);
        check(b.matched == static_cast<int>(tr.backchannels.size()) && b.extra == 0, "T36",
              std::string(name) + fmt(": backchannels %.0f of %.0f found, %.0f extra", b.matched,
                                      static_cast<double>(tr.backchannels.size()), b.extra));
        std::vector<Ev> counted;                            // the interruptions the layer should count
        for (const Ev& e : tr.barges)
            if (e.type == 2 || e.v >= minYield + 0.05f) counted.push_back(e);
        const Match i = matchEvents(counted, r.barges, 0.10f, 0.08f);
        check(i.matched == static_cast<int>(counted.size()) && i.extra == 0, "T36",
              std::string(name) + fmt(": interruptions %.0f of %.0f found with the right outcome, %.0f extra "
                                      "(%.0f scripted stops were too quick to count)",
                                      i.matched, static_cast<double>(counted.size()), i.extra,
                                      static_cast<double>(tr.barges.size() - counted.size())));
        rows.push_back(std::move(row));
    }

    // T28: the spread of reply gaps separates the scripted people from the scripted pipelines,
    // with and without network jitter; a constant extra delay does not change it
    const float h = 200.0f;                                // VS_CHK_TURN_GAPS threshold, ms
    for (const Row& row : rows) {
        const bool human = isGenuine(row.name);
        const float sd = row.duplex.stats.gap_sd_ms;
        check(row.duplex.stats.gaps >= 6 && (human ? sd > h : sd < h), "T28",
              row.name + fmt(": reply-gap spread %.0f ms over %.0f gaps, ", sd, row.duplex.stats.gaps) +
                  (human ? "above " : "below ") + fmt("%.0f ms", h));
    }
    {
        Stereo a = loadStereo(dir + "/dlg_genuine.wav");
        const size_t delay = 300 * VS_FS / 1000;           // +300 ms more round trip
        std::vector<int16_t> late(a.caller.size(), 0);
        for (size_t i = delay; i < late.size(); ++i) late[i] = a.caller[i - delay];
        const Result base = run(a);
        a.caller = late;
        const Result r = run(a);
        const float dSd = r.stats.gap_sd_ms - base.stats.gap_sd_ms;
        const float dMean = r.stats.gap_mean_ms - base.stats.gap_mean_ms;
        check(r.stats.gaps == base.stats.gaps && std::fabs(dSd) < 15.0f && std::fabs(dMean - 300.0f) < 15.0f,
              "T28", fmt("300 ms more delay: mean gap %+.0f ms, spread %+.0f ms (%.0f -> %.0f gaps)", dMean, dSd,
                         base.stats.gaps, r.stats.gaps));
    }

    // T21: each conversation check's increments sum to w x its final suspicion (counted once)
    for (const Row& row : rows) {
        if (row.name != "dlg_genuine" && row.name != "dlg_bot_cascaded") continue;
        for (int c = VS_FIRST_CONV_CHECK; c < VS_NUM_CHECKS; ++c) {
            double sum = 0.0;
            for (const Window& w : row.duplex.windows) sum += w.contrib[c];
            const double once = static_cast<double>(def.weight[c] * row.duplex.last.susp[c]);
            check(std::fabs(sum - once) < 1e-3, "T21",
                  row.name + ": " + vs_check_name(c) + fmt(" increments sum to %.4f = w*s %.4f", sum, once));
        }
    }

    // T20: genuine two-sided calls do not alert
    for (const Row& row : rows)
        if (isGenuine(row.name))
            check(row.duplex.last.state != VS_ALERT && row.duplex.maxS < def.h_alert, "T20",
                  row.name + fmt(": both sides, no alert, highest S %.2f below h %.1f", row.duplex.maxS, def.h_alert));

    // T37: without the user's side the conversation checks stay off
    for (const Row& row : rows) {
        if (row.name != "dlg_genuine" && row.name != "dlg_bot_cascaded") continue;
        const Stereo a = loadStereo(dir + "/" + row.name + ".wav");
        const std::vector<float> plain = plainLlrs(a.caller);
        bool same = plain.size() == row.callerOnly.windows.size();
        for (size_t k = 0; same && k < plain.size(); ++k) same = plain[k] == row.callerOnly.windows[k].llr;
        check(same, "T37", row.name + ": caller side only = the voice detector alone, window for window");
        double conv = 0.0;
        for (const Window& w : row.mixed.windows)
            for (int c = VS_FIRST_CONV_CHECK; c < VS_NUM_CHECKS; ++c) conv += std::fabs(w.contrib[c]);
        check(conv == 0.0 && !row.mixed.last.ready[VS_CHK_TURN_GAPS] && row.mixed.stats.gaps == 0, "T37",
              row.name + ": both sides mixed (speakerphone): conversation checks off, nothing added");
    }

    // Results (not pass/fail): what hearing both sides adds on these simulated calls
    std::printf("\n%-24s %-34s %-34s %s\n", "call", "voice only (caller side)", "both sides", "conversation added");
    for (const Row& row : rows) {
        auto verdict = [](const Result& r) {
            char b[64];
            if (r.firstAlert >= 0.0f) std::snprintf(b, sizeof b, "ALERT at %.1f s (S max %.1f)", r.firstAlert, r.maxS);
            else std::snprintf(b, sizeof b, "%s (S max %.1f)", vs_state_name(r.last.state), r.maxS);
            return std::string(b);
        };
        double conv = 0.0;
        for (const Window& w : row.duplex.windows)
            for (int c = VS_FIRST_CONV_CHECK; c < VS_NUM_CHECKS; ++c) conv += w.contrib[c];
        const VSCallStats& s = row.duplex.stats;
        std::printf("%-24s %-34s %-34s %+.2f  (gap spread %.0f ms, %u backchannels, ignored %u of %u)\n",
                    row.name.c_str(), verdict(row.callerOnly).c_str(), verdict(row.duplex).c_str(), conv,
                    static_cast<double>(s.gap_sd_ms), s.backchannels, s.ignored, s.interruptions);
    }

    std::printf("\n%s: %d failed\n", g_failed ? "FAILED" : "ALL PASSED", g_failed);
    return g_failed ? 1 : 0;
}
