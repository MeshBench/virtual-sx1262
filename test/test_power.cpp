/* What the part physically did, timed: the half of a power figure that comes
 * from the firmware. Each case is a way a firmware could get cheaper or dearer
 * that a ledger keyed on commands rather than on states would not show. */
#include "harness.h"

static const uint8_t kFrame[] = {0x11, 0x00, 0x33, 0x0a, 0xc2, 0x1f, 0x44, 0x55,
                                 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd};

static inline vsx_power power_of(vsx_chip* c) {
  vsx_power p;
  vsx_get_power(c, &p);
  return p;
}

static inline void run_to(vsx_chip* c, uint64_t* now, uint64_t until) {
  while (*now < until) vsx_tick(c, ++*now);
}

/* SetRxDutyCycle: 10 ms listening (640 x 15.625 us), 200 ms asleep. At the
 * harness's SF8 / 62.5 kHz a 16-symbol preamble leaves about 50 ms in which a
 * window opening still finds it. */
static inline void sniff(vsx_chip* c) {
  const uint8_t duty[] = {0x94, 0x00, 0x02, 0x80, 0x00, 0x32, 0x00};
  vsx_spi_transaction(c, duty, nullptr, sizeof(duty));
}

/* One frame on the air from `from`, handed over as it ends. */
static uint16_t frame_from(vsx_chip* c, uint64_t* now, uint64_t from) {
  run_to(c, now, from);
  vsx_set_channel_busy(c, 1);
  run_to(c, now, from + vsx_est_airtime_ms(c, static_cast<int>(sizeof(kFrame))));
  vsx_deliver_frame(c, kFrame, sizeof(kFrame));
  vsx_set_channel_busy(c, 0);
  vsx_tick(c, ++*now);
  return irq_flags(c);
}

int main() {
  std::printf("virtual-sx1262");

  /* ---------------------------------------------------------------- */
  CASE("sleep is told apart from standby, and waking from it is counted");
  {
    vsx_chip* c = vsx_create();
    uint64_t now = 0;
    vsx_tick(c, ++now);
    const uint8_t cold[] = {0x84, 0x00};
    vsx_spi_transaction(c, cold, nullptr, sizeof(cold));
    run_to(c, &now, 101);
    set_standby(c);
    run_to(c, &now, 201);
    const vsx_power p = power_of(c);
    check(p.sleep_cold_us == 100000, "a hundred milliseconds asleep, cold");
    check(p.stby_rc_us == 101000, "and the rest in standby, not folded into sleep");
    check(p.wakes_cold == 1, "the command that ended it woke the part once");
    vsx_destroy(c);
  }

  /* ---------------------------------------------------------------- */
  CASE("warm sleep keeps its own count");
  {
    vsx_chip* c = vsx_create();
    uint64_t now = 0;
    const uint8_t warm[] = {0x84, 0x04};
    vsx_spi_transaction(c, warm, nullptr, sizeof(warm));
    run_to(c, &now, 50);
    set_standby(c);
    const vsx_power p = power_of(c);
    check(p.sleep_warm_us == 50000 && p.sleep_cold_us == 0,
          "warm start is its own state");
    check(p.wakes_warm == 1 && p.wakes_cold == 0, "and its own wake");
    vsx_destroy(c);
  }

  /* ---------------------------------------------------------------- */
  CASE("transmit time is charged at the power it was sent at");
  {
    vsx_chip* c = vsx_create();
    uint64_t now = 0;
    const uint8_t txp[] = {0x8E, 22, 0x04};
    vsx_spi_transaction(c, txp, nullptr, sizeof(txp));
    const uint8_t buf[] = {0x0E, 0x00, 0x01, 0x02};
    vsx_spi_transaction(c, buf, nullptr, sizeof(buf));
    const uint8_t go[] = {0x83, 0x00, 0x00, 0x00};
    vsx_spi_transaction(c, go, nullptr, sizeof(go));
    run_to(c, &now, 40);
    vsx_transmit_finished(c);
    run_to(c, &now, 60);
    const vsx_power p = power_of(c);
    check(p.tx_us == 40000, "forty milliseconds keyed");
    check(p.tx_us_by_dbm[22 + 17] == 40000, "all of it at +22 dBm");
    check(p.stby_rc_us == 20000, "and back to standby after");
    vsx_destroy(c);
  }

  /* ---------------------------------------------------------------- */
  CASE("boosted receive gain is its own state");
  {
    vsx_chip* c = vsx_create();
    uint64_t now = 0;
    bring_up(c, &now);
    const uint8_t boost[] = {0x0D, 0x08, 0xAC, 0x96};
    vsx_spi_transaction(c, boost, nullptr, sizeof(boost));
    run_to(c, &now, 101);
    const vsx_power p = power_of(c);
    check(p.rx_boosted_us == 100000, "a hundred milliseconds boosted");
    check(p.rx_saving_us == 1000, "after the one at the reset gain");
    vsx_destroy(c);
  }

  /* ---------------------------------------------------------------- */
  CASE("a sniff loop is charged as the windows it ran, not as receive");
  {
    vsx_chip* c = vsx_create();
    uint64_t now = 0;
    bring_up(c, &now);
    sniff(c);
    run_to(c, &now, 1 + 2100);
    const vsx_power p = power_of(c);
    check(p.rx_saving_us == 1000 + 100000, "ten ten-millisecond windows listening");
    check(p.sleep_warm_us == 2000000, "and the rest asleep");
    check(p.sniff_windows == 10, "each window after the first a wake of its own");
    check(mode_of(c) == 1, "the status byte still says receive");
    vsx_destroy(c);
  }

  /* ---------------------------------------------------------------- */
  CASE("a frame whose preamble falls in a sleep window is lost");
  {
    vsx_chip* c = vsx_create();
    uint64_t now = 0;
    bring_up(c, &now);
    sniff(c);
    vsx_counters k0;
    vsx_get_counters(c, &k0);
    const uint16_t f = frame_from(c, &now, 1 + 30);
    vsx_counters k;
    vsx_get_counters(c, &k);
    check((f & IRQ_RX_DONE) == 0, "no RxDone: the receiver was asleep");
    check(k.frames_dropped == k0.frames_dropped + 1, "and the frame is counted lost");
    check(mode_of(c) == 1, "the loop carries on");
    vsx_destroy(c);
  }

  /* ---------------------------------------------------------------- */
  CASE("a preamble a window opens on holds the receiver awake to RxDone");
  {
    vsx_chip* c = vsx_create();
    uint64_t now = 0;
    bring_up(c, &now);
    sniff(c);
    const uint32_t air = vsx_est_airtime_ms(c, static_cast<int>(sizeof(kFrame)));
    const vsx_power before = power_of(c);
    const uint16_t f = frame_from(c, &now, 1 + 190);
    const vsx_power p = power_of(c);
    check((f & IRQ_RX_DONE) != 0, "the window at 210 ms found it");
    check(mode_of(c) == 0, "and the loop ended in standby, for the firmware to restart");
    check(p.rx_saving_us - before.rx_saving_us >= static_cast<uint64_t>(air - 20) * 1000,
          "the receiver was paid for through the frame, not asleep for it");
    vsx_destroy(c);
  }

  return report("power");
}
