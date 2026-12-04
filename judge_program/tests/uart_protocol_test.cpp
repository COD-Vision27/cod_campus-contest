#include "judge/board_controller.hpp"
#include "judge/config.hpp"

#include <algorithm>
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

template <typename Packet = judge::BoardPacket>
Packet receive_command(int fd) {
  Packet bytes{};
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    pollfd descriptor{fd, POLLIN, 0};
    assert(poll(&descriptor, 1, 2000) == 1);
    const auto count = read(fd, bytes.data() + offset, std::min<std::size_t>(31, bytes.size() - offset));
    assert(count > 0);
    offset += static_cast<std::size_t>(count);
  }
  return bytes;
}

void reply(int fd, const Bytes& bytes) {
  assert(write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()));
}

Bytes ack(unsigned char status = 0) {
  // Literal vectors from the protocol specification.
  assert(status <= 2);
  constexpr unsigned char low[]{0xec, 0xcd, 0xae};
  constexpr unsigned char high[]{0xe9, 0xf9, 0xc9};
  return {0xaa, 0x55, 1, 0, 0x80, status, low[status], high[status], 0x0d};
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
  // Digit 0, position 0 toggles index 1 off and 255 on. For other
  // states the index pair deliberately spans diagonally across the panel.
  const judge::NoisePixels flips{1, 255};
  std::thread board([&] {
    // Clean digit masks use a separate, human-readable representation.
    constexpr const char* rows[10][7] = {
        {"11111","10001","10001","10001","10001","10001","11111"},
        {"00000","00100","00100","00100","00100","00100","00000"},
        {"11111","00001","00001","11111","10000","10000","11111"},
        {"11111","00001","00001","11111","00001","00001","11111"},
        {"00000","10001","10001","11111","00001","00001","00000"},
        {"11111","10000","10000","11111","00001","00001","11111"},
        {"11111","10000","10000","11111","10001","10001","11111"},
        {"11111","00001","00001","00001","00001","00001","00000"},
        {"11111","10001","10001","11111","10001","10001","11111"},
        {"11111","10001","10001","11111","00001","00001","11111"},
    };
    for (int color = 0; color < 2; ++color) {
      for (int digit = 0; digit < 10; ++digit) {
        for (int position = 0; position < 4; ++position) {
          const auto packet = receive_command(port.master);
          assert((Bytes(packet.begin(), packet.begin() + 5) == Bytes{0xaa, 0x55, 0, 3, 1}));
          assert(packet.back() == 0x0d);
          int changed = 0;
          for (int led = 0; led < 256; ++led) {
            const int x = led % 16 - (1 + (position % 2) * 8);
            const int y = led / 16 - (position / 2) * 8;
            const bool lit = x >= 0 && x < 5 && y >= 0 && y < 7 && rows[digit][y][x] == '1';
            const auto value = packet[5 + 3 * led + 2 * color];
            assert(value == 0 || value == 64);
            const bool flipped = (value != 0) != lit;
            assert(flipped == (led == flips[0] || led == flips[1]));
            changed += flipped;
            assert(packet[5 + 3 * led + 1] == 0);
            assert(packet[5 + 3 * led + 2 * (1 - color)] == 0);
          }
          assert(changed == 2);
          // Junk, overlapping SOF and malformed CRC must not hide a valid reply.
          if (digit == 0 && position == 0) {
            reply(port.master, Bytes{0x22, 0xaa});
            auto malformed = ack();
            malformed[6] ^= 1;
            reply(port.master, malformed);
          }
          const auto response = ack();
          reply(port.master, Bytes(response.begin(), response.begin() + 1));
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
          reply(port.master, Bytes(response.begin() + 1, response.end()));
        }
      }
    }
  });
  for (int color = 0; color < 2; ++color) {
    for (int digit = 0; digit < 10; ++digit) {
      for (int position = 0; position < 4; ++position) {
        const judge::BoardState state{color, digit, position};
        assert(controller.apply(state, 0, judge::render_board(config.panel, state, flips)));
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
    if (scenario == 0 || scenario == 1) {
      reply(port.master, ack(static_cast<unsigned char>(scenario + 1)));
    } else if (scenario == 2) {
      auto truncated = ack();
      truncated.pop_back();
      reply(port.master, truncated);
    } else if (scenario == 3) {
      // A trickle of malformed bytes must not extend the total ACK deadline.
      for (int i = 0; i < 6; ++i) {
        reply(port.master, Bytes{0xaa});
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
      }
    } else if (scenario >= 4 && scenario <= 7) {
      auto malformed = ack();
      constexpr int field[]{2, 4, 6, 8};  // LEN, TYPE, CRC, TAIL
      malformed[field[scenario - 4]] ^= 1;
      reply(port.master, malformed);
    }
  });
  const auto start = Clock::now();
  assert(!controller.apply({0, 5, 0}, 0, judge::render_board(config.panel, {0, 5, 0}, {1, 255})));
  const auto elapsed = Clock::now() - start;
  assert(elapsed < std::chrono::seconds(1));
  if (scenario >= 2) assert(elapsed >= std::chrono::milliseconds(80));
  board.join();
}

void test_retry(judge::UartConfig config) {
  Port port;
  config.device = ptsname(port.master);
  config.ack_timeout_ms = 100;
  config.retry_count = 1;
  judge::UartBoardController controller(config);
  std::thread board([&] {
    const auto first = receive_command(port.master);  // No ACK for first attempt.
    assert(receive_command(port.master) == first);
    reply(port.master, ack());
  });
  const auto image = judge::render_board(config.panel, {1, 8, 3}, {0, 255},
                                         judge::GlyphPlacement{6, 2, 10, 14});
  assert(controller.apply({1, 8, 3}, 0, image));
  board.join();
}

void test_servo(judge::UartConfig config) {
  const judge::ServoPacket open{0xaa, 0x55, 2, 0, 2, 0x08, 7, 0xa1, 0xc2, 0x0d};
  const judge::ServoPacket close{0xaa, 0x55, 2, 0, 2, 0x84, 3, 0xd0, 0xdc, 0x0d};
  assert(judge::encode_servo_command(1800) == open);
  assert(judge::encode_servo_command(900) == close);
  expect_invalid([] { judge::encode_servo_command(1801); });

  Port port;
  config.device = ptsname(port.master);
  judge::UartBoardController controller(config);
  const judge::BoardState state{0, 5, 0};
  const auto image = judge::render_board(config.panel, state, {1, 255});
  std::thread board([&] {
    assert(receive_command<judge::ServoPacket>(port.master) == open);
    const auto response = ack();
    reply(port.master, Bytes(response.begin(), response.begin() + 4));
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    reply(port.master, Bytes(response.begin() + 4, response.end()));
    assert(receive_command(port.master) == judge::encode_board_command(image.pixels));
    reply(port.master, response);
    assert(receive_command<judge::ServoPacket>(port.master) == close);
    reply(port.master, Bytes{0xaa, 0x55, 1, 0, 0x80, 4, 0x68, 0xa9, 0x0d});
  });
  assert(controller.set_servo_angle(1800));
  assert(controller.apply(state, 0, image));
  assert(!controller.set_servo_angle(900));
  board.join();
}
}  // namespace

int main(int argc, char** argv) {
  assert(argc == 2);
  const auto config = judge::load_config(argv[1]).uart;
  const auto& panel = config.panel;
  // Reference script CRC for red 5 in TL, toggling x=1/y=0 off and x=15/y=15 on.
  const auto known = judge::render_board(panel, {0, 5, 0}, {1, 255});
  const auto known_frame = judge::encode_board_command(known.pixels);
  assert((Bytes(known_frame.end() - 3, known_frame.end()) == Bytes{0xa2, 0x4c, 0x0d}));
  expect_invalid([&] { judge::render_board(panel, {2, 5, 0}, {0, 1}); });
  expect_invalid([&] { judge::render_board(panel, {0, -1, 0}, {0, 1}); });
  expect_invalid([&] { judge::render_board(panel, {0, 5, 4}, {0, 1}); });
  expect_invalid([&] { judge::render_board(panel, {0, 5, 0}, {0, 0}); });
  expect_invalid([&] { judge::render_board(panel, {0, 5, 0}, {0, 256}); });
  expect_invalid([&] { judge::render_board(panel, {0, 5, 0}, {0, 1},
                                           judge::GlyphPlacement{7, 2, 10, 14}); });
  auto bad = config;
  bad.panel.x[0] = 4;
  expect_invalid([&] { judge::render_board(bad.panel, {0, 5, 0}, {0, 1}); });
  bad = config;
  bad.panel.brightness = 0;
  expect_invalid([&] { judge::render_board(bad.panel, {0, 5, 0}, {0, 1}); });
  bad = config;
  bad.ack_required = false;
  expect_invalid([&] { judge::UartBoardController controller(bad); });

  test_commands(config);
  for (int scenario = 0; scenario < 9; ++scenario) test_failure(config, scenario);
  test_retry(config);
  test_servo(config);
}
