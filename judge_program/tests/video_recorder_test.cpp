#include "judge/video_recorder.hpp"

#include <cassert>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include <unistd.h>

#include <opencv2/videoio.hpp>

namespace {
template <typename Function>
void expect_failure(Function function, const std::string& message) {
  bool failed = false;
  try {
    function();
  } catch (const std::exception& error) {
    failed = true;
    assert(std::string(error.what()).find(message) != std::string::npos);
  }
  assert(failed);
}

void verify_video(const std::filesystem::path& path, int expected_frames) {
  cv::VideoCapture input(path.string());
  assert(input.isOpened());
  assert(std::abs(input.get(cv::CAP_PROP_FPS) - 30.0) < 0.01);
  cv::Mat frame;
  int count = 0;
  while (input.read(frame)) {
    assert(frame.size() == cv::Size(64, 48));
    assert(frame.type() == CV_8UC3);
    const auto color = cv::mean(frame);
    const bool red = count % 2 == 0;
    assert(color[red ? 2 : 0] > 235);
    assert(color[red ? 0 : 2] < 15);
    assert(color[1] < 15);
    ++count;
  }
  assert(count == expected_frames);
}
}  // namespace

int main() {
  char directory[] = "/tmp/judge-video-recorder-test.XXXXXX";
  assert(::mkdtemp(directory));
  const std::filesystem::path root(directory);
  try {
    const cv::Mat red(48, 64, CV_8UC3, cv::Scalar(0, 0, 255));
    const cv::Mat blue(48, 64, CV_8UC3, cv::Scalar(255, 0, 0));
    const auto path = root / "red and blue.avi";
    {
      judge::VideoRecorder recorder(path, 30);
      assert(std::filesystem::file_size(path) == 0);  // First frame opens encoder.
      recorder.write(red);
      recorder.write(blue);
      recorder.finish();
      recorder.finish();
      expect_failure([&] { recorder.write(red); }, "already closed");
    }
    verify_video(path, 2);
    const auto original_size = std::filesystem::file_size(path);
    expect_failure([&] { judge::VideoRecorder recorder(path, 30); }, "never overwritten");
    assert(std::filesystem::file_size(path) == original_size);
    std::filesystem::create_symlink(path, root / "link.avi");
    expect_failure([&] { judge::VideoRecorder recorder(root / "link.avi", 30); }, "never overwritten");
    std::filesystem::create_symlink(root / "missing.avi", root / "dangling.avi");
    expect_failure([&] { judge::VideoRecorder recorder(root / "dangling.avi", 30); }, "never overwritten");
    expect_failure([&] { judge::VideoRecorder recorder(root / "bad.mp4", 30); }, ".avi");
    expect_failure([&] { judge::VideoRecorder recorder(root / "missing" / "out.avi", 30); }, "directory");
    expect_failure([&] { judge::VideoRecorder recorder(root / "fps.avi", 0); }, "frame rate");
    if (::geteuid() != 0) {
      std::filesystem::create_directory(root / "read-only");
      std::filesystem::permissions(root / "read-only", std::filesystem::perms::owner_read |
          std::filesystem::perms::owner_exec);
      expect_failure([&] { judge::VideoRecorder recorder(root / "read-only" / "out.avi", 30); },
                     "Permission denied");
      std::filesystem::permissions(root / "read-only", std::filesystem::perms::owner_all);
    }
    {
      judge::VideoRecorder recorder(root / "empty.avi", 30);
      expect_failure([&] { recorder.finish(); }, "no frames recorded");
    }
    assert(!std::filesystem::exists(root / "empty.avi"));
    {
      judge::VideoRecorder recorder(root / "validation.avi", 30);
      expect_failure([&] { recorder.write(cv::Mat()); }, "non-empty");
      expect_failure([&] { recorder.write(cv::Mat(48, 64, CV_8UC1)); }, "CV_8UC3");
      expect_failure([&] { recorder.write(cv::Mat(48, 63, CV_8UC3)); }, "even width");
      recorder.write(red);
      expect_failure([&] { recorder.write(cv::Mat(50, 64, CV_8UC3)); }, "size changed");
      // Destructor must finalize the already-written frames after an error.
    }
    verify_video(root / "validation.avi", 1);
    {
      judge::VideoRecorder recorder(root / "unwind.avi", 30);
      recorder.write(red);
      // Also exercise normal scope-exit without an explicit finish().
    }
    verify_video(root / "unwind.avi", 1);
  } catch (...) {
    std::filesystem::remove_all(root);
    throw;
  }
  std::filesystem::remove_all(root);
}
