#include "judge/record_preview.hpp"

// Exercise the actual CLI/main loop with Qt events, without opening hardware.
#define main vision_judge_entry_for_preview_test
#include "../src/main.cpp"
#undef main

#include <cassert>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>

#include <QApplication>
#include <QGraphicsView>
#include <QPixmap>
#include <QTest>
#include <QTimer>
#include <QWidget>
#include <opencv2/highgui.hpp>
#include <opencv2/videoio.hpp>

namespace {
QWidget* window() {
  for (QWidget* candidate : QApplication::topLevelWidgets()) {
    if (candidate->windowTitle().toStdString() == judge::RecordPreview::kWindowName) {
      return candidate;
    }
  }
  throw std::runtime_error("HighGUI Qt window not found");
}

QWidget* viewport() {
  for (QWidget* candidate : window()->findChildren<QWidget*>()) {
    if (auto* view = qobject_cast<QGraphicsView*>(candidate)) return view->viewport();
  }
  throw std::runtime_error("HighGUI Qt image viewport not found");
}

void send_click(int image_x, int image_y) {
  const auto rectangle = cv::getWindowImageRect(judge::RecordPreview::kWindowName);
  const QPoint global(rectangle.x + image_x * rectangle.width / 960,
                      rectangle.y + image_y * rectangle.height / 710);
  auto* target = viewport();
  QTest::mouseClick(target, Qt::LeftButton, Qt::NoModifier, target->mapFromGlobal(global));
}

void click(judge::RecordPreview& preview, int image_x, int image_y) {
  send_click(image_x, image_y);
  assert(preview.poll());
}

void key(judge::RecordPreview& preview, Qt::Key code) {
  QTest::keyClick(window(), code);
  assert(preview.poll());
}

void verify_clip(const std::filesystem::path& path, int count, bool red) {
  cv::VideoCapture input(path.string());
  assert(input.isOpened());
  assert(std::abs(input.get(cv::CAP_PROP_FPS) - 30) < 0.01);
  cv::Mat frame;
  int frames = 0;
  while (input.read(frame)) {
    assert(frame.size() == cv::Size(640, 480));  // Not the 960x710 preview canvas.
    cv::Scalar mean, deviation;
    cv::meanStdDev(frame, mean, deviation);
    assert(std::abs(mean[red ? 2 : 0] - 200) < 10);
    assert(mean[red ? 0 : 2] < 10 && mean[1] < 10);
    // Any button, text or status copied into the video would break uniformity.
    assert(deviation[0] < 2 && deviation[1] < 2 && deviation[2] < 2);
    ++frames;
  }
  assert(frames == count);
}

void verify_cli(const std::filesystem::path& root, const std::string& config, bool screenshot,
                int exit_signal = 0, bool dynamic_board = false) {
  stop_requested = 0;  // Each in-process CLI invocation starts with fresh signal state.
  const std::string suffix = dynamic_board ? "-dynamic"
      : exit_signal ? "-signal-" + std::to_string(exit_signal) : "";
  const auto clips = root / ("cli-clips" + suffix);
  std::filesystem::create_directory(clips);
  std::vector<std::string> arguments = {
      "vision_judge", "--config", config, "--board-controller", "console",
      "--source", "synthetic", "--record-preview", clips.string(),
      "--runtime-dir", (root / ("cli-runtime" + suffix)).string(), "--shm-name",
      "/judge_preview_cli_" + std::to_string(::getpid()), "--max-frames", "120",
      "--prediction-timeout-ms", "0", "--seed", "123"};
  if (dynamic_board) arguments.push_back("--dynamic-board");
  std::vector<char*> argv;
  for (auto& argument : arguments) argv.push_back(argument.data());
  QTimer timer;
  int tick = 0;
  QObject::connect(&timer, &QTimer::timeout, [&] {
    ++tick;
    if (tick == 2 || tick == 9) send_click(100, 575);
    if (tick == 4 && screenshot) {
      const auto name = dynamic_board ? "dynamic-preview.png" : "synthetic-preview.png";
      assert(window()->grab().save(QString::fromStdString((root / name).string())));
    }
    if (tick == 6) send_click(280, 575);
    if (tick == 13) {
      timer.stop();
      if (exit_signal) std::raise(exit_signal);
      else window()->close();
    }
  });
  timer.start(80);
  assert(vision_judge_entry_for_preview_test(static_cast<int>(argv.size()), argv.data()) == 0);
  timer.stop();
  assert(tick == 13);  // Window-close or signal, not max-frames, ended the CLI.
  int clips_found = 0;
  std::set<std::string> lit_masks;
  for (const auto& entry : std::filesystem::directory_iterator(clips)) {
    cv::VideoCapture input(entry.path().string());
    assert(input.isOpened());
    cv::Mat frame;
    int count = 0;
    while (input.read(frame)) {
      assert(frame.size() == cv::Size(640, 480));
      const auto corner = frame.at<cv::Vec3b>(470, 10);
      for (int channel = 0; channel < 3; ++channel) {
        assert(std::abs(corner[channel] - (dynamic_board ? 0 : 28)) < 10);
      }
      if (dynamic_board) {
        std::string lit;
        for (int row = 0; row < 16; ++row) {
          for (int col = 0; col < 16; ++col) {
            const auto led = frame.at<cv::Vec3b>(52 + 25 * row, 132 + 25 * col);
            lit += (led[0] > 100 || led[2] > 100) ? '1' : '0';
          }
        }
        assert(lit.find('1') != std::string::npos);
        lit_masks.insert(std::move(lit));
      } else {
        const auto color = frame.at<cv::Vec3b>(70, 150);
        assert(color[2] > 150 || color[0] > 150);
      }
      ++count;
    }
    assert(count >= 2);
    ++clips_found;
  }
  assert(clips_found == 2);
  if (dynamic_board) assert(lit_masks.size() >= 2);
}
}  // namespace

int main(int argc, char** argv) {
  char temporary[] = "/tmp/judge-record-preview-test.XXXXXX";
  assert(::mkdtemp(temporary));
  assert(argc >= 2);  // Configuration path supplied by CTest.
  const bool keep_artifacts = argc > 2;
  const std::filesystem::path root = keep_artifacts ? argv[2] : temporary;
  assert(std::filesystem::is_directory(root) && std::filesystem::is_empty(root));
  const cv::Mat red(480, 640, CV_8UC3, cv::Scalar(0, 0, 200));
  const cv::Mat green(480, 640, CV_8UC3, cv::Scalar(0, 200, 0));
  const cv::Mat blue(480, 640, CV_8UC3, cv::Scalar(200, 0, 0));
  {
    judge::RecordPreview preview(root, 30);
    for (int frame = 0; frame < 3; ++frame) {
      assert(preview.poll());
      preview.write(green, frame);
    }
    assert(std::filesystem::is_empty(root));  // Preview alone creates nothing.
    // Shrink and stretch the native window; mouse input must still map to the
    // fixed canvas coordinates even with aspect-ratio letterboxing.
    cv::resizeWindow(judge::RecordPreview::kWindowName, 720, 500);
    assert(preview.poll());
    click(preview, 100, 575);
    assert(std::filesystem::is_empty(root));  // Armed, still no image written.
    preview.write(red, 10);
    preview.write(red, 11);
    assert(preview.poll());
    if (keep_artifacts) {
      assert(window()->grab().save(QString::fromStdString((root / "preview-rec.png").string())));
    }
    click(preview, 280, 575);
    verify_clip(root / "clip_000001.avi", 2, true);  // Stop finalized immediately.
    for (int frame = 20; frame < 25; ++frame) {
      preview.write(green, frame);
      assert(preview.poll());
    }
    key(preview, Qt::Key_R);
    preview.write(blue, 30);
    preview.write(blue, 31);
    preview.write(blue, 32);
    key(preview, Qt::Key_S);
    verify_clip(root / "clip_000002.avi", 3, false);  // No green gap frames.
    key(preview, Qt::Key_R);
    preview.write(blue, 40);
    window()->close();
    assert(!preview.poll());
    verify_clip(root / "clip_000003.avi", 1, false);  // Window-close saves active clip.
  }
  assert(cv::norm(red, cv::Mat(red.size(), red.type(), cv::Scalar(0, 0, 200)), cv::NORM_INF) == 0);
  assert(cv::norm(blue, cv::Mat(blue.size(), blue.type(), cv::Scalar(200, 0, 0)), cv::NORM_INF) == 0);
  {
    // A fresh session skips old names instead of overwriting the first clip.
    judge::RecordPreview preview(root, 30);
    assert(preview.poll());
    key(preview, Qt::Key_R);
    preview.write(red, 50);
    QTest::keyClick(window(), Qt::Key_Escape);
    assert(!preview.poll());
    verify_clip(root / "clip_000004.avi", 1, true);
    verify_clip(root / "clip_000001.avi", 2, true);
  }
  {
    std::filesystem::create_directory(root / "preview-only");
    judge::RecordPreview preview(root / "preview-only", 30);
    assert(preview.poll());
    // Start then stop while waiting for a camera: no empty AVI should appear.
    key(preview, Qt::Key_R);
    key(preview, Qt::Key_S);
    preview.finish();
    assert(std::filesystem::is_empty(root / "preview-only"));
  }
  verify_cli(root, argv[1], keep_artifacts);
  verify_cli(root, argv[1], false, SIGINT);
  verify_cli(root, argv[1], false, SIGTERM);
  verify_cli(root, argv[1], keep_artifacts, 0, true);
  if (!keep_artifacts) std::filesystem::remove_all(root);
  else std::cout << "GUI test artifacts: " << root << '\n';
  if (keep_artifacts) std::filesystem::remove(temporary);
  std::cout << "PASS: real Qt mouse/keyboard, scaled buttons, preview only, independent clips, gap excluded, window-close/Esc/SIGINT/SIGTERM\n";
}
