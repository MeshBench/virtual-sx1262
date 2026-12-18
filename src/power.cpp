#include "power.h"

#include "VirtualSX1262.h"
#include "registers.h"

PowerState fallbackRest(uint8_t mode) {
  return mode == 0x30 ? kPwrStbyXosc : mode == 0x40 ? kPwrFs : kPwrStbyRc;
}

// The physical state, from the logical one: mode_ says whether the part is
// receiving, sending or scanning, and power_.rest which of its resting states
// it is in otherwise.
void VirtualSX1262::notePower() {
  PowerState s = power_.rest;
  if (mode_ == kModeRx) {
    s = rxGainReg() == kRxGainBoosted ? kPwrRxBoosted : kPwrRxSaving;
  } else if (mode_ == kModeTx) {
    s = kPwrTx;
  } else if (mode_ == 3) {
    s = kPwrCad;
  }
  const bool looping = mode_ == kModeRx && sniff_.on && !sniff_.held;
  power_.observe(s, txPowerDbm_, nowMs_, looping ? &sniff_ : nullptr);
}

void Power::observe(PowerState now, int8_t txDbm, uint64_t nowMs, const Sniff* loop) {
  if (nowMs > sinceMs_) {
    charge(sinceMs_, nowMs);
    sinceMs_ = nowMs;
  }
  cur_ = now;
  curDbm_ = txDbm;
  looping_ = loop != nullptr;
  if (loop) loop_ = *loop;
}

void Power::charge(uint64_t fromMs, uint64_t toMs) {
  const uint64_t spent = (toMs - fromMs) * 1000;
  if (looping_) {
    const double listen =
        loop_.listenMs(static_cast<double>(fromMs), static_cast<double>(toMs)) * 1000;
    const uint64_t listenUs = static_cast<uint64_t>(listen + 0.5);
    us[cur_] += listenUs;
    us[kPwrSleepWarm] += spent - listenUs;
    sniffWindows +=
        loop_.windowsIn(static_cast<double>(fromMs), static_cast<double>(toMs));
    return;
  }
  us[cur_] += spent;
  if (cur_ == kPwrTx) {
    int i = curDbm_ - kTxMinDbm;
    i = i < 0 ? 0 : (i >= kTxDbmSteps ? kTxDbmSteps - 1 : i);
    txUsByDbm[i] += spent;
  }
}

void Power::wake(uint64_t nowMs) {
  if (rest != kPwrSleepCold && rest != kPwrSleepWarm) return;
  if (rest == kPwrSleepCold) {
    wakesCold++;
  } else {
    wakesWarm++;
  }
  rest = kPwrStbyRc;
  observe(kPwrStbyRc, curDbm_, nowMs);
}
