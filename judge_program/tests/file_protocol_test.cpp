#include "judge/file_protocol.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>

#include <unistd.h>

int main() {
  const auto base = std::filesystem::temp_directory_path() /
                    ("judge_protocol_" + std::to_string(getpid()));
  const auto predictions = base.string() + "_predictions.csv";
  const auto commands = base.string() + "_commands.txt";

  judge::PredictionReader prediction_reader(predictions);
  prediction_reader.poll();  // A missing file may be created later by the contestant.
  {
    std::ofstream output(predictions);
    output << "# frame_id,color,digit\n"
              "0, 0 ,7\n"
              "bad line\n"
              "0,1,3\n";
  }
  prediction_reader.poll();
  const auto first = prediction_reader.take(0);
  assert(first && first->color == 0 && first->digit == 7);
  assert(prediction_reader.malformed_lines() == 1);
  assert(!prediction_reader.take(0));
  {
    std::ofstream output(predictions, std::ios::app);
    output << "1,1,2\n";
  }
  prediction_reader.poll();
  assert(prediction_reader.take(1)->digit == 2);

  {
    std::ofstream output(predictions, std::ios::app);
    output << " 2 ,0, 4\r\n"
              "4,1,5\n"
              "-1,0,1\n"
              "3,2,1\n"
              "3,red,1\n"
              "3,0,1,2\n"
              "3,0,10\n";
  }
  prediction_reader.poll(2, 3);
  assert(prediction_reader.take(2)->digit == 4);
  assert(!prediction_reader.take(4));
  assert(prediction_reader.out_of_range_lines() == 1);
  assert(prediction_reader.malformed_lines() == 6);
  {
    std::ofstream output(predictions, std::ios::app);
    output << "3,1,8,\n3,1,";
  }
  prediction_reader.poll(3, 3);
  assert(!prediction_reader.take(3));
  assert(prediction_reader.malformed_lines() == 7);
  {
    std::ofstream output(predictions, std::ios::app);
    output << "9\n";
  }
  prediction_reader.poll(3, 3);
  assert(prediction_reader.take(3)->digit == 9);
  assert(prediction_reader.malformed_lines() == 7);

  judge::CommandReader command_reader(commands);
  assert(command_reader.poll_open_requests() == 0);
  {
    std::ofstream output(commands);
    output << "open\nignored\n OPEN \n";
  }
  assert(command_reader.poll_open_requests() == 2);
  assert(command_reader.poll_open_requests() == 0);
  {
    std::ofstream output(commands, std::ios::app);
    output << "op";
  }
  assert(command_reader.poll_open_requests() == 0);
  {
    std::ofstream output(commands, std::ios::app);
    output << "en";
  }
  assert(command_reader.poll_open_requests() == 0);
  {
    std::ofstream output(commands, std::ios::app);
    output << "\nopen\r\n";
  }
  assert(command_reader.poll_open_requests() == 2);
  assert(command_reader.poll_open_requests() == 0);

  std::filesystem::remove(predictions);
  std::filesystem::remove(commands);
}
