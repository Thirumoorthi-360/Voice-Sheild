// lpc.cpp - VoiceShield LPC learning engine (VoiceShield.md Parts A-E, E01).
//
//   lpc synth                    five vowels + report, glide, pitch/voicing/vocoder checks
//   lpc custom F1 F2 F3 [pitch]  one vowel from your own formants (Hz)
//   lpc analyze voice.wav [f0]   LPC vocoder: resynth.wav (tracked pitch) or robot.wav (flat f0)
//   lpc selftest                 tests T01-T07; exit code 0 when all pass
//
// Portable C++17, double precision: runs on a PC or any Arm Linux board (Cortex-A). It is a
// reference and learning tool; the device code is rt/voiceshield_rt.cpp.
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using Vec = std::vector<double>;
using Complex = std::complex<double>;

namespace {

// ---- settings (VoiceShield.md section 2)
constexpr int    FS = 16000;
constexpr double PITCH = 120.0;
constexpr double DURATION = 1.2;
constexpr int    LPC_ORDER = 18;
constexpr double PRE_EMPH = 0.97;
constexpr int    FRAME_MS = 30;
constexpr int    HOP_MS = 10;
constexpr double MAX_FORMANT_BW = 700.0;
constexpr double VOICED_MIN_DB = -40.0;
constexpr double VOICED_MAX_ZCR = 0.15;
constexpr double PITCH_MIN_STRENGTH = 0.3;
constexpr double PI = 3.14159265358979323846;
constexpr int    FRAME = FS * FRAME_MS / 1000;   // 480 samples
constexpr int    HOP = FS * HOP_MS / 1000;       // 160 samples

// ================================================================ Part A: audio in and out
// A1. 16-bit PCM WAV. Writing scales the peak to 0.9.
bool writeWav(const std::string& path, Vec x, int fs = FS) {
    double peak = 0.0;
    for (double v : x) peak = std::max(peak, std::fabs(v));
    if (peak > 0.0) for (double& v : x) v = v / peak * 0.9;
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    auto w32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto w16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    const uint32_t bytes = static_cast<uint32_t>(x.size() * 2);
    f.write("RIFF", 4); w32(36 + bytes); f.write("WAVE", 4);
    f.write("fmt ", 4); w32(16); w16(1); w16(1); w32(static_cast<uint32_t>(fs));
    w32(static_cast<uint32_t>(fs) * 2); w16(2); w16(16);
    f.write("data", 4); w32(bytes);
    for (double v : x) w16(static_cast<uint16_t>(static_cast<int16_t>(std::lround(v * 32767))));
    return static_cast<bool>(f);
}

bool readWav(const std::string& path, Vec& x, int& fs) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    char id[4];
    uint32_t size = 0;
    f.read(id, 4); f.read(reinterpret_cast<char*>(&size), 4); f.read(id, 4);
    if (!f || std::memcmp(id, "WAVE", 4)) return false;
    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    bool haveFmt = false;
    while (f.read(id, 4) && f.read(reinterpret_cast<char*>(&size), 4)) {
        if (!std::memcmp(id, "fmt ", 4)) {
            std::vector<char> b(size);
            f.read(b.data(), size);
            std::memcpy(&format, &b[0], 2); std::memcpy(&channels, &b[2], 2);
            std::memcpy(&rate, &b[4], 4); std::memcpy(&bits, &b[14], 2);
            if (format == 0xFFFE && size >= 26) std::memcpy(&format, &b[24], 2);
            haveFmt = true;
        } else if (!std::memcmp(id, "data", 4)) {
            if (!haveFmt || format != 1 || bits != 16 || !channels) return false;
            const size_t frames = size / (2u * channels);
            x.assign(frames, 0.0);
            for (size_t i = 0; i < frames; ++i)
                for (int c = 0; c < channels; ++c) {           // stereo -> mono
                    int16_t s = 0;
                    f.read(reinterpret_cast<char*>(&s), 2);
                    x[i] += s / 32768.0 / channels;
                }
            fs = static_cast<int>(rate);
            return true;
        } else {
            f.seekg(size + (size & 1u), std::ios::cur);
        }
    }
    return false;
}

// A2. Windowed-sinc resampling. The cutoff is 0.45 x the lower rate, expressed in cycles per
// input sample (divided by fsIn), which keeps it just below the new Nyquist frequency.
Vec resample(const Vec& x, int fsIn, int fsOut) {
    if (fsIn == fsOut) return x;
    const double ratio = static_cast<double>(fsOut) / fsIn;
    const double fc = 0.45 * std::min(fsIn, fsOut) / fsIn;
    const long half = 32;
    Vec y(static_cast<size_t>(x.size() * ratio), 0.0);
    for (size_t n = 0; n < y.size(); ++n) {
        const double t = n / ratio;                             // position on the input timeline
        const long c = static_cast<long>(std::floor(t));
        double acc = 0.0;
        for (long k = c - half + 1; k <= c + half; ++k) {
            if (k < 0 || k >= static_cast<long>(x.size())) continue;
            const double d = t - k;
            const double sinc = d == 0 ? 1.0 : std::sin(2 * PI * fc * d) / (2 * PI * fc * d);
            const double win = 0.5 + 0.5 * std::cos(PI * d / half);   // Hann window
            acc += x[static_cast<size_t>(k)] * 2 * fc * sinc * win;
        }
        y[n] = acc;
    }
    return y;
}

// A3. 40 ms raised-cosine fade in and out.
void fade(Vec& x, double ms = 40.0) {
    const size_t m = std::min(x.size() / 2, static_cast<size_t>(ms * FS / 1000));
    for (size_t i = 0; i < m; ++i) {
        const double g = 0.5 * (1 - std::cos(PI * i / m));
        x[i] *= g;
        x[x.size() - 1 - i] *= g;
    }
}

// ================================================================ Part B: synthesis
// B2. Rosenberg glottal pulse, t = position in the period (0..1).
double rosenbergPulse(double t) {
    const double open = 0.40, close = 0.16;
    if (t < open) return 0.5 * (1.0 - std::cos(PI * t / open));
    if (t < open + close) return std::cos(PI * (t - open) / (2.0 * close));
    return 0.0;
}

// B1 + B3. Pitch clock with 1% vibrato at 5 Hz; Rosenberg pulses + lip radiation, or impulses.
Vec makeBuzz(double pitchHz, double seconds, bool smooth, bool vibrato = true) {
    const size_t n = static_cast<size_t>(seconds * FS);
    Vec u(n, 0.0);
    double phase = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double f0 = pitchHz * (1.0 + (vibrato ? 0.01 * std::sin(2 * PI * 5.0 * i / FS) : 0.0));
        phase += f0 / FS;
        bool newPeriod = false;
        if (phase >= 1.0) { phase -= 1.0; newPeriod = true; }
        u[i] = smooth ? rosenbergPulse(phase) : (newPeriod ? 1.0 : 0.0);
    }
    if (smooth)
        for (size_t i = n - 1; i > 0; --i) u[i] -= 0.98 * u[i - 1];   // backwards: reads old values
    return u;
}

struct Formant { double F, B; };

// B4. One formant as a 2-pole resonator, unity gain at 0 Hz.
struct Resonator {
    double c1 = 0, c2 = 0, gain = 1, y1 = 0, y2 = 0;
    void set(double F, double B) {
        const double r = std::exp(-PI * B / FS);
        const double theta = 2 * PI * F / FS;
        c1 = 2 * r * std::cos(theta);
        c2 = -r * r;
        gain = 1 - c1 - c2;
    }
    double process(double x) {
        const double y = gain * x + c1 * y1 + c2 * y2;
        y2 = y1;
        y1 = y;
        return y;
    }
};

// B5. Vowel table (Peterson & Barney, adult male) and the resonator chain.
struct Vowel { const char* name; const char* word; double F1, F2, F3; };
const Vowel kVowels[] = {
    {"aa", "father", 730, 1090, 2440}, {"ee", "see", 270, 2290, 3010}, {"eh", "bed", 530, 1840, 2480},
    {"oh", "law", 570, 840, 2410},     {"oo", "boot", 300, 870, 2240},
};

std::vector<Formant> vowelFormants(double F1, double F2, double F3) {
    return {{F1, 60}, {F2, 90}, {F3, 150}, {3500, 250}, {4500, 300}};
}

Vec vocalTract(const Vec& source, const std::vector<Formant>& formants) {
    std::vector<Resonator> tract(formants.size());
    for (size_t i = 0; i < formants.size(); ++i) tract[i].set(formants[i].F, formants[i].B);
    Vec out(source.size());
    for (size_t n = 0; n < source.size(); ++n) {
        double s = source[n];
        for (auto& r : tract) s = r.process(s);                  // F1 -> F2 -> ... -> F5
        out[n] = s;
    }
    return out;
}

// B6. Formants -> LPC weights: multiply the 2nd-order sections, a_k = -coefficient of z^-k.
Vec formantsToLPC(const std::vector<Formant>& formants) {
    Vec poly = {1.0};
    for (const auto& f : formants) {
        const double r = std::exp(-PI * f.B / FS), theta = 2 * PI * f.F / FS;
        const Vec sec = {1.0, -2 * r * std::cos(theta), r * r};
        Vec next(poly.size() + 2, 0.0);
        for (size_t i = 0; i < poly.size(); ++i)
            for (size_t j = 0; j < 3; ++j) next[i + j] += poly[i] * sec[j];    // convolution
        poly = next;
    }
    Vec a(poly.size(), 0.0);
    for (size_t k = 1; k < poly.size(); ++k) a[k] = -poly[k];
    return a;
}

// B7. Vowel glide: hold each vowel for half a segment, glide during the second half;
// resonators retuned every 5 ms.
Vec glide(const std::vector<int>& order, double segSeconds) {
    const Vec src = makeBuzz(PITCH, segSeconds * order.size(), true);
    std::vector<Resonator> tract(5);
    Vec out(src.size());
    const size_t block = FS / 200;
    for (size_t n = 0; n < src.size(); ++n) {
        if (n % block == 0) {
            const double pos = n / (segSeconds * FS);             // position in segments
            const size_t i = std::min(static_cast<size_t>(pos), order.size() - 1);
            const size_t j = std::min(i + 1, order.size() - 1);
            const double t = std::clamp((pos - i - 0.5) * 2.0, 0.0, 1.0);
            const Vowel& A = kVowels[order[i]];
            const Vowel& B = kVowels[order[j]];
            const auto fa = vowelFormants(A.F1, A.F2, A.F3), fb = vowelFormants(B.F1, B.F2, B.F3);
            for (size_t f = 0; f < 5; ++f)
                tract[f].set(fa[f].F + t * (fb[f].F - fa[f].F), fa[f].B + t * (fb[f].B - fa[f].B));
        }
        double s = src[n];
        for (auto& r : tract) s = r.process(s);
        out[n] = s;
    }
    return out;
}

// ================================================================ Part C: LPC analysis
Vec preEmphasis(const Vec& x, double mu = PRE_EMPH) {                   // C1
    Vec y(x);
    for (size_t n = 1; n < x.size(); ++n) y[n] = x[n] - mu * x[n - 1];
    return y;
}

Vec hamming(const Vec& x) {                                             // C2
    Vec y(x.size());
    const double N = static_cast<double>(x.size());
    for (size_t n = 0; n < x.size(); ++n) y[n] = x[n] * (0.54 - 0.46 * std::cos(2 * PI * n / (N - 1)));
    return y;
}

Vec autocorrelation(const Vec& x, int p) {                              // C3
    Vec R(static_cast<size_t>(p) + 1, 0.0);
    for (int k = 0; k <= p; ++k)
        for (size_t n = 0; n + static_cast<size_t>(k) < x.size(); ++n) R[k] += x[n] * x[n + k];
    return R;
}

struct LPC {
    Vec a, k;           // a[1..p] predictor weights, k[1..p] reflection coefficients
    double E = 0;       // final prediction error Ep
    double R0 = 0;
};

LPC levinsonDurbin(const Vec& R, int p) {                               // C4
    LPC res;
    res.a.assign(static_cast<size_t>(p) + 1, 0.0);
    res.k.assign(static_cast<size_t>(p) + 1, 0.0);
    res.R0 = R[0];
    if (R[0] <= 1e-12) return res;                                      // silent frame
    double E = R[0] * (1.0 + 1e-9);                                     // keeps the maths stable
    Vec& a = res.a;
    for (int i = 1; i <= p; ++i) {
        double gamma = R[i];
        for (int j = 1; j < i; ++j) gamma -= a[j] * R[i - j];
        const double ki = gamma / E;
        const Vec prev = a;
        a[i] = ki;
        for (int j = 1; j < i; ++j) a[j] = prev[j] - ki * prev[i - j];
        E *= (1.0 - ki * ki);
        res.k[i] = ki;
    }
    res.E = E;
    return res;
}

LPC analyzeFrame(const Vec& frame, int p = LPC_ORDER) {                // C1-C4
    return levinsonDurbin(autocorrelation(hamming(preEmphasis(frame)), p), p);
}

// C5. Stability: every |k_i| < 1, and R(0) x prod(1 - k_i^2) = Ep. Returns the relative mismatch.
double reflectionCheck(const LPC& r, bool* stable) {
    double prod = 1.0;
    *stable = true;
    for (size_t i = 1; i < r.k.size(); ++i) {
        *stable = *stable && std::fabs(r.k[i]) < 1.0;
        prod *= 1.0 - r.k[i] * r.k[i];
    }
    const double want = r.R0 * (1.0 + 1e-9) * prod;
    return r.E > 0 ? std::fabs(want - r.E) / r.E : 0.0;
}

void printReflection(const LPC& r) {
    std::printf("  reflection k:");
    for (size_t i = 1; i < r.k.size(); ++i) std::printf(" %+.3f", r.k[i]);
    bool stable = false;
    const double mismatch = reflectionCheck(r, &stable);
    std::printf("\n  -> %s.  Check: R0 * prod(1 - k^2) matches Ep to %.1e\n",
                stable ? "stable (all |k| < 1)" : "UNSTABLE", mismatch);
}

// C7. All roots of z^p - a1 z^(p-1) - ... - ap by Durand-Kerner.
std::vector<Complex> polyRoots(const Vec& a) {
    const int p = static_cast<int>(a.size()) - 1;
    auto P = [&](Complex x) {
        Complex v = 1.0;
        for (int k = 1; k <= p; ++k) v = v * x - a[k];                  // Horner's rule
        return v;
    };
    std::vector<Complex> z(static_cast<size_t>(p));
    for (int i = 0; i < p; ++i) z[i] = std::pow(Complex(0.4, 0.9), i);
    for (int iter = 0; iter < 1000; ++iter) {
        double moved = 0.0;
        for (int i = 0; i < p; ++i) {
            Complex denom = 1.0;
            for (int j = 0; j < p; ++j) if (j != i) denom *= (z[i] - z[j]);
            if (std::abs(denom) < 1e-300) denom = 1e-12;
            const Complex step = P(z[i]) / denom;
            z[i] -= step;
            moved = std::max(moved, std::abs(step));
        }
        if (moved < 1e-12) break;
    }
    return z;
}

// C8. Roots -> formants (positive imaginary part, 90 Hz < F < fs/2 - 50, B < 700 Hz), sorted.
std::vector<Formant> lpcToFormants(const Vec& a) {
    std::vector<Formant> out;
    for (const auto& z : polyRoots(a)) {
        if (z.imag() <= 0) continue;
        const double F = std::arg(z) * FS / (2 * PI);
        const double B = -FS / PI * std::log(std::abs(z));
        if (F > 90 && F < FS / 2.0 - 50 && B < MAX_FORMANT_BW) out.push_back({F, B});
    }
    std::sort(out.begin(), out.end(), [](const Formant& x, const Formant& y) { return x.F < y.F; });
    return out;
}

// C9. LPC envelope in dB at one frequency, G = sqrt(Ep).
double envelopeDb(const Vec& a, double G, double freq) {
    const double w = 2 * PI * freq / FS;
    Complex A = 1.0;
    for (size_t k = 1; k < a.size(); ++k) A -= a[k] * std::polar(1.0, -w * static_cast<double>(k));
    return 20 * std::log10(G / std::abs(A) + 1e-12);
}

// ================================================================ Part D: source analysis
Vec residual(const Vec& s, const Vec& a) {                              // D1
    const int p = static_cast<int>(a.size()) - 1;
    Vec e(s.size(), 0.0);
    for (size_t n = static_cast<size_t>(p); n < s.size(); ++n) {      // start where history exists
        double pred = 0;
        for (int k = 1; k <= p; ++k) pred += a[k] * s[n - k];
        e[n] = s[n] - pred;
    }
    return e;
}

bool isVoiced(const Vec& frame, double* energyDb = nullptr, double* zcrOut = nullptr) {   // D2
    double E = 0.0;
    int crossings = 0;
    for (size_t n = 0; n < frame.size(); ++n) {
        E += frame[n] * frame[n];
        if (n && (frame[n] >= 0) != (frame[n - 1] >= 0)) ++crossings;
    }
    const double db = 10 * std::log10(E / frame.size() + 1e-20);
    const double zcr = static_cast<double>(crossings) / frame.size();
    if (energyDb) *energyDb = db;
    if (zcrOut) *zcrOut = zcr;
    return db > VOICED_MIN_DB && zcr < VOICED_MAX_ZCR;
}

double detectPitch(const Vec& e, double* strength) {                    // D3: 60-400 Hz
    const int minLag = FS / 400, maxLag = FS / 60;
    double r0 = 0.0;
    for (double v : e) r0 += v * v;
    double best = -1e300;
    int bestLag = minLag;
    for (int lag = minLag; lag <= maxLag; ++lag) {
        double r = 0.0;
        for (size_t n = 0; n + static_cast<size_t>(lag) < e.size(); ++n) r += e[n] * e[n + lag];
        if (r > best) { best = r; bestLag = lag; }
    }
    *strength = r0 > 0 ? best / r0 : 0.0;
    return static_cast<double>(FS) / bestLag;
}

Vec lpcCepstrum(const Vec& a, double G, int nCeps) {                    // D4
    const int p = static_cast<int>(a.size()) - 1;
    Vec c(static_cast<size_t>(nCeps) + 1, 0.0);
    c[0] = std::log(G);
    for (int n = 1; n <= nCeps; ++n) {
        double sum = (n <= p) ? a[n] : 0.0;
        for (int k = std::max(1, n - p); k < n; ++k) sum += (static_cast<double>(k) / n) * c[k] * a[n - k];
        c[n] = sum;
    }
    return c;
}

// ================================================================ Part E: LPC vocoder
struct VocoderStats { size_t frames = 0, unvoiced = 0; bool finite = true; std::vector<bool> voiced; };

Vec vocoder(const Vec& x, double flatPitch, VocoderStats* st) {
    VocoderStats s;
    const size_t frames = x.size() >= static_cast<size_t>(FRAME) ? (x.size() - FRAME) / HOP + 1 : 0;
    Vec y;
    y.reserve(frames * HOP);
    Vec hist(LPC_ORDER, 0.0);                    // all-pole memory carries over between frames
    double phase = 0.0;
    uint32_t noiseSeed = 12345u;
    for (size_t f = 0; f < frames; ++f) {
        const Vec frame(x.begin() + static_cast<long>(f * HOP), x.begin() + static_cast<long>(f * HOP + FRAME));
        const LPC r = analyzeFrame(frame);                                     // step 1
        double strength = 0.0;
        const double f0Detected = detectPitch(residual(preEmphasis(frame), r.a), &strength);   // step 2
        const bool voiced = isVoiced(frame) && strength > PITCH_MIN_STRENGTH;
        const double f0 = flatPitch > 0 ? flatPitch : f0Detected;
        const double power = r.E / (FRAME * 0.397);                            // step 3
        s.voiced.push_back(voiced);
        if (!voiced) ++s.unvoiced;
        for (int i = 0; i < HOP; ++i) {                                        // steps 4-5
            double u = 0.0;
            if (voiced) {
                phase += f0 / FS;
                if (phase >= 1.0) { phase -= 1.0; u = std::sqrt(power * FS / f0); }
            } else {
                noiseSeed = noiseSeed * 1103515245u + 12345u;
                u = std::sqrt(3.0 * power) * ((noiseSeed >> 8) / 8388608.0 - 1.0);
            }
            double out = u;
            for (int k = 1; k <= LPC_ORDER; ++k) out += r.a[k] * hist[k - 1];  // all-pole filter
            for (int k = LPC_ORDER - 1; k > 0; --k) hist[k] = hist[k - 1];
            hist[0] = out;
            if (!std::isfinite(out)) s.finite = false;
            y.push_back(out);
        }
    }
    for (size_t n = 1; n < y.size(); ++n) y[n] += PRE_EMPH * y[n - 1];        // step 6: de-emphasis
    s.frames = frames;
    if (st) *st = s;
    return y;
}

// ================================================================ reports and modes
Vec centreFrame(const Vec& x) {
    const size_t start = (x.size() - FRAME) / 2;
    return Vec(x.begin() + static_cast<long>(start), x.begin() + static_cast<long>(start + FRAME));
}

Vec synthVowel(double F1, double F2, double F3, double pitch = PITCH, double seconds = DURATION) {
    Vec x = vocalTract(makeBuzz(pitch, seconds, true), vowelFormants(F1, F2, F3));
    fade(x);
    return x;
}

void reportVowel(const std::string& name, const Vec& x, const std::vector<Formant>& built) {
    const Vec frame = centreFrame(x);
    const LPC r = analyzeFrame(frame);
    const auto found = lpcToFormants(r.a);
    std::printf("\n== %s: prediction gain %.1f dB\n", name.c_str(), 10 * std::log10(r.R0 / r.E));
    for (size_t i = 0; i < 3 && i < built.size(); ++i)
        std::printf("  F%zu built %6.0f Hz -> found %6.0f Hz (B %4.0f Hz)\n", i + 1, built[i].F,
                    i < found.size() ? found[i].F : 0.0, i < found.size() ? found[i].B : 0.0);
    printReflection(r);
    double strength = 0, edb = 0, zcr = 0;
    const double f0 = detectPitch(residual(preEmphasis(frame), r.a), &strength);
    const bool v = isVoiced(frame, &edb, &zcr);
    std::printf("  pitch %.1f Hz (strength %.2f); energy %.1f dB, ZCR %.3f -> %s\n", f0, strength, edb, zcr,
                v ? "voiced" : "unvoiced");
    const Vec c = lpcCepstrum(r.a, std::sqrt(r.E), 5);
    std::printf("  LPCC c1-c5: %.3f %.3f %.3f %.3f %.3f\n", c[1], c[2], c[3], c[4], c[5]);

    const double G = std::sqrt(r.E);
    std::ofstream csv("envelope_" + name + ".csv");
    csv << "freq_hz,db\n";
    for (int fq = 0; fq <= FS / 2; fq += 20) csv << fq << "," << envelopeDb(r.a, G, fq) << "\n";
    double top = -1e9;
    for (int fq = 0; fq <= FS / 2; fq += 250) top = std::max(top, envelopeDb(r.a, G, fq));
    std::printf("  envelope (envelope_%s.csv):\n", name.c_str());
    for (int fq = 0; fq <= 5000; fq += 250) {
        const int bars = std::max(0, static_cast<int>((envelopeDb(r.a, G, fq) - top + 50) / 1.5));
        std::printf("   %5d Hz |%s\n", fq, std::string(static_cast<size_t>(bars), '#').c_str());
    }
}

int modeSynth() {
    for (const auto& v : kVowels) {
        const Vec x = synthVowel(v.F1, v.F2, v.F3);
        writeWav(std::string("vowel_") + v.name + ".wav", x);
        reportVowel(std::string(v.name) + " (" + v.word + ")", x, vowelFormants(v.F1, v.F2, v.F3));
    }
    const Vec a = formantsToLPC(vowelFormants(kVowels[0].F1, kVowels[0].F2, kVowels[0].F3));
    std::printf("\n== B6: the 'aa' formant filter written as LPC weights a1..a10:\n ");
    for (size_t k = 1; k < a.size(); ++k) std::printf(" %+.4f", a[k]);
    std::printf("\n");

    writeWav("glide.wav", glide({0, 1, 3, 4, 2}, 0.6));
    std::printf("\nWrote vowel_*.wav, envelope_*.csv and glide.wav (aa -> ee -> oh -> oo -> eh).\n");
    return 0;
}

int modeCustom(double F1, double F2, double F3, double pitch) {
    const Vec x = synthVowel(F1, F2, F3, pitch);
    writeWav("custom.wav", x);
    reportVowel("custom", x, vowelFormants(F1, F2, F3));
    std::printf("\nWrote custom.wav and envelope_custom.csv.\n");
    return 0;
}

int modeAnalyze(const std::string& path, double flatPitch) {
    Vec x;
    int fs = 0;
    if (!readWav(path, x, fs)) { std::fprintf(stderr, "cannot read %s (need 16-bit PCM WAV)\n", path.c_str()); return 1; }
    if (fs != FS) { std::printf("Resampling %d Hz -> %d Hz\n", fs, FS); x = resample(x, fs, FS); }
    VocoderStats st;
    const Vec y = vocoder(x, flatPitch, &st);
    const std::string out = flatPitch > 0 ? "robot.wav" : "resynth.wav";
    writeWav(out, y);
    std::printf("%s: %zu frames, %zu unvoiced; output %s%s\n", path.c_str(), st.frames, st.unvoiced, out.c_str(),
                st.finite ? "" : " (WARNING: non-finite samples)");
    return 0;
}

// ================================================================ selftest (T01-T07)
int g_fail = 0;
void check(bool ok, const char* id, const std::string& what) {
    std::printf("%s  %s  %s\n", ok ? "PASS" : "FAIL", id, what.c_str());
    if (!ok) ++g_fail;
}
std::string fmt(const char* f, double a = 0, double b = 0, double c = 0) {
    char buf[200];
    std::snprintf(buf, sizeof buf, f, a, b, c);
    return buf;
}
double toneRms(double hz, int fsIn, int fsOut) {
    Vec x(static_cast<size_t>(fsIn), 0.0);                                  // 1 s tone
    for (size_t n = 0; n < x.size(); ++n) x[n] = std::sin(2 * PI * hz * n / fsIn);
    const Vec y = resample(x, fsIn, fsOut);
    double e = 0;
    const size_t a = y.size() / 4, b = 3 * y.size() / 4;                    // skip the edges
    for (size_t n = a; n < b; ++n) e += y[n] * y[n];
    return std::sqrt(e / (b - a));
}

int modeSelftest() {
    // T01 formant recovery, T04 stability, voicing per vowel (informational)
    double worst = 0;
    bool allStable = true;
    double worstMismatch = 0;
    std::string unvoicedVowels;
    for (const auto& v : kVowels) {
        const Vec frame = centreFrame(synthVowel(v.F1, v.F2, v.F3));
        const LPC r = analyzeFrame(frame);
        const auto found = lpcToFormants(r.a);
        const double built[3] = {v.F1, v.F2, v.F3};
        for (int i = 0; i < 3; ++i)
            worst = std::max(worst, i < static_cast<int>(found.size()) ? std::fabs(found[i].F - built[i]) : 1e9);
        bool stable = false;
        worstMismatch = std::max(worstMismatch, reflectionCheck(r, &stable));
        allStable = allStable && stable;
        if (!isVoiced(frame)) unvoicedVowels += std::string(" ") + v.name;
    }
    check(worst <= 60.0, "T01", fmt("F1-F3 of all five vowels within %.0f Hz of the built values (limit 60)", worst));

    // T02 pitch accuracy at 100, 120, 150, 220 Hz
    double pitchErr = 0;
    for (double f0 : {100.0, 120.0, 150.0, 220.0}) {
        const Vec frame = centreFrame(vocalTract(makeBuzz(f0, DURATION, true), vowelFormants(730, 1090, 2440)));
        double strength = 0;
        const double got = detectPitch(residual(preEmphasis(frame), analyzeFrame(frame).a), &strength);
        pitchErr = std::max(pitchErr, std::fabs(got - f0));
    }
    check(pitchErr <= 1.5, "T02", fmt("pitch within %.1f Hz at 100, 120, 150 and 220 Hz (limit 1.5)", pitchErr));

    // T03 voicing: a vowel is voiced, white noise is not
    Vec noise(FRAME);
    uint32_t seed = 1;
    for (double& v : noise) { seed = seed * 1103515245u + 12345u; v = 0.3 * ((seed >> 8) / 8388608.0 - 1.0); }
    double zv = 0, zn = 0;
    const bool vowelVoiced = isVoiced(centreFrame(synthVowel(730, 1090, 2440)), nullptr, &zv);
    const bool noiseVoiced = isVoiced(noise, nullptr, &zn);
    check(vowelVoiced && !noiseVoiced, "T03", fmt("'aa' voiced (ZCR %.3f), white noise unvoiced (ZCR %.3f)", zv, zn));
    if (!unvoicedVowels.empty())
        std::printf("note  T03  ZCR rule marks these vowels unvoiced:%s (high F2/F3 raise the ZCR above 0.15)\n",
                    unvoicedVowels.c_str());

    // T05 vocoder: 'aa', 0.4 s hiss, 'oh'; also feeds T04
    const Vec v1 = synthVowel(730, 1090, 2440, PITCH, 0.8), v2 = synthVowel(570, 840, 2410, PITCH, 0.8);
    Vec sig = v1;
    double peak = 0;
    for (double v : v1) peak = std::max(peak, std::fabs(v));
    for (int i = 0; i < FS * 4 / 10; ++i) { seed = seed * 1103515245u + 12345u; sig.push_back(0.3 * peak * ((seed >> 8) / 8388608.0 - 1.0)); }
    sig.insert(sig.end(), v2.begin(), v2.end());
    VocoderStats st;
    vocoder(sig, 0.0, &st);
    size_t hissFrames = 0, hissUnvoiced = 0, vowelFrames = 0, vowelVoicedN = 0;
    const size_t hissStart = v1.size(), hissEnd = v1.size() + FS * 4 / 10;
    for (size_t f = 0; f < st.frames; ++f) {
        const size_t a = f * HOP, b = a + FRAME;
        const bool inHiss = a >= hissStart && b <= hissEnd;
        const bool inVowel = (b <= hissStart && a >= FS / 10 && b + FS / 10 <= hissStart) ||
                             (a >= hissEnd + FS / 10 && b + FS / 10 <= sig.size());   // away from fades
        if (inHiss) { ++hissFrames; if (!st.voiced[f]) ++hissUnvoiced; }
        if (inVowel) { ++vowelFrames; if (st.voiced[f]) ++vowelVoicedN; }
        const Vec frame(sig.begin() + static_cast<long>(a), sig.begin() + static_cast<long>(b));
        bool stable = false;
        worstMismatch = std::max(worstMismatch, reflectionCheck(analyzeFrame(frame), &stable));
        allStable = allStable && stable;
    }
    check(st.finite && hissUnvoiced == hissFrames && vowelVoicedN == vowelFrames, "T05",
          fmt("vocoder output finite; %.0f/%.0f hiss frames unvoiced, ", static_cast<double>(hissUnvoiced),
              static_cast<double>(hissFrames)) +
              fmt("%.0f/%.0f vowel frames voiced", static_cast<double>(vowelVoicedN), static_cast<double>(vowelFrames)));
    check(allStable && worstMismatch < 1e-6, "T04",
          fmt("every frame stable (|k| < 1); R0 x prod(1-k^2) matches Ep to %.1e", worstMismatch));

    // T06 worked examples (C4, D4, B4)
    const LPC w = levinsonDurbin({1.0, 0.8, 0.5}, 2);
    const Vec c = lpcCepstrum({0.0, 10.0 / 9.0, -7.0 / 18.0}, 1.0, 3);
    Resonator res;
    res.set(730, 60);
    const bool t6 = std::fabs(w.a[1] - 1.1111) < 1e-3 && std::fabs(w.a[2] + 0.3889) < 1e-3 &&
                    std::fabs(w.E - 0.3056) < 1e-3 && std::fabs(c[1] - 1.1111) < 1e-3 &&
                    std::fabs(c[2] - 0.2284) < 1e-3 && std::fabs(c[3] - 0.0251) < 1e-3 &&
                    std::fabs(res.gain - 0.0808) < 1e-3 && std::fabs(res.c1 - 1.8959) < 1e-3 &&
                    std::fabs(res.c2 + 0.9767) < 1e-3;
    check(t6, "T06", fmt("Levinson a = %.4f, %.4f, Ep %.4f; ", w.a[1], w.a[2], w.E) +
                         fmt("LPCC %.4f %.4f %.4f; ", c[1], c[2], c[3]) +
                         fmt("resonator g %.4f c1 %.4f c2 %.4f", res.gain, res.c1, res.c2));

    // T07 resampler: 48 kHz -> 16 kHz keeps 3 kHz, removes 9 kHz (above the new 8 kHz Nyquist)
    const double pass = 20 * std::log10(toneRms(3000, 48000, 16000) / std::sqrt(0.5));
    const double stop = 20 * std::log10(toneRms(9000, 48000, 16000) / std::sqrt(0.5));
    check(std::fabs(pass) < 0.5 && stop < -30.0, "T07",
          fmt("resample 48 -> 16 kHz: 3 kHz tone %+.2f dB, 9 kHz tone %.1f dB (limits +-0.5, -30)", pass, stop));

    std::printf("\n%s: %d failed\n", g_fail ? "FAILED" : "ALL PASSED", g_fail);
    return g_fail ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "synth") return modeSynth();
    if (mode == "selftest") return modeSelftest();
    if (mode == "custom" && argc >= 5)
        return modeCustom(std::atof(argv[2]), std::atof(argv[3]), std::atof(argv[4]), argc > 5 ? std::atof(argv[5]) : PITCH);
    if (mode == "analyze" && argc >= 3) return modeAnalyze(argv[2], argc > 3 ? std::atof(argv[3]) : 0.0);
    std::fprintf(stderr,
                 "usage: lpc synth | lpc custom F1 F2 F3 [pitch] | lpc analyze voice.wav [flat_f0] | lpc selftest\n");
    return 2;
}
