# 校赛视觉裁判程序

`judge_program` 生成灯板颜色、数字和位置，在命令成功下发后采集图像，通过 POSIX 共享内存发布 BGR 帧，然后实时读取选手答案并评分。

> 灯板协议已记录在工作区根目录 `SERIAL_PROTOCOL.md` 并写入 `config.yaml`。当前默认配置使用 UART 控制器向 `/dev/ttyACM0` 发送固定亮度命令；新协议不返回 ACK。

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
- 连续 900 帧（30 秒）颜色和数字都正确获得 1 次开门机会，一帧错误即重置连续计数。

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
                         终端实时对比与评分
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
|   `-- scoring.hpp                  得分与开门状态机
|-- src/
|   |-- main.cpp                     参数、图像源和主循环
|   |-- board_controller.cpp         console/UART 控制器与状态生成
|   |-- config.cpp                   OpenCV FileStorage YAML 解析和校验
|   |-- file_protocol.cpp
|   |-- frame_publisher.cpp
|   `-- scoring.cpp
|-- contestant_program/              独立选手工程模板
|   |-- CMakeLists.txt               可替换为选手自己的构建配置
|   |-- src/main.cpp                 共享内存读取和答案输出示例
|   `-- README.md                    选手接口与构建说明
|-- examples/contestant_example.cpp  旧兼容副本，不参与裁判构建
|-- docs/CONTESTANT_INTEGRATION_ZH.md 选手接入协议
|-- scripts/run_match.sh             裁判和选手程序联合启动
|-- scripts/build_contestant.sh     调用选手工程自己的 CMakeLists.txt
|-- tests/                           配置、灯板、文件协议和评分测试
`-- runtime/                         运行时自动创建，不进 Git
    |-- predictions.csv              选手实时答案通道
    `-- commands.txt                 选手开门请求通道
```

### 3.1 `config.yaml`

从 `judge_program/` 启动时默认读取当前目录的 `config.yaml`。从其他目录启动时应显式传入：

```bash
/path/to/vision_judge --config /path/to/judge_program/config.yaml [其他参数]
```

当前默认配置把状态保持时间设为 2.0 至 3.0 秒。裁判启动时按 30 FPS 换算成 60 至 90 帧并打印换算结果。修改 YAML 后要重启裁判才会生效。

`board.response_delay_ms` 是灯板物理响应等待时间，默认 200ms。每次 UART 命令成功写入后，裁判先等待该时间，再接受相机帧作为新状态的第一帧；等待期间的旧帧不会发布或评分。若实物灯板切换较慢，可在 `config.yaml` 中增大该值，范围为 0 至 10000ms。命令行 `--board-response-delay-ms N` 可用于单次覆盖。`console` 控制器没有物理灯板，不会执行这段等待。

图像源会在未传入 `--source` 时自动选择：`uart.protocol_ready: 1` 使用 `hikrobot`，`uart.protocol_ready: 0` 使用 `synthetic`。后一种模式还会自动切换为 `console` 灯板控制器，不访问串口。启动日志会打印最终的 `image_source=hikrobot` 或 `image_source=synthetic`。命令行显式参数优先。

UART 配置已按工作区根目录的 `SERIAL_PROTOCOL.md` 填入 12 字节灯板帧、颜色/数字/位置编码和成功应答。当前使用突变固定亮度模式（亮度 `0x40`），呼吸模式关闭；显示位置映射为协议编码 `1=左上, 2=左下, 3=右上, 4=右下`。`device` 默认是 Linux 常见的 `/dev/ttyACM0`，若系统枚举路径不同需要修改。

UART 控制器已完成带超时的非阻塞发送。无 ACK 模式下写入 12 字节后立即返回，不会等待串口回应；若未连接灯板或设备路径不同，启动会因端口打开/写入失败而停止。门控命令不属于当前灯板协议。

UART 字段含义：

| YAML 字段 | 用途 |
|---|---|
| `device` | 串口设备路径或稳定 udev 名 |
| `baud_rate`, `data_bits`, `parity`, `stop_bits`, `flow_control` | 串口基本参数 |
| `write_timeout_ms`, `retry_count` | 写入超时和失败重试 |
| `board_command_hex_template` | 完整 12 字节灯板命令帧模板 |
| `color_red_hex`, `color_blue_hex` | 红色和蓝色的协议值 |
| `digit_values_hex` | 下标 0..9 对应的 10 个数字协议值 |
| `position_values_hex` | 左上、右上、左下、右下的 4 个协议值 |
| `byte_order`, `checksum` | 多字节字段字节序及帧尾说明；当前关闭呼吸，不使用周期字段，也无额外校验和 |
| `ack.*` | 保留的兼容配置；当前协议 `required: 0`，不读取 ACK |
| `door.open_command_hex` | 实体开门命令 |
| `notes` | 协议版本、联调结论或其他备注 |

`protocol_ready` 已设为 `1`，因为已完成串口命令发送验证。正式比赛前仍需确认设备路径、位置方向和断线处理。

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

`run_match.sh` 先启动裁判，等共享内存出现后再启动选手程序。它把答案路径作为选手程序的第一个命令行参数。如果选手程序还需其他参数，可使用一个包装脚本转发。

未设置 `JUDGE_BIN` 时，脚本优先使用支持海康相机的 `build-hik/vision_judge`；如果该文件不存在或不可执行，才回退到 `build/vision_judge`。也可以通过 `JUDGE_BIN=/path/to/vision_judge` 明确指定裁判版本。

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

合成图是 640x480 BGR，中央是被分为四象限的 400x400 大正方形，只在指定位置绘制数字。它与真值使用同一个 `BoardState`，适合端到端软件联调。

### 海康相机

```bash
./build-hik/vision_judge --source hikrobot \
  --vid-pid 2bdf:0001 --exposure-ms 3.0 --gain 10.0
```

海康模式不需要、也不接受 `--truth-file`。默认 UART 控制器会在每次状态切换时发送命令，等待 `board.response_delay_ms` 后再发布新状态；无硬件联调时可用 `--board-controller console`。

### 视频文件

```bash
./build/vision_judge --source video --video /path/to/input.mp4 --max-frames 300
```

录像内容不会跟随新生成的灯板命令，因此该模式只用于检查图像发布和答案管线，不能作为有效比赛评分源。

## 8. 参数表

| 参数 | 默认值 | 说明 |
|---|---:|---|
| `--config FILE` | `config.yaml` | YAML 配置路径，相对于启动时工作目录 |
| `--source` | 自动 | `protocol_ready=1` 默认 `hikrobot`，否则默认 `synthetic`；可显式覆盖 |
| `--video FILE` | 空 | `video` 模式必填 |
| `--board-controller` | 配置值（当前为 `uart`） | 覆盖为 `uart` 或 `console` |
| `--state-min-frames` | YAML 换算 | 覆盖配置的最少帧数，仅建议测试时使用 |
| `--state-max-frames` | YAML 换算 | 覆盖配置的最多帧数，仅建议测试时使用 |
| `--board-response-delay-ms` | YAML 配置（200） | UART 命令后的灯板稳定等待时间 |
| `--seed N` | 随机 | 固定随机序列；启动时总会打印实际 seed |
| `--runtime-dir DIR` | `runtime` | 答案和命令通道目录 |
| `--shm-name NAME` | `/school_vision_frame` | POSIX 共享内存名 |
| `--fps` | `30` | 规则按帧定义，固定只允许 30 |
| `--max-frames N` | `0` | `0` 表示运行到图像源结束 |
| `--prediction-timeout-ms N` | `500` | 每帧等待答案的最长时间 |
| `--vid-pid HEX:HEX` | 空 | 海康 USB 设备选择，空值选第一台 |
| `--exposure-ms N` | `3.0` | 相机曝光毫秒 |
| `--gain N` | `10.0` | 相机增益 |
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

请求开门时向同目录 `commands.txt` 追加 `open` 并 flush。当前裁判会消耗一次机会并打印 `GRANTED` 或 `DENIED`；灯板串口协议没有定义门控命令，因此不会驱动实体门。

## 10. 终端输出

```text
board_sequence_seed=123 color_map=0:red,1:blue position_map=0:top-left,1:top-right,2:bottom-left,3:bottom-right
[board command] mode=console effective_frame=0 color=1 digit=7 position=1
[frame 0] truth=1/7 answer=1/7 result=CORRECT points=0 consecutive_correct=1 door_credits=0
```

每帧显示真值、答案、正误、总分、连续正确帧和开门机会。得分帧还显示 `scoring_window` 和 `window_correct`。对比信息只输出到终端。

## 11. 正式比赛检查

- 已实现真实 UART `BoardController`；无 ACK 协议下 `apply()` 成功表示 12 字节已写入串口内核缓冲区。
- 物理灯板 0/1/2/3 与相机图像左上/右上/左下/右下一致。
- 已用红、蓝实物验证 Bayer 转 BGR 通道顺序。
- 曝光、增益、焦距、白平衡和灯板位置已固定。
- 选手程序在时限内输出三字段答案 `frame_id,color,digit`。
- 使用默认实时 30 FPS，不使用 `--no-realtime`。
- 保留裁判终端日志和启动时打印的 seed。

共享内存 ABI、示例代码和排障见 `docs/CONTESTANT_INTEGRATION_ZH.md` 和顶层 `../裁判程序使用说明.md`。
