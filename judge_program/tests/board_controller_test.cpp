#include "judge/board_controller.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <set>

int main() {
  judge::BoardSequence sequence(60, 90, 12345);
  judge::BoardNoise expected_noise(12345);
  judge::BoardMotion motion(12345);
  judge::BoardState previous;
  std::uint64_t previous_change = 0;
  int transitions = 0;
  judge::NoisePixels previous_noise{};
  judge::GlyphPlacement previous_glyph{};
  std::set<std::pair<int, int>> sizes;
  bool moved = false;

  for (std::uint64_t frame = 0; frame < 10000; ++frame) {
    const bool changed = sequence.update(frame);
    if (changed) motion.next_state();
    const auto glyph = motion.at(static_cast<double>(frame) / 30);
    assert(glyph.x >= 0 && glyph.x + glyph.width <= 16);
    assert(glyph.y >= 0 && glyph.y + glyph.height <= 16);
    if (!changed) {
      assert(sequence.noise() == previous_noise);
      assert(glyph.width == previous_glyph.width && glyph.height == previous_glyph.height);
      assert(std::abs(glyph.x - previous_glyph.x) <= 1);
      assert(std::abs(glyph.y - previous_glyph.y) <= 1);
      moved |= glyph.x != previous_glyph.x || glyph.y != previous_glyph.y;
    }
    previous_glyph = glyph;
    if (!changed) {
      continue;
    }
    sizes.emplace(glyph.width, glyph.height);

    const auto& state = sequence.current();
    assert(state.color == 0 || state.color == 1);
    assert(state.digit >= 0 && state.digit <= 9);
    assert(state.position >= 0 && state.position <= 3);
    assert(sequence.noise() == expected_noise.next());
    assert(sequence.noise()[0] != sequence.noise()[1]);
    for (const auto index : sequence.noise()) assert(index >= 0 && index < 256);
    assert(sequence.next_change_frame() >= frame + 60);
    assert(sequence.next_change_frame() <= frame + 90);

    if (transitions > 0) {
      assert(frame - previous_change >= 60);
      assert(frame - previous_change <= 90);
      assert(state != previous);
      assert(state.digit != previous.digit);
    }
    previous = state;
    previous_noise = sequence.noise();
    previous_change = frame;
    ++transitions;
  }

  assert(transitions > 100);
  assert(moved);
  assert((sizes == std::set<std::pair<int, int>>{{5, 7}, {6, 8}, {8, 11}, {10, 14}}));
  std::cout << "PASS: board sequence unit test (no UART commands sent).\n"
            << "For the connected LED board, run ./build-hik/board_uart_test from judge_program/.\n";
}
