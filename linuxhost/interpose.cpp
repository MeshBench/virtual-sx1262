// The calls the program makes that land here instead of in libc.
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <sys/time.h>
#include <unistd.h>

#include "host.h"

using linuxhost::host;
using linuxhost::init;
using linuxhost::wait;

namespace {

uint64_t micros(const struct timespec* t) {
  return static_cast<uint64_t>(t->tv_sec) * 1000000 +
         static_cast<uint64_t>(t->tv_nsec) / 1000;
}

}  // namespace

extern "C" {

int clock_gettime(clockid_t id, struct timespec* ts) {
  init();
  // A program reading the clock in a loop is waiting for it to move.
  if (++host().spins > 5000) wait(host().nowUs + 1000, nullptr, 0);
  linuxhost::fillTime(id, ts);
  return 0;
}

int gettimeofday(struct timeval* tv, void*) {
  init();
  struct timespec ts;
  linuxhost::fillTime(CLOCK_REALTIME, &ts);
  tv->tv_sec = ts.tv_sec;
  tv->tv_usec = ts.tv_nsec / 1000;
  return 0;
}

time_t time(time_t* t) {
  init();
  auto now = static_cast<time_t>(linuxhost::kEpoch + host().nowUs / 1000000);
  if (t) *t = now;
  return now;
}

int nanosleep(const struct timespec* req, struct timespec* rem) {
  init();
  wait(host().nowUs + micros(req), nullptr, 0);
  if (rem) rem->tv_sec = rem->tv_nsec = 0;
  return 0;
}

int clock_nanosleep(clockid_t, int flags, const struct timespec* req,
                    struct timespec* rem) {
  init();
  wait((flags & TIMER_ABSTIME) ? micros(req) : host().nowUs + micros(req), nullptr, 0);
  if (rem) rem->tv_sec = rem->tv_nsec = 0;
  return 0;
}

int usleep(useconds_t us) {
  init();
  wait(host().nowUs + us, nullptr, 0);
  return 0;
}

int poll(struct pollfd* fds, nfds_t n, int timeout) {
  init();
  if (timeout == 0) return host().realPoll(fds, n, 0);
  uint64_t deadline =
      timeout < 0 ? UINT64_MAX : host().nowUs + static_cast<uint64_t>(timeout) * 1000;
  return wait(deadline, fds, n);
}

int open(const char* path, int flags, ...) {
  init();
  va_list ap;
  va_start(ap, flags);
  mode_t mode = (flags & (O_CREAT | O_TMPFILE)) ? va_arg(ap, mode_t) : 0;
  va_end(ap);
  if (host().spidev == path || host().gpiochip == path)
    return linuxhost::openDevice(path);
  return host().realOpen(path, flags, mode);
}

int open64(const char* path, int flags, ...) __attribute__((alias("open")));

int ioctl(int fd, unsigned long req, ...) {
  init();
  va_list ap;
  va_start(ap, req);
  void* arg = va_arg(ap, void*);
  va_end(ap);
  if (fd >= 0 && fd == host().spiFd) return linuxhost::spiIoctl(req, arg);
  if (fd >= 0) {
    int r = linuxhost::gpioIoctl(fd, req, arg);
    if (r != -2) return r;
  }
  return host().realIoctl(fd, req, arg);
}

}  // extern "C"
