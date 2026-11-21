# 校赛视觉裁判程序

`judge_program` 生成灯板颜色、数字和位置，在命令成功下发后采集图像，通过 POSIX 共享内存发布 BGR 帧，然后实时读取选手答案并评分。

> 最新灯板协议见工作区根目录 [readme.md](../readme.md)（注意小写文件名）。当前使用 14 字节命令和 14 字节应答，`config.yaml` 已同步；`SERIAL_PROTOCOL.md` 是不兼容的旧版记录。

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

当前默认配置把状态保持时间设为 2.0 至 3.0 秒。裁判启动时按 30 FPS 换算成 60 至 90 帧并打印换算结果。修改 YAML 后要重启裁判才会生效。

`board.response_delay_ms` 是灯板物理响应等待时间，默认 200ms。每次 UART 命令收到成功应答后，裁判先等待该时间，再接受相机帧作为新状态的第一帧；等待期间的旧帧不会发布或评分。若实物灯板切换较慢，可在 `config.yaml` 中增大该值，范围为 0 至 10000ms。命令行 `--board-response-delay-ms N` 可用于单次覆盖。`console` 控制器没有物理灯板，不会执行这段等待。

图像源会在未传入 `--source` 时自动选择：`uart.protocol_ready: 1` 使用 `hikrobot`，`uart.protocol_ready: 0` 使用 `synthetic`。后一种模式还会自动切换为 `console` 灯板控制器，不访问串口。启动日志会打印最终的 `image_source=hikrobot` 或 `image_source=synthetic`。命令行显式参数优先。

UART 配置按根目录 `readme.md` 的最新协议发送 14 字节完整状态：`FF EN CHAR X Y SIZE COLOR MODE BRIGHT BMIN BMAX PER_L PER_H 0D`。比赛只用数字 0..9、红蓝颜色、固定亮度 `0x40`（64），`MODE=0`，呼吸字段全部填 0。`device` 默认为 `/dev/ttyACM0`。

`position_values_hex` 仍按位置 0/1/2/3（左上、右上、左下、右下）排列，但每项现在是三个十六进制字节 `X Y SIZE`，会一起替换模板中的 `{position}`：

| 位置 | YAML 值 | X/Y（十进制） | 字模 |
|---|---|---|---|
| 0 左上 | `01 00 01` | 1, 0 | 5×7 |
| 1 右上 | `09 00 01` | 9, 0 | 5×7 |
| 2 左下 | `01 08 01` | 1, 8 | 5×7 |
| 3 右下 | `09 08 01` | 9, 8 | 5×7 |

`X/Y` 是字模左上角，范围为 0..15。`SIZE=1/2/3/4` 分别为 5×7、6×8、8×11、10×14；四象限比赛默认使用 1 档，修改时注意字模不能超出预期象限。

每发送一包，必须读走一包 14 字节应答，避免固件 USB 发送忙导致后续解析停滞。`ack.required` 必须为 `1`，`timeout_ms` 默认 1000；收到 `FF 00 00 00 00 00 00 00 00 00 00 00 00 0D` 才算成功。状态 1 表示字段非法，超时或拒绝会中止比赛，不会将该状态用于后续取图。程序支持分段应答和帧头重新同步，读写均有总超时。默认 `retry_count: 0`；协议没有事务编号，建议排除错误后重新启动，避免延迟应答与重发混淆。门控命令不属于当前协议。

例如红色数字 5、左上象限、亮度 64：

```text
发送：FF 01 35 01 00 01 00 00 40 00 00 00 00 0D
应答：FF 00 00 00 00 00 00 00 00 00 00 00 00 0D
```

UART 字段含义：

| YAML 字段 | 用途 |
|---|---|
| `device` | 串口设备路径或稳定 udev 名 |
| `baud_rate`, `data_bits`, `parity`, `stop_bits`, `flow_control` | 串口基本参数 |
| `write_timeout_ms`, `retry_count` | 写入超时和失败重试 |
| `board_command_hex_template` | 完整 14 字节灯板命令帧模板 |
| `color_red_hex`, `color_blue_hex` | 红色和蓝色的协议值 |
| `digit_values_hex` | 下标 0..9 对应的 10 个数字协议值 |
| `position_values_hex` | 左上、右上、左下、右下的 4 组 `X Y SIZE` 字节 |
| `byte_order`, `checksum` | 多字节字段字节序及帧尾说明；当前关闭呼吸，不使用周期字段，也无额外校验和 |
| `ack.*` | `required: 1`，14 字节成功应答和读取总超时 |
| `door.open_command_hex` | 实体开门命令 |
| `notes` | 协议版本、联调结论或其他备注 |

`protocol_ready` 保持为 `1`，使用 UART 与海康相机模式。升级固件后需实机确认新协议的 ACK、位置方向和断线处理；无硬件时将其设为 `0` 进入合成模式。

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

它读取 `config.yaml`，默认向 `/dev/ttyACM0` 发送 8 个状态，间隔 2.5 秒：红色数字 0/1/2/3 依次出现在左上/右上/左下/右下，然后蓝色数字 4/5/6/7 依次出现在这四个象限。终端打印每次发送的 14 字节报文和 ACK 结果，任一失败立即停止。全部通过时打印 `PASS`，结束后保留最后一个显示状态。此工具不启动相机、选手程序或评分，不要与其他占用该串口的程序同时运行。

```bash
# 只发送第一个状态：红色 0，左上象限
./build-hik/board_uart_test --count 1

# 指定设备、配置和显示间隔
./build-hik/board_uart_test --config config.yaml --device /dev/ttyACM0 --interval-ms 3000

# 只检查即将发送的报文，不访问串口
./build-hik/board_uart_test --dry-run
```

普通版构建也提供 `./build/board_uart_test`。从其他目录运行时应通过 `--config` 指定配置文件路径。实机工具要求 `uart.protocol_ready: 1`，`--dry-run` 不受该限制。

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
- 到达 `--max-frames`、视频输入结束、Ctrl+C（SIGINT）和正常 SIGTERM 都会关闭编码器、写完 AVI 索引并打印已录帧数。SIGKILL、崩溃、断电及磁盘故障无法保证视频完整；遇到错误请检查终端，不要仅根据文件存在判断成功。
- **这是同步写盘的调试功能**，编码和磁盘速度会影响主循环，未验证性能时正式比赛应关闭。录像按每帧 1/30 秒播放，不补帧，也不记录真实时间间隔；取图卡顿、灯板等待或 `--no-realtime` 下的视频时长不一定等于运行的墙上时间。MJPG 为有损压缩，回放像素可能有少量颜色误差。

开发验证：`video_recorder_test` 使用 OpenCV 读回检查尺寸和 BGR；若有 Python 3、`ffmpeg` 与 `ffprobe`，CMake 还会注册 `video_recording_integration_test`。若安装了 Qt5 Widgets/Test 开发包，会额外注册 `record_preview_test`，在 offscreen HighGUI 中实际注入缩放后鼠标点击、R/S/Esc 和窗口关闭事件，并驱动真实裁判主循环的合成源，检查分段、空档排除、旧文件保留、录像不含 UI 及 SIGINT/SIGTERM 保存。Qt5 仅用于可选测试，不给生产界面增加新的框架依赖。所有测试均使用独立临时目录，不访问相机或串口。

## 8. 参数表

| 参数 | 默认值 | 说明 |
|---|---:|---|
| `--config FILE` | `config.yaml` | YAML 配置路径，相对于启动时工作目录 |
| `--source` | 自动 | `protocol_ready=1` 默认 `hikrobot`，否则默认 `synthetic`；可显式覆盖 |
| `--video FILE` | 空 | `video` 模式必填 |
| `--record-video PATH.avi` | 关闭 | 同步记录实际发布的 BGR 帧，AVI/MJPG、30 FPS，拒绝覆盖已有文件；见 7.1 |
| `--record-preview DIR` | 关闭 | 实时显示，Start/R 开始、Stop/S 停止，支持分段；与 `--record-video` 互斥；见 7.1 |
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

请求开门时向同目录 `commands.txt` 追加 `open` 并 flush。当前裁判会消耗一次机会并打印 `GRANTED` 或 `DENIED`；灯板串口协议没有定义门控命令，因此不会驱动实体门。

## 10. 终端输出

```text
board_sequence_seed=123 color_map=0:red,1:blue position_map=0:top-left,1:top-right,2:bottom-left,3:bottom-right
[board command] mode=console effective_frame=0 color=1 digit=7 position=1
[frame 0] truth=1/7 answer=1/7 result=CORRECT points=0 consecutive_correct=1 door_credits=0
```

每帧显示真值、答案、正误、总分、连续正确帧和开门机会。得分帧还显示 `scoring_window` 和 `window_correct`。对比信息只输出到终端。

## 11. 正式比赛检查

- 已实现真实 UART `BoardController`；`apply()` 成功表示已读完 14 字节状态 0 应答，之后再等待配置的灯板稳定时间。
- 物理灯板 0/1/2/3 与相机图像左上/右上/左下/右下一致。
- 已用红、蓝实物验证 Bayer 转 BGR 通道顺序。
- 曝光、增益、焦距、白平衡和灯板位置已固定。
- 选手程序在时限内输出三字段答案 `frame_id,color,digit`。
- 使用默认实时 30 FPS，不使用 `--no-realtime`。
- 保留裁判终端日志和启动时打印的 seed。

共享内存 ABI、示例代码和排障见 `docs/CONTESTANT_INTEGRATION_ZH.md` 和顶层 `../裁判程序使用说明.md`。
