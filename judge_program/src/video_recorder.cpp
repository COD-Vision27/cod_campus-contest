#include "judge/video_recorder.hpp"

#include <cerrno>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <system_error>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace judge {

VideoRecorder::VideoRecorder(const std::filesystem::path& path, double fps, bool verbose)
    : path_(std::filesystem::absolute(path)), fps_(fps), verbose_(verbose) {
  if (path.empty() || path.extension() != ".avi" || path.filename() == ".avi") {
    throw std::invalid_argument("--record-video requires a new .avi file (MJPG codec)");
  }
  if (!std::isfinite(fps_) || fps_ <= 0) {
    throw std::invalid_argument("recording frame rate must be positive and finite");
  }
  if (!std::filesystem::is_directory(path_.parent_path())) {
    throw std::invalid_argument("recording parent directory must already exist: " +
                                path_.parent_path().string());
  }
  // O_EXCL also rejects existing symlinks, including dangling symlinks. Reserve
  // before opening the source/UART so invalid output never starts hardware.
  reservation_fd_ = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
  if (reservation_fd_ < 0) {
    throw std::system_error(errno, std::generic_category(),
        "cannot create recording (existing files are never overwritten): " + path_.string());
  }
  if (verbose_) {
    std::cout << "[video] enabled path=" << path_ << " codec=MJPG fps=" << fps_
              << " waiting_for_first_frame\n" << std::flush;
  }
}

VideoRecorder::~VideoRecorder() {
  if (finished_) return;
  try {
    finish();
  } catch (const std::exception& error) {
    std::cerr << "[video] close failed: " << error.what() << '\n';
  }
}

void VideoRecorder::write(const cv::Mat& bgr) {
  if (finished_) throw std::logic_error("recording is already closed");
  if (bgr.empty() || bgr.type() != CV_8UC3) {
    throw std::invalid_argument("recording requires a non-empty CV_8UC3 BGR frame");
  }
  if (bgr.cols % 2 != 0 || bgr.rows % 2 != 0) {
    throw std::invalid_argument("MJPG recording requires even width and height; refusing to crop frame");
  }
  if (writer_.isOpened() && bgr.size() != frame_size_) {
    throw std::runtime_error("recording frame size changed from " +
        std::to_string(frame_size_.width) + "x" + std::to_string(frame_size_.height) +
        " to " + std::to_string(bgr.cols) + "x" + std::to_string(bgr.rows));
  }
  try {
    if (!writer_.isOpened()) {
      frame_size_ = bgr.size();
      if (!writer_.open(path_.string(), cv::VideoWriter::fourcc('M', 'J', 'P', 'G'),
                        fps_, frame_size_, true)) {
        throw std::runtime_error("cannot open AVI/MJPG encoder for " + path_.string() +
            "; check OpenCV video backend, codec availability and output permissions");
      }
      if (verbose_) {
        std::cout << "[video] started path=" << path_ << " size=" << bgr.cols << 'x'
                  << bgr.rows << " pixel_format=BGR8\n" << std::flush;
      }
    }
    writer_.write(bgr);
    ++frames_;
  } catch (const cv::Exception& error) {
    throw std::runtime_error("AVI/MJPG encoding failed for " + path_.string() + ": " + error.what());
  }
}

void VideoRecorder::discard_empty_file() noexcept {
  struct stat reserved {}, current {};
  // Do not remove a different file if the path was replaced during the run.
  if (reservation_fd_ >= 0 && ::fstat(reservation_fd_, &reserved) == 0 &&
      ::lstat(path_.c_str(), &current) == 0 && reserved.st_dev == current.st_dev &&
      reserved.st_ino == current.st_ino) {
    if (::unlink(path_.c_str()) != 0) {
      std::cerr << "[video] cannot remove empty recording: " << path_ << '\n';
    }
  }
}

void VideoRecorder::close_reservation() noexcept {
  if (reservation_fd_ >= 0) ::close(reservation_fd_);
  reservation_fd_ = -1;
}

void VideoRecorder::finish() {
  if (finished_) return;
  try {
    writer_.release();  // Includes AVI trailer/index on normal and signal exit.
    if (frames_ == 0) {
      throw std::runtime_error("no frames recorded; recording not created: " + path_.string());
    }
    struct stat info {};
    if (::fstat(reservation_fd_, &info) != 0) {
      throw std::system_error(errno, std::generic_category(), "cannot inspect recording " + path_.string());
    }
    if (info.st_size == 0) {
      throw std::runtime_error("encoder produced an empty recording: " + path_.string());
    }
    if (::fsync(reservation_fd_) != 0) {
      throw std::system_error(errno, std::generic_category(), "cannot flush recording " + path_.string());
    }
  } catch (...) {
    if (frames_ == 0) discard_empty_file();
    close_reservation();
    finished_ = true;
    throw;
  }
  close_reservation();
  finished_ = true;
  if (verbose_) {
    std::cout << "[video] saved path=" << path_ << " frames=" << frames_
              << " fps=" << fps_ << '\n' << std::flush;
  }
}

}  // namespace judge
