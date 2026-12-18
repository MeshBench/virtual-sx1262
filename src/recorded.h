#pragma once

// The settings the part is told and this model records without acting on:
// the mode it falls back to, how its DIO2 and DIO3 are used, and the power
// amplifier's configuration. Reset values throughout, so a chip nobody has
// configured reads as the part does rather than as zero.

#include <stdint.h>

struct Recorded {
  uint8_t fallbackMode = 0x20;  // STDBY_RC, the part's reset value
  bool dio2AsRfSwitch = false;
  bool dio3AsTcxo = false;
  uint8_t paDutyCycle = 0;
  uint8_t paHpMax = 0;
  uint8_t paDeviceSel = 0;
  uint8_t paLut = 1;
};
