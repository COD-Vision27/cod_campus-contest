#include "hikrobot_camera.hpp"
#include <iostream>
#include <opencv2/highgui.hpp>
int main() {
  hikrobot_camera::HikRobotCamera camera(3.0, 10.0, "2bdf:0001");
  while (true) { cv::Mat image; std::chrono::steady_clock::time_point t; camera.read(image, t); if (image.empty()) break; std::cout << image.cols << 'x' << image.rows << " type=" << image.type() << " channels=" << image.channels() << '\n'; cv::imshow("HikRobot BGR image", image); if (cv::waitKey(1) == 'q') break; }
}
