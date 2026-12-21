// The board's radio as the program reaches it: a spidev for the SPI bus and
// a gpiochip for the lines around it, both answered from the model.
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/spi/spidev.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "host.h"

namespace linuxhost {

namespace {

int requestLine(gpio_v2_line_request* r) {
  int p[2];
  if (pipe2(p, O_CLOEXEC | O_NONBLOCK) != 0) return -1;
  uint64_t f = r->config.flags;
  TRACE("line %u requested, flags %llx", r->offsets[0],
        static_cast<unsigned long long>(f));
  host().lines[p[0]] = Line{r->offsets[0], (f & GPIO_V2_LINE_FLAG_EDGE_RISING) != 0,
                            (f & GPIO_V2_LINE_FLAG_EDGE_FALLING) != 0, p[1]};
  r->fd = p[0];
  return 0;
}

// NSS held low by the program brackets a transfer it clocks a byte at a time.
void setLine(uint32_t pin, bool high) {
  Host& h = host();
  if (static_cast<int>(pin) != h.pinNss) return;
  if (!high && !h.selected) vsx_spi_begin(h.chip);
  if (high && h.selected) {
    vsx_spi_end(h.chip);
    sampleDio1();
  }
  h.selected = !high;
}

int readLine(uint32_t pin) {
  Host& h = host();
  if (static_cast<int>(pin) == h.pinBusy) {
    int level = vsx_busy(h.chip);
    // A driver spins on BUSY; a spin is time passing, or it never ends.
    if (level && ++h.spins > 200) wait(h.nowUs + 1000, nullptr, 0);
    return level;
  }
  if (static_cast<int>(pin) == h.pinDio1) return vsx_dio1_asserted(h.chip);
  return 1;  // a line nothing models reads as pulled up
}

}  // namespace

// Returns -2 for a descriptor that is not one of ours.
int gpioIoctl(int fd, unsigned long req, void* arg) {
  Host& h = host();
  if (fd == h.chipFd) {
    if (req == GPIO_V2_GET_LINE_IOCTL)
      return requestLine(static_cast<gpio_v2_line_request*>(arg));
    return 0;
  }
  auto it = h.lines.find(fd);
  if (it == h.lines.end()) return -2;
  Line& l = it->second;
  if (req == GPIO_V2_LINE_SET_CONFIG_IOCTL) {
    // A line asked for as an input and given its edges later, as an interrupt
    // attached to a pin already set up is.
    uint64_t f = static_cast<gpio_v2_line_config*>(arg)->flags;
    l.rising = (f & GPIO_V2_LINE_FLAG_EDGE_RISING) != 0;
    l.falling = (f & GPIO_V2_LINE_FLAG_EDGE_FALLING) != 0;
  } else if (req == GPIO_V2_LINE_SET_VALUES_IOCTL) {
    setLine(l.pin, (static_cast<gpio_v2_line_values*>(arg)->bits & 1) != 0);
  } else if (req == GPIO_V2_LINE_GET_VALUES_IOCTL) {
    auto* v = static_cast<gpio_v2_line_values*>(arg);
    v->bits = readLine(l.pin) ? (v->mask & 1) : 0;
  }
  return 0;
}

int spiIoctl(unsigned long req, void* arg) {
  // SPI_IOC_MESSAGE(n): everything else is configuration with nothing to model.
  if (_IOC_TYPE(req) != SPI_IOC_MAGIC || _IOC_NR(req) != 0 || _IOC_DIR(req) != _IOC_WRITE)
    return 0;
  Host& h = host();
  size_t count = _IOC_SIZE(req) / sizeof(spi_ioc_transfer);
  auto* x = static_cast<spi_ioc_transfer*>(arg);
  std::vector<uint8_t> zeros;
  for (size_t i = 0; i < count; i++) {
    const auto* out =
        reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(x[i].tx_buf));
    auto* in = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(x[i].rx_buf));
    if (!out) {
      zeros.assign(x[i].len, 0);
      out = zeros.data();
    }
    if (!h.selected) {
      vsx_spi_transaction(h.chip, out, in, x[i].len);
      continue;
    }
    for (uint32_t k = 0; k < x[i].len; k++) {
      uint8_t b = vsx_spi_byte(h.chip, out[k]);
      if (in) in[k] = b;
    }
  }
  sampleDio1();
  return 0;
}

// The board's devices open as /dev/null, so the descriptor is real to anything
// that checks it and its ioctls come here.
int openDevice(const char* path) {
  Host& h = host();
  int fd = h.realOpen("/dev/null", O_RDWR | O_CLOEXEC);
  (h.spidev == path ? h.spiFd : h.chipFd) = fd;
  return fd;
}

}  // namespace linuxhost
