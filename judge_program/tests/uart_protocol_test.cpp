#include "judge/board_controller.hpp"
#include "judge/config.hpp"

#include <array>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

namespace {
using Bytes = std::vector<unsigned char>;
using Clock = std::chrono::steady_clock;

// Use the real termios/read/write path against a simulated USB serial board.
struct Port {
  int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
  Port() {
    assert(master >= 0);
    assert(grantpt(master) == 0);
    assert(unlockpt(master) == 0);
  }
  ~Port() { close(master); }
};

Bytes receive_command(int fd) {
  Bytes bytes(14);
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    pollfd descriptor{fd, POLLIN, 0};
    assert(poll(&descriptor, 1, 2000) == 1);
    const auto count = read(fd, bytes.data() + offset, bytes.size() - offset);
    assert(count > 0);
    offset += static_cast<std::size_t>(count);
  }
  return bytes;
}

void reply(int fd, const Bytes& bytes) {
  assert(write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()));
}

Bytes ack(unsigned char status = 0) {
  Bytes bytes(14, 0);
  bytes[0] = 0xff;
  bytes[1] = status;
  bytes[13] = 0x0d;
  return bytes;
}

template <typename Function>
void expect_invalid(Function function) {
  bool rejected = false;
  try {
    function();
  } catch (const std::exception&) {
    rejected = true;
  }
  assert(rejected);
}

void test_commands(judge::UartConfig config) {
  Port port;
  config.device = ptsname(port.master);
  judge::UartBoardController controller(config);
  std::thread board([&] {
    // All 80 competition states: real byte stream, independently specified
    // coordinates, ASCII digit, fixed mode and brightness, and 14-byte ACK.
    const std::array<unsigned char, 4> xs{1, 9, 1, 9};
    const std::array<unsigned char, 4> ys{0, 0, 8, 8};
    for (int color = 0; color < 2; ++color) {
      for (int digit = 0; digit < 10; ++digit) {
        for (int position = 0; position < 4; ++position) {
          const Bytes expected{0xff, 1, static_cast<unsigned char>('0' + digit),
              xs[position], ys[position], 1, static_cast<unsigned char>(color),
              0, 0x40, 0, 0, 0, 0, 0x0d};
          assert(receive_command(port.master) == expected);
          // Noise and a malformed candidate must not hide a valid reply.
          if (digit == 0 && position == 0) {
            reply(port.master, Bytes{0x22, 0xff, 0x55});
          }
          const auto response = ack();
          reply(port.master, Bytes(response.begin(), response.begin() + 5));
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
          reply(port.master, Bytes(response.begin() + 5, response.end()));
        }
      }
    }
  });
  for (int color = 0; color < 2; ++color) {
    for (int digit = 0; digit < 10; ++digit) {
      for (int position = 0; position < 4; ++position) {
        assert(controller.apply({color, digit, position}, 0));
      }
    }
  }
  board.join();
}

void test_failure(judge::UartConfig config, int scenario) {
  Port port;
  config.device = ptsname(port.master);
  config.ack_timeout_ms = 100;
  config.retry_count = 0;
  judge::UartBoardController controller(config);
  std::thread board([&] {
    receive_command(port.master);
    if (scenario == 0) {
      reply(port.master, ack(1));  // Explicit rejection must fail immediately.
    } else if (scenario == 1) {
      // A truncated legacy-length ACK must time out, not count as success.
      reply(port.master, Bytes{0xff, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x0d});
    } else if (scenario == 2) {
      // A trickle of malformed bytes must not extend the total ACK deadline.
      for (int i = 0; i < 6; ++i) {
        reply(port.master, Bytes{0xff});
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
      }
    }
    // scenario 3 sends no reply.
  });
  const auto start = Clock::now();
  assert(!controller.apply({0, 5, 0}, 0));
  const auto elapsed = Clock::now() - start;
  assert(elapsed < std::chrono::seconds(1));
  if (scenario != 0) assert(elapsed >= std::chrono::milliseconds(80));
  board.join();
}
}  // namespace

int main(int argc, char** argv) {
  assert(argc == 2);
  const auto config = judge::load_config(argv[1]).uart;
  // Expected red '5', top-left, 5x7, fixed brightness 64.
  assert(judge::encode_board_command(config, {0, 5, 0}) ==
      (Bytes{0xff, 1, 0x35, 1, 0, 1, 0, 0, 0x40, 0, 0, 0, 0, 0x0d}));
  auto bad = config;
  bad.position_values_hex[0] = "01";
  expect_invalid([&] { judge::encode_board_command(bad, {0, 5, 0}); });
  bad.position_values_hex[0] = "10 00 01";
  expect_invalid([&] { judge::encode_board_command(bad, {0, 5, 0}); });
  bad.position_values_hex[0] = "01 00 00";
  expect_invalid([&] { judge::encode_board_command(bad, {0, 5, 0}); });
  bad.position_values_hex[0] = "01 00 1G";
  expect_invalid([&] { judge::encode_board_command(bad, {0, 5, 0}); });
  bad = config;
  bad.ack_required = false;
  expect_invalid([&] { judge::UartBoardController controller(bad); });
  bad = config;
  bad.ack_success_hex = "FF 00 00 00 00 00 00 00 00 00 00 0D";
  expect_invalid([&] { judge::UartBoardController controller(bad); });

  test_commands(config);
  for (int scenario = 0; scenario < 4; ++scenario) test_failure(config, scenario);
}
