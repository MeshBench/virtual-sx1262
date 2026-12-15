// What the part is physically doing, timed, so a host can price it.
//
// Kept apart from mode_, which is what GetStatus reports and what the receive
// and transmit logic run on. That one has four values because four is all the
// firmware can tell apart through the status byte; the silicon has more, and
// they draw very different currents. Cold sleep is under a microamp, standby
// with the crystal running is most of a milliamp, and receive with boosted
// gain costs more than receive without it. A firmware improved to sleep the
// radio between packets only shows its gain if those are told apart.
//
// Nothing here is a current. Currents are the board's business: the same part
// draws differently on its DC-DC regulator than on its LDO, and behind a
// front-end module than without one. This only says how long the part spent in
// each state, which is the half that comes from the firmware.
#pragma once

#include <cstdint>

#include "sniff.h"

enum PowerState : uint8_t {
  kPwrSleepCold,  // configuration lost, wakes through a full reset
  kPwrSleepWarm,  // configuration kept
  kPwrStbyRc,     // the RC oscillator only
  kPwrStbyXosc,   // the crystal running, ready to synthesise quickly
  kPwrFs,         // the synthesiser locked, neither sending nor receiving
  kPwrRxBoosted,  // receiving with register 0x08AC at 0x96
  kPwrRxSaving,   // receiving with anything else, the reset value 0x94 included
  kPwrTx,
  kPwrCad,
  kPwrStates
};

// Output powers are timed separately, from -17 dBm (the low-power PA's floor)
// to +22 dBm (the high-power PA's ceiling), because the PA's current climbs
// steeply with it and a firmware that drops its power for short hops should be
// seen to save.
constexpr int kTxMinDbm = -17;
constexpr int kTxDbmSteps = 40;

// Where the part rests after a transmission or reception completes, from the
// SetRxTxFallbackMode byte: 0x30 STDBY_XOSC, 0x40 FS, anything else STDBY_RC.
PowerState fallbackRest(uint8_t mode);

class Power {
 public:
  // The state the part rests in when it is not receiving, transmitting or
  // scanning: one of the two sleeps, the two standbys or FS. Set by whichever
  // command or event last put it there.
  PowerState rest = kPwrStbyRc;

  // Time spent in each state, and in transmit at each output power, in
  // microseconds of chip time. Microseconds although the clock moves in
  // milliseconds, so a finer host clock needs no change to anybody's ABI.
  uint64_t us[kPwrStates] = {};
  uint64_t txUsByDbm[kTxDbmSteps] = {};
  // Wakes from sleep, which cost a start-up each that no amount of state time
  // shows: a firmware that sleeps for a millisecond at a time can spend more
  // than one that never sleeps.
  uint32_t wakesCold = 0, wakesWarm = 0;
  // Listening windows a sniff loop opened, each a wake from warm sleep that
  // the part makes on its own. Kept apart from wakesWarm, which the firmware
  // caused, because the two are tuned in different places.
  uint32_t sniffWindows = 0;

  // Called whenever what the part is doing might have changed. Charges the
  // time since the last call to the state it was in then, so a state is paid
  // for up to the moment something moved it on.
  // A sniff loop is passed as loop, with now the receive state its listening
  // windows are in; it is charged by its schedule rather than as one state.
  void observe(PowerState now, int8_t txDbm, uint64_t nowMs, const Sniff* loop = nullptr);
  // The part leaving sleep, as chip select falling wakes it.
  void wake(uint64_t nowMs);

 private:
  PowerState cur_ = kPwrStbyRc;
  int8_t curDbm_ = 0;
  uint64_t sinceMs_ = 0;
  bool looping_ = false;
  Sniff loop_;

  void charge(uint64_t fromMs, uint64_t toMs);
};
