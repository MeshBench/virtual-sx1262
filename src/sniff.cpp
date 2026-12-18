/* virtual-sx1262 - SetRxDutyCycle, as the part runs it.
 *
 * Modelled as hardware, not as a setting: the receiver really is asleep for
 * the sleep windows, so a frame whose preamble is over before the next window
 * opens is lost, and a firmware that tunes rxPeriod and sleepPeriod against its
 * preamble length is rewarded or punished by what it then hears. Which frames
 * reach the antenna is still the engine's to say; this only decides whether a
 * receiver that was asleep when one went by could have heard it, which is the
 * chip's own business in exactly the way a receiver left in standby is.
 */
#include "VirtualSX1262.h"
#include "registers.h"

void VirtualSX1262::applyRxDutyCycle(const uint8_t* p) {
  startRx(0);
  // The loop has its own timers; a symbol timeout from an earlier SetRx is not
  // one of them.
  rxDeadlineArmed_ = false;
  sniff_.rxRaw =
      (static_cast<uint32_t>(p[0]) << 16) | (static_cast<uint32_t>(p[1]) << 8) | p[2];
  sniff_.sleepRaw =
      (static_cast<uint32_t>(p[3]) << 16) | (static_cast<uint32_t>(p[4]) << 8) | p[5];
  sniff_.on = sniff_.rxRaw > 0;
  sniff_.anchorMs = static_cast<double>(nowMs_);
}

// The latest instant a preamble starting at startMs can still be found: the
// detector needs kPreambleSymbols of it, and the rest is spare. One millisecond
// of slack for a host stepping its clock in whole milliseconds.
static double lockByMs(double startMs, double preambleSyms, double symMs) {
  const double spare = preambleSyms - kPreambleSymbols;
  return startMs + (spare > 0 ? spare : 0) * symMs + 1;
}

// Whether a frame ending now, len bytes long, began while the loop could find
// it. For hosts that never say when a carrier starts, which is judged from the
// frame's own airtime instead.
bool VirtualSX1262::sniffHeard(size_t len) const {
  if (sniff_.held) return true;
  const uint64_t air = estAirtimeMs(static_cast<int>(len));
  double start = nowMs_ > air ? static_cast<double>(nowMs_ - air) : 0;
  if (start < sniff_.anchorMs) start = sniff_.anchorMs;
  return sniff_.listenFrom(start) <= lockByMs(start, preambleSyms_, symbolMs());
}

// A carrier the loop found holds it awake, past the end of its window, until
// the air is quiet and nothing is waiting to be handed over. Then the timer the
// part restarts on a preamble (2 x rxPeriod + sleepPeriod) runs out and the
// loop carries on from a sleep window, as it does on silicon when a preamble
// comes to nothing.
void VirtualSX1262::tickSniff() {
  if (!sniff_.on) return;
  if (mode_ != kModeRx) {
    sniff_.on = false;
    sniff_.held = false;
    return;
  }
  const double now = static_cast<double>(nowMs_);
  if (!sniff_.held && channelBusy_) {
    double start = static_cast<double>(busySinceMs_);
    if (start < sniff_.anchorMs) start = sniff_.anchorMs;
    const double at = sniff_.listenFrom(start);
    if (at <= now && at <= lockByMs(start, preambleSyms_, symbolMs())) {
      notePower();  // charge the loop up to here before it stops looping
      sniff_.held = true;
      sniff_.holdUntilMs = at + 2 * sniff_.rxMs() + sniff_.sleepMs();
    }
  }
  if (!sniff_.held) return;
  if (channelBusy_ || !inbox.empty()) {
    const double grace = now + static_cast<double>(kInboxGraceFloorMs);
    if (grace > sniff_.holdUntilMs) sniff_.holdUntilMs = grace;
    return;
  }
  if (now < sniff_.holdUntilMs) return;
  notePower();
  sniff_.held = false;
  sniff_.anchorMs = now - sniff_.rxMs();
}
