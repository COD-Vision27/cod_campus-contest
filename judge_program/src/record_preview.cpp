#include "judge/record_preview.hpp"

#include <algorithm>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <system_error>

#include <opencv2/highgui.hpp>
#include <opencv2/imgproc.hpp>

namespace judge {
namespace {
constexpr int kWidth = 960;
constexpr int kImageHeight = 540;
constexpr int kHeight = 710;
const cv::Rect kStart(20, 552, 170, 48);
const cv::Rect kStop(210, 552, 170, 48);
const cv::Rect kQuit(400, 552, 170, 48);

std::string ascii_tail(const std::string& text, std::size_t length = 108) {
  std::string result = text;
  // Hershey fonts cannot render UTF-8; the terminal always prints full paths.
  for (char& ch : result) {
    if (static_cast<unsigned char>(ch) >= 128 || ch < 32) ch = '?';
  }
  if (result.size() > length) result = "..." + result.substr(result.size() - length + 3);
  return result;
}
}  // namespace

RecordPreview::RecordPreview(const std::filesystem::path& directory, double fps, bool verbose)
    : directory_(std::filesystem::absolute(directory)), fps_(fps), verbose_(verbose) {
  if (directory.empty() || !std::filesystem::is_directory(directory_)) {
    throw std::invalid_argument("--record-preview requires an existing output directory");
  }
  if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY") &&
      !std::getenv("QT_QPA_PLATFORM")) {
    throw std::runtime_error("--record-preview requires a working desktop display; use --record-video for headless recording");
  }
  // Limit implicit Qt desktop auto-scaling before HighGUI creates QApplication.
  // Explicit user overrides still win; resizing remains available.
  ::setenv("QT_AUTO_SCREEN_SCALE_FACTOR", "0", 0);
  ::setenv("QT_ENABLE_HIGHDPI_SCALING", "0", 0);
  ::setenv("QT_SCALE_FACTOR", "1", 0);
  cv::namedWindow(kWindowName, cv::WINDOW_NORMAL | cv::WINDOW_KEEPRATIO | cv::WINDOW_GUI_NORMAL);
  window_open_ = true;
  try {
    cv::setMouseCallback(kWindowName, mouse_callback, this);
    draw();
    cv::resizeWindow(kWindowName, kWidth, kHeight);
    if (verbose_) {
      std::cout << "[preview] ready directory=" << directory_
                << " Start/R=record Stop/S=save Esc/Q=quit; no recording started\n"
                << std::flush;
    }
  } catch (...) {
    cv::destroyWindow(kWindowName);
    window_open_ = false;
    throw;
  }
}

RecordPreview::~RecordPreview() {
  finish();
  if (window_open_) {
    try { cv::destroyWindow(kWindowName); } catch (const cv::Exception&) {}
  }
}

void RecordPreview::mouse_callback(int event, int x, int y, int, void* context) {
  if (event != cv::EVENT_LBUTTONUP) return;
  auto& self = *static_cast<RecordPreview*>(context);
  // HighGUI supplies image coordinates, undoing WINDOW_NORMAL scaling and
  // letterboxing. Hit boxes match the fixed canvas, not screen/window pixels.
  if (kStart.contains({x, y})) self.actions_.push_back(Action::Start);
  else if (kStop.contains({x, y})) self.actions_.push_back(Action::Stop);
  else if (kQuit.contains({x, y})) self.actions_.push_back(Action::Quit);
}

void RecordPreview::report_error(const std::exception& error) {
  error_ = error.what();
  std::cerr << "[preview] ERROR: " << error_ << '\n' << std::flush;
}

void RecordPreview::start_recording(std::uint64_t frame_id) {
  // No file is reserved until both Start and an actual frame have arrived.
  for (;;) {
    std::ostringstream name;
    name << "clip_" << std::setw(6) << std::setfill('0') << next_clip_++ << ".avi";
    current_path_ = directory_ / name.str();
    try {
      recorder_ = std::make_unique<VideoRecorder>(current_path_, fps_, verbose_);
      break;
    } catch (const std::system_error& error) {
      if (error.code() != std::errc::file_exists) throw;
      // Concurrent starts or old clips never overwrite each other.
    }
  }
  frames_ = 0;
  first_frame_id_ = frame_id;
  armed_ = false;
  detail_ = current_path_.string();
  if (verbose_) {
    std::cout << "[preview] clip_started path=" << current_path_
              << " first_frame_id=" << frame_id << '\n' << std::flush;
  }
}

void RecordPreview::stop_recording() {
  armed_ = false;
  if (recorder_) {
    try {
      recorder_->finish();
      status_ = "SAVED " + current_path_.filename().string() +
                " frames=" + std::to_string(frames_) + " - preview continues";
      if (verbose_) {
        std::cout << "[preview] clip_saved path=" << current_path_ << " frames=" << frames_
                  << " first_frame_id=" << first_frame_id_ << " last_frame_id="
                  << last_frame_id_ << '\n' << std::flush;
      }
    } catch (const std::exception& error) {
      report_error(error);
      status_ = "PREVIEW ONLY - recording failed; see terminal";
    }
    recorder_.reset();
  } else {
    status_ = "PREVIEW ONLY - press Start or R to record";
  }
}

void RecordPreview::finish() {
  stop_recording();
  quitting_ = true;
}

bool RecordPreview::poll() {
  if (quitting_) return false;
  const int key = cv::waitKey(1) & 0xff;
  if (key == 'r' || key == 'R') actions_.push_back(Action::Start);
  else if (key == 's' || key == 'S') actions_.push_back(Action::Stop);
  else if (key == 27 || key == 'q' || key == 'Q') actions_.push_back(Action::Quit);
  try {
    if (cv::getWindowProperty(kWindowName, cv::WND_PROP_VISIBLE) < 1) {
      actions_.push_back(Action::Quit);
    }
  } catch (const cv::Exception&) {
    actions_.push_back(Action::Quit);
  }
  while (!actions_.empty() && !quitting_) {
    const Action action = actions_.front();
    actions_.pop_front();
    if (action == Action::Start) {
      if (!recorder_ && !armed_) {
        armed_ = true;
        error_.clear();
        status_ = "ARMED - recording starts on the next available frame";
      }
    } else if (action == Action::Stop) {
      stop_recording();
    } else {
      finish();
    }
  }
  if (!quitting_) draw();
  return !quitting_;
}

void RecordPreview::write(const cv::Mat& bgr, std::uint64_t frame_id) {
  if (quitting_) return;
  if (bgr.empty() || bgr.type() != CV_8UC3) {
    throw std::invalid_argument("preview requires a non-empty CV_8UC3 BGR frame");
  }
  if (armed_ || recorder_) {
    try {
      if (armed_) start_recording(frame_id);
      recorder_->write(bgr);
      ++frames_;
      last_frame_id_ = frame_id;
    } catch (const std::exception& error) {
      report_error(error);
      stop_recording();
    }
  }
  source_size_ = bgr.size();
  const double scale = std::min(static_cast<double>(kWidth) / bgr.cols,
                                static_cast<double>(kImageHeight) / bgr.rows);
  cv::resize(bgr, video_view_, {}, scale, scale, cv::INTER_AREA);
  draw();
}

void RecordPreview::draw() {
  cv::Mat canvas(kHeight, kWidth, CV_8UC3, cv::Scalar(24, 24, 24));
  if (video_view_.empty()) {
    cv::putText(canvas, "Waiting for camera frames...", {190, 270},
                cv::FONT_HERSHEY_SIMPLEX, 0.8, {220, 220, 220}, 2);
  } else {
    video_view_.copyTo(canvas(cv::Rect((kWidth - video_view_.cols) / 2,
        (kImageHeight - video_view_.rows) / 2, video_view_.cols, video_view_.rows)));
  }
  const auto button = [&](const cv::Rect& bounds, const char* label, const cv::Scalar& color) {
    cv::rectangle(canvas, bounds, color, cv::FILLED);
    cv::putText(canvas, label, bounds.tl() + cv::Point(12, 32),
                cv::FONT_HERSHEY_SIMPLEX, 0.65, {255, 255, 255}, 2, cv::LINE_AA);
  };
  button(kStart, "Start (R)", (recorder_ || armed_) ? cv::Scalar(75, 75, 75) : cv::Scalar(45, 125, 30));
  button(kStop, "Stop (S)", (recorder_ || armed_) ? cv::Scalar(35, 35, 180) : cv::Scalar(75, 75, 75));
  button(kQuit, "Exit (Esc)", {85, 65, 45});
  cv::putText(canvas, "Video: " + std::to_string(source_size_.width) + "x" +
      std::to_string(source_size_.height) + " BGR / 30 FPS", {590, 580},
      cv::FONT_HERSHEY_SIMPLEX, 0.5, {220, 220, 220}, 1, cv::LINE_AA);
  const std::string status = recorder_ ? "REC  frames=" + std::to_string(frames_) +
      "  " + current_path_.filename().string() : status_;
  cv::putText(canvas, ascii_tail(status), {20, 628}, cv::FONT_HERSHEY_SIMPLEX,
              0.65, recorder_ ? cv::Scalar(40, 40, 255) : cv::Scalar(200, 230, 200), 2);
  cv::putText(canvas, ascii_tail(detail_.empty() ? directory_.string() : detail_),
              {20, 659}, cv::FONT_HERSHEY_SIMPLEX, 0.48, {205, 205, 205}, 1);
  cv::putText(canvas, error_.empty() ? "" : "ERROR: " + ascii_tail(error_, 100), {20, 691}, cv::FONT_HERSHEY_SIMPLEX,
              0.48, {70, 100, 255}, 1);
  cv::imshow(kWindowName, canvas);
}

}  // namespace judge
