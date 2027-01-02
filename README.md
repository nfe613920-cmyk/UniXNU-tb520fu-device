# Lenovo TB520FU · macOS 27.3 设备仓

这是 Yoga Tab Plus / YOGA Pad Pro（`lapis`，SM8650）的 Format 2 板级仓库。目标系统 `26C5035r`，实测天马 NT36532 面板，默认 120 Hz。

**[当前构建教程和功能表](https://github.com/nfe613920-cmyk/UniXNU-TB520FU/blob/main/README.zh-CN.md)** · [框架 main](https://github.com/nfe613920-cmyk/UniXNU-TB520FU/tree/main) · [板级配置](board.toml) · [内核配置](configs/tb520fu_macos_defconfig) · [依赖锁](unixnu.lock)

## main 分支与配套版本

B-222 对应框架 [4732fa2](https://github.com/nfe613920-cmyk/UniXNU-TB520FU/commit/4732fa2) 和设备 [9f9f9ad](https://github.com/nfe613920-cmyk/UniXNU-tb520fu-device/commit/9f9f9ad)。两仓请使用同名分支。当前配置为 6 GiB 内存窗口、120 Hz 和 23 项 addon。USB CDC-ACM 和 USB SSH 调试仅留在 `dev`。

B-222 发布包沿用单系统 Android boot v4 头 `0x1c0001a4` 和 `LapisSlotSuccess`，保留双系统引导与 USB 2.0 Host。主线使用 RELEASE 固件，XNU 仍为 DEVELOPMENT。板级串口、USB SSH 和实验性浅睡跟踪不进入发布版。

按[构建说明](BUILD.md)准备依赖、独立输出目录和[本地配置模板](configs/unixnu.main.toml.example)。从工作区根目录执行以下命令。脚本只构建并校验镜像，不会操作设备。

```bash
./work/tb520fu-main/build-tb520fu.sh main
```

## 真机状态与代码入口

以下为同一测试机的跨版本分项结果。每次更新仅复测部分功能。

| 子系统 | 已验证 | 仍需处理 |
| --- | --- | --- |
| [存储](package/Tb520fuSourceStorage/) 与 [系统设置](package/BootWatchdogPolicy.c) | UFS/APFS 桌面、Apple 账号登录、App Store 下载、远程登录设置重启保持 | 沿用本机身份和持久化 Data，保留 watchdogd 保护 |
| [GPU](package/Tb520fuA750/)、[背光](package/Tb520fuBacklight/) 与 [输入](package/Tb520fuPogo/) | NativeMetal、双 KTZ8866、触摸、主动笔、实体键、磁吸键盘和触控板 | 天气连续启动退出三次通过，登录恢复与长期运行待测。 |
| [Iris33](package/Tb520fuIris/) | H.264 720p、HEVC 720p/1080p/4K 硬编硬解及空闲恢复 | P010、VP9、Safari、长播放 |
| [音频](package/Tb520fuAudio/) 与 [蓝牙](package/Tb520fuBluetooth/) | 六路扬声器、WCD9395 内置麦克风、蓝牙配对、播放和唤醒重连 | 保留音量限幅。蓝牙麦克风本地回放音质欠佳，双向通话待测 |
| [Wi-Fi](package/Tb520fuWifi/) | 原生菜单、WPA2、DHCP、冷启自动加入、无线 SSH | 隐藏热点、组密钥轮换、长期稳定性 |
| [传感器](package/Tb520fuSensors/) | 环境光、加速度、重力、方向。ADSP Fatal 和遥测失效已有检测 | 崩溃根因与恢复、磁吸盖霍尔翻转待查 |
| [电源](package/Tb520fuPower/) 与 [浅睡](package/LapisStandby.inc) | 八核、四域 EPSS、共享 L3 调频、19 路 CPU 温控、电池显示、电源键唤醒 | **睡后插电可能无法充电**，长待机功耗待测 |
| [USB-C](package/Tb520fuOtg/) | USB 2.0 Host 已在 B-197 用双 Type-C 键盘验证供电、HID 枚举和实际输入，B-198 已纳入发布包 | USB DAC 和 DP 待测 |
| 相机 | B-222 临时引导已验证三摄预览、切换与反复关流 | 微距清晰度和跨启动稳定性待测 |
| 其他外设 | 振动尚未验收 | 待单项验证 |

## 已知问题与回归检查

- **先睡后插原充**。浅睡中 PMIC 接收槽可能占满，插电后未必开始充电。手动唤醒后测到约 20 W，无法证明睡中已充电。详细事件跟踪与回归用例保留在 dev。
- **USB 键盘回归**。同时检查供电、系统 HID 设备和实际输入。接电脑或原装充电器时不应误进 Host。见[角色选择](package/Tb520fuOtg/Tb520fuOtgRole.h)和 [USB2 PHY](package/Tb520fuOtg/Tb520fuUsb2Phy.h)。
- **发布验证**。保留 [SEC 发布准备脚本](scripts/prepare-release-sec.py)及[镜像校验](scripts/verify-tb520fu-image.py)。检查串口参数和调试符号，分别验证单系统启动与双系统菜单，避免将开发版的 USB 调试通道带入发布镜像。

## 主机回归测试

以下测试在 Ubuntu 的设备仓根目录运行，无需连接平板。它们覆盖状态机和模拟设置文件，硬件时序、供电与枚举仍需真机验证。

```bash
set -euo pipefail
OUT=$(mktemp -d)
for test in otg_host; do
  g++ -std=c++17 -Wall -Wextra -Werror "tests/test_$test.cpp" -o "$OUT/$test"
  "$OUT/$test"
done
gcc -std=c11 -Wall -Wextra -Werror tests/test_launchd_policy.c -o "$OUT/launchd"
"$OUT/launchd"
```

提交 PR 请注明两仓提交号、面板和系统版本、测试步骤、预期与实际结果，并对日志脱敏。USB CDC 调试仅限开发分支。

## 使用与开发边界

- 仅在匹配的测试设备上临时引导。即便不刷写分区，启动后仍可能更新 Data 上的驱动和固件。请先备份，勿在未准备存储布局的平板上试启动。
- 背光与音频共用 QUP1 SE6/SE7，访问需串行化。保持 GPIO 72/73 的面板偏压配置。GPIO 119 用作 Pogo TX 使能，勿同时用作振动复位。
- 在 `dev` 开发并记录真机结果，验收后再考虑合入 `main`。外部输入放在仓库外的 `inputs/`，产物和日志放在 `build/`。不要提交设备身份、系统镜像、密钥或个人数据。
- 优先核对 UniXNU、NativeMetal、其他在维护的设备移植和本机实时设备树。硬件参数不可直接套用到其他设备。

## 实机核实的硬件基线（`ZUI_18.5.10.037_ST_260929`）

以下参数来自测试机的实时设备树（`qcom,lapis-qrd`）。不同容量和批次须重新核对，切勿套用分区地址。

- **SoC / CPU**：Qualcomm SM8650（`pineapple`），8 核 `2+3+2+1`
  - `cpu0-1`：`0xd80`（A520，最高 2.2656 GHz）
  - `cpu2-4`：`0xd81`（A720，最高 3.1488 GHz）
  - `cpu5-6`：`0xd81`（A720，最高 2.9568 GHz）
  - `cpu7`：`0xd82`（X4，最高 3.3024 GHz）
- **GPU / 视频**：Adreno 750（`gen70900`，`gpu_microcode_region@9b09a000` 8 KiB），Iris33（`vpu33_4v.mbn`）
- **显示面板**：`2944×1840` Tianma NT36532（双 4-lane DSI + DSC 1.1 video mode，30/60/90/120/144 Hz；`splash_region@d5100000` 43 MiB）
- **背光**：双 KTZ8866（`QUP1_SE6` `0xa98000` / `QUP1_SE7` `0xa9c000` `0x11`，`hwen=GPIO82`，`enp=GPIO72`，`enn=GPIO73`，`max=2047`）
- **音频**：6× `aw882xx_smartpa`
  - `0xa98000`：`0x34` (ch0)、`0x36` (ch2)、`0x35` (ch4)，复位 `GPIO128`
  - `0xa9c000`：`0x34` (ch1)、`0x35` (ch3)、`0x36` (ch5)，复位 `GPIO28`
- **振动马达**：`haptic_hv_r@5A`、`haptic_hv_l@5B`（挂于 `0xa9c000`）
- **触控 / 手写笔**：Novatek NT36532 SPI（`a90000.spi`）
- **磁吸键盘 / 触控板**：3-pin Pogo UART `QUP2_SE2`（`0x888000`，`/dev/ttyHS1`），DT 引用 GPIO `10/11/173/198/171/119/180/200`
- **电池**：`10,200 mAh`（PMIC GLINK `battmgr`）

---

## 天马 NT36532 刷新率

在 `board.toml` 的内核参数中只保留一个 `vsync=` 项。默认 `vsync=120` 使用固件的 120 Hz 扫描，每帧通知一次。设为 `vsync=60` 可改为每两帧通知一次。实验选项 `vsync=144` 在启动时切换双 DSI 时序，核对两路 INTF 帧计数后再发布刷新率。若切换验证失败，驱动会尝试恢复 120 Hz。未提供运行中切换。

本机实测 144 Hz 下主动笔无效，切回 120 Hz 后恢复正常。
