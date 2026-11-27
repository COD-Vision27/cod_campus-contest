#include "judge/board_controller.hpp"

#include <cassert>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <optional>
#include <set>
#include <unordered_map>

namespace {

using LedMask = std::bitset<judge::kPanelPixels>;
constexpr judge::NoisePixels kProbeFlips{0, 1};

LedMask lit_pixels(const judge::BoardImage& image, int color) {
  LedMask mask;
  for (int led = 0; led < judge::kPanelPixels; ++led) {
    mask[led] = image.pixels[led * 3 + color * 2] != 0;
  }
  return mask;
}

LedMask clean_pixels(const judge::PanelConfig& panel, const judge::BoardState& state,
                     std::optional<judge::GlyphPlacement> glyph) {
  auto mask = lit_pixels(judge::render_board(panel, state, kProbeFlips, glyph), state.color);
  for (int led : kProbeFlips) mask.flip(led);
  return mask;
}

void test_noise() {
  constexpr std::pair<int, int> sizes[] = {{5, 7}, {6, 8}, {8, 11}, {10, 14}};
  constexpr int side = judge::PanelConfig::side;
  const judge::PanelConfig panel;
  std::unordered_map<LedMask, unsigned> clean_digits;
  for (const auto& [width, height] : sizes) {
    for (int y = 0; y <= side - height; ++y) {
      for (int x = 0; x <= side - width; ++x) {
        const judge::GlyphPlacement glyph{x, y, width, height};
        for (int digit = 0; digit < 10; ++digit) {
          clean_digits[clean_pixels(panel, {0, digit, 0}, glyph)] |= 1u << digit;
        }
      }
    }
  }

  const auto check = [&](const judge::BoardState& state, const judge::NoisePixels& flips,
                         std::optional<judge::GlyphPlacement> glyph = std::nullopt) {
    const auto noisy = lit_pixels(judge::render_board(panel, state, flips, glyph), state.color);
    assert((noisy ^ clean_pixels(panel, state, glyph)).count() == 2);
    const auto match = clean_digits.find(noisy);
    assert(match == clean_digits.end() || (match->second & ~(1u << state.digit)) == 0);
  };

  const judge::BoardState six{0, 6, 0};
  const auto flipped_six = lit_pixels(judge::render_board(panel, six, {21, 37}), 0);
  assert(flipped_six == clean_pixels(panel, {0, 8, 0}, std::nullopt));
  // The old sampler picks LEDs 21 and 37 with seed 4021.
  judge::BoardNoise regression(4021);
  check(six, regression.next(panel, six));

  judge::BoardNoise noise(12345);
  for (int position = 0; position < 4; ++position) {
    for (int digit = 0; digit < 10; ++digit) {
      const judge::BoardState state{position % 2, digit, position};
      check(state, noise.next(panel, state));
    }
  }

  judge::BoardMotion motion(12345);
  std::set<std::pair<int, int>> checked_sizes;
  for (int sample = 0; sample < 32 && checked_sizes.size() < std::size(sizes); ++sample) {
    motion.next_state();
    const auto size = motion.at(0);
    if (!checked_sizes.emplace(size.width, size.height).second) continue;
    for (int digit = 0; digit < 10; ++digit) {
      const judge::BoardState state{digit % 2, digit, 0};
      const auto flips = noise.next(panel, state, &motion);
      for (int y = 0; y <= side - size.height; ++y) {
        for (int x = 0; x <= side - size.width; ++x) {
          check(state, flips, judge::GlyphPlacement{x, y, size.width, size.height});
        }
      }
    }
  }
  assert(checked_sizes.size() == std::size(sizes));
}

}  // namespace

int main() {
  test_noise();
  judge::BoardSequence sequence(60, 90, 12345);
  judge::BoardMotion motion(12345);
  judge::BoardState previous;
  std::uint64_t previous_change = 0;
  int transitions = 0;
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
    assert(sequence.next_change_frame() >= frame + 60);
    assert(sequence.next_change_frame() <= frame + 90);

    if (transitions > 0) {
      assert(frame - previous_change >= 60);
      assert(frame - previous_change <= 90);
      assert(state != previous);
      assert(state.digit != previous.digit);
    }
    previous = state;
    previous_change = frame;
    ++transitions;
  }

  assert(transitions > 100);
  assert(moved);
  assert((sizes == std::set<std::pair<int, int>>{{5, 7}, {6, 8}, {8, 11}, {10, 14}}));
  std::cout << "PASS: board sequence and noise tests (no UART commands sent).\n"
            << "For the connected LED board, run ./build-hik/board_uart_test from judge_program/.\n";
}
