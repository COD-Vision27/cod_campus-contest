#include "judge/board_controller.hpp"
#include "judge/config.hpp"
#include "judge/file_protocol.hpp"
#include "judge/frame_protocol.hpp"
#include "judge/frame_publisher.hpp"
#include "judge/scoring.hpp"
#include "judge/video_recorder.hpp"
#include "judge/record_preview.hpp"

#include <chrono>
#include <csignal>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>

#include <opencv2/imgproc.hpp>
#include <opencv2/videoio.hpp>

#ifdef ENABLE_HIKROBOT
#include "hikrobot_camera.hpp"
#endif

namespace {
using Clock = std::chrono::steady_clock;
volatile std::sig_atomic_t stop_requested = 0;
void request_stop(int) { stop_requested = 1; }

struct Options {
  std::string config_path = "config.yaml";
  std::string source = "synthetic";
  std::string video_path;
  std::string record_video_path;
  std::string record_preview_dir;
  std::string board_controller = "console";
  std::string runtime_dir = "runtime";
  std::string shm_name = judge::kDefaultSharedMemoryName;
  std::string vid_pid;
  double exposure_ms = -1.0;
  double gain = -1.0;
  std::uint64_t max_frames = 0;
  int fps = 30;
  int prediction_timeout_ms = 500;
  std::uint32_t state_min_frames = 60;
  std::uint32_t state_max_frames = 90;
  std::uint32_t board_response_delay_ms = 200;
  std::optional<std::uint32_t> seed;
  bool board_controller_overridden = false;
  bool source_overridden = false;
  bool fps_overridden = false;
  bool state_min_frames_overridden = false;
  bool state_max_frames_overridden = false;
  bool board_response_delay_overridden = false;
  bool dynamic_board_overridden = false;
  bool dynamic_board = false;
  bool realtime = true;
  bool verbose = false;
  bool quiet = false;
};

std::string next_value(int& index, int argc, char** argv) {
  if (++index >= argc) throw std::invalid_argument("missing value after " + std::string(argv[index - 1]));
  return argv[index];
}

Options parse_options(int argc, char** argv) {
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--config") options.config_path = next_value(i, argc, argv);
    else if (arg == "--source") {
      options.source = next_value(i, argc, argv);
      options.source_overridden = true;
    }
    else if (arg == "--video") options.video_path = next_value(i, argc, argv);
    else if (arg == "--record-video") {
      options.record_video_path = next_value(i, argc, argv);
      if (options.record_video_path.empty()) {
        throw std::invalid_argument("--record-video path must not be empty");
      }
    }
    else if (arg == "--record-preview") {
      options.record_preview_dir = next_value(i, argc, argv);
      if (options.record_preview_dir.empty()) {
        throw std::invalid_argument("--record-preview directory must not be empty");
      }
    }
    else if (arg == "--board-controller") {
      options.board_controller = next_value(i, argc, argv);
      options.board_controller_overridden = true;
    }
    else if (arg == "--runtime-dir") options.runtime_dir = next_value(i, argc, argv);
    else if (arg == "--shm-name") options.shm_name = next_value(i, argc, argv);
    else if (arg == "--vid-pid") options.vid_pid = next_value(i, argc, argv);
    else if (arg == "--exposure-ms") options.exposure_ms = std::stod(next_value(i, argc, argv));
    else if (arg == "--gain") options.gain = std::stod(next_value(i, argc, argv));
    else if (arg == "--fps") {
      options.fps = std::stoi(next_value(i, argc, argv));
      options.fps_overridden = true;
    }
    else if (arg == "--max-frames") options.max_frames = std::stoull(next_value(i, argc, argv));
    else if (arg == "--prediction-timeout-ms") options.prediction_timeout_ms = std::stoi(next_value(i, argc, argv));
    else if (arg == "--state-min-frames") {
      options.state_min_frames = std::stoul(next_value(i, argc, argv));
      options.state_min_frames_overridden = true;
    }
    else if (arg == "--state-max-frames") {
      options.state_max_frames = std::stoul(next_value(i, argc, argv));
      options.state_max_frames_overridden = true;
    }
    else if (arg == "--seed") options.seed = std::stoul(next_value(i, argc, argv));
    else if (arg == "--board-response-delay-ms") {
      options.board_response_delay_ms = std::stoul(next_value(i, argc, argv));
      options.board_response_delay_overridden = true;
    }
    else if (arg == "--dynamic-board" || arg == "--fixed-board") {
      options.dynamic_board = arg == "--dynamic-board";
      options.dynamic_board_overridden = true;
    }
    else if (arg == "--no-realtime") options.realtime = false;
    else if (arg == "--verbose" || arg == "--quiet") {
      options.verbose = arg == "--verbose";
      options.quiet = arg == "--quiet";
    }
    else if (arg == "--help") {
      std::cout
          << "Usage: vision_judge [options]\n"
          << "  --config FILE                YAML configuration (default config.yaml)\n"
          << "  --source synthetic|video|hikrobot (default: auto from UART readiness)\n"
          << "  --video FILE                 video source path\n"
          << "  --record-video PATH.avi      optional MJPG/30fps recording; never overwrite\n"
          << "  --record-preview DIR         preview with Start/R, Stop/S and Esc controls\n"
          << "  --board-controller uart|console override configured board adapter\n"
          << "  --dynamic-board              move and resize digits across the full LED panel\n"
          << "  --fixed-board                use fixed quadrants instead of moving digits\n"
          << "  --state-min-frames N         override configured minimum duration\n"
          << "  --state-max-frames N         override configured maximum duration\n"
          << "  --board-response-delay-ms N wait after a board command\n"
          << "  --seed N                     reproducible board sequence seed\n"
          << "  --runtime-dir DIR            contestant protocol files\n"
          << "  --shm-name NAME              POSIX shared memory name\n"
          << "  --fps 30                     fixed competition frame rate\n"
          << "  --max-frames N               optional early stop before the match time limit\n"
          << "  --verbose                    also print setup and board commands\n"
          << "  --quiet                      print only the final result and errors\n"
          << "  --prediction-timeout-ms N    answer deadline per frame\n"
          << "  --vid-pid HEX:HEX            optional HikRobot selector\n"
          << "  --exposure-ms N --gain N     temporary overrides; omitted/-1 preserves camera settings\n"
          << "  --no-realtime                do not pace synthetic/video input\n";
      std::exit(0);
    } else {
      throw std::invalid_argument("unknown option: " + arg);
    }
  }
  return options;
}

std::uint32_t seconds_to_frames(double seconds, int fps) {
  const double frames = seconds * fps;
  if (!std::isfinite(frames) || frames < 1.0 ||
      frames > static_cast<double>(std::numeric_limits<std::uint32_t>::max())) {
    throw std::invalid_argument("board state duration cannot be represented in frames");
  }
  return static_cast<std::uint32_t>(std::lround(frames));
}

void apply_config(Options& options, const judge::JudgeConfig& config) {
  if (!options.record_video_path.empty() && !options.record_preview_dir.empty()) {
    throw std::invalid_argument("--record-preview and --record-video are mutually exclusive");
  }
  if (!options.board_controller_overridden) {
    options.board_controller = config.board_controller;
  }
  if (!options.dynamic_board_overridden) options.dynamic_board = config.dynamic_board;
  // A config with no verified UART is intentionally usable on a development
  // machine: default to the console adapter and synthetic frames. Explicit
  // command-line choices still take precedence for advanced diagnostics.
  if (!config.uart.protocol_ready) {
    if (!options.board_controller_overridden) options.board_controller = "console";
    if (!options.source_overridden) options.source = "synthetic";
  } else if (!options.source_overridden) {
    options.source = "hikrobot";
  }
  if (!options.fps_overridden) options.fps = config.frame_rate;
  if (!options.state_min_frames_overridden) {
    options.state_min_frames = seconds_to_frames(config.state_min_seconds, options.fps);
  }
  if (!options.state_max_frames_overridden) {
    options.state_max_frames = seconds_to_frames(config.state_max_seconds, options.fps);
  }
  if (!options.board_response_delay_overridden) {
    options.board_response_delay_ms = config.board_response_delay_ms;
  }
  if (options.board_response_delay_ms > 10000) {
    throw std::invalid_argument("--board-response-delay-ms must be between 0 and 10000");
  }

  if (options.fps != 30) {
    throw std::invalid_argument("--fps must be 30 because the scoring rules are frame-based");
  }
  if (options.prediction_timeout_ms < 0) {
    throw std::invalid_argument("prediction timeout must be non-negative");
  }
  if (!std::isfinite(options.exposure_ms) || !std::isfinite(options.gain) ||
      (options.exposure_ms != -1.0 && options.exposure_ms <= 0.0) ||
      (options.gain != -1.0 && options.gain < 0.0)) {
    throw std::invalid_argument("exposure must be positive or -1; gain must be non-negative or -1");
  }
  if (options.source == "video" && options.video_path.empty()) {
    throw std::invalid_argument("--video is required for video source");
  }
  if (options.state_min_frames == 0 ||
      options.state_min_frames > options.state_max_frames) {
    throw std::invalid_argument("invalid board state frame range");
  }
  if (options.board_controller == "uart" && !config.uart.protocol_ready) {
    throw std::invalid_argument(
        "board.controller is uart but uart.protocol_ready is false in " +
        options.config_path);
  }
  if (options.dynamic_board && options.board_controller == "uart" && !options.realtime) {
    throw std::invalid_argument("dynamic board mode with UART requires real-time pacing");
  }
  if (options.board_controller != "console") {
    if (options.board_controller != "uart") {
      throw std::invalid_argument("unsupported board controller: " + options.board_controller);
    }
  }
}

class ImageSource {
 public:
  virtual ~ImageSource() = default;
  virtual bool read(const judge::BoardState& state, const judge::PanelPixels& pixels,
                    cv::Mat& image,
                    Clock::time_point& timestamp) = 0;
};

class SyntheticSource final : public ImageSource {
 public:
  explicit SyntheticSource(bool dynamic_board) : dynamic_board_(dynamic_board) {}

  bool read(const judge::BoardState& state, const judge::PanelPixels& pixels, cv::Mat& image,
            Clock::time_point& timestamp) override {
    if (dynamic_board_) {
      constexpr int pitch = 25;
      constexpr int side = judge::PanelConfig::side;
      image = cv::Mat::zeros(480, 640, CV_8UC3);
      for (int row = 0; row < side; ++row) {
        for (int col = 0; col < side; ++col) {
          const int offset = (row * side + col) * 3;
          const auto r = pixels[offset], g = pixels[offset + 1], b = pixels[offset + 2];
          if (!(r || g || b)) continue;
          // Simulate visible LED light on black while preserving RGB channel order
          // and relative brightness. The byte values on the wire are unchanged.
          cv::circle(image, {120 + col * pitch + pitch / 2, 40 + row * pitch + pitch / 2},
                     6, cv::Scalar(b, g, r) * 3, cv::FILLED, cv::LINE_AA);
        }
      }
      timestamp = Clock::now();
      return true;
    }
    image = cv::Mat(480, 640, CV_8UC3, cv::Scalar(28, 28, 28));
    const cv::Rect board(120, 40, 400, 400);
    const cv::Scalar board_color =
        state.color == 0 ? cv::Scalar(25, 25, 190) : cv::Scalar(190, 55, 25);
    cv::rectangle(image, board, board_color, cv::FILLED);
    cv::line(image, {320, 40}, {320, 440}, {235, 235, 235}, 3);
    cv::line(image, {120, 240}, {520, 240}, {235, 235, 235}, 3);

    const int column = state.position % 2;
    const int row = state.position / 2;
    const std::string digit = std::to_string(state.digit);
    int baseline = 0;
    const auto size = cv::getTextSize(digit, cv::FONT_HERSHEY_SIMPLEX, 4.0, 10,
                                      &baseline);
    const int center_x = board.x + column * 200 + 100;
    const int center_y = board.y + row * 200 + 100;
    cv::putText(image, digit,
                {center_x - size.width / 2, center_y + size.height / 2},
                cv::FONT_HERSHEY_SIMPLEX, 4.0, {245, 245, 245}, 10,
                cv::LINE_AA);
    timestamp = Clock::now();
    return true;
  }

 private:
  bool dynamic_board_;
};

class VideoSource final : public ImageSource {
 public:
  explicit VideoSource(const std::string& path) : capture_(path) {
    if (!capture_.isOpened()) throw std::runtime_error("cannot open video: " + path);
  }
  bool read(const judge::BoardState&, const judge::PanelPixels&, cv::Mat& image,
            Clock::time_point& timestamp) override {
    if (!capture_.read(image)) return false;
    if (image.channels() == 1) cv::cvtColor(image, image, cv::COLOR_GRAY2BGR);
    if (image.type() != CV_8UC3) throw std::runtime_error("video did not produce BGR8 frames");
    timestamp = Clock::now();
    return true;
  }

 private:
  cv::VideoCapture capture_;
};

#ifdef ENABLE_HIKROBOT
class HikRobotSource final : public ImageSource {
 public:
  HikRobotSource(double exposure_ms, double gain, const std::string& vid_pid,
                 std::function<bool()> idle)
      : camera_(exposure_ms, gain, vid_pid), idle_(std::move(idle)) {}
  bool read(const judge::BoardState&, const judge::PanelPixels&, cv::Mat& image,
            Clock::time_point& timestamp) override {
    // Timed waits allow SIGINT/SIGTERM to unwind and restore camera settings,
    // even when no frame arrives (device missing, triggered mode, or disconnect).
    while (!stop_requested) {
      if (camera_.read_for(image, timestamp, std::chrono::milliseconds(100))) break;
      if (idle_ && !idle_()) return false;
    }
    if (stop_requested || image.empty()) return false;
    if (image.channels() == 1) cv::cvtColor(image, image, cv::COLOR_GRAY2BGR);
    return true;
  }

 private:
  hikrobot_camera::HikRobotCamera camera_;
  std::function<bool()> idle_;
};
#endif

std::unique_ptr<ImageSource> make_source(const Options& options,
                                        const std::function<bool()>& idle) {
  (void)idle;  // Used by the HikRobot build while waiting for a frame.
  if (options.source == "synthetic") return std::make_unique<SyntheticSource>(options.dynamic_board);
  if (options.source == "video") return std::make_unique<VideoSource>(options.video_path);
#ifdef ENABLE_HIKROBOT
  if (options.source == "hikrobot") {
    return std::make_unique<HikRobotSource>(options.exposure_ms, options.gain, options.vid_pid, idle);
  }
#else
  if (options.source == "hikrobot") {
    throw std::runtime_error("this binary was built without -DENABLE_HIKROBOT=ON");
  }
#endif
  throw std::invalid_argument("unsupported source: " + options.source);
}

struct PendingFrame {
  std::uint64_t id;
  judge::BoardState truth;
  Clock::time_point deadline;
};

void prepare_runtime_files(const std::string& directory) {
  std::filesystem::create_directories(directory);
  for (const char* name : {"predictions.csv", "commands.txt"}) {
    const auto path = std::filesystem::path(directory) / name;
    // Start with empty channels before publishing the shared-memory name.
    std::ofstream file(path, std::ios::trunc);
    file.close();
    if (!file) throw std::runtime_error("cannot initialize runtime file: " + path.string());
  }
  std::filesystem::remove(std::filesystem::path(directory) / "results.csv");
  std::filesystem::remove(std::filesystem::path(directory) / "door_events.csv");
}

class Runtime {
 public:
  Runtime(const Options& options, const judge::DoorConfig& door_config,
          judge::UartBoardController* door_uart, Clock::time_point match_deadline)
      : options_(options),
        predictions_(options.runtime_dir + "/predictions.csv"),
        commands_(options.runtime_dir + "/commands.txt"),
        publisher_(options.shm_name, judge::kDefaultMaxFrameBytes),
        door_config_(door_config),
        door_uart_(door_uart),
        match_deadline_(match_deadline) {}

  ~Runtime() {
    if (door_close_at_) {
      try {
        finish_door();
      } catch (const std::exception& error) {
        std::cerr << "door shutdown: " << error.what() << '\n';
      }
    }
  }

  void service_door() {
    if (!door_close_at_) return;
    const auto now = Clock::now();
    if (now >= *door_close_at_ && now < match_deadline_) finish_door();
  }

  void finish_door() {
    if (!door_close_at_) return;
    if (!door_uart_->set_servo_angle(door_config_.close_angle_tenths)) {
      throw std::runtime_error("door close command was not acknowledged");
    }
    door_close_at_.reset();
    if (!options_.quiet) std::cout << "[door servo] action=close ack=OK\n" << std::flush;
  }

  bool finish_match(bool time_limit_reached) {
    if (!time_limit_reached || stop_requested || !door_uart_) {
      finish_door();
      return true;
    }

    // At the time limit, opening is the final target. A lost ACK must not
    // cause shutdown to send a conflicting close command.
    door_close_at_.reset();
    if (!door_uart_->set_servo_angle(door_config_.open_angle_tenths)) {
      std::cerr << "door: opening at the match time limit was not acknowledged\n";
      return false;
    }
    if (!options_.quiet) {
      std::cout << "[door servo] action=open reason=time_limit ack=OK\n" << std::flush;
    }
    return true;
  }

  void publish(std::uint64_t id, Clock::time_point timestamp, const cv::Mat& image,
               const judge::BoardState& truth) {
    const auto timestamp_ns = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(timestamp.time_since_epoch()).count());
    publisher_.publish(id, timestamp_ns, image);
    pending_.push_back({id, truth, std::min(match_deadline_,
        Clock::now() + std::chrono::milliseconds(options_.prediction_timeout_ms))});
    poll(false);
  }

  void poll(bool draining) {
    service_door();
    if (!pending_.empty()) {
      // Answers are only eligible while their frame has been published and is
      // still awaiting judgment. This rejects advance guesses and late writes.
      predictions_.poll(pending_.front().id, pending_.back().id);
    }
    while (!pending_.empty()) {
      auto prediction = predictions_.take(pending_.front().id);
      if (!prediction && Clock::now() < pending_.front().deadline) break;
      evaluate(pending_.front(), prediction);
      pending_.pop_front();
    }
    if (!draining && !stop_requested) handle_door_requests();
  }

  void drain() {
    while (!pending_.empty()) {
      poll(true);
      if (!pending_.empty()) {
        std::this_thread::sleep_until(std::min(
            pending_.front().deadline, Clock::now() + std::chrono::milliseconds(2)));
      }
    }
  }

  const judge::Scorer& scorer() const { return scorer_; }
  std::uint64_t answered_frames() const { return answered_frames_; }
  std::uint64_t malformed_lines() const { return predictions_.malformed_lines(); }
  std::uint64_t out_of_range_lines() const { return predictions_.out_of_range_lines(); }

 private:
  void evaluate(const PendingFrame& frame,
                const std::optional<judge::BoardState>& prediction) {
    const bool correct = prediction && prediction->color == frame.truth.color &&
                         prediction->digit == frame.truth.digit;
    if (prediction) ++answered_frames_;
    const auto update = scorer_.record(correct);
    if (options_.quiet) return;
    std::cout << "[frame " << frame.id << "] truth=" << frame.truth.color << '/'
              << frame.truth.digit << " answer=";
    if (prediction) {
      std::cout << prediction->color << '/' << prediction->digit;
    } else {
      std::cout << "MISSING";
    }
    std::cout << " result=" << (correct ? "CORRECT" : "WRONG")
              << " points=" << update.points
              << " consecutive_correct=" << update.consecutive_correct
              << " door_credits=" << update.door_credits;
    if (update.point_awarded) {
      std::cout << " point=+1 scoring_window=" << update.window_start_frame << '-'
                << update.window_end_frame << " window_correct="
                << update.window_correct << "/60";
    }
    if (update.door_credit_awarded) std::cout << " door_credit=+1";
    std::cout << '\n' << std::flush;
  }

  void handle_door_requests() {
    if (Clock::now() >= match_deadline_) return;
    for (std::uint32_t i = commands_.poll_open_requests();
         i > 0 && !stop_requested && Clock::now() < match_deadline_; --i) {
      const char* result = "DENIED";
      bool open_failed = false;
      if (scorer_.door_credits() != 0) {
        if (!door_uart_) {
          scorer_.use_door_credit();
          result = "GRANTED";
        } else if (door_close_at_) {
          result = "BUSY";
        } else {
          // A missing ACK can mean the board moved the servo but lost the
          // reply. Arm cleanup before sending the open command.
          door_close_at_ = Clock::now();
          if (door_uart_->set_servo_angle(door_config_.open_angle_tenths)) {
            door_close_at_ = Clock::now() + std::chrono::milliseconds(door_config_.hold_ms);
            scorer_.use_door_credit();
            result = "GRANTED";
          } else {
            result = "ERROR";
            open_failed = true;
          }
        }
      }
      if (!options_.quiet) {
        std::cout << "[door " << door_request_index_++ << "] result=" << result
                  << " remaining_credits=" << scorer_.door_credits() << '\n'
                  << std::flush;
      }
      if (open_failed) finish_door();
    }
  }

  const Options& options_;
  judge::PredictionReader predictions_;
  judge::CommandReader commands_;
  judge::FramePublisher publisher_;
  judge::Scorer scorer_;
  std::deque<PendingFrame> pending_;
  std::uint64_t answered_frames_ = 0;
  std::uint64_t door_request_index_ = 0;
  judge::DoorConfig door_config_;
  judge::UartBoardController* door_uart_;
  Clock::time_point match_deadline_;
  std::optional<Clock::time_point> door_close_at_;
};

}  // namespace

int main(int argc, char** argv) {
  try {
    Options options = parse_options(argc, argv);
    const judge::JudgeConfig config = judge::load_config(options.config_path);
    apply_config(options, config);
    std::signal(SIGINT, request_stop);
    std::signal(SIGTERM, request_stop);
    std::unique_ptr<judge::VideoRecorder> recorder;
    if (!options.record_video_path.empty()) {
      recorder = std::make_unique<judge::VideoRecorder>(
          options.record_video_path, options.fps, options.verbose);
    }
    std::unique_ptr<judge::RecordPreview> preview;
    if (!options.record_preview_dir.empty()) {
      preview = std::make_unique<judge::RecordPreview>(
          options.record_preview_dir, options.fps, options.verbose);
    }
    const std::uint32_t seed = options.seed.value_or(std::random_device{}());
    const auto match_deadline = Clock::now() + std::chrono::seconds(config.duration_seconds);
    const auto match_running = [&] { return !stop_requested && Clock::now() < match_deadline; };
    Runtime* active_runtime = nullptr;
    auto source = make_source(options, [&] {
      if (!match_running()) return false;
      if (active_runtime) active_runtime->poll(false);
      return !preview || preview->poll();
    });
    std::unique_ptr<judge::BoardController> board_controller;
    judge::UartBoardController* door_uart = nullptr;
    if (options.board_controller == "uart") {
      auto uart = std::make_unique<judge::UartBoardController>(config.uart, options.verbose);
      if (config.door.enabled) {
        if (!uart->set_servo_angle(config.door.close_angle_tenths)) {
          throw std::runtime_error("door initialization was not acknowledged");
        }
        door_uart = uart.get();
      }
      board_controller = std::move(uart);
    } else {
      board_controller = std::make_unique<judge::ConsoleBoardController>(options.verbose);
    }
    judge::BoardSequence board_sequence(options.state_min_frames,
                                        options.state_max_frames, seed);
    judge::BoardMotion motion(seed);
    judge::BoardNoise noise(seed);
    judge::NoisePixels flips{};
    judge::BoardImage displayed{};
    prepare_runtime_files(options.runtime_dir);
    Runtime runtime(options, config.door, door_uart, match_deadline);
    active_runtime = &runtime;
    if (options.verbose) {
      std::cout << "config=" << options.config_path
                << " duration_seconds=" << config.duration_seconds
                << " state_duration_seconds=" << config.state_min_seconds << ".."
                << config.state_max_seconds << " effective_frames="
                << options.state_min_frames << ".." << options.state_max_frames
                << " board_response_delay_ms=" << options.board_response_delay_ms
                << " uart_protocol_ready="
                << (config.uart.protocol_ready ? "yes" : "no")
                << " image_source=" << options.source << '\n'
                << "board_display=" << (options.dynamic_board ? "dynamic" : "quadrants") << '\n'
                << "door_mode=" << (door_uart ? "servo" : "logic-only") << '\n'
                << (!config.uart.protocol_ready
                        ? "UART disabled: using console board and synthetic source unless explicitly overridden\n"
                        : "")
                << "board_sequence_seed=" << seed
                << " color_map=0:red,1:blue"
                << (options.dynamic_board ? " geometry_log=glyph:x,y,widthxheight\n"
                    : " position_map=0:top-left,1:top-right,2:bottom-left,3:bottom-right\n")
                << (options.board_controller == "console"
                        ? "warning: board controller is console-only; no physical UART command is sent\n"
                        : "board controller: UART physical commands enabled\n")
                << ((options.board_controller == "uart" && options.source == "synthetic")
                        ? "warning: UART board is active but image_source=synthetic; contestants will not receive camera frames\n"
                        : "")
                << std::flush;
    }
    const auto interval = std::chrono::nanoseconds(1'000'000'000LL / options.fps);
    auto next_frame_time = Clock::now();
    std::uint64_t frame_id = 0;

    while (match_running() && (options.max_frames == 0 || frame_id < options.max_frames)) {
      runtime.service_door();
      if (preview && !preview->poll()) break;
      if (options.dynamic_board) {
        // Avoid a burst of position commands when a previous frame ran late.
        next_frame_time = std::max(next_frame_time, Clock::now());
      }
      const bool state_changed = board_sequence.update(frame_id);
      if (state_changed) {
        if (options.dynamic_board) motion.next_state();
        flips = noise.next(config.uart.panel, board_sequence.current(),
                           options.dynamic_board ? &motion : nullptr);
      }
      Clock::time_point command_ready_at{};
      if (state_changed || options.dynamic_board) {
        std::optional<judge::GlyphPlacement> glyph;
        if (options.dynamic_board) {
          glyph = motion.at(static_cast<double>(frame_id) / options.fps);
        }
        auto image = judge::render_board(config.uart.panel, board_sequence.current(),
                                         flips, glyph);
        if (state_changed || image.pixels != displayed.pixels) {
          if (!match_running()) break;
          if (!board_controller->apply(board_sequence.current(), frame_id, image)) {
            throw std::runtime_error("board command failed before frame " +
                                     std::to_string(frame_id));
          }
          displayed = std::move(image);
          command_ready_at = Clock::now();
        }
      }
      if (state_changed) {
        if (options.board_controller == "uart") {
          command_ready_at +=
              std::chrono::milliseconds(options.board_response_delay_ms);
        }
        if (options.realtime) {
          next_frame_time = std::max(next_frame_time, command_ready_at);
        }
        const auto wait_until = std::min(command_ready_at, match_deadline);
        if (preview || door_uart) {
          bool preview_open = true;
          while (!stop_requested && preview_open && Clock::now() < wait_until) {
            runtime.poll(false);
            preview_open = !preview || preview->poll();
            if (preview_open) {
              std::this_thread::sleep_until(std::min(wait_until,
                  Clock::now() + std::chrono::milliseconds(10)));
            }
          }
          if (stop_requested || !preview_open) break;
        } else {
          std::this_thread::sleep_until(wait_until);
        }
      }
      cv::Mat image;
      Clock::time_point timestamp;
      do {
        if (!match_running() ||
            !source->read(board_sequence.current(), displayed.pixels, image, timestamp)) {
          image.release();
          break;
        }
      } while (timestamp < command_ready_at);
      if (image.empty() || !match_running()) break;
      runtime.publish(frame_id++, timestamp, image, board_sequence.current());
      if (recorder) recorder->write(image);
      if (preview) preview->write(image, frame_id - 1);
      if (options.realtime) {
        next_frame_time += interval;
        std::this_thread::sleep_until(std::min(next_frame_time, match_deadline));
      }
    }
    const bool time_limit_reached = Clock::now() >= match_deadline;
    runtime.drain();
    const bool door_ok = runtime.finish_match(time_limit_reached);
    if (recorder) recorder->finish();
    if (preview) preview->finish();
    const auto& scorer = runtime.scorer();
    std::cout << "finished frames=" << frame_id << " points=" << scorer.points()
              << " correct_frames=" << scorer.correct_frames()
              << " answered_frames=" << runtime.answered_frames()
              << " missing_frames=" << frame_id - runtime.answered_frames()
              << " door_credits_earned=" << scorer.door_credits_earned()
              << " door_credits_used=" << scorer.door_credits_used()
              << " door_credits=" << scorer.door_credits()
              << " malformed_predictions=" << runtime.malformed_lines()
              << " early_or_late_predictions=" << runtime.out_of_range_lines()
              << " time_limit_reached=" << (time_limit_reached ? "yes" : "no")
              << " seed=" << seed << '\n';
    return door_ok ? 0 : 1;
  } catch (const std::exception& error) {
    std::cerr << "fatal: " << error.what() << '\n';
    return 1;
  }
}
