# 校赛视觉识别裁判系统

裁判控制 16×16 灯板上的红蓝数字，将海康相机或合成源的 BGR 图像发布到共享内存，按帧核对选手答案。选手只需识别颜色和数字。

## 目录

1. [项目结构](#1-项目结构)
2. [运行前准备](#2-运行前准备)
3. [编译](#3-编译)
4. [联调与比赛](#4-联调与比赛)
5. [评分与开门](#5-评分与开门)
6. [接入选手程序](#6-接入选手程序)
7. [配置与常用参数](#7-配置与常用参数)
8. [预览录像与测试](#8-预览录像与测试)
9. [排查问题](#9-排查问题)
10. [硬件接口与二次开发](#10-硬件接口与二次开发)

## 1. 项目结构

```text
peixun/
├── README.md                             项目手册
├── judge_program/
│   ├── CMakeLists.txt                    裁判、串口工具与测试
│   ├── config.yaml                       比赛时间、灯板、舵机和串口配置
│   ├── src/                              取图、发布、评分、串口和录像
│   ├── include/judge/frame_protocol.hpp   选手读取共享内存所用的头文件
│   ├── contestant_program/               独立选手工程，入口为 src/main.cpp
│   ├── scripts/
│   │   ├── build_contestant.sh            用选手自己的 CMakeLists.txt 构建
│   │   └── run_match.sh                   先启动裁判，再启动选手程序
│   ├── tools/board_uart_test.cpp           实体灯板与舵机测试
│   ├── tests/                            评分、文件、串口、开门、相机和录像测试
│   └── runtime/                          运行时生成的答案与命令通道
├── hikrobot_camera_extracted/             相机封装、MVS SDK 和读取示例
└── 2024-algorithm-group-training/         2024 年算法培训资料
```

以下命令均从仓库内的 `judge_program/` 执行。首次打开仓库时，先运行 `cd judge_program`。裁判和选手的构建目录各自独立。

## 2. 运行前准备

**软件环境**为 Linux、CMake 3.16 或以上、C++17 编译器和 OpenCV 开发包。Ubuntu/Debian 可安装：

```bash
sudo apt install build-essential cmake pkg-config libopencv-dev usbutils
```

运行自动化测试可另装 `python3`、`ffmpeg` 和 `qtbase5-dev`。预览窗口需要可用桌面环境。通过海康相机运行时，使用与主机架构匹配的 MVS SDK 库，仓库提供 `amd64` 和 `arm64` 两组。

**实机准备**

1. 接上海康 USB 相机和灯板，确认 16×16 灯板完整入镜，对焦并在 MVS 中核对曝光、增益、白平衡。关闭占用相机的 MVS 预览。
2. 用 `lsusb` 查相机 VID:PID。本项目的海康相机示例为 `2bdf:0001`。
3. 用 `ls -l /dev/serial/by-id/` 查灯板串口。将实际端口写入 `config.yaml` 的 `uart.device`，默认是 `/dev/ttyACM0`。在 Ubuntu 上，串口权限不足时可运行 `sudo usermod -aG dialout "$USER"`，随后重新登录。
4. 确认固件支持 **776 字节灯板帧、10 字节舵机帧、9 字节应答**。同一串口一次只由一个程序使用。

## 3. 编译

**普通版**用于合成图、视频或独立串口测试：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DENABLE_HIKROBOT=OFF
cmake --build build -j"$(nproc)"
```

**海康版**用于实机比赛：

```bash
cmake -S . -B build-hik -DCMAKE_BUILD_TYPE=Release -DENABLE_HIKROBOT=ON
cmake --build build-hik -j"$(nproc)"
```

裁判文件为 `build/vision_judge` 或 `build-hik/vision_judge`。从仓库根目录打开 VS Code 时，CMake Tools 使用 `build-hik/`。在终端里更新海康版，应编译同一目录。移动仓库后，备份旧构建目录，再从新路径重新配置 CMake。

**选手示例**独立编译：

```bash
./scripts/build_contestant.sh ./contestant_program
```

产物为 `contestant_program/build/contestant_example`。当前示例从共享内存读取图像，使用代码中的数字字模识别。选手可以替换源码及自己的 `CMakeLists.txt`。

## 4. 联调与比赛

### 4.1 用合成画面检查流程

编译普通版及选手示例后，运行：

```bash
JUDGE_BIN=./build/vision_judge \
  ./scripts/run_match.sh ./contestant_program/build/contestant_example \
  --board-controller console --source synthetic --max-frames 300 --seed 123
```

此模式只用软件图像和控制台灯板。终端会实时显示真值、答案、判定、分数和剩余开门次数。300 帧结束后显示汇总。默认合成画面是移动的黑底红蓝点阵；加 `--fixed-board` 可切换到固定四象限模式。

### 4.2 接入相机和灯板

检查 [运行前准备](#2-运行前准备)，并确认 `config.yaml` 中 `uart.protocol_ready: 1` 和实际设备路径正确，然后运行：

```bash
JUDGE_BIN=./build-hik/vision_judge \
  ./scripts/run_match.sh ./contestant_program/build/contestant_example \
  --source hikrobot --vid-pid 2bdf:0001
```

将可执行文件路径替换为实际选手程序。首次联调可加 `--verbose`，核对 `image_source=hikrobot`、`ack=OK` 和 `predictions file:`。比赛按实际时间运行 4 分 15 秒。短测可加 `--max-frames 300` 提前结束本场。需要手动结束时按 **Ctrl+C**。

`run_match.sh` 默认优先使用已构建的 `build-hik/vision_judge`，其次是 `build/vision_judge`，也可用 `JUDGE_BIN` 指定。裁判先清空本场的通信文件，再分配共享内存。脚本在内存分配完成后启动选手程序，裁判结束后回收选手进程。

### 4.3 阅读终端结果

```text
[frame 23] truth=1/7 answer=1/7 result=CORRECT points=0 consecutive_correct=24 door_credits=0
```

`truth` 和 `answer` 均为“颜色/数字”，`0` 是红色，`1` 是蓝色。`WRONG` 搭配具体答案表示收到答案但判错，`answer=MISSING` 表示结算该帧时没有可采纳的答案。

最终的 `finished` 行会给出得分 `points`、答对帧 `correct_frames`、收到有效答案的帧 `answered_frames`、缺失帧 `missing_frames`、累计获得/使用/剩余开门次数、格式错误及超前/过期次数，以及实际使用的随机种子。加 `--quiet` 只显示最终汇总及错误。

## 5. 评分与开门

| 项目 | 规则 |
| --- | --- |
| 真值 | 裁判成功下发的颜色与数字。位置和字号由裁判控制。 |
| 状态时长 | 每段保持 60–90 个发布帧，在 30 FPS 下对应 2–3 秒。每段切换数字。 |
| 得 1 分 | 任意连续 60 帧内至少 50 帧的颜色与数字都正确。 |
| 得 1 次开门额度 | 任意连续 450 帧内至少 430 帧正确，即 15 秒窗口内允许最多 20 帧错误、漏答或超时。 |

两种窗口独立累计。未达标时窗口逐帧滑动，达标后用完该窗口的全部帧。移动模式每段随机选择 5×7、6×8、8×11 或 10×14 字号，字模沿双轴轨迹移动。每段固定翻转两颗灯珠，筛除能把点阵变成其他完整数字字模的组合。

启用 UART 舵机时，裁判在开赛前先发送 **90° 关门**并等待应答。比赛中，通过 `commands.txt` 追加一行 `open` 申请开门：

```bash
printf 'open\n' >> runtime/commands.txt
```

如启动时指定了 `--runtime-dir`，在该目录的 `commands.txt` 追加。每个请求占一行，保存或 flush 后生效。有额度且门已关闭时，裁判发 **180° 开门**，收到成功应答后扣一次额度，并在 **15 秒后自动发送 90° 关门**指令。额度不足、门已打开或开门指令失败时，均保留原额度。终端分别用 `GRANTED`、`DENIED`、`BUSY`、`ERROR` 报告结果。

**满 4 分 15 秒时，裁判停止发布新帧，结算已有答案，发送 180° 开门指令再退出。** 门保持打开，赛后开门免扣额度。应答失败会报告串口错误并输出比赛成绩。手动或提前结束时，裁判会关闭仍开着的门。

## 6. 接入选手程序

### 6.1 使用自己的工程

把代码放入 `contestant_program/`，按项目依赖修改它自己的 `CMakeLists.txt`，或者构建外部工程：

```bash
./scripts/build_contestant.sh /path/to/contestant-project
CONTESTANT_CWD=/path/to/contestant-project \
  JUDGE_BIN=./build-hik/vision_judge \
  ./scripts/run_match.sh /path/to/contestant-project/build/your_recognizer \
  --source hikrobot --vid-pid 2bdf:0001
```

`CONTESTANT_CWD` 用于加载相对路径下的模型和模板。选手程序的第一个参数是裁判给出的答案文件绝对路径。裁判负责采图、控制灯板、评分和舵机。选手独立运行，只读共享内存并按协议提交答案。

### 6.2 图像和答案协议

- 默认共享内存名为 `/school_vision_frame`。若自定义 `--shm-name`，选手也须读取同名对象。当前示例使用默认名称。
- 布局是 64 字节 `SharedFrameHeader`，随后是 `data_size` 字节像素。用 `width`、`height` 和 **字节数** `stride` 建立 `CV_8UC3` 图像。通道 **0=B、1=G、2=R**，转 HSV 使用 `cv::COLOR_BGR2HSV`。 [帧头定义](judge_program/include/judge/frame_protocol.hpp)
- 校验 `magic=0x4a46524d`、`version=1`、`header_size=64`、`pixel_format=1`、图像尺寸和可读容量。复制像素前后用原子 acquire 读取 `sequence`，两次必须相等且为非零偶数。只识别复制后的稳定帧。共享内存保留最新一帧。
- 向答案文件**追加**一行 `frame_id,color,digit` 后 flush。例如 `125,0,7` 表示第 125 帧识别为红色 7。颜色只接受 `0` 或 `1`，数字是 `0–9`。每帧只采纳第一条符合格式和时限的答案。位置由裁判控制。
- `runtime/predictions.csv` 与 `runtime/commands.txt` 是运行期通道。真值直接来自裁判的灯板命令，裁判在终端输出判定和成绩。

手动双终端联调时，在相同的 `judge_program/` 目录先启动裁判，再把 `runtime/predictions.csv` 传给选手。若裁判使用自定义 `--runtime-dir`，答案路径应改为对应目录。

## 7. 配置与常用参数

配置文件为 [judge_program/config.yaml](judge_program/config.yaml)。从其他目录直接运行时，用 `--config` 指定路径。

| YAML 项 | 默认值与用途 |
| --- | --- |
| `competition.frame_rate` | 30 FPS，评分窗口以发布帧为单位 |
| `competition.duration_seconds` | 255 秒（4 分 15 秒），包含等相机和灯板稳定的时间 |
| `competition.state_duration_seconds` | 2.0–3.0 秒，按 30 FPS 换算为 60–90 帧 |
| `board.controller` / `board.dynamic_board` | `uart` / `1`，使用串口灯板和整板移动 |
| `board.response_delay_ms` | 200 ms，每段首条灯板帧应答后的稳定等待 |
| `uart.protocol_ready` | 为 `1` 时默认用海康；为 `0` 时默认使用控制台灯板和合成图。显式的图像源参数优先 |
| `uart.device` / `uart.baud_rate` | `/dev/ttyACM0` / `115200`，其他默认参数为 8N1、无流控 |
| `uart.panel` | 亮度 64。固定象限模式的 5×7 字模起点为 `[1,0]`、`[9,0]`、`[1,8]`、`[9,8]` |
| `uart.ack.required` / `uart.ack.timeout_ms` | `1` / 1000 ms；当前协议要求每帧读完整应答 |
| `door.enabled` / 角度 / `door.hold_ms` | `1` / 开门 `1800`、关门 `900`（单位 0.1°）/ 比赛期间单次开门保持 15000 ms（15 秒） |

| 命令行选项 | 用途 |
| --- | --- |
| `--source synthetic\|hikrobot\|video` | 选图像源；视频另传 `--video FILE`，用于取图链路调试 |
| `--board-controller console\|uart` | 覆盖灯板控制器 |
| `--dynamic-board` / `--fixed-board` | 开启整板移动或切换为固定四象限 |
| `--seed N` / `--max-frames N` | 复现序列 / 设置联调提前结束的帧数 |
| `--prediction-timeout-ms N` | 每帧答案等待时长，默认 500 ms |
| `--runtime-dir DIR` / `--shm-name NAME` | 隔离通信文件和共享内存；使用自定义名称时双方必须一致 |
| `--exposure-ms N` / `--gain N` | 临时设置海康曝光（毫秒）及增益，正常退出恢复 |
| `--verbose` / `--quiet` | 显示额外调试信息 / 只显示最终汇总及错误 |

完整参数可运行 `./build-hik/vision_judge --help` 查看。

## 8. 预览录像与测试

**单独测试硬件。** 先退出占用串口的裁判：

```bash
./build-hik/board_uart_test
./build-hik/board_uart_test --servo-cycle
```

第一条检查灯板显示和应答。第二条执行 **90° → 180° → 90°**，前两个位置各停 2.5 秒。两条命令都可加 `--dry-run` 查看报文，也可通过 `--device` 指定端口。`--servo-cycle` 只操作舵机，`PASS` 表示三条指令均收到成功应答。

**只预览相机或手动录制。** 使用独立的通信目录：

```bash
mkdir -p recordings
capture_dir=$(mktemp -d "$PWD/recordings/check.XXXXXX")
./build-hik/vision_judge --source hikrobot --vid-pid 2bdf:0001 \
  --board-controller console --record-preview "$capture_dir" \
  --runtime-dir "$capture_dir/protocol" --shm-name "/judge_preview_${capture_dir##*.}"
```

点击 **Start** 或按 **R** 录制，点击 **Stop** 或按 **S** 保存，按 **Esc** 退出。自动录制可改用 `--record-video /path/to/new.avi`，目录需存在。录像保存发布给选手的原始 BGR 帧，格式为 AVI/MJPG、30 FPS。预览按钮和界面信息留在窗口中。两种录像选项各自使用。

**自动化测试**使用合成图、伪串口或 SDK 测试替身：

```bash
ctest --test-dir build-hik --output-on-failure
ctest --test-dir build-hik -R '^door_integration_test$' --output-on-failure
```

## 9. 排查问题

| 现象 | 检查方法 |
| --- | --- |
| 启动了旧版裁判 | 加 `--verbose` 看 `judge executable:`，随后编译该文件所属的构建目录。 |
| 选手收到合成图 | 检查 `image_source=`、`--source` 和 `uart.protocol_ready`。实机显式使用 `--source hikrobot`。 |
| 海康模式无帧 | 检查 `lsusb`、VID:PID、USB 权限和设备占用。在 MVS 中检查取流模式和像素格式。 |
| 找不到 `libMvCameraControl.so` | 用 `ldd build-hik/vision_judge` 检查依赖，按架构把 `../hikrobot_camera_extracted/sdk/lib/amd64` 或 `arm64` 对应目录加入 `LD_LIBRARY_PATH`。 |
| 开赛时串口或舵机初始化失败 | 检查 `uart.device`、读写权限、固件版本和占用。使用 `board_uart_test` 定位应答。 |
| 终端大量 `MISSING` | 用 `--verbose` 核对答案文件绝对路径，确认选手进程读取同名共享内存并按行追加、flush。终局的 `malformed_predictions` 与 `early_or_late_predictions` 可定位格式和时限问题。 |
| `WRONG` 很多但 `answered_frames` 正常 | 对比 `truth` 与 `answer`，检查取景、数字识别和 BGR 通道顺序。 |
| 编辑 `commands.txt` 后门无动作 | 检查终端开门结果、剩余额度和实际通信目录。编辑器可能保存为新文件，使用 `printf 'open\n' >> runtime/commands.txt` 直接追加。 |

在 x86_64 上，若 MVS 库未被动态链接器找到，可从 `judge_program/` 运行：

```bash
export LD_LIBRARY_PATH="$PWD/../hikrobot_camera_extracted/sdk/lib/amd64:${LD_LIBRARY_PATH:-}"
```

ARM64 主机将最后的 `amd64` 改为 `arm64`。

## 10. 硬件接口与二次开发

### 10.1 海康相机封装

相机模块可作为 CMake 子目录编译，依赖目标为 `hikrobot_camera`。海康版中，独立示例位于 `build-hik/hikrobot_camera_build/read_camera`。 [相机公开头文件](hikrobot_camera_extracted/include/hikrobot_camera.hpp) · [读取示例](hikrobot_camera_extracted/examples/read_camera.cpp)

| 接口 | 行为 |
| --- | --- |
| `HikRobotCamera(exposure_ms, gain, vid_pid)` | 构造后启动后台枚举与取流；`-1` 沿用 MVS 设置，空 VID:PID 选择第一台 USB 相机 |
| `read(image, timestamp)` | 阻塞等待图像；设备未就绪时会继续等待 |
| `read_for(image, timestamp, timeout)` | 限时等待，超时返回 `false` 并清空图像；适合需响应退出的循环 |
| `convert_frame_to_mat(raw, image)` | 转换并复制受支持的 SDK 帧；不支持的格式返回 `false` |
| 析构 | 停止取流、回收线程、恢复临时曝光和增益、释放 SDK 设备 |

常用输入包括 Bayer GR8/RG8/GB8/BG8、RGB8、BGR8 和 Mono8。彩色输出统一为 BGR，Mono8 在封装中为单通道，裁判发布前将其转为 BGR。队列保留最新帧，时间戳来自主机 `steady_clock`。扩展像素格式时，应在归还 SDK 缓冲区前复制或转换像素。正常运行沿用设备的像素格式、白平衡、ROI 和采集帧率。

### 10.2 灯板和舵机串口

当前帧格式为 `AA 55 | 负载长度 | 类型 | 负载 | CRC16 | 0D`，长度、舵机角度和 CRC 字段为小端。CRC-16/CCITT-FALSE 覆盖长度、类型与负载。灯板负载按行优先排列，单颗灯使用 **RGB** 三字节。相机图像则是 **BGR**。

| 类型 | 用途 |
| --- | --- |
| `0x01` | 768 字节 RGB 负载，整帧 776 字节 |
| `0x02` | 2 字节舵机角度，单位 0.1°，整帧 10 字节 |
| `0x80` | 1 字节状态，整帧 9 字节，状态 0 为成功 |

`UartBoardController::apply()` 发送灯板帧，`set_servo_angle()` 发送舵机帧。两者均检查完整应答。状态 1 为类型或长度错误，2 为 CRC 错误，4 为参数越界。调试时可核对底层实现和旧版协议资料。 [当前串口实现](judge_program/src/board_controller.cpp) · [逐灯协议交接原稿](readme.md) · [旧版灯效协议](SERIAL_PROTOCOL.md)
