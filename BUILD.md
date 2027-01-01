# TB520FU 双版本构建

目标为 Ubuntu 24.04 / WSL2 上的 macOS 27.3（26C5035r）。在项目根目录执行，入口只做主机构建与校验，不连接平板。两版均为候选镜像，实机记录来自此前的开发版。

| 选择 | 框架 | 设备仓 | UEFI 和 package | 输出根目录 |
| --- | --- | --- | --- | --- |
| main | `work/main` | `work/tb520fu-main` | RELEASE | `build/tb520fu-main` |
| dev | `work/dev` | `work/tb520fu` | DEBUG | `build/tb520fu-dev/dual` |

框架和设备工作树须检出同名本地分支。两版 XNU 沿用 `DEVELOPMENT_ARM64_BCM2837` 和 16 KiB 页。main 去掉板级 USB 调试通道、串口启动参数和实验性浅睡跟踪，保留无线远程登录设置、watchdogd 保护和 USB Host 驱动。dev 保留调试通道与跟踪。不要把 dev 整分支合入 main。

## GitHub Actions 主机检查

[TB520FU host CI](.github/workflows/tb520fu.yml) 在包含该工作流的分支推送、PR 更新时运行。PR 按目标分支检查，面向 `main` 或 `release/*` 时拒绝板级 CDC 文件、链接配置和调试启动参数。工作流只读，无需仓库密钥。

本地复跑使用 Ubuntu 24.04、Git、Python 3.12、GCC/G++、device-tree-compiler 和 mtools。双系统测试从设备仓同级的 `dev/scripts/dual_sys` 和 `dev/drivers/DarwinBoot/Test` 导入模块。CI 固定了框架和 DarwinBoot 提交，更新框架时应一并核对其 DarwinBoot 子模块版本。

在设备仓根目录运行以下命令。检查 PR 时可设置 `TB520FU_TARGET` 为目标分支名。

```bash
bash tests/ci-host.sh
```

检查涵盖板级配置、补丁清单、设备树编译、脚本语法、双系统布局、构建入口和 ASan/UBSan 主机测试。构建入口测试使用模拟框架命令。完整 arm64e 内核、私有固件、相机硬件测试与引导镜像仍需按下文在本地验证。

## 一次性准备

1. 参阅[框架教程](https://github.com/nfe613920-cmyk/UniXNU-TB520FU/blob/main/README.zh-CN.md)准备外部依赖和 23 项 addon。教程的历史固定提交用于复现旧版本，双版本入口要求上表的分支布局。使用 Python 3.11+、mtools、flock、LLVM 18、`/opt/unixnu-linux` 和 `build/linux-mach-o/llvm-arm64e/bin/clang`。
2. 每版各自准备 `<输出根目录>/uefi-sheng`（66421cb），应用对应设备仓的 `firmware/overlay/`、0001、0002，按教程为各版执行 defconfig 和 fetch 以准备独立 feeds。不要把 UEFI、feeds、临时目录或对象目录软链接到另一版。main 固件预检会在自己的 SEC 源中为串口构造函数补上条件编译，重复执行不会叠加。
3. 从对应设备仓的 `configs/unixnu.main.toml.example` 和 `configs/unixnu.dev.toml.example` 复制到 `inputs/tb520fu/unixnu.main.toml`、`inputs/tb520fu/unixnu.dev.toml`，仅在缺少配置时创建，权限 0600。填入本机原有的私有平台种子，核对 DTB、IPSW、KernelCache、Data、蓝牙和 Iris33 固件。路径相对于 TOML 所在目录。两个配置可以共用只读输入，模板沿用 B-063 的 `combo1/addon.bin` 与 `combo1/hal/owner.bin`，如自行准备请同步修改两项路径。B-209 集成版 dev 模板已允许天气启动。复用旧 dev 配置时，仅从 `deny-exec` 的逗号分隔列表中移除 `/System/Applications/Weather.app/Contents/MacOS/Weather`。main 模板仍保留天气限制。
4. 在根目录可用 `ln -s work/tb520fu/build-tb520fu.sh build-tb520fu.sh` 创建快捷入口。只有一个版本时可直接用所选设备仓内的脚本。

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

---

## 历史参考（旧版 22 项 addon，仅供追溯）

# 在 Linux / WSL2 构建 TB520FU 的 macOS 27.3 引导镜像

[返回设备进度](README.md) · [框架构建说明](https://github.com/nfe613920-cmyk/UniXNU-TB520FU/blob/3de9aa3c3f7d85db5a03e8f38a7c7552c939a116/docs/zh/building.md)

目标是从源码生成 **Android boot v4 格式的 `boot.img`**，复现天马屏 120 Hz、原生 Wi-Fi 和蓝牙的开发配置。本文覆盖主机工具、源码、输入校验、编译、打包和引导前验收。首次安装 macOS、分区和恢复系统不在本文范围内。

> **先判断能否复现。** 两个 Git 仓库不提供 Apple 系统、设备固件、个人 Data 种子或已签名的图形运行时。只有源码时，可以准备工具链和检查配置。完成开发版打包还需要第 2 节的外部输入。临时引导也可能写入 Data，请只使用已备份、已有匹配 APFS 系统卷和持久化 Data 布局的测试机。

## 1. 创建独立工作目录

验证环境为 Ubuntu 24.04 x86_64。Windows 用户可在 PowerShell 7 运行 `wsl.exe -d Ubuntu-24.04`。以下命令在**同一个 Bash 会话**按顺序执行，使用 Linux 文件系统，保留大小写、执行位和符号链接。LLVM、XNU 和 IPSW 都需要大量空间，先用 `df -h "$HOME"` 和 `free -h` 检查资源。内存紧张时下调并行数。

以下操作只用于全新目录。已有工作树请另选目录，尤其不要对正在开发的分支执行检出或覆盖操作。

```bash
set -euo pipefail
umask 077
sudo apt-get update
sudo apt-get install -y git curl ca-certificates python3 python3-venv python3-pip \
  build-essential cmake ninja-build clang-18 llvm-18 lld-18 nasm acpica-tools \
  device-tree-compiler mtools dosfstools gzip xz-utils zstd unzip patch
ROOT="$HOME/lapis-build"
mkdir "$ROOT"
F="$ROOT/work/dev"
I="$ROOT/inputs/tb520fu"
T="$ROOT/build/linux-mach-o"
export UNIXNU_DEVICE="$ROOT/work/tb520fu" UNIXNU_OUT="$ROOT/build/tb520fu-dev"
D="$UNIXNU_DEVICE"
U="$UNIXNU_OUT/uefi-sheng"
export TMPDIR="$UNIXNU_OUT/tmp" PYTHONDONTWRITEBYTECODE=1
mkdir -p "$ROOT/work" "$I" "$T" "$TMPDIR"
checkout_pin() {
  git clone --no-checkout "$1" "$2"
  git -C "$2" checkout --detach "$3"
}
checkout_pin https://github.com/nfe613920-cmyk/UniXNU-TB520FU.git "$F" 3de9aa3c3f7d85db5a03e8f38a7c7552c939a116
checkout_pin https://github.com/nfe613920-cmyk/UniXNU-tb520fu-device.git "$D" 9e010f66e6b539bae6ff83649f35b23c550b1069
checkout_pin https://github.com/UniXNU/uefi-sheng.git "$U" 66421cb7bb5694843aec8de1ca3d1de4c20cca38
git -C "$F" submodule update --init --recursive
git -C "$D" submodule update --init --recursive
cd "$F"
```

设备基线刻意固定在 Wi-Fi 误报修复提交，方便核对真机结果。使用较新的 `dev` 时同步复核 [board.toml](board.toml)、[feeds.toml](feeds.toml)、[unixnu.lock](unixnu.lock) 和固件要求。

## 2. 准备外部输入

将以下文件放在 `$I` 下。密钥、平台身份、Data 和包含它们的镜像均留在本机。

| 相对路径 | 来源及用途 |
| --- | --- |
| `device-dump/live.dtb` | 本机原厂环境导出的二进制实时设备树。可从有读取权限的 Android 环境导出 `/sys/firmware/fdt`。不要把文本 DTS 改名 |
| `UniversalMac_27.3_26C5035r_Restore.ipsw` | 自行从 Apple 获取的对应完整恢复包，用于提取匹配的内核缓存 |
| `firmware/vendor/bt_firmware/image/hmtbtfw20.tlv` 和 `hmtnv20_Lapis.bin` | 本机 ZUI vendor 的蓝牙补丁和 NVM。[服务构建脚本](scripts/build-tb520fu-macos27-services.py) 逐项校验哈希 |
| `data.dbr` | 与本人测试机持久化布局和身份匹配的打包 Data 种子。开发基线逻辑容量为 128 GiB。不能用空文件或裸 APFS 镜像代替 |
| `runtime/bdf.bin`、`runtime/owner.bin` | 配套的 NGPUADD2 完整包和 owner trust cache。可从自己已验证的构建中取用，或按第 5 节组合。这里的 `bdf.bin` 是整个 addon，单独的无线板级数据无法替代它 |

记录原设备使用的非零 64 位十六进制平台种子，稍后在本地输入。已部署的设备要沿用原值。该版本的 `[payload.runtime]` 已关闭自动生成，框架不会自动补齐这些个人输入。

```bash
export TB520FU_BT_FW="$I/firmware/vendor/bt_firmware/image"
# B-202 集成分支使用实机匹配的 CamX 模组和设备树。
export TB520FU_CAMERA_DIR="$ROOT/repos/proprietary_vendor_lenovo_TB520FU/proprietary/vendor/lib64/camera"
export TB520FU_LIVE_DTB="$I/device-dump/live.dtb"
for file in "$I/device-dump/live.dtb" "$I/UniversalMac_27.3_26C5035r_Restore.ipsw" \
  "$TB520FU_BT_FW/hmtbtfw20.tlv" "$TB520FU_BT_FW/hmtnv20_Lapis.bin" "$I/data.dbr"; do
  test -s "$file" || { echo "缺少 $file"; exit 1; }
done
fdtget -t s "$I/device-dump/live.dtb" / compatible
(cd "$D" && python3 -B tests/check_wifi_dtb.py "$I/device-dump/live.dtb" &&
 python3 -B tests/check_bt_dtb.py "$I/device-dump/live.dtb")
```

核对 `qcom,lapis-qrd`、SM8650 和两项检查的输出。若板型、屏幕或固件不一致，先核对差异。

## 3. 安装主机工具并构建 arm64e Clang

安装器会使用管理员权限安装系统依赖及 XNU 兼容工具，建议在专用 Linux 环境运行。先检查脚本和软件包列表。

```bash
cd "$F"
export UNIXNU_TOOLCHAIN=/opt/unixnu-linux
python3 scripts/linux/setup-toolchain.py --print-packages
sudo env TMPDIR="$T" PYTHONUNBUFFERED=1 python3 scripts/linux/setup-toolchain.py \
  --package-manager apt -j 4 2>&1 | tee "$T/setup.log"
python3 scripts/linux/setup-toolchain.py --check
for tool in clang ld libtool nm lipo mig iig; do xcrun --find "$tool"; done
```

保留标准工具链，另编内核专用 Clang。框架补丁提供 XNU 内建函数，设备补丁支持指针认证参数和内核 ABI。

```bash
L="$T/llvm-project"
git clone --filter=blob:none --no-checkout https://github.com/llvm/llvm-project.git "$L"
git -C "$L" checkout --detach 58c46bae21181fb4240cf964461bea738d96d50e
for p in "$F/scripts/linux/llvm-xnu-builtin-type.patch" \
  "$D/patches/llvm/0001-llvm-ptrauth-null-values.patch" \
  "$D/patches/llvm/0002-arm64e-kernel-abi.patch"; do
  git -C "$L" apply --check "$p"
  git -C "$L" apply "$p"
done
cmake -G Ninja -S "$L/llvm" -B "$T/obj" -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_ENABLE_PROJECTS=clang -DLLVM_TARGETS_TO_BUILD=AArch64 \
  -DLLVM_ENABLE_ASSERTIONS=ON -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF \
  -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_PARALLEL_LINK_JOBS=1 \
  -DCMAKE_INSTALL_PREFIX="$T/llvm-arm64e"
ninja -C "$T/obj" -j4 install-clang install-clang-resource-headers
export CROSS_CLANG="$T/llvm-arm64e/bin/clang"
echo 'int probe(void) { return 42; }' | "$CROSS_CLANG" -target arm64e-apple-macos26.0 \
  -mllvm -arm64e-kernel-abi -x c -c - -o "$T/probe.o"
python3 - "$T/probe.o" <<'PY'
import struct, sys
with open(sys.argv[1], 'rb') as f:
    assert struct.unpack('<III', f.read(12)) == (0xfeedfacf, 0x100000c, 0xc0000002)
print('arm64e kernel ABI OK')
PY
```

若得到 `0x80000002`，检查 `CROSS_CLANG` 和第二个设备补丁。不要修改已编译文件的头部来跳过检查。

## 4. 准备 UEFI、配置和源码依赖

下面的复制和补丁只在第 1 节新建的专用 UEFI 目录做一次。框架会按板级配置初始化所需 Mu 子模块。

```bash
cd "$F"
cp -a "$D/firmware/overlay/." "$U/"
for p in "$D/firmware/0001-simplefb-validate-region-and-propagate-gop-errors.patch" \
         "$D/firmware/0002-bootshim-unxnfat1-mailbox.patch"; do
  git -C "$U" apply --check "$p"
  git -C "$U" apply "$p"
done
test -f "$U/Resources/Configs/tb520fu.toml"
export CLANG_BIN=/usr/lib/llvm-18/bin
OS=macos-27.3-26C5035r
CFG="$I/unixnu.local.toml"
read -rsp '输入本机平台种子（1 至 16 位十六进制，不含 0x） ' seed
echo
[[ "$seed" =~ ^[[:xdigit:]]{1,16}$ && "$seed" =~ [1-9a-fA-F] ]] || exit 1
export UNIXNU_UNIQUE_CHIP_ID="$seed"
unset seed
cat > "$CFG" <<'TOML'
[build]
device = "../../work/tb520fu"
dtb = "device-dump/live.dtb"
ipsw = "UniversalMac_27.3_26C5035r_Restore.ipsw"
kernelcache = "../../build/tb520fu-dev/ipsw/26C5035r/kernelcache.decompressed"
gpu_backend = "native"
jobs = 4
target = "DEBUG"
uefi = "../../build/tb520fu-dev/uefi-sheng"
data_ramdisk = "data.dbr"
TOML
./unixnu defconfig tb520fu_macos_defconfig -D "$D" --os "$OS" --config "$CFG"
./unixnu fetch --os "$OS" --config "$CFG"
./unixnu status --json --os "$OS" --config "$CFG"
./unixnu ipsw info --os "$OS" --config "$CFG"
./unixnu ipsw fetch KernelCache --os "$OS" --config "$CFG"
KC="$UNIXNU_OUT/ipsw/26C5035r/kernelcache.decompressed"
echo "d1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9  $KC" | sha256sum -c -
```

TOML 中的相对路径以配置文件所在目录为起点。确认输出为 `tb520fu`、`26C5035r` 和 `tb520fu_macos`。重新打开终端后需恢复变量并重新输入种子，不要重复应用补丁。

## 5. 准备图形、音频和 Wi-Fi 运行时

**已有配套的完整包**时，直接使用第 2 节的文件，跳过下面的可选合并步骤。开发机上曾验证的 22 项版本 SHA-256 如下。自己签名或改变输入后，哈希会变化。

```text
df4c352432cde45c9755894eea6a84a3d92ed0454c6699abc03346a950487699  runtime/bdf.bin
8ea5e4d842c649713f17a8aa7b21b4b5fb579bb07359065cb8c0a98466b84e77  runtime/owner.bin
```

**可选合并步骤**适用于已有自己签名的基础图形包 `$I/gpu-addon.bin` 和匹配的 `$I/owner-trust-cache.bin` 的开发者。基础包需要与内核匹配的 NativeMetal、Adreno 固件和相关用户态组件。参考框架的 `scripts/make-gpu-addon.py --help` 和 `scripts/trust-append-module.py --help`。基础包、个人 Data 和本地签名环境均需单独准备，设备仓没有从原厂 IPSW 一键生成它们的脚本。

额外准备 MacOSX26.1 SDK、支持 arm64e 的 ld64 和 rcodesign，按 [HAL 脚本](scripts/build-tb520fu-audio-hal.sh) 放好工具。ZUI vendor 需包含 `firmware_mnt/image` 下的 ADSP、ADSP DTB 分片及 `firmware/aw882xx_acf.bin`。将 linux-firmware 20260916 对应的 WCN7850 `amss.bin`、`board-2.bin` 和 `m3.bin` 放到 `$I/wcn7850/`。脚本会校验输入并提取 PCI 板级数据和监管数据库。

```bash
R="$I/runtime"
mkdir "$R"
test -x "$T/apple-ld64/bin/aarch64-apple-darwin-ld"
test -x "$T/apple-ld64/bin/rcodesign"
bash "$D/scripts/build-tb520fu-audio-hal.sh" "$F" "$T" "$I/sdk/MacOSX26.1.sdk" \
  "$I/owner-trust-cache.bin" "$R/hal"
python3 -B "$D/scripts/make-tb520fu-audio.py" "$F" "$I/gpu-addon.bin" \
  "$I/firmware/vendor" "$R/audio.bin" --hal "$R/hal/Tb520fuAudio.driver"
python3 -B "$D/scripts/make-tb520fu-wifi.py" "$F" "$R/audio.bin" \
  "$I/wcn7850/amss.bin" "$R/bdf.bin" --wcn7850
cp "$R/hal/owner.bin" "$R/owner.bin"
```

两条路径都执行以下检查。核对 22 项的具体路径，确认符合目标设备允许写入的范围。

```bash
R="$I/runtime"
test -s "$R/owner.bin"
python3 - "$F" "$R/bdf.bin" <<'PY'
from pathlib import Path
import runpy, sys
items = runpy.run_path(str(Path(sys.argv[1]) / 'scripts/addon-add-dir.py'))['read'](Path(sys.argv[2]))
paths = [name for name, _, _ in items]
print(*paths, sep='\n')
assert len(paths) == len(set(paths)) == 22
assert {'Wifi/amss.bin','Wifi/board.elf','Wifi/regdb.bin','Wifi/m3.bin'} <= set(paths)
PY
sha256sum "$R/bdf.bin" "$R/owner.bin"
```

## 6. 编译并打包

先编内核和固件。首次构建需要拉取依赖。只改内核时可以复用同一版本的固件，配置片段变化后先重新执行 `defconfig`。

```bash
cd "$F"
OUT="$UNIXNU_OUT/tb520fu/$OS/tb520fu_macos"
./unixnu kernel --config "$CFG" 2>&1 | tee "$UNIXNU_OUT/kernel.log"
./unixnu build package --config "$CFG"
./unixnu build firmware --config "$CFG" 2>&1 | tee "$UNIXNU_OUT/firmware.log"
test -s "$OUT/kernel/kernel.macho"
FD="$U/Build/tb520fuPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
test "$(stat -c %s "$FD")" = 3145728
```

以下示例针对 B-209 集成版 dev，仅限制 mobileactivationd 和 cryptexd。框架限制内核参数为 1000 字节。下方在**独占的新检出目录**内暂时移除三项，结束时恢复。不要在多人共享或有未提交修改的设备树执行。

```bash
(
  cd "$F"
  git -C "$D" diff --exit-code HEAD -- board.toml
  backup=$(mktemp "$TMPDIR/board.XXXXXX")
  cp "$D/board.toml" "$backup"
  trap 'cp "$backup" "$D/board.toml"' EXIT
  sed -i '/"-noprogress",/d;/"offline-legacy-validate=1",/d;/"offline-legacy-pm=1",/d' "$D/board.toml"
  ./unixnu payload --config "$CFG" --gpu-addon "$R/bdf.bin" \
    --owner-trust-cache "$R/owner.bin" \
    --kernel-arg deny-exec=/usr/libexec/mobileactivationd,/usr/libexec/cryptexd
  ./unixnu bootimg --config "$CFG"
)
git -C "$D" diff --exit-code HEAD -- board.toml
```

## 7. 验收产物

先核对构建报告和文件摘要，再确认 FAT 内实际封入的内核、Data 种子、addon 和信任缓存与本轮输入一致。

```bash
IMG="$OUT/boot/boot.img"
FAT="$OUT/payload/payload.img"
python3 - "$OUT" "$I" <<'PY'
from pathlib import Path
import hashlib, json, sys
out, inputs = map(Path, sys.argv[1:])
boot = json.loads((out/'boot/boot.json').read_text())
payload = json.loads((out/'payload/payload.json').read_text())
def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
assert digest(out/'boot/boot.img') == boot['image_sha256']
assert digest(out/'payload/payload.img') == payload['payload_sha256']
assert digest(inputs/'data.dbr') == payload['data_ramdisk_sha256']
args = payload['kernel_args']
assert len(args.encode()) <= 1000
assert {'vsync=120','platform-sleep=1','wifi=6','bt=4'} <= set(args.split())
assert 'deny-exec=/usr/libexec/mobileactivationd,/usr/libexec/cryptexd' in args.split()
assert '/System/Applications/Weather.app/Contents/MacOS/Weather' not in args
print(len(args.encode()), 'bytes', boot['image_sha256'])
PY
P=::/EFI/UniXNU/Payloads
mtype -i "$FAT" "$P/kernel.macho" | cmp - "$OUT/kernel/kernel.macho"
mtype -i "$FAT" "$P/kernel.macho.gpuaddon" | cmp - "$R/bdf.bin"
mtype -i "$FAT" "$P/kernel.macho.trustcache" | cmp - "$R/owner.bin"
mtype -i "$FAT" "$P/scratch-data.img" | cmp - "$I/data.dbr"
sha256sum "$IMG"
printf '%s\n' "$IMG"
```

产物在 `build/tb520fu-dev/tb520fu/macos-27.3-26C5035r/tb520fu_macos/boot/boot.img`。个人输入不同会影响摘要，应与本轮 `boot.json` 比对。镜像含个人 Data 种子，不宜公开分享。

## 8. 临时引导风险与单系统反馈

构建到第 7 节即完成。B-153 A 和 B-157 mini 曾在 HA2437CC 上返回 Invalid Parameter，随后 A 槽出现 unbootable 标记。失败同一会话的读数可能尚未变化。不要把 fastboot boot 当作无副作用的验证方式，不自动重启、重试或切槽。当前 19 分区设备禁止使用单系统安装流程。B-186 是另行授权的双系统菜单诊断候选。

若单系统用户反馈开机返回 Fastboot，先按 [只读采集说明](scripts/lapis-boot-report.txt) 收集状态。拍照记录首次失败和安装日志，区分第一次开机失败与多次重启后耗尽重试。候选构建和局限见 [B-188](BOOT-REVIEW.md)。

## 常见故障

| 现象 | 首先检查 |
| --- | --- |
| LLVM 编译时进程被终止 | 查看可用内存和磁盘，降低 Ninja 并行度，保持单链接任务 |
| 预链接失败或内核缓存哈希异常 | 核对 IPSW build、`kernelcache.decompressed` 摘要和 arm64e 探针 |
| UEFI 找不到 tb520fu 配置或启动后找不到 payload | 核对 UEFI 提交、overlay、两份补丁和 3 MiB FD，重建固件及 bootimg |
| 缺少 root policies | 核对目标系统和设备仓 `scripts/policies/`，先完成同一输出目录的内核构建 |
| 固件校验失败、音频缺失或 Wi-Fi 无法初始化 | 核对本机 vendor 版本、WCN7850 三个输入、完整 addon 清单及 HAL 对应的 owner cache |
| 参数超限或校验失败 | 查看 `payload.json`，排查重复参数和旧产物。停止引导，修正后重新生成 payload 和 bootimg |

<!-- Temporary pull_request trigger check for TB520FU host CI. Do not merge. -->
