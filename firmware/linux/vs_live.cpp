// vs_live.cpp - VoiceShield port for Arm Linux (Cortex-A boards such as a Raspberry Pi) and PCs.
// Implements firmware/common/vs_port.h with stdin as the audio input: raw 8 kHz, 16-bit,
// little-endian, mono PCM. Time is measured in nanoseconds instead of CPU cycles.
//
//   Live microphone:  arecord -q -f S16_LE -r 8000 -c 1 -t raw | ./vs_live
//   Any recording:    ffmpeg -loglevel error -i call.wav -f s16le -ac 1 -ar 8000 - | ./vs_live
//
// Build on the board (or cross-compile with aarch64-linux-gnu-g++ / arm-linux-gnueabihf-g++):
//   g++ -O2 -std=c++17 -I../../rt -I../common vs_live.cpp ../common/vs_app.cpp
//       ../../rt/voiceshield_rt.cpp -o vs_live
#include <chrono>
#include <cstdio>

#include "voiceshield_rt.h"
#include "vs_app.h"
#include "vs_port.h"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {
int16_t g_pcm[VS_HOP];
bool g_led = false;
}  // namespace

void port_init(void) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);              // raw PCM, not text
#endif
}
void port_audio_start(void) {}

const int16_t* port_wait_hop(void) {                  // blocks until 10 ms of audio arrive
    return std::fread(g_pcm, sizeof(int16_t), VS_HOP, stdin) == VS_HOP ? g_pcm : nullptr;
}

int port_restart(void) { return 0; }                  // end of input: stop

uint32_t port_cycles(void) {                          // ns; differences are wrap-safe
    return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}
uint32_t port_cycles_per_hop(void) { return 10000000u; }   // 10 ms in ns
uint32_t port_overruns(void) { return 0; }            // a pipe buffers input, so none are lost
void port_led(int on) { g_led = on != 0; }            // no LED: the state lines are printed instead
void port_vibe(int) {}
void port_puts(const char* s) {                       // serial-style \r\n -> plain newlines
    for (; *s; ++s)
        if (*s != '\r') std::fputc(*s, stdout);
    std::fflush(stdout);
}

int main() { return vs_app_run("VoiceShield on Linux / PC, 8 kHz PCM on stdin (times in ns)"); }
