#include "judge/file_protocol.hpp"

#include <algorithm>
#include <cctype>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace judge {
namespace {

std::vector<std::string> split_csv(const std::string& line) {
  std::vector<std::string> fields;
  std::stringstream input(line);
  for (std::string field; std::getline(input, field, ',');) fields.push_back(field);
  if (!line.empty() && line.back() == ',') fields.emplace_back();
  return fields;
}

std::string trim(std::string value) {
  value.erase(value.begin(), std::find_if(value.begin(), value.end(), [](unsigned char c) {
                return !std::isspace(c);
              }));
  value.erase(std::find_if(value.rbegin(), value.rend(), [](unsigned char c) {
                return !std::isspace(c);
              }).base(), value.end());
  return value;
}

bool is_decimal(const std::string& value) {
  return !value.empty() &&
         std::all_of(value.begin(), value.end(), [](unsigned char c) {
           return std::isdigit(c) != 0;
         });
}

bool parse_record(const std::string& line, std::uint64_t& frame_id,
                  BoardState& state) {
  const auto fields = split_csv(line);
  if (fields.size() != 3) return false;
  const std::string id_field = trim(fields[0]);
  const std::string color_field = trim(fields[1]);
  const std::string digit_field = trim(fields[2]);
  if (!is_decimal(id_field) || !is_decimal(color_field) ||
      !is_decimal(digit_field)) {
    return false;
  }
  try {
    std::size_t used_id = 0, used_color = 0, used_digit = 0;
    frame_id = std::stoull(id_field, &used_id);
    state.color = std::stoi(color_field, &used_color);
    state.digit = std::stoi(digit_field, &used_digit);
    return used_id == id_field.size() && used_digit == digit_field.size() &&
           used_color == color_field.size() && state.color >= 0 &&
           state.color <= 1 && state.digit >= 0 && state.digit <= 9;
  } catch (...) {
    return false;
  }
}

void open_if_needed(const std::string& path, std::ifstream& stream) {
  if (!stream.is_open()) stream.open(path);
  stream.clear();
}

bool read_complete_line(std::ifstream& stream, std::string& line) {
  const auto start = stream.tellg();
  if (!std::getline(stream, line)) return false;
  if (!stream.eof()) return true;

  // The writer has not appended the newline yet. Re-read this line next poll.
  stream.clear();
  stream.seekg(start);
  return false;
}

}  // namespace

std::string normalize_color(std::string value) {
  value = trim(std::move(value));
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

void PredictionReader::poll() {
  poll(0, std::numeric_limits<std::uint64_t>::max());
}

void PredictionReader::poll(std::uint64_t minimum_frame_id,
                            std::uint64_t maximum_frame_id) {
  open_if_needed(path_, stream_);
  if (!stream_.is_open()) return;
  for (std::string line; read_complete_line(stream_, line);) {
    const std::string normalized_line = trim(line);
    if (normalized_line.empty() || normalized_line[0] == '#') continue;
    std::uint64_t id = 0;
    BoardState state;
    if (!parse_record(line, id, state)) {
      ++malformed_lines_;
      continue;
    }
    if (id < minimum_frame_id || id > maximum_frame_id) {
      ++out_of_range_lines_;
      continue;
    }
    predictions_.try_emplace(id, std::move(state));  // First answer is final.
  }
}

std::optional<BoardState> PredictionReader::take(std::uint64_t frame_id) {
  const auto found = predictions_.find(frame_id);
  if (found == predictions_.end()) return std::nullopt;
  BoardState result = std::move(found->second);
  predictions_.erase(found);
  return result;
}

std::uint32_t CommandReader::poll_open_requests() {
  open_if_needed(path_, stream_);
  if (!stream_.is_open()) return 0;
  std::uint32_t count = 0;
  for (std::string line; read_complete_line(stream_, line);) {
    if (normalize_color(line) == "open") ++count;
  }
  return count;
}

}  // namespace judge
