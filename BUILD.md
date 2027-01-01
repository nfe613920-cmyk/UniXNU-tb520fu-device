# TB520FU 双版本构建

目标为 Ubuntu 24.04 / WSL2 上的 macOS 27.3（26C5035r）。在项目根目录执行，入口只做主机构建与校验，不连接平板。两版均为候选镜像，实机记录来自此前的开发版。

| 选择 | 框架 | 设备仓 | UEFI 和 package | 输出根目录 |
| --- | --- | --- | --- | --- |
| main | `work/main` | `work/tb520fu-main` | RELEASE | `build/tb520fu-main` |
| dev | `work/dev` | `work/tb520fu` | DEBUG | `build/tb520fu-dev/dual` |

框架和设备工作树须检出同名本地分支。两版 XNU 沿用 `DEVELOPMENT_ARM64_BCM2837` 和 16 KiB 页。main 去掉板级 USB 调试通道、串口启动参数和实验性浅睡跟踪，保留无线远程登录设置、watchdogd 保护和 USB Host 驱动。dev 保留调试通道与跟踪。不要把 dev 整分支合入 main。

## 一次性准备

1. 参阅[框架教程](https://github.com/nfe613920-cmyk/UniXNU-TB520FU/blob/main/README.zh-CN.md)准备外部依赖和 23 项 addon。教程的历史固定提交用于复现旧版本，双版本入口要求上表的分支布局。使用 Python 3.11+、mtools、flock、LLVM 18、`/opt/unixnu-linux` 和 `build/linux-mach-o/llvm-arm64e/bin/clang`。
2. 每版各自准备 `<输出根目录>/uefi-sheng`（66421cb），应用对应设备仓的 `firmware/overlay/`、0001、0002，按教程为各版执行 defconfig 和 fetch 以准备独立 feeds。不要把 UEFI、feeds、临时目录或对象目录软链接到另一版。main 固件预检会在自己的 SEC 源中为串口构造函数补上条件编译，重复执行不会叠加。
3. 从对应设备仓的 `configs/unixnu.main.toml.example` 和 `configs/unixnu.dev.toml.example` 复制到 `inputs/tb520fu/unixnu.main.toml`、`inputs/tb520fu/unixnu.dev.toml`，仅在缺少配置时创建，权限 0600。填入本机原有的私有平台种子，核对 DTB、IPSW、KernelCache、Data、蓝牙和 Iris33 固件。路径相对于 TOML 所在目录。两个配置可以共用只读输入，模板沿用 B-063 的 `combo1/addon.bin` 与 `combo1/hal/owner.bin`，如自行准备请同步修改两项路径。B-222 的 main 模板允许启动天气。旧配置需从 deny-exec 列表移除 Weather 可执行路径，保留 mobileactivationd 和 cryptexd。
4. 准备同一固件的 CamX 模组目录（TB520FU_CAMERA_DIR）与实机设备树（TB520FU_LIVE_DTB），默认路径见本仓构建脚本。使用本仓的 main 脚本构建 RELEASE。
5. 在根目录可用 `ln -s work/tb520fu-main/build-tb520fu.sh build-tb520fu.sh` 创建快捷入口。只有一个版本时可直接用所选设备仓内的脚本。

## 构建与检查

```bash
./build-tb520fu.sh main
./build-tb520fu.sh dev
./build-tb520fu.sh main verify
./build-tb520fu.sh dev verify
```

默认 `all` 顺序执行 `kernel`（含 defconfig）、`package`、`firmware`、`payload`、`bootimg` 和 `verify`。单阶段命令复用已有产物，改动源码后应重跑 all。同一版本有互斥锁。各阶段日志在输出根目录。

verify 解开 Android boot v4、核对固件和 FAT 内容，逐字节比较内核、addon、owner 信任缓存和 Data，检查 120 Hz、默认传感器、必需驱动与两版调试符号。成功后输出 SHA-256，并在输出根目录保存带版本和哈希前缀的镜像。工作文件 `boot/boot.img` 可被下次构建替换，归档不会覆盖不同内容。不要公开私有配置或镜像。

主机校验无法证明可进入桌面。main 首次实测仍需确认 GPU 和显示启动、音频、无线网络、外设及休眠恢复。睡后插电和 USB-C 键盘问题仍未解决。
