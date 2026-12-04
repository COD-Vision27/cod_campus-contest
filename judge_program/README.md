# 校赛视觉裁判程序

`judge_program` 生成灯板颜色、数字和位置，在命令成功下发后采集图像，通过 POSIX 共享内存发布 BGR 帧，然后实时读取选手答案并评分。

> 裁判使用新版 16×16 逐灯 RGB 协议。实物灯板需使用匹配的逐灯固件，随附的 `vision_LED.zip` 内是旧 14 字节字符协议，无法与新版裁判通信。协议见仓库根目录的小写 [readme.md](../readme.md)。

## 1. 规则与真值

灯板状态为：

```text
color    = 0 | 1  (0=red, 1=blue)
digit    = 0..9
position = 0..3
```

位置按相机正向图像的四象限定义：

```text
+-----------+-----------+
| 0 左上    | 1 右上    |
+-----------+-----------+
| 2 左下    | 3 右下    |
+-----------+-----------+
```

- 裁判随机生成状态，默认保持 60 至 90 帧，即 30 FPS 下的 2 至 3 秒。
- 转换时先调用 `BoardController::apply()`，成功后才采集新状态的第一帧。时间戳早于命令完成时刻的相机缓存帧会被丢弃，该命令就是后续发布帧的真值。
- 任意连续 60 帧的滑动窗口中至少 50 帧颜色和数字都正确，获得 1 分。
- 已得分的 60 帧整体消耗，不与后续得分窗口重叠；未达标窗口每次滑动 1 帧。
- 任意连续 450 帧（30 FPS 下为 15 秒）中至少 430 帧正确，获得 1 次开门机会。错误、缺失和超时答案合计允许 20 帧。两个获得机会的窗口互不重叠，未达标的窗口逐帧滑动。
- 每场按实际时间运行 4 分钟，终端实时显示逐帧判定，结束时输出汇总。

位置仅由裁判控制，用来指定数字出现的象限。选手不输出位置，位置也不参与答案比较。
选手每帧只返回 `frame_id,color,digit`，颜色为整数 `0`（红色）或 `1`（蓝色）。

项目不再使用 `truth.csv`。海康相机只提供图像，真值始终来自裁判自己成功下发的命令。

## 2. 数据流

```text
BoardSequence -- 颜色/数字/位置 --> BoardController::apply()
                                             |
                             成功后成为当前真值
                                  /          \
                                 v            v
                         物理灯板         PendingFrame.truth
                             |                   ^
                             v                   |
海康相机 -> BGR 帧 -> 共享内存 -> 选手识别
                                      |
                                      v
                         runtime/predictions.csv
                                      |
                                      v
                         实时终端对比 → 结束时汇总
```

`predictions.csv` 是运行期间的选手答案通道，不是赛后报告。裁判不生成 `results.csv` 或 `door_events.csv`。

## 3. 项目结构

```text
judge_program/
|-- CMakeLists.txt
|-- Dockerfile
|-- README.md
|-- config.yaml                      状态时间和 UART 协议单一配置入口
|-- include/judge/
|   |-- board_state.hpp              颜色、数字、位置值对象
|   |-- board_controller.hpp         灯板控制抽象和随机序列
|   |-- config.hpp                   YAML 配置数据结构与加载接口
|   |-- file_protocol.hpp            答案和开门命令读取
|   |-- frame_protocol.hpp           共享内存 ABI
|   |-- frame_publisher.hpp          共享帧发布器
|   |-- video_recorder.hpp           可选 AVI/MJPG 调试录像
|   |-- record_preview.hpp           实时预览和手动分段录像界面
|   `-- scoring.hpp                  得分与开门状态机
|-- src/
|   |-- main.cpp                     参数、图像源和主循环
|   |-- board_controller.cpp         console/UART 控制器与状态生成
|   |-- config.cpp                   OpenCV FileStorage YAML 解析和校验
|   |-- file_protocol.cpp
|   |-- frame_publisher.cpp
|   |-- video_recorder.cpp           首帧初始化、独占新文件、退出封装
|   |-- record_preview.cpp           Start/Stop 按钮、快捷键和独立显示画布
|   `-- scoring.cpp
|-- contestant_program/              独立选手工程模板
|   |-- CMakeLists.txt               可替换为选手自己的构建配置
|   |-- src/main.cpp                 共享内存读取和答案输出示例
|   `-- README.md                    选手接口与构建说明
|-- examples/contestant_example.cpp  旧兼容副本，不参与裁判构建
|-- docs/CONTESTANT_INTEGRATION_ZH.md 选手接入协议
|-- scripts/run_match.sh             裁判和选手程序联合启动
|-- scripts/build_contestant.sh     调用选手工程自己的 CMakeLists.txt
|-- tools/board_uart_test.cpp       灯板串口实机测试入口（无需相机）
|-- tests/                           配置、灯板、文件协议、评分、相机及录像测试
`-- runtime/                         运行时自动创建，不进 Git
    |-- predictions.csv              选手实时答案通道
    `-- commands.txt                 选手开门请求通道
```

### 3.1 `config.yaml`

从 `judge_program/` 启动时默认读取当前目录的 `config.yaml`。从其他目录启动时应显式传入：

```bash
/path/to/vision_judge --config /path/to/judge_program/config.yaml [其他参数]
```

当前默认配置把状态保持时间设为 2.0 至 3.0 秒，按 30 FPS 换算为 60 至 90 帧。使用 `--verbose` 可查看启动时的换算结果。修改 YAML 后要重启裁判才会生效。

`competition.duration_seconds` 默认是 `240`。计时从裁判准备取图并开始本场运行时起算，等待相机帧和灯板稳定的时间也计入。到时停止发布新帧和受理开门请求，结算已经发布的帧。启用 UART 舵机时，裁判发送 180° 开门指令，收到成功应答后输出汇总并退出，门保持打开。旧配置缺少该字段时仍使用 240 秒。

`board.dynamic_board: 1` 启用整板移动与分段变字号，裁判和串口测试工具共用此设置。设为 `0` 可固定在四象限。旧配置缺少该字段时沿用固定象限。命令行 `--dynamic-board` 和 `--fixed-board` 可以临时覆盖。

`board.response_delay_ms` 是灯板物理响应等待时间，默认 200ms。每次 UART 命令收到成功应答后，裁判先等待该时间，再接受相机帧作为新状态的第一帧；等待期间的旧帧不会发布或评分。若实物灯板切换较慢，可在 `config.yaml` 中增大该值，范围为 0 至 10000ms。命令行 `--board-response-delay-ms N` 可用于单次覆盖。`console` 控制器没有物理灯板，不会执行这段等待。

图像源会在未传入 `--source` 时自动选择：`uart.protocol_ready: 1` 使用 `hikrobot`，`uart.protocol_ready: 0` 使用 `synthetic`。后一种模式还会自动切换为 `console` 灯板控制器，不访问串口。加 `--verbose` 可在启动日志中查看最终的 `image_source=`。命令行显式参数优先。

裁判使用 `serial_move_test.py` 的 0–9 七段 5×7 字模，在 16×16 灯板上生成逐灯图像。默认亮度 64，`uart.panel.positions` 中的字模左上角按左上、右上、左下、右下依次为 `[1,0]`、`[9,0]`、`[1,8]`、`[9,8]`。同一象限内的坐标可以调整，字模必须完整落在该象限。

每次更换显示状态，裁判先排除会让点阵与其他数字的完整字模重合的灯珠组合，例如把 6 补成 8 的两点，再从其余组合中均匀抽取一对。原来亮的灯珠熄灭，原来灭的按当前数字的颜色和亮度点亮。两点保持到下一次换状态，重发复用原帧。相同 `--seed` 可复现真值序列与噪点序列，两者使用各自的随机数生成器。真值取翻转前的颜色和数字。终端 `noise_indices` 为从 0 起算的灯珠索引，行、列分别为 `index / 16` 和 `index % 16`。

线上负载按行优先排列，每颗灯三个字节 R、G、B。LEN 与 CRC 均以小端发送，CRC-16/CCITT-FALSE 覆盖 LEN、TYPE 和负载。格式如下。

```text
发送   AA 55 | 00 03 | 01 | 768 字节 RGB | CRC_L CRC_H | 0D   共 776 字节
成功   AA 55 | 01 00 | 80 | 00          | EC E9       | 0D   共 9 字节
```

每发送一帧都要读完应答。`ack.required` 保持为 `1`，读取和写入各有总超时。应答通过帧头、LEN、TYPE、CRC 和帧尾检查后才读取状态码，1 表示类型或长度错误，2 表示板端 CRC 校验失败，4 表示参数越界。默认 `retry_count: 0`。串口协议没有事务编号，启用重试时可能收到前次延迟的应答。新版固件还支持舵机帧，见开门协议一节。

| YAML 字段 | 用途 |
|---|---|
| `device` | 串口设备路径或稳定 udev 名 |
| `baud_rate`, `data_bits`, `parity`, `stop_bits`, `flow_control` | 串口基本参数 |
| `write_timeout_ms`, `retry_count` | 写入超时和失败重试 |
| `protocol.format` | 当前固定为 `rgb16x16-v1` |
| `panel.brightness`, `panel.positions` | 亮度 1–255，四个象限各自的 `[x,y]` 字模起点 |
| `ack.required`, `ack.timeout_ms` | 必须读取 9 字节应答，默认总超时 1000 ms |

`protocol_ready` 为 `1` 时默认使用 UART 与海康相机。升级固件后实机确认 ACK、位置方向和断线处理。无硬件时可设为 `0`，或显式指定 `--board-controller console --source synthetic`。

## 4. 使用前置

通用环境：

- Linux（共享内存依赖 POSIX `shm_open`）
- CMake 3.16+
- 支持 C++17 的 GCC/Clang
- OpenCV 开发包
- pthread 和 POSIX realtime library

Ubuntu/Debian 安装：

```bash
sudo apt update
sudo apt install -y build-essential cmake libopencv-dev
```

海康实机还要求 MVS 驱动和 USB 权限正确，`../hikrobot_camera_extracted/sdk/lib/<arch>/libMvCameraControl.so` 与机器架构匹配，并且动态链接器能找到该库。详见 `../hikrobot_camera_extracted/DEVELOPMENT_ZH.md`。

## 5. 编译和测试

普通版：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DENABLE_HIKROBOT=OFF
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

海康版：

```bash
cmake -S . -B build-hik -DCMAKE_BUILD_TYPE=Release -DENABLE_HIKROBOT=ON
cmake --build build-hik -j"$(nproc)"
ctest --test-dir build-hik --output-on-failure
```

Linux x86_64 运行前：

```bash
export LD_LIBRARY_PATH="$PWD/../hikrobot_camera_extracted/sdk/lib/amd64:${LD_LIBRARY_PATH:-}"
```

ARM64 将 `amd64` 改为 `arm64`。

### 5.1 单独测试灯板

`board_controller_test` 是状态序列单元测试，`uart_protocol_test` 使用伪串口；这两个测试都不会给实体灯板发送指令。连接灯板后，在 `judge_program/` 下运行专用实机工具：

```bash
./build-hik/board_uart_test
```

它读取 `config.yaml`，默认在 `/dev/ttyACM0` 上展示 8 段移动数字，每段 2.5 秒。红蓝交替，数字按 0–9 循环。终端打印字模坐标、字号、噪点索引和 ACK。全部通过时打印 `PASS`，结束后保留最后一帧。该工具只需灯板，无需相机、选手程序或评分。

```bash
# 只发送第一个状态：红色 0，左上象限
./build-hik/board_uart_test --fixed-board --count 1

# 指定设备、配置和显示间隔
./build-hik/board_uart_test --config config.yaml --device /dev/ttyACM0 --interval-ms 3000

# 只检查即将发送的报文，不访问串口
./build-hik/board_uart_test --dry-run --count 1 --seed 123
```

普通版构建也提供 `./build/board_uart_test`。从其他目录运行时应通过 `--config` 指定配置文件路径。实机工具要求 `uart.protocol_ready: 1`，`--dry-run` 不受该限制。

可用 `--dynamic-board` 显式开启整板移动与变字号。`--count` 是展示段数，`--interval-ms` 是每段时长。动态模式的 `--dry-run` 只打印段首及后续像素有变化的报文。固定象限模式依次显示红色 0–3 和蓝色 4–7，并打印完整 TX 报文。

```bash
./build-hik/board_uart_test --dynamic-board --dry-run --count 2 --seed 123
./build-hik/board_uart_test --dynamic-board --device /dev/ttyACM0 --count 8
```

### 5.2 单独测试舵机

关闭正在使用串口的裁判程序后，在 `judge_program/` 下运行：

```bash
./build-hik/board_uart_test --servo-cycle
```

测试从 `config.yaml` 读取开关门角度和串口配置。默认动作是 **90° 关门 → 180° 开门 → 90° 关门**，前两个位置各停留 2.5 秒。可用 `--interval-ms` 调整停留时间，用 `--dry-run` 查看串口报文。收到三次成功应答后打印 `PASS`，可用现场观察核对门的实际位置。这个维护测试直接操作舵机，比赛中仍通过 `commands.txt` 请求开门并检查额度。

自动化测试用模拟串口验证开关门顺序、无额度拒绝、应答失败后保留额度、成功后扣减和比赛到时开门：

```bash
ctest --test-dir build-hik -R '^door_integration_test$' --output-on-failure
```

## 6. 载入选手程序

选手交付一个可执行文件。它必须连接默认共享内存 `/school_vision_frame`，对每个新 `frame_id` 复制一份稳定 BGR 图像，然后向脚本传入的路径追加并 flush：

```text
frame_id,color,digit
```

推荐一键联调：

```bash
chmod +x /absolute/path/to/contestant_program
./scripts/run_match.sh /absolute/path/to/contestant_program \
  --source synthetic --max-frames 300 --seed 123
```

使用仓库内模板时，先按选手工程自己的 `CMakeLists.txt` 构建：

```bash
./scripts/build_contestant.sh ./contestant_program
./scripts/run_match.sh ./contestant_program/build/contestant_example \
  --board-controller console --source synthetic --max-frames 300 --seed 123
```

`run_match.sh` 先启动裁判，等共享内存分配完成后再启动选手程序。它把答案文件的绝对路径作为选手程序的第一个命令行参数。如果选手程序还需其他参数，可用包装脚本转发。选手程序若在联调中报错退出，脚本会显示退出码并停止裁判。

选手程序默认从 `judge_program/` 启动。若程序通过相对路径加载 `templates/` 或模型文件，可用 `CONTESTANT_CWD` 指定包含这些资源的目录，例如：

```bash
CONTESTANT_CWD=./contestant_program \
  ./scripts/run_match.sh ./contestant_program/build/contestant_example --source hikrobot
```

未设置 `JUDGE_BIN` 时，脚本优先使用支持海康相机的 `build-hik/vision_judge`；如果该文件不存在或不可执行，才回退到 `build/vision_judge`。也可以通过 `JUDGE_BIN=/path/to/vision_judge` 明确指定裁判版本。

更新裁判后，在 `judge_program/` 下执行 `cmake --build build-hik --target vision_judge board_uart_test`，即可更新默认联调使用的裁判和串口测试工具。单独编译 `build/` 或运行 `build_contestant.sh` 会输出到各自的构建目录。联合启动时加 `--verbose` 可核对 `judge executable:` 路径和裁判日志里的 `board_display=dynamic`。

海康版本：

```bash
JUDGE_BIN=./build-hik/vision_judge \
./scripts/run_match.sh /absolute/path/to/contestant_program \
  --source hikrobot --vid-pid 2bdf:0001
```

默认配置中 `protocol_ready: 1`，因此也可省略 `JUDGE_BIN` 和 `--source hikrobot`：

```bash
./scripts/run_match.sh ./contestant_program/build/contestant_example \
  --vid-pid 2bdf:0001
```

实机运行不要沿用合成测试命令中的 `--source synthetic`，因为显式命令行参数会覆盖自动选择。

## 7. 图像源

### 合成源

```bash
./scripts/run_match.sh ./contestant_program/build/contestant_example \
  --source synthetic --max-frames 300 --seed 123
```

动态模式的 640×480 BGR 合成图显示与串口发送内容对应的 16×16 黑底红蓝圆灯珠。使用 `--fixed-board` 时显示原来的彩色方板和白色数字。

### 海康相机

```bash
./build-hik/vision_judge --source hikrobot \
  --vid-pid 2bdf:0001
```

海康模式不需要、也不接受 `--truth-file`。默认 UART 控制器会在每次状态切换时发送命令，等待 `board.response_delay_ms` 后再发布新状态；无硬件联调时可用 `--board-controller console`。

默认沿用 MVS 中已有的曝光、增益、白平衡、帧率和像素格式。需要临时覆盖时才加 `--exposure-ms 3.0 --gain 10.0`；关闭设备前会恢复曝光/增益及其自动模式。Ctrl+C 或启动脚本终止裁判时会执行清理，强制结束或断线不能保证恢复。旧程序曾强制连续白平衡，若 MVS 已偏绿，请在 MVS 中恢复赛前配置，或在中性白/灰目标上执行一次白平衡后关闭自动白平衡；无法从现有画面推断旧白平衡值。

### 视频文件

```bash
./build/vision_judge --source video --video /path/to/input.mp4 --max-frames 300
```

录像内容不会跟随新生成的灯板命令，因此该模式只用于检查图像发布和答案管线，不能作为有效比赛评分源。

### 7.1 保存相机画面（可选调试录像）

推荐加上 `--record-preview DIR`，先显示实时画面，再由你手动开始、停止录像。也保留旧的 `--record-video PATH.avi` 自动录像方式，两种参数**不能同时使用**。不加这两个选项时维持原有裁判行为，不显示预览，也不录像。

两种方式都将裁判**实际发布到共享内存的原始 BGR 图像**保存为 AVI/MJPG、30 FPS；复用现有取流，不另开相机，不改变相机配置。按钮、REC 字样、显示用的缩放和黑边只出现在窗口，**不写进录像**。灯板稳定等待期间丢弃的旧帧也不录制。

以下命令均从 `judge_program/` 执行。自行确认 MVS 或其他程序已经释放相机，再运行海康命令；不要同时启动两个裁判或占用相机的程序。示例显式使用 `console` 控制器，不会打开灯板串口。

#### 交互预览：手动开始 / 停止（推荐）

```bash
# 海康：启动只预览，不自动录像，不控制实体灯板
mkdir -p recordings
recording_run=$(mktemp -d ./recordings/run.XXXXXX)
./build-hik/vision_judge --board-controller console --source hikrobot \
  --record-preview "$recording_run" \
  --runtime-dir "$recording_run/protocol" --shm-name /judge_camera_recording
```

`mktemp` 每次创建新的独立目录，既不覆盖片段，也不清空默认 `runtime/`。启动会创建独立的协议文件，但**不会创建任何 `.avi` 文件**，除非你开始录像。此命令不启动选手，所以看到 `answer=MISSING` 是预期现象，不影响预览和录像。

窗口操作（快捷键需让窗口获得焦点）：

| 操作 | 鼠标 / 按键 | 效果 |
| --- | --- | --- |
| 开始一段 | **Start (R)** 按钮或 `R` | 从下一张有效帧开始录制，显示红色 `REC`、当前片段名和已录帧数 |
| 停止当前段 | **Stop (S)** 按钮或 `S` | 立即关闭、封装并保存片段，继续显示实时画面；此后的空档帧不会录入 |
| 再录一段 | 再次 Start / `R` | 创建下一编号的新文件，不向前一段追加 |
| 退出 | **Exit (Esc)** 按钮、`Esc` / `Q`、窗口关闭按钮，或终端 Ctrl+C | 保存当前正在录制的片段，然后退出；从未开始过则不生成空录像 |

片段名为 `clip_000001.avi`、`clip_000002.avi` 等；存在同名文件或软链接时会跳过，绝不覆盖。窗口底部显示当前/上次文件位置，完整路径和对应首末 `frame_id` 会打印在终端。开始按钮重复按下不会拆分当前片段；无录像时按停止不会创建文件。若还没有相机帧，开始后显示 `ARMED`，直到第一张有效帧到来才创建录像；这期间按停止可取消。

窗口默认约 960×710，可拖动边缘缩放，按钮坐标会随显示图像缩放和留黑边正确映射。界面使用 ASCII 文本避免 OpenCV 字库缺少中文，中文目录在窗口内可能显示 `?`，终端仍打印完整路径。默认关闭本进程的 Qt 自动高 DPI 放大，但保留用户显式设置的 Qt 缩放环境变量。

```bash
# 不接相机、不接灯板，用合成画面练习 Start/Stop；需要桌面显示环境
mkdir -p recordings
recording_run=$(mktemp -d ./recordings/run.XXXXXX)
./build/vision_judge --board-controller console --source synthetic \
  --seed 123 --record-preview "$recording_run" \
  --runtime-dir "$recording_run/protocol" --shm-name /judge_synthetic_recording
```

输出示例：

```text
[preview] ready directory=".../run.xxx" Start/R=record Stop/S=save Esc/Q=quit; no recording started
[preview] clip_started path=".../clip_000001.avi" first_frame_id=42
[video] saved path=".../clip_000001.avi" frames=100 fps=30
[preview] clip_saved path=".../clip_000001.avi" frames=100 first_frame_id=42 last_frame_id=141
```

需要 Linux 图形桌面和可用的 OpenCV HighGUI 后端；无显示环境请用下方自动录像。取图等待时仍会处理界面事件；如果显示 `Waiting for camera frames...`，请检查相机连接、占用及触发模式，而不是把它当成录像已经开始。输出权限、编码或尺寸异常会在窗口显示 `ERROR` 并打印终端详情，结束失败的片段后保留预览，可排除原因再开始。

#### 自动录像：保留原命令行兼容

`--record-video PATH.avi` 不弹窗口，程序收到第一帧后自动录制，适合无桌面或固定帧数调试：

```bash
# 无相机、无串口：录制 300 帧合成画面，约 10 秒后自动保存
mkdir -p recordings
recording_run=$(mktemp -d ./recordings/run.XXXXXX)
./build/vision_judge --board-controller console --source synthetic \
  --max-frames 300 --seed 123 --record-video "$recording_run/synthetic.avi" \
  --runtime-dir "$recording_run/protocol" --shm-name /judge_batch_recording

# 可选：使用 FFmpeg 工具检查编码、分辨率、帧率和实际可解码帧数
ffprobe -v error -count_frames -select_streams v:0 \
  -show_entries stream=codec_name,width,height,r_frame_rate,nb_read_frames \
  "$recording_run/synthetic.avi"
```

将合成命令中的可执行文件改为 `./build-hik/vision_judge`、图像源改为 `--source hikrobot` 即为海康自动录像。已有裁判与选手联调命令也可追加任一种录像参数，启动脚本会转交；脚本仍使用原有 `runtime/` 和共享内存约定，不应与上述独立实例并发运行。

注意事项：

- 仅支持小写 `.avi` 扩展名和 MJPG 编码，固定沿用裁判的 30 FPS。父目录必须已存在；相对路径以启动时工作目录为准。普通 OpenCV 构建已包含 `videoio`，不新增 Python/FFmpeg 运行依赖；独立检查命令需要另外安装 `ffprobe`。
- 自动模式在启动时独占创建新文件，已有普通文件、软链接或目录一律拒绝，不会覆盖。输出路径无效或无创建权限时，在启动相机/串口之前报错。交互模式启动仅检查输出目录已存在，创建文件/权限检查推迟到点击开始且收到有效帧时；错误在界面和终端可见。
- 编码器在第一张有效 BGR 帧到达后按实际尺寸初始化。自动模式如果只出现 `waiting_for_first_frame`，不能据此认为已开始录像；无帧时退出会报告 `no frames recorded`、返回非零状态并移除空占位文件。交互模式未开始或等待帧时退出，不创建空录像，也不会因未开始而报错。
- 保存时不缩放、不裁剪、不转换 BGR/RGB 顺序。为避免编码器悄悄裁边，录像要求宽高均为偶数；非 BGR8 帧、尺寸变化或编码失败会明确报错。自动模式中止程序并封装已有帧；交互模式停止该段、保留实时预览和错误提示。预览画面的显示缩放不改变共享内存或录像原图。
- 比赛到时、达到 `--max-frames`、视频输入结束、Ctrl+C（SIGINT）和正常 SIGTERM 都会关闭编码器并写完 AVI 索引。加 `--verbose` 可查看已录帧数。SIGKILL、崩溃、断电及磁盘故障无法保证视频完整；遇到错误请检查终端，不要仅根据文件存在判断成功。
- **这是同步写盘的调试功能**，编码和磁盘速度会影响主循环，未验证性能时正式比赛应关闭。录像按每帧 1/30 秒播放，不补帧，也不记录真实时间间隔；取图卡顿、灯板等待或 `--no-realtime` 下的视频时长不一定等于运行的墙上时间。MJPG 为有损压缩，回放像素可能有少量颜色误差。

开发验证：`video_recorder_test` 使用 OpenCV 读回检查尺寸和 BGR；若有 Python 3、`ffmpeg` 与 `ffprobe`，CMake 还会注册 `video_recording_integration_test`。若安装了 Qt5 Widgets/Test 开发包，会额外注册 `record_preview_test`，在 offscreen HighGUI 中实际注入缩放后鼠标点击、R/S/Esc 和窗口关闭事件，并驱动真实裁判主循环的合成源，检查分段、空档排除、旧文件保留、录像不含 UI 及 SIGINT/SIGTERM 保存。Qt5 仅用于可选测试，不给生产界面增加新的框架依赖。所有测试均使用独立临时目录，不访问相机或串口。

### 7.2 整板移动与变字号

仓库配置默认开启整板移动，使用 `--verbose` 时启动日志显示 `board_display=dynamic`。每段沿用原有 60–90 个发布帧，段首抽取字号，可选 5×7、6×8、8×11、10×14。字模按最近邻放大，沿双轴正弦轨迹逐格移动，始终完整落在 16×16 内。裁判按所选字号检查整板上所有可放下字模的位置，在每段固定两颗通过筛选的灯珠。评分真值取本段的颜色与数字。

裁判按 30 FPS 取样运动位置。段首发送新状态，段内仅在像素变化时下发。每次发送都校验 ACK，配置中的 200 ms 稳定等待只在段首执行。运动时间随已发布的图像推进。使用串口的动态模式要求实时节奏。

在 `judge_program/` 下开启无硬件预览。点击 **Start** 或按 **R** 开始录像，点击 **Stop** 或按 **S** 保存片段，关闭窗口退出。

```bash
mkdir -p recordings
demo=$(mktemp -d ./recordings/dynamic.XXXXXX)
./build/vision_judge --dynamic-board --source synthetic --board-controller console \
  --record-preview "$demo" --runtime-dir "$demo/protocol" \
  --shm-name "/judge_dynamic_${demo##*.}" --seed 123
```

海康取图、串口控制和手动录像可同时使用。先确认海康相机空闲，并在 `config.yaml` 中填入新版灯板的串口设备，再执行以下命令。

```bash
mkdir -p recordings
demo=$(mktemp -d ./recordings/dynamic-hik.XXXXXX)
./build-hik/vision_judge --dynamic-board --source hikrobot --board-controller uart \
  --record-preview "$demo" --runtime-dir "$demo/protocol" \
  --shm-name "/judge_dynamic_hik_${demo##*.}" --seed 123
```

终端的 `glyph=x,y,宽x高` 是实际放置位置和字号。`noise_indices` 是该段固定的两个灯珠索引。

## 8. 参数表

| 参数 | 默认值 | 说明 |
|---|---:|---|
| `--config FILE` | `config.yaml` | YAML 配置路径，相对于启动时工作目录 |
| `--source` | 自动 | `protocol_ready=1` 默认 `hikrobot`，否则默认 `synthetic`；可显式覆盖 |
| `--video FILE` | 空 | `video` 模式必填 |
| `--record-video PATH.avi` | 关闭 | 同步记录实际发布的 BGR 帧，AVI/MJPG、30 FPS，拒绝覆盖已有文件；见 7.1 |
| `--record-preview DIR` | 关闭 | 实时显示，Start/R 开始、Stop/S 停止，支持分段；与 `--record-video` 互斥；见 7.1 |
| `--board-controller` | 配置值（当前为 `uart`） | 覆盖为 `uart` 或 `console` |
| `--dynamic-board` / `--fixed-board` | `board.dynamic_board`（当前为 `1`） | 启用 16×16 整板移动与分段变字号，或切换为固定四象限 |
| `--state-min-frames` | YAML 换算 | 覆盖配置的最少帧数，仅建议测试时使用 |
| `--state-max-frames` | YAML 换算 | 覆盖配置的最多帧数，仅建议测试时使用 |
| `--board-response-delay-ms` | YAML 配置（200） | UART 命令后的灯板稳定等待时间 |
| `--seed N` | 随机 | 固定随机序列，结束汇总会打印实际 seed |
| `--runtime-dir DIR` | `runtime` | 答案和命令通道目录 |
| `--shm-name NAME` | `/school_vision_frame` | POSIX 共享内存名 |
| `--fps` | `30` | 规则按帧定义，固定只允许 30 |
| `--max-frames N` | `0` | 正数为联调时的额外结束条件。默认按比赛时间或图像源结束 |
| `--verbose` | 关闭 | 额外显示启动信息、串口指令和选手标准输出 |
| `--quiet` | 关闭 | 仅输出最终汇总及错误 |
| `--prediction-timeout-ms N` | `500` | 每帧等待答案的最长时间 |
| `--vid-pid HEX:HEX` | 空 | 海康 USB 设备选择，空值选第一台 |
| `--exposure-ms N` | `-1`（沿用相机） | 正数临时覆盖曝光毫秒，正常退出后恢复 |
| `--gain N` | `-1`（沿用相机） | 非负数临时覆盖增益，正常退出后恢复 |
| `--no-realtime` | 关 | 取消合成/视频的 30 FPS 节拍，仅用于快速测试 |

每次状态转换都会更换数字，因此同一数字的连续显示时间严格是一个 2 至 3 秒区间。颜色或位置可以在相邻状态中重复。`--no-realtime` 可能使裁判在选手进程连接前就运行完，不用于多进程正常联调。

`--board-controller`、`--fps`、`--state-min-frames` 和 `--state-max-frames` 会覆盖 YAML 对应值。其中 FPS 根据比赛规则仍必须为 30。

## 9. 答案和开门协议

选手每处理一帧就追加一行：

```text
42,0,7
43,1,3
```

- `frame_id` 必须已发布且仍在等待评分。
- `color` 只接受整数 `0`（红）或 `1`（蓝），不接受字符串 `red` / `blue`。
- `digit` 必须在 `0..9`。位置由裁判控制，不属于选手答案。
- 同一帧只采用第一个合法答案。
- 超前、超时或格式错误的行不得分，并在结束摘要中计数。

请求开门时向同目录 `commands.txt` 追加 `open\n`，即一行以换行结尾的 `open`，并 flush。连续 450 帧内至少 430 帧识别正确即可获得一次开门额度。

使用 UART 且启用 `door` 时，裁判启动后先发送 **90° 关门**指令，收到成功应答才开始比赛。比赛期间有可用额度且门已关闭时，`open` 请求会发送 **180° 开门**指令，收到成功应答后消耗一次额度。请求的开门保持时间到期时，裁判会关门。达到比赛时限时，裁判统一发出 180° 开门指令并退出，免扣选手额度。停在该角度后，下场比赛启动会先关门。手动或提前结束时，裁判会关上仍处于开启状态的门。舵机帧类型为 `0x02`，总长 10 字节，角度负载为小端整数，单位为 0.1°。ACK 确认板端接受目标角度，实际位置需实机观察。

```yaml
door:
  enabled: 1
  open_angle_tenths: 1800
  close_angle_tenths: 900
  hold_ms: 240000
```

终端默认显示开门结果。成功为 `GRANTED`，额度用尽为 `DENIED`，门仍处于开启状态且有剩余额度时为 `BUSY`，开门应答失败为 `ERROR`。失败或被拒绝的请求保留剩余额度，门已开启时原关门时刻保持不变。开门应答失败时裁判会尝试关门。串口断开、进程被强杀或板子掉电时，需实机确认门的位置。

使用 `--board-controller console`、设置 `door.enabled: 0` 或使用没有 `door` 段的旧配置时，仅处理逻辑开门额度。实体门需要支持 `0x02` 的新版固件。

## 10. 终端输出

终端默认随评分输出真值、选手答案、正误、当前得分和开门额度。例如 `truth=1/7 answer=1/1 result=WRONG` 表示蓝色 7 被识别成蓝色 1。`answer=MISSING` 表示结算该帧时没有可采纳的答案。加 `--quiet` 可只显示结束汇总和错误。加 `--verbose` 可额外查看串口指令和选手标准输出。

```text
finished frames=7100 points=100 correct_frames=6800 answered_frames=6950 missing_frames=150 door_credits_earned=8 door_credits_used=1 door_credits=7 malformed_predictions=0 early_or_late_predictions=0 time_limit_reached=yes seed=123
```

`answered_frames` 是裁判采纳了有效答案的帧数，包含答错的帧。`missing_frames` 是结算时没有可采纳答案的帧数，`correct_frames` 是颜色与数字都正确的帧数。`door_credits_earned`、`door_credits_used` 和 `door_credits` 分别是累计获得、累计使用和剩余次数字段。`time_limit_reached=yes` 表示达到比赛时限。裁判不生成比赛结果 CSV。

## 11. 正式比赛检查

- 联调时用 `--verbose` 检查 UART 日志出现 `ack=OK frame_bytes=776`，然后确认灯板稳定等待时间和显示效果。
- 物理灯板 0/1/2/3 与相机图像左上/右上/左下/右下一致。
- 已用红、蓝实物验证 Bayer 转 BGR 通道顺序。
- 曝光、增益、焦距、白平衡和灯板位置已固定。
- 选手程序在时限内输出三字段答案 `frame_id,color,digit`。
- 使用默认实时 30 FPS，不使用 `--no-realtime`。
- 保留终端最终汇总中的得分和 seed。

共享内存 ABI、示例代码和排障见 `docs/CONTESTANT_INTEGRATION_ZH.md` 和顶层 `../裁判程序使用说明.md`。
