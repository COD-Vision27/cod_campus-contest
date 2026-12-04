# 选手程序接入指南

## 1. 接入边界

选手程序的职责只有：

1. 从 POSIX 共享内存读取裁判发布的 BGR 图像和 `frame_id`。
2. 对图像执行颜色和数字识别。
3. 在答案截止前将 `frame_id,color,digit` 追加到指定文件。
4. 获得开门机会后，需要开门时向命令文件追加 `open\n` 并 flush。

选手程序不负责：

- 打开海康相机。
- 生成 `frame_id`。
- 读取真值文件或串口。
- 计分。
- 修改裁判程序。

这个边界保留了 2024 年参考项目“选手只实现识别”的主体，但不再让选手代码与裁判的相机、灯板控制和计分代码编译到同一进程。旧项目的串口编码和输出格式不适用于当前比赛。

## 2. 裁判如何“载入”选手程序

当前不使用 `dlopen()`、插件或固定 C++ 函数名加载选手代码。裁判方接收的应是已编译的独立可执行程序。

有两种启动方式：

- 推荐的正式方式：使用 `scripts/run_match.sh`，将选手可执行文件作为第一个参数。
- 联调方式：打开两个终端，先手动启动 `vision_judge`，再启动选手程序。

两种方式的底层协议完全相同。

## 3. 选手可执行程序约定

建议选手程序接受一个位置参数：

```text
contestant_program OUTPUT_PREDICTIONS_PATH
```

例如：

```bash
./contestant_program /absolute/path/to/judge_program/runtime/predictions.csv
```

`scripts/run_match.sh` 会按这个约定调用选手程序。如果选手程序不支持参数，必须自行保证它固定写入同一个绝对路径，且不能直接使用该启动脚本。

选手程序需要在收到 `SIGTERM` 或裁判结束后能够退出。当前示例程序是无限循环，由启动脚本在裁判结束时终止。

## 4. 从官方示例改造

示例工程：

```text
judge_program/contestant_program/
|-- CMakeLists.txt
`-- src/main.cpp
```

它已完成：

- `shm_open` 打开 `/school_vision_frame`。
- `fstat` 获取映射大小。
- `mmap` 建立只读映射。
- 使用 `sequence` 前后一致性检查避免读到撕裂帧。
- 跳过已经处理过的 `frame_id`。
- 追加答案并每行 flush。

选手主要替换示例中的 `recognize()` 占位函数：

```cpp
Recognition recognize(const cv::Mat& bgr) {
  // Return color (0=red, 1=blue) and digit only.
  return {0, 7};
}
```

主循环已安全复制 `width`、`height`、`stride` 和像素，然后构造：

```cpp
cv::Mat image(
    static_cast<int>(header->height),
    static_cast<int>(header->width),
    CV_8UC3,
    local.data(),
    static_cast<std::size_t>(header->stride));

const Recognition recognition = recognize(image);
output << frame_id << ','
       << recognition.color << ','
       << recognition.digit << '\n';
output.flush();
```

`image` 引用局部 `std::vector` 中的像素，不引用正在变化的共享内存。识别函数返回前该内存始终有效。

## 5. 选手自己的 CMake 项目

选手可以使用自己的目录，不需要把源码复制进 `judge_program`。一个最小结构：

```text
contestant_submission/
|-- CMakeLists.txt
`-- src/main.cpp
```

`CMakeLists.txt` 示例：

```cmake
cmake_minimum_required(VERSION 3.16)
project(contestant LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(OpenCV REQUIRED COMPONENTS core imgproc highgui)

add_executable(contestant src/main.cpp)
target_include_directories(contestant PRIVATE
    /absolute/path/to/peixun/judge_program/include)
target_link_libraries(contestant PRIVATE ${OpenCV_LIBS} pthread rt)
```

选手也可以把 `include/judge/frame_protocol.hpp` 随提交复制一份，但赛前必须检查 `kFrameProtocolVersion`、`SharedFrameHeader` 大小和字段与裁判版本一致。

官方模板可直接构建：

```bash
cd judge_program
./scripts/build_contestant.sh ./contestant_program
```

`build_contestant.sh` 只调用选手目录内的 `CMakeLists.txt`。选手可以在 `contestant_program/` 中增加自己的源码、库和构建目标，或完全替换该 CMake 文件；裁判主工程不会替选手链接这些依赖。

构建：

```bash
cmake -S contestant_submission -B contestant_submission/build \
  -DCMAKE_BUILD_TYPE=Release
cmake --build contestant_submission/build -j"$(nproc)"
```

生成的 `contestant_submission/build/contestant` 就是交给裁判启动的程序。

## 6. 图像协议

共享内存默认名称：

```text
/school_vision_frame
```

布局：

```text
SharedFrameHeader（64 bytes）
BGR 像素数据（data_size bytes）
```

图像是 `CV_8UC3`，每通道为 0..255 的无符号字节，交错排列 `B0,G0,R0,B1,G1,R1,...`。通道顺序：

```cpp
const cv::Vec3b pixel = image.at<cv::Vec3b>(y, x);
const unsigned char blue  = pixel[0];  // 通道 0：蓝 B
const unsigned char green = pixel[1];  // 通道 1：绿 G
const unsigned char red   = pixel[2];  // 通道 2：红 R
```

转 HSV 时使用 `cv::COLOR_BGR2HSV`。识别模型要求 RGB 时才用 `cv::COLOR_BGR2RGB` 转换。这里的图像通道顺序与答案中的颜色编码 `0=红/1=蓝` 是两个独立概念。

必须检查：

- `magic == 0x4a46524d`
- `version == 1`
- `header_size == 64`
- `pixel_format == 1`（BGR8）
- `data_size` 不超过 mmap 中帧头后的容量
- `sequence` 前后相同且为非零偶数

不要直接持有共享内存像素指针做耗时识别，否则裁判可能在识别过程中覆盖它。必须先复制到选手自己的内存。

## 7. 答案协议

每行：

```text
frame_id,color,digit
```

例如：

```text
125,0,7
126,1,3
```

要求：

- 必须追加写入，不能每帧截断文件。
- 每行写入后必须 flush。
- `frame_id` 必须与识别图像的帧号完全相同。
- `color` 必须是整数：`0` 表示红色，`1` 表示蓝色；不接受 `red` 或 `blue` 字符串。
- `digit` 只允许 0 到 9。
- 位置由裁判控制，仅决定数字在灯板四象限中的出现位置。选手不输出位置，位置不参与评分。
- 同一 `frame_id` 的第一个答案有效，后续不能更改。
- 提前猜测未来帧和截止后补交都会被拒绝。

开门请求追加写入与 `predictions.csv` 同目录的 `commands.txt`。每个请求是一行以换行结尾的 `open`，写入后 flush。

```text
open
```

连续 450 帧内至少 430 帧识别正确即可获得一次开门额度。使用 UART 舵机时，裁判在开赛前先发送 90° 关门指令并等待成功应答。比赛期间有额度且门已关闭时，裁判收到请求就发送 180° 开门指令，收到成功应答后扣除一次。请求被拒绝或开门应答失败时，剩余额度保持原值。达到比赛时限后，裁判统一发送 180° 开门指令，门保持开启并免扣额度。

## 8. 使用启动脚本

以无相机合成源为例：

```bash
cd judge_program
./scripts/run_match.sh \
  /absolute/path/to/contestant_program \
  --source synthetic \
  --max-frames 300
```

海康相机：

```bash
JUDGE_BIN="$PWD/build-hik/vision_judge" \
./scripts/run_match.sh \
  /absolute/path/to/contestant_program \
  --source hikrobot \
  --vid-pid 2bdf:0001
```

当 `config.yaml` 中 `uart.protocol_ready: 1` 且 `build-hik/vision_judge` 已构建时，可简化为：

```bash
./scripts/run_match.sh \
  ./contestant_program/build/contestant_example \
  --vid-pid 2bdf:0001
```

联调时可加 `--verbose`，确认启动日志为 `image_source=hikrobot`。默认实时显示逐帧判定，结束时输出成绩汇总。软件测试命令里的 `--source synthetic` 是显式覆盖，实机联调时应删除或改成 `--source hikrobot`。

脚本固定使用 `judge_program/runtime`，并完成：

1. 验证裁判与选手可执行文件。
2. 启动裁判进程。
3. 等待共享内存准备好。
4. 将绝对答案路径作为第一参数启动选手程序。
5. 裁判结束后终止并回收选手进程。

## 9. 手动双终端联调

终端 A：

```bash
cd judge_program
./build/vision_judge \
  --source synthetic \
  --max-frames 300 \
  --runtime-dir runtime
```

终端 B：

```bash
cd judge_program
/absolute/path/to/contestant_program "$PWD/runtime/predictions.csv"
```

终端 A 必须先启动。裁判结束后，如果选手程序没有自动退出，在终端 B 按 `Ctrl+C`。

## 10. 赛前提交检查

- Release 模式可以从空 build 目录编译。
- 不依赖选手个人主目录中的绝对模型路径，或者提交中已包含对应资源。
- 从其他工作目录启动时仍能找到模型/配置。
- 不需要 root 权限。
- 能正确读取 BGR8，不把图像当作 RGB。
- 每帧处理时间能满足裁判的答案截止时间。
- 不重复处理同一 `frame_id`。
- 每行答案立即 flush。
- 不读取裁判灯板命令、裁判终端或其他真值来源。
- 对颜色和数字输出合法值；颜色使用 `0`（红）或 `1`（蓝）。
