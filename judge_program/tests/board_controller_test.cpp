#include "judge/board_controller.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>

int main() {
  judge::BoardSequence sequence(60, 90, 12345);
  judge::BoardState previous;
  std::uint64_t previous_change = 0;
  int transitions = 0;

  for (std::uint64_t frame = 0; frame < 10000; ++frame) {
    if (!sequence.update(frame)) continue;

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
  std::cout << "PASS: board sequence unit test (no UART commands sent).\n"
            << "For the connected LED board, run ./build-hik/board_uart_test from judge_program/.\n";
}
