# 校赛项目路径迁移检查报告

日期：2026-11-06。

## 范围与结论

当前项目根目录为 `/home/kendas/桌面/2027RM/peixun`，公共赛事资料目录为 `/home/kendas/桌面/2027RM/历史规则参考`。上级目录已按 **2027 备战赛季**纠正命名；赛季名称不是本项目校赛规则的变更依据。

迁移记录：原 `/home/kendas/桌面/peixun` 首次移入 `2026RM/peixun` 后，上级目录再次更名为 `2027RM`。本次针对第二次更名重新处理三个活动构建缓存，旧目录 `/home/kendas/桌面/2026RM` 不再作为运行或构建入口。仅处理 `peixun/` 内的路径配置与当前工程构建缓存，不修改比赛规则、业务算法、串口协议或相机参数。

当前裁判普通版、海康版及独立选手模板均已在新路径重新配置、编译成功。两种裁判构建分别通过全部 6 项自动测试，并分别通过 3 帧无硬件合成影像启动验证。没有连接或操作相机、灯板等实体硬件。

## 已修复

1. `.vscode/settings.json`：上次已将写死的旧相机工程目录改为 `${workspaceFolder}/hikrobot_camera_extracted`，本次检查仍适用，无需再改。使用此配置时，编辑器应打开 `peixun/` 文件夹；相机工程的默认选择保持不变。
2. 原样备份三份仍绑定 `2026RM` 的失效构建目录，再由 CMake 在 `2027RM` 下生成新目录；没有手工改写缓存、创建旧路径软链接或删除原构建产物。
3. 根目录 `README.md` 及本报告：将当前入口、命令和迁移说明更新为 `2027RM`，明确 2027 赛季目录名不改变校赛自身规则。

备份目录（相对本项目根目录）：

```text
judge_program/build-path-migration-2027-backup.qchHxm/
|-- judge-build/       原 judge_program/build/
|-- judge-build-hik/   原 judge_program/build-hik/
`-- contestant-build/ 原 judge_program/contestant_program/build/
```

本次备份约 5.2 MiB，包含第二次更名前的旧缓存和构建产物。首次迁移备份 `judge_program/build-path-migration-backup.v9iwt7/` 也原样保留。两者均受现有 `judge_program/.gitignore` 的 `/build*/` 规则忽略，不会随 Git 提交。备份用于追溯，不应作为当前可用构建恢复运行；未删除任何备份。

重新配置的目录：

| 当前构建目录 | 配置 |
| --- | --- |
| `judge_program/build/` | Release，`ENABLE_HIKROBOT=OFF` |
| `judge_program/build-hik/` | Release，`ENABLE_HIKROBOT=ON` |
| `judge_program/contestant_program/build/` | Release，通过现有 `build_contestant.sh` 配置与编译 |

三份活动缓存的 `CMAKE_HOME_DIRECTORY` 和 `CMAKE_CACHEFILE_DIR` 均指向 `2027RM` 下的新位置，选手缓存中的 `JUDGE_PROGRAM_DIR` 也已重新生成。活动构建文本文件扫描未发现最初项目根目录或 `2026RM` 旧根目录。此次使用已安装的 GCC 13.3.0 和 OpenCV 4.6.0，没有重装或重新构建依赖库。

## 检查通过但无需修改

- `judge_program/scripts/run_match.sh`：从脚本位置推导裁判根目录，先选择海康版，再回退普通版；不依赖旧绝对路径。
- `judge_program/scripts/build_contestant.sh`：根据调用者提供的工程目录配置、编译；以新位置的绝对工程路径调用成功。
- 两份脚本通过 `bash -n` 语法检查。相对选手路径仍按调用时终端所在目录解析，这是原有接口约定。
- 裁判、选手模板与相机封装的 CMake 源文件使用相对源码引用或 CMake 当前目录变量，没有需要替换的旧项目绝对路径。
- 新海康裁判的 ELF RUNPATH 指向新项目中的 SDK 库目录；清除 `LD_LIBRARY_PATH` 后检查依赖仍全部可解析，启动亦正常。

## 验证记录

- 三个当前工程配置与编译成功，海康构建同时生成 `hikrobot_camera_build/read_camera`；未启动该相机示例。
- `ctest --test-dir judge_program/build --output-on-failure`：6/6 通过。
- `ctest --test-dir judge_program/build-hik --output-on-failure`：6/6 通过。
- 测试覆盖评分、文件协议、灯板状态序列、配置、伪串口及使用 SDK 替身的相机回归；不会访问实体硬件。
- 普通版与海康版均以 `--source synthetic --board-controller console --max-frames 3 --prediction-timeout-ms 0 --seed 123` 启动，显式指定配置绝对路径，退出码均为 0，均输出 `finished frames=3`。
- 本轮启动验证使用独立共享内存名 `/peixun_path_migration_2027_standard`、`/peixun_path_migration_2027_hik`，已随正常退出释放；运行文件隔离在 `/tmp/peixun-path-migration-2027.hdUyb0/`，未覆盖项目现有 `runtime/`。首次迁移的验证目录 `/tmp/peixun-path-migration.XvItxh/` 不作为本轮证据。
- 本次没有启动选手图形界面或进行裁判与选手的完整联调。未启动选手时出现 `answer=MISSING result=WRONG` 为预期现象，不代表启动失败。
- `git diff --check` 通过。

## 未处理与边界

- `2024-algorithm-group-training/校赛代码格式/build/` 的 `/home/rm/...` 缓存保留：这是历史参考工程，不是本次迁移的当前裁判构建。
- 既有相机色彩修复、相关文档与测试等未提交修改全部保留，本次没有回退、提交或推送。
- 赛事资料统一目录为 `../历史规则参考/`，本次未搬动、改写任何赛事资料，也未修改规则或业务算法。
- 旧会话的工作目录元数据、已打开终端的当前目录、用户手工设置的 `JUDGE_BIN` 或 `LD_LIBRARY_PATH` 不属于仓库文件；本次不修改编辑器全局状态或 shell 配置。请重新打开新目录并清除仍指向旧目录的手工覆盖值。
- 海康相机能否枚举、MVS 画面、USB 权限、灯板供电及串口应答等硬件事项均未实测，不能从此次软件验证推断硬件正常。

## 迁移后使用

```bash
cd /home/kendas/桌面/2027RM/peixun/judge_program

# 无硬件联调；显式覆盖当前配置中的 UART/海康默认模式
./scripts/run_match.sh ./contestant_program/build/contestant_example \
  --source synthetic --board-controller console --max-frames 300 --seed 123
```

上述联调会启动选手模板的图像窗口，需要可用桌面显示环境；本次只做了前述非图形启动检查，没有执行这条完整联调命令。实机使用仍按 `judge_program/README.md` 检查硬件与配置。
