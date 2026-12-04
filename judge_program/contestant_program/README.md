# 参考选手程序

这个独立工程包含当前选手程序 `src/main.cpp`。程序从共享内存复制 BGR 图像，定位数字和识别红蓝颜色，再用 `digit_cnn.onnx` 分类数字。

## 构建

在 `judge_program/` 目录执行：

```bash
./scripts/build_contestant.sh ./contestant_program
```

默认生成 `contestant_program/build/contestant_example`。也可以直接使用选手自己的 CMake：

```bash
cmake -S ./contestant_program -B ./contestant_program/build -DCMAKE_BUILD_TYPE=Release
cmake --build ./contestant_program/build -j"$(nproc)"
```

若选手工程不再生成名为 `contestant_example` 的目标，构建完成后把实际可执行文件路径传给 `scripts/run_match.sh` 即可。

## 接口约定

裁判先创建 POSIX 共享内存 `/school_vision_frame`，选手程序读取其中的稳定 BGR8 图像。裁判启动脚本会把答案文件路径作为选手程序的第一个参数传入。选手提交时追加并 flush 一行：

```text
frame_id,color,digit
```

颜色只能是整数 `0`（红色）或 `1`（蓝色），数字为 `0..9`。灯板位置由裁判控制，选手不需要输出位置。

输入图像为 `CV_8UC3`，通道按 **B、G、R** 排列：`pixel[0]` 是蓝色、`pixel[1]` 是绿色、`pixel[2]` 是红色，各通道范围 0..255。转 HSV 使用 `cv::COLOR_BGR2HSV`；模型要求 RGB 时才使用 `cv::COLOR_BGR2RGB`。通道编号与答案颜色编码（0 红/1 蓝）无关。

共享内存协议定义在 `../include/judge/frame_protocol.hpp`。如果选手把工程复制到其他位置，应将该头文件复制到自己的工程，或在自己的 `CMakeLists.txt` 中设置：

```bash
cmake -S . -B build \
  -DJUDGE_PROGRAM_DIR=/absolute/path/to/judge_program
```

## 联调

在 `judge_program/` 下可用合成点阵检查共享内存和答案通信。可通过 `DIGIT_ONNX` 指定模型路径：

```bash
DIGIT_ONNX="$PWD/digit_cnn.onnx" \
  ./scripts/run_match.sh ./contestant_program/build/contestant_example \
  --board-controller console --source synthetic --max-frames 300 --seed 123
```

使用海康相机和灯板联调时：

```bash
DIGIT_ONNX="$PWD/digit_cnn.onnx" \
  ./scripts/run_match.sh ./contestant_program/build/contestant_example \
  --source hikrobot --vid-pid 2bdf:0001 --max-frames 300 --seed 123
```

当 `config.yaml` 中 `uart.protocol_ready: 1` 时，省略 `--source hikrobot` 也会默认选择海康相机。联调时加 `--verbose` 可核对启动日志显示 `image_source=hikrobot`。

最终汇总中的 `answered_frames` 是裁判成功采纳答案的帧数，`missing_frames` 是缺失的帧数。逐帧日志里 `answer=1/7 result=WRONG` 表示已收到答案，判定错误。
