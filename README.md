# Nikon Z5 II (C1.20) QEMU

基于 **QEMU v10.2.4** 与 [WonderLantern/z63-qemu](https://github.com/WonderLantern/z63-qemu) 移植的 Nikon Z5 II（固件 C1.20）仿真器。

> **说明**：本仓库采用直接移植方案，复用 `-machine nikon-z63` 机器名与外设框架，原地适配了 Z5 II C1.20 的 DRAM 映射、SD2、GENADC、5×6 GPIOF 按键矩阵、Photo/Video 拨杆、SNOR 回写与实时取景色彩管线（`Z52_COLOR_PIPE`），不再保证 Z 6III 原固件兼容。  
> 本仓库**不包含**任何 Nikon 原厂固件、密钥或相机私有数据。

## 目录补充说明

```text
SHA256SUMS                    Z5 II C1.20 原厂解包文件 SHA-256 校验清单
z52-tools/
├── run_z52.sh                一键启动脚本（首次自动生成 SNOR/RAW 并初始化 NAND）
├── smoke.sh                  无头冒烟测试（校验 SHA256SUMS + 原厂/自定义固件启动）
├── build_snor_user.py        生成合成 SNOR_USER 镜像（snor_user_z52.bin）
├── nand_provision.py         通过固件自身 ANAND 写入接口生成 nand_z52.img
└── make_sensor_raw.py        生成 NZ9RAW1 传感器测试图（ColorChecker / 图片转 RAW）
```

## 已支持功能

- **双系统启动**：EXPEED 7 RTOS（3× Cortex-A53）+ Linux（第 4 核）+ 机身 MCU（STM32F4 / Cortex-M4，`ex2270_010000.bi`）。
- **显示与菜单**：2D GFX 引擎与 scanout 合成输出（`1024×682`），支持完整菜单浏览、HUD 与拍照/视频界面。
- **按键与拨杆**：
  - 5×6 GPIOF 按键矩阵（`play`、`i`、`disp`、`menu`、`up`/`down`/`left`/`right`、`ok`、`delete`、`zoom-in`/`zoom-out`、`iso`、`exp-comp`、`picture-ctrl`、`movie`、`fn`/`fn2`、`release-mode` 等）。
  - 半按/全按快门、`AF-ON`、触摸屏点击与拖拽。
  - Photo/Video 拨杆（GUI 按 `V` 键或 QMP `lever=photo|video`）。
- **实时取景与色彩管线**：支持 `NZ9RAW1` 测试图注入（`z9-capture=on`），以及环境变量 `Z52_COLOR_PIPE=off|auto|log|va` 控制的 EXPEED 7 ISP / View Assist 实时渲染（在 Video 模式下自动门控）。
- **存储与持久化**：NAND（`nand=`）、SNOR_USER 回写持久化（`snor-user=`）、SD 卡槽与 TCG 日志插件（`libz63log.so`）。

## 已知限制

- **指令拨轮未重映射**：`dial-main` / `dial-sub` 在 `hw/arm/nikon-z63-mcukeys.h` 中仍沿用 Z 6III 引脚（`PE7/PE13`、`PF11/PF14`），暂不支持通过拨轮调参，可使用方向键操作菜单。
- **仅仿真模型**：传感器、镜头为合成/桩模型；机械快门、连拍、USB/Wi-Fi/蓝牙与真实散热/时序未完整建模。

## 构建依赖与编译

### Ubuntu / WSL2

```bash
sudo apt-get update
sudo apt-get install -y \
  git build-essential clang ninja-build meson pkg-config python3 \
  libglib2.0-dev libpixman-1-dev libfdt-dev device-tree-compiler \
  libjpeg-turbo8-dev libx264-dev libx265-dev libslirp-dev \
  libgtk-3-dev libsdl2-dev zlib1g-dev flex bison
```

### 编译 QEMU 与 TCG 日志插件

```bash
./configure --target-list=aarch64-softmmu --enable-plugins --enable-gtk --enable-sdl --disable-docs --disable-werror
ninja -C build qemu-system-aarch64

# 编译固件日志插件（可选）
cc -O2 -shared -fPIC -Iinclude/qemu $(pkg-config --cflags glib-2.0) \
  z63-tools/plugins/z63log.c -o z63-tools/plugins/libz63log.so \
  $(pkg-config --libs glib-2.0)
```

> macOS 用户可改用 Homebrew 安装依赖，并在 `./configure` 时使用 `--enable-cocoa --disable-pvg`。

## 准备固件与校验

用户需自行准备 Nikon Z5 II C1.20 官方固件解包后的 `.bi` 文件，并在固件目录中用仓库根目录的 `SHA256SUMS` 校验：

```bash
(cd /path/to/unpacked_z52 && sha256sum -c /path/to/z52-qemu/SHA256SUMS)
```

| 文件名 | 用途 |
| --- | --- |
| `eg2270_0120i0.bi` | EXPEED 7 主 RTOS 镜像（`-bios`） |
| `li2270_0120i0.bi` | Linux 组件（NISI 容器，首次自动写入 `nand_z52.img`） |
| `ex2270_010000.bi` | 机身 MCU（STM32F4）固件（`mcu-image=`） |
| `vr2270_010000.bi` | 同包其余组件（仅校验，不加载） |

## 快速启动与测试

### 1. 一键启动（首次会自动生成 `snor_user_z52.bin`、`bars.raw` 并初始化 `nand_z52.img`）

```bash
# 交互 GUI 窗口
./z52-tools/run_z52.sh --fw-dir /path/to/unpacked_z52

# 无头模式启动并截图到 run_z52/frame.png
./z52-tools/run_z52.sh --fw-dir /path/to/unpacked_z52 --headless --wake-hud

# 使用自定义固件（如 eg2270_full.bi）
./z52-tools/run_z52.sh --fw-dir /path/to/unpacked_z52 --fw /path/to/eg2270_full.bi
```

### 2. 冒烟测试（校验 + 原厂固件 + 可选自定义固件）

```bash
./z52-tools/smoke.sh --fw-dir /path/to/unpacked_z52
./z52-tools/smoke.sh --fw-dir /path/to/unpacked_z52 --custom-fw /path/to/eg2270_full.bi
```

### 3. 快捷键与接线说明

- **GUI 快捷键**：`V` 切换 Photo/Video 拨杆，`M` 打开 MENU，`I` 打开 i 菜单，方向键与 `Enter` 对应十字键与 OK，`H`/`Space` 对应半按/全按快门。
- **接线约束**：`mcu-wires` 使用 `B14=a3:2+E3=a3:3+D12=a4:3+G6=a4:7+G8=a3:12+D7=a3:7`，**禁止**接入 `F4`（会与 `GPIOF` 按键矩阵冲突）。
- **QMP 提示**：`-qmp` Unix socket 同一时间只服务一个客户端。

## 致谢与协议

- 上游 QEMU 代码遵循 GNU GPL v2（见 [COPYING](COPYING)）。
- 机器框架与外设模型基于 [WonderLantern/z63-qemu](https://github.com/WonderLantern/z63-qemu) 与 `z9-qemu`。
