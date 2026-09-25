#pragma once

namespace judge {

// Internal lamp-board state. color: 0 = red, 1 = blue.
// position: 0 = top-left, 1 = top-right, 2 = bottom-left, 3 = bottom-right.
struct BoardState {
  int color = -1;
  int digit = -1;
  int position = -1;
};

inline bool operator==(const BoardState& lhs, const BoardState& rhs) {
  return lhs.color == rhs.color && lhs.digit == rhs.digit &&
         lhs.position == rhs.position;
}

inline bool operator!=(const BoardState& lhs, const BoardState& rhs) {
  return !(lhs == rhs);
}

}  // namespace judge
