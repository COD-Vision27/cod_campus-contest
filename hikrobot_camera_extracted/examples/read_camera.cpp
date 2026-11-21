#include "hikrobot_camera.hpp"
#include <iostream>
#include <csignal>
#include <opencv2/highgui.hpp>
namespace {
volatile std::sig_atomic_t stop_requested = 0;
void request_stop(int) { stop_requested = 1; }
}
int main() {
  std::signal(SIGINT, request_stop);
  std::signal(SIGTERM, request_stop);
  // Preserve the settings previously selected in MVS.
  hikrobot_camera::HikRobotCamera camera(-1.0, -1.0, "2bdf:0001");
  while (!stop_requested) {
    cv::Mat image;
    std::chrono::steady_clock::time_point t;
    if (!camera.read_for(image, t, std::chrono::milliseconds(100))) continue;
    std::cout << image.cols << 'x' << image.rows << " type=" << image.type()
              << " channels=" << image.channels() << '\n';
    cv::imshow("HikRobot BGR image", image);
    if (cv::waitKey(1) == 'q') break;
  }
}
