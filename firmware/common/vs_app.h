// vs_app.h - the board-independent VoiceShield application loop.
#pragma once

// Runs calls until the port stops: each 10 ms hop goes through the detector, timed with the
// port's counter; the LED and vibration outputs follow the state; one log line per evidence
// window and a summary when the input ends. Returns 0 when port_restart() says stop.
int vs_app_run(const char* banner);
