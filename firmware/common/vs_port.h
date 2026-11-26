// vs_port.h - what a board must provide to run VoiceShield (the port layer).
//
// The detector (rt/voiceshield_rt.cpp) and the application loop (vs_app.cpp) are the same on
// every device. A port implements these functions for one board or operating system:
//   firmware/nucleo_f446re/src/main.cpp   bare-metal Cortex-M (ADC + DMA, DWT cycle counter)
//   firmware/linux/vs_live.cpp            Arm Linux / Cortex-A, or a PC (PCM on stdin)
// A new port is one file. Only the audio input, a counter, two outputs and text change.
#pragma once
#include <stdint.h>

void           port_init(void);            // clocks, pins, serial, counters
void           port_audio_start(void);     // start delivering 10 ms hops (80 samples, 8 kHz)
const int16_t* port_wait_hop(void);        // sleep until the next hop; nullptr = input ended
int            port_restart(void);         // after the input ended: 1 = start a new call, 0 = stop
uint32_t       port_cycles(void);          // free-running counter (CPU cycles, or ns on an OS)
uint32_t       port_cycles_per_hop(void);  // counter ticks in 10 ms, for the CPU-load figure
uint32_t       port_overruns(void);        // hops that arrived before the previous one was taken
void           port_led(int on);           // state indicator
void           port_vibe(int on);          // vibration motor / buzzer driver
void           port_puts(const char* s);   // log text (serial port, stdout, ...)
