# 选手程序模板

这个目录是选手识别程序的独立工程。选手可以直接修改 `src/main.cpp`，也可以把自己的多个源文件、OpenCV 模块、海康相机封装和其他依赖放进这里，并按自己的需要重写 `CMakeLists.txt`。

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

裁判先创建 POSIX 共享内存 `/school_vision_frame`，选手程序读取其中的稳定 BGR8 图像。裁判启动脚本会把答案文件路径作为选手程序的第一个参数传入。每处理一帧，追加并 flush 一行：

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

当前识别程序先从工作目录的 `templates/` 加载模板，再连接裁判。目录中需要数字 0–9 各至少一张 64×64 的 PNG，例如 `0.png` 或 `0_01.png`。将原始模板放在 `contestant_program/templates/`，从 `judge_program/` 执行以下命令。模板若存放在其他位置，将 `CONTESTANT_CWD` 指向 `templates/` 的上一级。

```bash
CONTESTANT_CWD=./contestant_program \
  ./scripts/run_match.sh ./contestant_program/build/contestant_example \
  --board-controller console --source synthetic --max-frames 300 --seed 123
```

上面是纯软件合成图联调。使用真实灯板和海康相机时，不要保留 `--source synthetic`，应执行：

```bash
CONTESTANT_CWD=./contestant_program \
  ./scripts/run_match.sh ./contestant_program/build/contestant_example \
  --source hikrobot --max-frames 300 --seed 123
```

当 `config.yaml` 中 `uart.protocol_ready: 1` 时，省略 `--source hikrobot` 也会默认选择海康相机。启动后必须检查裁判日志包含 `image_source=hikrobot`；如果显示 `image_source=synthetic`，说明命令行仍显式选择了合成图。
