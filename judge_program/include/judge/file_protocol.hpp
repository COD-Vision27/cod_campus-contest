#pragma once

#include "judge/board_state.hpp"

#include <cstdint>
#include <fstream>
#include <map>
#include <optional>
#include <string>

namespace judge {

std::string normalize_color(std::string value);

class PredictionReader {
 public:
  explicit PredictionReader(std::string path) : path_(std::move(path)) {}
  void poll();
  void poll(std::uint64_t minimum_frame_id, std::uint64_t maximum_frame_id);
  std::optional<BoardState> take(std::uint64_t frame_id);
  std::uint64_t malformed_lines() const { return malformed_lines_; }
  std::uint64_t out_of_range_lines() const { return out_of_range_lines_; }

 private:
  std::string path_;
  std::ifstream stream_;
  std::map<std::uint64_t, BoardState> predictions_;
  std::uint64_t malformed_lines_ = 0;
  std::uint64_t out_of_range_lines_ = 0;
};

class CommandReader {
 public:
  explicit CommandReader(std::string path) : path_(std::move(path)) {}
  std::uint32_t poll_open_requests();

 private:
  std::string path_;
  std::ifstream stream_;
};

}  // namespace judge
