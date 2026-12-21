// The engine's side of the program: the bridge it is driven over, and the clock
// that moves only as far as the engine has granted.
#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdlib>

#include "host.h"

namespace linuxhost {

Host& host() {
  static Host h;
  return h;
}

namespace {

int envInt(const char* name, int def) {
  const char* v = getenv(name);
  return v && *v ? atoi(v) : def;
}

std::string envStr(const char* name, const char* def) {
  const char* v = getenv(name);
  return v && *v ? v : def;
}

bool readAll(int fd, void* p, size_t n) {
  auto* b = static_cast<uint8_t*>(p);
  while (n) {
    ssize_t r = read(fd, b, n);
    if (r <= 0) return false;
    b += r;
    n -= static_cast<size_t>(r);
  }
  return true;
}

void send(uint8_t kind, const void* p, size_t n) {
  std::vector<uint8_t> out{kind, static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)};
  const auto* b = static_cast<const uint8_t*>(p);
  out.insert(out.end(), b, b + n);
  size_t at = 0;
  while (at < out.size()) {
    ssize_t w = write(host().bridge, out.data() + at, out.size() - at);
    if (w <= 0) _exit(0);  // the engine has gone: so has the node
    at += static_cast<size_t>(w);
  }
}

void put32(uint8_t* b, uint32_t v) {
  b[0] = static_cast<uint8_t>(v >> 24);
  b[1] = static_cast<uint8_t>(v >> 16);
  b[2] = static_cast<uint8_t>(v >> 8);
  b[3] = static_cast<uint8_t>(v);
}

void put16(uint8_t* b, uint16_t v) {
  b[0] = static_cast<uint8_t>(v >> 8);
  b[1] = static_cast<uint8_t>(v);
}

uint32_t be32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 |
         static_cast<uint32_t>(p[2]) << 8 | p[3];
}

int connectBridge(const std::string& a) {
  auto colon = a.rfind(':');
  if (colon == std::string::npos) return -1;
  int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(static_cast<uint16_t>(atoi(a.c_str() + colon + 1)));
  if (inet_pton(AF_INET, a.substr(0, colon).c_str(), &sa.sin_addr) != 1) return -1;
  if (connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa) != 0) return -1;
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  return fd;
}

// An edge sent to the program when DIO1 changes, on the lines that asked for it.
void raiseDio1(bool asserted) {
  Host& h = host();
  TRACE("dio1 %d", asserted);
  for (auto& [fd, l] : h.lines) {
    if (static_cast<int>(l.pin) != h.pinDio1 || !(asserted ? l.rising : l.falling))
      continue;
    gpio_v2_line_event ev{};
    ev.timestamp_ns = h.nowUs * 1000;
    ev.id = asserted ? GPIO_V2_LINE_EVENT_RISING_EDGE : GPIO_V2_LINE_EVENT_FALLING_EDGE;
    ev.offset = l.pin;
    ev.seqno = ev.line_seqno = ++h.seqno;
    if (write(l.wfd, &ev, sizeof ev) < 0) die("cannot raise DIO1");
  }
}

void drainTx() {
  uint8_t buf[256];
  size_t n = vsx_take_tx(host().chip, buf, sizeof buf);
  if (n) {
    TRACE("tx %zu bytes", n);
    send(kFrame, buf, n);
  }
}

void flushConsole() {
  uint8_t buf[4096];
  for (;;) {
    ssize_t n = read(host().console, buf, sizeof buf);
    if (n <= 0) break;
    send(kConsoleOut, buf, static_cast<size_t>(n));
  }
}

// What the chip has seen, in the shape the native bridge sends it.
void sendStats() {
  Host& h = host();
  vsx_state st;
  vsx_counters c;
  vsx_get_state(h.chip, &st);
  vsx_get_counters(h.chip, &c);
  uint8_t sb[48] = {};
  put32(sb, c.irq_reads);
  put32(sb + 4, c.busy_reads);
  put32(sb + 8, c.busy_ms);
  put32(sb + 12, c.spurious_raises);
  sb[16] = st.rx_gain_reg;
  sb[17] = static_cast<uint8_t>(st.tx_power_dbm);
  sb[19] = st.mode;
  sb[20] = st.spreading_factor;
  sb[21] = st.coding_rate;
  put32(sb + 22, st.freq_hz);
  put32(sb + 26, st.bandwidth_hz);
  put16(sb + 30, st.preamble_syms);
  put16(sb + 32, st.irq_mask);
  put16(sb + 34, st.irq_flags);
  put16(sb + 37, st.dio1_mask);
  put32(sb + 43, c.irq_suppressed);
  sb[47] = kCaps;
  send(kRadioStats, sb, sizeof sb);
}

void onTick(const std::vector<uint8_t>& p) {
  Host& h = host();
  if (p.size() != 4) return;
  uint64_t at = be32(p.data());
  if (at > h.grantMs) h.grantMs = at;
  h.owesAck = true;
}

// One message from the engine.
void handle() {
  Host& h = host();
  uint8_t hdr[3];
  if (!readAll(h.bridge, hdr, 3)) _exit(0);
  size_t n = static_cast<size_t>(hdr[1] << 8 | hdr[2]);
  std::vector<uint8_t> p(n);
  if (n && !readAll(h.bridge, p.data(), n)) _exit(0);
  switch (hdr[0]) {
    case kFrame:
      vsx_deliver_frame(h.chip, p.data(), n);
      break;
    case kFrameFailed:
      if (n >= 1) vsx_deliver_frame_failed(h.chip, p.data() + 1, n - 1, p[0]);
      break;
    case kFrameStarted:
      if (n > 4)
        h.starts.emplace_back(be32(p.data()),
                              std::vector<uint8_t>(p.begin() + 4, p.end()));
      break;
    case kSignal:
      if (n >= 4) {
        auto rssi = static_cast<int16_t>(p[0] << 8 | p[1]);
        auto snr = static_cast<int16_t>(p[2] << 8 | p[3]);
        vsx_set_last_signal(h.chip, rssi / 4.0f, snr / 4.0f);
      }
      break;
    case kTxDone:
      vsx_transmit_finished(h.chip);
      break;
    case kChannelBusy:
      vsx_set_channel_busy(h.chip, n && p[0]);
      break;
    case kConsoleIn:
      if (write(h.console, p.data(), n) < 0) die("console input");
      break;
    case kOriginate:
      fprintf(stderr,
              "meshbench-preload: a Linux program is driven from its console, not asked "
              "to originate\n");
      break;
    case kTick:
      onTick(p);
      break;
    default:
      _exit(0);
  }
  sampleDio1();
}

// The chip's millisecond, as the program's clock crosses it.
void onMillisecond(uint64_t ms) {
  Host& h = host();
  vsx_tick(h.chip, ms);
  while (!h.starts.empty() && h.starts.front().first <= ms) {
    auto& f = h.starts.front().second;
    vsx_frame_started(h.chip, f.data(), f.size());
    h.starts.pop_front();
  }
  sampleDio1();
  drainTx();
}

// Moves the program's clock as far as `us`, but never past the grant.
void advanceTo(uint64_t us) {
  Host& h = host();
  uint64_t limit = h.grantMs * 1000;
  if (us > limit) us = limit;
  while (h.nowUs / 1000 < us / 1000) {
    h.nowUs = (h.nowUs / 1000 + 1) * 1000;
    onMillisecond(h.nowUs / 1000);
  }
  if (us > h.nowUs) h.nowUs = us;
}

void acknowledge() {
  Host& h = host();
  flushConsole();
  sendStats();
  uint8_t at[4];
  put32(at, static_cast<uint32_t>(h.grantMs));
  send(kAck, at, 4);
  h.owesAck = false;
}

}  // namespace

[[noreturn]] void die(const char* why) {
  fprintf(stderr, "meshbench-preload: %s\n", why);
  _exit(70);
}

bool tracing() {
  static const bool on = getenv("MESHBENCH_PRELOAD_TRACE") != nullptr;
  return on;
}

// Sampled after anything that could move it, as the native host does, because
// the model does not call back for every change: a transmission finishing is one.
void sampleDio1() {
  Host& h = host();
  bool high = vsx_dio1_asserted(h.chip) != 0;
  if (high == h.dio1) return;
  h.dio1 = high;
  raiseDio1(high);
}

// Time is moved a millisecond at a time inside the grant; at the grant's edge
// the tick is acknowledged and the engine is asked for more.
int wait(uint64_t deadline, struct pollfd* fds, nfds_t n) {
  Host& h = host();
  h.spins = 0;
  drainTx();
  for (;;) {
    if (n) {
      int r = h.realPoll(fds, n, 0);
      if (r != 0) return r;
    }
    if (h.nowUs >= deadline) return 0;
    if (h.nowUs < h.grantMs * 1000) {
      uint64_t next = (h.nowUs / 1000 + 1) * 1000;
      advanceTo(deadline < next ? deadline : next);
      continue;
    }
    if (h.owesAck) acknowledge();
    handle();
  }
}

void fillTime(clockid_t id, struct timespec* ts) {
  uint64_t us = host().nowUs;
  if (id == CLOCK_REALTIME || id == CLOCK_REALTIME_COARSE) us += kEpoch * 1000000;
  ts->tv_sec = static_cast<time_t>(us / 1000000);
  ts->tv_nsec = static_cast<long>(us % 1000000) * 1000;
}

void init() {
  Host& h = host();
  if (h.ready) return;
  h.ready = true;
  h.realPoll = reinterpret_cast<poll_fn>(dlsym(RTLD_NEXT, "poll"));
  h.realOpen = reinterpret_cast<open_fn>(dlsym(RTLD_NEXT, "open"));
  h.realIoctl = reinterpret_cast<ioctl_fn>(dlsym(RTLD_NEXT, "ioctl"));
  const char* bridge = getenv("MESHBENCH_BRIDGE");
  if (!bridge)
    die("MESHBENCH_BRIDGE is not set: this library runs a program on MeshBench's bridge");
  h.bridge = connectBridge(bridge);
  if (h.bridge < 0) die("cannot reach the engine");
  h.spidev = envStr("MESHBENCH_SPIDEV", "/dev/spidev0.0");
  h.gpiochip = envStr("MESHBENCH_GPIOCHIP", "/dev/gpiochip0");
  h.pinDio1 = envInt("MESHBENCH_PIN_DIO1", -1);
  h.pinBusy = envInt("MESHBENCH_PIN_BUSY", -1);
  h.pinNss = envInt("MESHBENCH_PIN_NSS", -1);
  h.pinReset = envInt("MESHBENCH_PIN_RESET", -1);
  h.chip = vsx_create();
  uint64_t seed = strtoull(envStr("MESHBENCH_SEED", "0").c_str(), nullptr, 10);
  vsx_set_noise_seed(h.chip, seed ^ 0x9E3779B97F4A7C15ULL);
  vsx_set_strict_receive(h.chip, 1);
  // The program's stdin and stdout become one end of a socket pair: what it
  // prints goes to the engine as console output, and what is typed there
  // arrives as its input.
  int sp[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sp) != 0) die("no socket pair");
  dup2(sp[1], 0);
  dup2(sp[1], 1);
  close(sp[1]);
  h.console = sp[0];
  fcntl(h.console, F_SETFL, O_NONBLOCK);
}

__attribute__((constructor)) static void early() {
  init();
}

// A program that gives up says why on its console; that line is the only
// account of it, so it goes to the engine before the process ends.
__attribute__((destructor)) static void late() {
  if (host().bridge < 0) return;
  fflush(stdout);
  flushConsole();
}

}  // namespace linuxhost
