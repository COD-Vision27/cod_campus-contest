#include "judge/frame_protocol.hpp"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <algorithm>
#include <filesystem>
#include <opencv2/opencv.hpp>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
using namespace cv;
using namespace std;

namespace {

struct Recognition {
  int color;
  int digit;
};

const int NW = 40;                 
const int NH = 64;
#ifndef SHUZI_TMPL_DIR
#define SHUZI_TMPL_DIR "tmpl"
#endif
const char* TMPL_DIR = SHUZI_TMPL_DIR;    
const double THRESH = 0.3;        
const int MORPH_K = 3;        
const Scalar CLO[3] = {Scalar(0, 60, 40), Scalar(156, 60, 40), Scalar(100, 60, 40)};
const Scalar CHI[3] = {Scalar(25, 255, 255), Scalar(179, 255, 255), Scalar(124, 255, 255)};
const char* COL_EN[3] = {"RED", "RED", "BLUE"}; 
struct Sample { char label; Mat img; };   
static vector<Sample> ts;

Mat chuli(Mat image)
{
    Mat gray, bright;
    cvtColor(image, gray, COLOR_BGR2GRAY);
    threshold(gray, bright, 0, 255, THRESH_BINARY | THRESH_OTSU);
    dilate(bright, bright, getStructuringElement(MORPH_RECT, Size(71, 71)));
    erode(bright, bright,  getStructuringElement(MORPH_RECT, Size(41, 41)));
    return bright;
}

vector<Sample> loadTmpl(const string& dir)
{
    vector<Sample> ts;
    if (!filesystem::is_directory(dir)) return ts;     
    vector<String> files;
    glob(dir + "/*.png", files, false);
    glob(dir + "/*.jpg", files, false);
    for (const String& p : files) {
        string base = p.substr(p.find_last_of('/') + 1);
        if (base.empty() || base[0] < '0' || base[0] > '9') continue;
        Mat g = imread(p, IMREAD_GRAYSCALE);
        if (g.empty()) continue;
        threshold(g, g, 127, 255, THRESH_BINARY);
        vector<Point> pts;
        findNonZero(g, pts);
        if (pts.empty()) continue;
        Mat roi = g(boundingRect(pts)), rs, canvas = Mat::zeros(NH, NW, CV_8U);
        double s = min((double)(NW - 4) / roi.cols, (double)(NH - 4) / roi.rows);
        resize(roi, rs, Size(), s, s, INTER_AREA);
        rs.copyTo(canvas(Rect((NW - rs.cols) / 2, (NH - rs.rows) / 2, rs.cols, rs.rows)));
        Mat f;
        canvas.convertTo(f, CV_32F, 1.0 / 255.0);
        ts.push_back({ base[0], f });
    }
    return ts;
}

vector<Rect> findChars(const Mat& bin)
{
    Mat work = bin;
    if (MORPH_K > 0)
        erode(bin, work, getStructuringElement(MORPH_RECT, Size(MORPH_K, MORPH_K)));

    vector<vector<Point>> cs;
    findContours(work, cs, RETR_EXTERNAL, CHAIN_APPROX_SIMPLE);

    const int A = (int)work.total();
    vector<Rect> boxes;
    for (auto& c : cs) {
        Rect b = boundingRect(c);
        if (b.area() < 25 || b.width < 3 || b.height < 8) continue;   // 噪点
        if (b.height > work.rows * 0.7) continue;                    
        const double real = contourArea(c);
        if (real > A * 0.25 && real / (double)(b.width * b.height) > 0.9)
            continue;                                                 
                    boxes.push_back(b);
    }
    sort(boxes.begin(), boxes.end(), [](const Rect& a, const Rect& b) { return a.x < b.x; });
    return boxes;
}


Mat normChar(const Mat& bin, const Rect& r)
{
    Mat roi = bin(r), rs, canvas = Mat::zeros(NH, NW, CV_8U);
    double s = min((double)(NW - 4) / roi.cols, (double)(NH - 4) / roi.rows);
    resize(roi, rs, Size(), s, s, INTER_AREA);
    rs.copyTo(canvas(Rect((NW - rs.cols) / 2, (NH - rs.rows) / 2, rs.cols, rs.rows)));
    Mat f;
    canvas.convertTo(f, CV_32F, 1.0 / 255.0);
    return f;
}


char matchTmpl(const Mat& q, const vector<Sample>& ts, double& best)
{
    best = -1;
    char label = '?';
    for (const Sample& t : ts) {
        Mat score;
        matchTemplate(q, t.img, score, TM_CCOEFF_NORMED);
        double v = score.at<float>(0, 0);
        if (v > best) { best = v; label = t.label; }
    }
    return label;
}

int findColors(const Mat& hsv)
{
    string en;
    for (int i = 0; i < 3; ++i) {
        Mat mask;
        inRange(hsv, CLO[i], CHI[i], mask);
        morphologyEx(mask, mask, MORPH_OPEN, getStructuringElement(MORPH_ELLIPSE, Size(5, 5)));
        if (countNonZero(mask) < mask.total() * 0.002) continue;
        if (en.find(COL_EN[i]) != string::npos) continue;
        if (!en.empty()) en += " ";
        en += COL_EN[i];
    }
    return en.find("BLUE") != string::npos ? 0 : 1;
}

Recognition recognize(const cv::Mat& image)
{
    

    Mat frame = image;
    Mat out = chuli(frame);

    char label = '?';
    double best = -1;
    for (const Rect& b : findChars(out)) {
        double score = 0;
        char c = matchTmpl(normChar(out, b), ts, score);
        if (score < THRESH) continue;                   // 认不准不输出，避免满屏 ?
        rectangle(frame, b, Scalar(0, 180, 0), 2);
        putText(frame, string(1, c), Point(b.x, max(12, b.y - 4)),
                FONT_HERSHEY_SIMPLEX, 0.6, Scalar(0, 180, 0), 2);
        if (score > best) { best = score; label = c; }
    }

    Mat hsv;
    cvtColor(frame, hsv, COLOR_BGR2HSV);
    const int digit = (label >= '0' && label <= '9') ? label - '0' : 0;
    Mat out3, show;
    cvtColor(out, out3, COLOR_GRAY2BGR);
    hconcat(frame, out3, show);
    imshow("TS", out3);   
    waitKey(1);
    return { findColors(hsv), digit };
}

}  // namespace

int main(int argc, char** argv) {
    ts = [] {
        vector<Sample> t = loadTmpl("./tmpl");
        if (t.empty()) t = loadTmpl(TMPL_DIR);
        else cout<<"YES!!!!!!|||||||!|!|++@+@#)!@)#!@)$i\n";
        if (t.empty()) t = loadTmpl(string("../../") + TMPL_DIR);
        return t;
    }();
  const std::string output_path = argc > 1 ? argv[1] : "runtime/predictions.csv";
  const int fd = shm_open(judge::kDefaultSharedMemoryName, O_RDONLY, 0);
  if (fd < 0) {
    std::cerr << "shared memory is not ready; start vision_judge first\n";
    return 1;
  }
  struct stat info {};
  if (fstat(fd, &info) != 0) return 1;
  void* mapping = mmap(nullptr, info.st_size, PROT_READ, MAP_SHARED, fd, 0);
  if (mapping == MAP_FAILED) return 1;
  const auto* header = static_cast<const judge::SharedFrameHeader*>(mapping);
  const auto* pixels = reinterpret_cast<const unsigned char*>(header + 1);
  const auto pixel_capacity = static_cast<std::size_t>(info.st_size) - sizeof(*header);
  std::ofstream output(output_path, std::ios::app);
  std::uint64_t last_frame_id = static_cast<std::uint64_t>(-1);

  while (true) {
    const std::uint64_t before = __atomic_load_n(&header->sequence, __ATOMIC_ACQUIRE);
    if ((before & 1U) || before == 0 || header->magic != judge::kFrameMagic) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      continue;
    }
    const auto frame_id = header->frame_id;
    const auto width = header->width;
    const auto height = header->height;
    const auto stride = header->stride;
    const auto data_size = header->data_size;
    if (header->version != judge::kFrameProtocolVersion ||
        header->header_size != sizeof(*header) ||
        header->pixel_format != judge::kPixelFormatBgr8 || width == 0 || height == 0 ||
        stride < width * 3U ||
        static_cast<std::uint64_t>(stride) * height != data_size ||
        data_size > pixel_capacity) {
      std::cerr << "invalid shared frame header\n";
      break;
    }
    std::vector<unsigned char> local(data_size);
    std::memcpy(local.data(), pixels, data_size);
    const std::uint64_t after = __atomic_load_n(&header->sequence, __ATOMIC_ACQUIRE);
    if (before != after || (after & 1U) || frame_id == last_frame_id) continue;
    last_frame_id = frame_id;

    cv::Mat image(static_cast<int>(height), static_cast<int>(width), CV_8UC3,
                  local.data(), static_cast<std::size_t>(stride));
    const Recognition result = recognize(image);
    output << frame_id << ',' << result.color << ',' << result.digit << '\n';
    output.flush();
  }
}
