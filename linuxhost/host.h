// A Linux program's radio, clock and console, on MeshBench's bridge.
//
// Loaded with LD_PRELOAD into an unmodified program built for a Linux board
// with an SX1262 on spidev. The program opens its spidev and gpiochip as it
// would on the board; this answers those from the model in this repository,
// and owns the program's clock: time moves only while the program is blocked
// (poll, nanosleep, usleep) or spinning on the clock, and never past the tick
// the engine has granted. That is the lockstep MeshBench's native bridge
// keeps, without the program being built for it.
//
// Environment, set by MeshBench:
//   MESHBENCH_BRIDGE      host:port of the engine
//   MESHBENCH_SEED        the node's identity seed (decimal)
//   MESHBENCH_SPIDEV      the path the program opens for its radio's SPI
//   MESHBENCH_GPIOCHIP    the path it opens for its GPIO chip
//   MESHBENCH_PIN_DIO1, _BUSY, _NSS, _RESET   the line numbers it uses
//   MESHBENCH_PRELOAD_TRACE  set to log what the radio does on stderr
#pragma once

#include <poll.h>
#include <time.h>

#include <cstdint>
#include <cstdio>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "virtual_sx1262.h"

namespace linuxhost {

constexpr uint8_t kFrame = 0x01, kTick = 0x02, kAck = 0x03, kTxDone = 0x04,
                  kOriginate = 0x05, kConsoleIn = 0x06, kConsoleOut = 0x07,
                  kChannelBusy = 0x08, kRadioStats = 0x09, kFrameFailed = 0x0A,
                  kFrameStarted = 0x0B, kSignal = 0x0C;
constexpr uint8_t kCaps = 0x01 | 0x02 | 0x04 | 0x08 | 0x10;
// The native bridge's RTC starts here; the same instant keeps the two comparable.
constexpr uint64_t kEpoch = 1754700000;

using poll_fn = int (*)(struct pollfd*, nfds_t, int);
using open_fn = int (*)(const char*, int, ...);
using ioctl_fn = int (*)(int, unsigned long, ...);

struct Line {
  uint32_t pin;
  bool rising, falling;  // the edges the program asked to be told of
  int wfd;               // the write end of the pipe the program reads events from
};

struct Host {
  bool ready = false;
  int bridge = -1;
  int console = -1;  // our end of the program's stdin and stdout
  vsx_chip* chip = nullptr;
  uint64_t nowUs = 0;    // the program's clock
  uint64_t grantMs = 0;  // how far the engine has let it run
  bool owesAck = false;
  int spins = 0;
  bool dio1 = false;  // the level the program was last told of
  std::string spidev, gpiochip;
  int pinDio1 = -1, pinBusy = -1, pinNss = -1, pinReset = -1;
  int spiFd = -1, chipFd = -1;
  bool selected = false;
  std::map<int, Line> lines;  // by the fd the program holds
  std::deque<std::pair<uint64_t, std::vector<uint8_t>>> starts;
  uint32_t seqno = 0;
  poll_fn realPoll = nullptr;
  open_fn realOpen = nullptr;
  ioctl_fn realIoctl = nullptr;
};

// Built on first use: a global would be constructed after the library's
// constructor had already used it, and wipe what it set up.
Host& host();

void init();
[[noreturn]] void die(const char* why);
bool tracing();
void sampleDio1();
// Blocks the program until its clock reaches `deadline` or one of `fds` is ready.
int wait(uint64_t deadline, struct pollfd* fds, nfds_t n);
void fillTime(clockid_t id, struct timespec* ts);

int gpioIoctl(int fd, unsigned long req, void* arg);
int spiIoctl(unsigned long req, void* arg);
int openDevice(const char* path);

}  // namespace linuxhost

#define TRACE(...)                                                       \
  do {                                                                   \
    if (linuxhost::tracing()) {                                          \
      fprintf(stderr, "[%llu us] ",                                      \
              static_cast<unsigned long long>(linuxhost::host().nowUs)); \
      fprintf(stderr, __VA_ARGS__);                                      \
      fputc('\n', stderr);                                               \
    }                                                                    \
  } while (0)
