#include <opencv2/opencv.hpp>
using namespace cv;

int main()
{
    VideoCapture cap(4);
    if (!cap.isOpened()) {
        printf("摄像头打开失败\n");
        return -1;
    }

    Mat img;
    while (true)
    {
        cap >> img;
        if (img.empty()) break;

        imshow("ts", img);

        if (waitKey(30) == 27)   // 30ms 刷新一次，按 ESC 退出
            break;
    }
    return 0;
}