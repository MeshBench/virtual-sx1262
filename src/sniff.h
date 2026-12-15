// SetRxDutyCycle's loop, as the part runs it on its own timers (DS_SX1261-2
// 13.1.7): listen for rxPeriod, warm-sleep for sleepPeriod, round again. A
// preamble found while listening holds the receiver awake until its frame is
// done; RxDone ends the loop in STDBY_RC, and the firmware has to start it
// again. A preamble that begins and ends inside a sleep window is never heard.
//
// Pure arithmetic over the chip's clock, so it can be asked about any instant
// and an interval's listening time is exact however coarsely the host ticks.
#pragma once

#include <cmath>
#include <cstdint>

struct Sniff {
  uint32_t rxRaw = 0, sleepRaw = 0;  // as programmed, in 15.625 us steps
  bool on = false;
  bool held = false;    // a preamble was found: awake until the frame ends
  double anchorMs = 0;  // the start of a listening window
  double holdUntilMs = 0;

  double rxMs() const { return rxRaw / 64.0; }
  double sleepMs() const { return sleepRaw / 64.0; }
  double periodMs() const { return rxMs() + sleepMs(); }

  // The first instant at or after t that the receiver is listening.
  double listenFrom(double t) const {
    if (held || sleepRaw == 0) return t;
    const double p = periodMs();
    const double phase = std::fmod(t - anchorMs, p);
    return phase < rxMs() ? t : t + (p - phase);
  }
  // Listening time between a and b, by the schedule alone.
  double listenMs(double a, double b) const { return upTo(b) - upTo(a); }
  // Listening windows that opened in (a, b]: each one is a wake from sleep.
  uint32_t windowsIn(double a, double b) const {
    const double p = periodMs();
    return static_cast<uint32_t>(std::floor((b - anchorMs) / p) -
                                 std::floor((a - anchorMs) / p));
  }

 private:
  double upTo(double t) const {
    const double p = periodMs();
    const double n = std::floor((t - anchorMs) / p);
    const double r = (t - anchorMs) - n * p;
    return n * rxMs() + (r < rxMs() ? r : rxMs());
  }
};
