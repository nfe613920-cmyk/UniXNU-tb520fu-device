# TB520FU 单系统和临时引导排查

## B-193（2026-12-31，外部 ZUXOS 1.5.10.186 单系统故障机无损恢复实测进入 macOS 登录界面）

- 外部 B-189 反馈用户（TB520FU 12+256GB，ZUXOS 1.5.10.186，原刷入 B-148 单系统后首启退回 Fastboot、A 槽 `successful=no / unbootable=yes / retry=6`）使用独立补丁包 `TB520FU-B192-BootOnly-Recovery.zip`（SHA-256 `fc89cfc1b8502530e53cadb9877a006e56a959e1dfd961ac430b48f3f5e6d76d`，内置 `8c37a3544e06834fb9a296541c08083b832a09778c23f01d1179f9e93be93dce`，含 v4 版本头 `0x1c0001a4` 与失败关闭 `LapisSlotSuccess`）仅更新当前活动槽 `boot`（未重刷 `userdata`），**实机成功进入 macOS 登录界面**。
- 至此，两类核心引导问题均已获真机实测证实修复：① `HA2437CC`（B-192）无损 `fastboot boot` 消除 `Invalid Parameter` 与 A 槽 `unbootable=yes`；② 外部 ZUXOS .186 单系统故障机（B-193）通过无损仅更新 `boot` 直接进入 macOS 登录界面。
- 后续可选观察项：如外部用户后续方便反馈一次重启后的 Fastboot `slot-successful` 读数或连续 8 次以上重启状态，可进一步实机闭合 `LapisSlotSuccess` LUN 4 写回验收。

## B-192（2026-12-31，真机 `HA2437CC` 无损实测通关）

经用户明确授权，在 `HA2437CC`（ZUXOS 1.5.10.186 ABL + `vbmeta_a flags=3`，19 分区 PixelOS + macOS 27.3 双系统日用机）上完成单次无损 `fastboot boot` 实机对照验证，**仅改 3 字节 v4 版本头（`0x1c0001a4`）彻底消除 B-153/B-157 的 `Invalid Parameter` 与 A 槽 `unbootable=yes` 副作用**：

- **测试镜像**：`build/tb520fu-dev/B191/zux-verified/mini/boot.img`（与 `B190/verified/mini/boot.img` 逐字节一致，1,773,568 B，SHA-256 `425a087255ba2095a690195b42bf929e2347e2117b4310be3f71596da953dd60`，相对 B-158 失败的 `B-157 mini` 仅改动偏移 16 版本头 3 字节）。
- **引导前状态**（`17:46:55`）：Bootloader Fastboot，`product=lapis`、`is-userspace=no`、`unlocked=yes`、`current-slot=a`、`snapshot-update-status=none`，A 槽 `successful=yes / unbootable=no / retry=5`，B 槽 `no / no / 0`。
- **单次临时引导结果**：`Sending 'boot.img' (1732 KB) OKAY [0.041s]`、`Booting OKAY [10.151s]`（退出码 0，无 `Invalid Parameter`）；Windows 临时副本已立即清理。
- **自动重启与槽位只读回读**（`17:48:12`–`17:48:21`）：`B-157 OK - Restart` 12 秒超时后自动重启，直接经 B-148 v3 双系统菜单回到 PixelOS Android `_a`（未落入 Fastboot）；`sys.boot_completed=1`、`bootanim=stopped`、新 `boot_id=b283575c-2774-43c3-a6de-67353f93f424`（较前次 `3924fb80...` 变更），19 分区 `sda17/18/19` 完好；只读直读 LUN 4 `/dev/block/sde` GPT 确认 `boot_a` 属性保持 **`0x006f000000000000`（`prio=3 active=1 retry=5 successful=1 unbootable=0`）** 逐位未变，`boot_b` 保持 `0x0002000000000000`。
- **边界说明**：本次实机已证实 `os_version` 头字段缺失正是 `HA2437CC`（ZUXOS .186 ABL + `vbmeta flags=3`）临时引导报错及置位 `unbootable` 的直接根因。禁止在 19 分区日用机刷写单系统；外部故障机的无损仅更新 `boot_a` 恢复及 `LapisSlotSuccess` 在真机 XNU EL1 写 LUN 4 GPT / 8+ 次重启闭环，尚待故障机或独立测试机实测确认。
- **独立无损仅更新 `boot` 恢复补丁包**：新增 `scripts/recover_single_boot.py`、`scripts/build-lapis-bootonly-patch.py` 与 `tests/check_lapis_bootonly_patch.py`，只读复用原发布包 `fastboot.exe` 与内置 Windows Python 3.12（不含 ADB/TWRP，脚本内零 `erase`/`userdata`/`metadata`/`set_active`），封装 `B191/slot-verified/single/boot/macos-single-boot.img`（`8c37a354...`，含 `0x1c0001a4` 与失败关闭 `LapisSlotSuccess`）为独立可重复构建 ZIP：`TB520FU-B192-BootOnly-Recovery.zip`（95,054,866 B，两次独立打包 SHA-256 一致 `fc89cfc1b8502530e53cadb9877a006e56a959e1dfd961ac430b48f3f5e6d76d`），WSL 与 Windows 解压内置 `python.exe`（含空格括号路径 + `cmd.exe` `.bat`）8 项离线回归全通过。

## B-191（2026-12-31）

独立复核 B-190 的 ZUXOS 1.5.10.186 `abl.elf` 反汇编与 Unicorn 回放，结果准确，并进一步反汇编 PixelOS `pixel.efi` 与 `load_and_verify_vbmeta`、`CmdBoot`、`CmdFlash`、`FindBootableSlot` 和 `BootLinux`，补齐跨底层启动链、单系统长期 A/B 重试耗尽与无损仅更新 `boot` 恢复方案。仍为离线验证，尚未在真机实测。

### 独立复核与跨底层根因闭环

1. **PixelOS 与 ZUXOS .186 共享同一版本门控**：`pixel.efi`（`0x3109c..0x3178c`）与 ZUXOS .186 `abl.efi`（`0x30fdc..0x316cc`）指令逻辑一致，22 组 Unicorn 回放结果完全相同。`board.toml` `[bootimg.image]` 的全局 `os_version = "14"` / `os_patch_level = "2026-04-05"`（`0x1c0001a4`）对 ZUXOS 与 PixelOS 独立/临时 `boot.img` 均必要；双系统 `lapis-stage0-hook.py` 保留宿主 Android `boot.img` 头部与 AVB 属性，不受 `board.toml` 影响。
2. **为何 B-117 曾成功而 B-153/B-157 失败**：`load_and_verify_vbmeta`（`0x3b16c`）在顶层 `vbmeta` 未置位 `VERIFICATION_DISABLED`（`flags=0`）时，会按链描述符递归加载闪存 `boot_<slot>` 的 AVB 属性（即使 `fastboot boot` 未将 `boot` 放入 `requested_partitions`），B-117 借此读到闪存 PixelOS `boot_b` 属性而绕过零头检查；B-149 刷写 `vbmeta_a flags=3` 后触发 `0x3b904` 捷径跳过链描述符，迫使 `LoadImageAndAuthVB2` 回退读头，从而拒绝 `os_version == 0` 的 B-153/B-157（`B148-Pixel-dual` 含非零头 `0x220001ab` 仍可启动；注意若在 ZUXOS 双系统下启用 `vbmeta flags=3`，零头的 `B148-ZUX-dual` 亦会被拒）。
3. **为何 B-158 当次读数 `unbootable=no`、重启后变 `yes`**：`CmdBoot`（`0x60128`）在 `LoadImageAndAuth` 失败调用 `HandleActiveSlotUnbootable` 立即落盘 LUN 4 GPT bit 55 后，未刷新 Fastboot 内存 `getvar` 字符串缓存（`0xa6d18`），故同会话仍读出旧值 `no`，重启重读 GPT 后显现 `yes`。
4. **为何故障机首启即 `successful=no / unbootable=yes / retry=6`**：`CmdFlash`（`0x621f8 -> 0x624b4`，`0x62584..0x62640`）在刷写 `boot_<slot>` 后无条件清零 `successful` 与 `unbootable`、置 `retry=7`（`0x003f...`）并同步刷新 Fastboot 缓存。首启时 `FindBootableSlot`（`0x185e8..0x18c54`）因 `successful=0` 先将 `retry` 7→6 写盘，随后 `LoadImageAndAuthVB2` 拒绝 B-148 单系统零头/无属性镜像并置位 `unbootable=yes`，精确复现 `no/yes/6`。
5. **兼容性核查**：`BootLinux`（`0x8168..0x81d4`、`0x8e54..0x8e9c`）在 v4 路径使用 `vendor_boot` DTB 且支持单附加 DTB，2016 B 精简 DTB 与 `signature_size=4096` 无额外冲突；`KeyMasterSetRotAndBootState`（`0x41550`）已由 `HA2437CC` 的 `B148-Pixel-dual` 在 ZUXOS .186 TZ 下经头回退路径日用验证。

### 单系统长期 A/B 成功标记（解决 7 次重启耗尽）

ABL `FindBootableSlot` 离线回放确认：单系统刷写 `boot_<slot>` 后 `successful=0, retry=7`，因不再进入 Android，每次开机递减 `retry`，第 8 次启动进入 `HandleActiveSlotUnbootable` 返回 Fastboot；一旦 LUN 4 GPT 活动 `boot_<slot>` 置位 bit 54（`PART_ATT_SUCCESSFUL_BOOT`），`FindBootableSlot` 不再递减计数且零 GPT 写入。

新增 `package/SlotSuccess/LapisSlotSuccess.h` 与 `patches/ufs/0003-single-os-slot-success.patch`（接入 `build-tb520fu-source-storage.py` 的 `PROD_UFS_PATCHES`，保持 `UFS_PATCHES` 不变以零影响保留 B-186 隔离存储哈希锁定）：
- 仅在同时满足 `tb520fu-mark-slot-ok=1`、单系统 `userdata` 根布局且 `NativeUfs::startRoot` 通过根策略校验后触发；双系统（`macos`/`macos_data`）与 B-186 诊断内核绝不触发。
- 严格校验 LUN 4 主/备 GPT 头、表 CRC32、主备表逐字节一致、唯一 `boot_a`/`boot_b` 及唯一活动且非 `unbootable` 槽；若 bit 54 已置位则零写入退出；否则仅置位活动槽 bit 54，重算主备 CRC32，仅写受影响的 4 个 4 KiB 扇区（`WRITE(10)` FUA + `SYNCHRONIZE CACHE(10)`）并回读逐字节核对。

### 无损仅更新 `boot` 恢复方案与安装器修正

原 B-188/B-190 安装器存在两处阻塞：① 刷写 `boot_<slot>` 后第 4 次 `guard` 仍要求 `slot-successful=yes`，与 ABL `CmdFlash` 无条件清零 `successful=no, retry=7` 冲突，实机必然在重启前误中止；② 对已刷入单系统且处于 `no/yes/6` 或 `no/no/7` 的故障机，仅更新 `boot` 模式被拦截。

`scripts/lapis_boot_check.py` 与 `scripts/build-lapis-boot-review.py` 已升级为三阶段门控：
- `mode="install"`（全量安装 `[2]`）：保持严格健康校验（`unbootable=no`, `successful=yes`），拒绝 19 分区及不健康槽。
- `mode="recover"`（无损仅更新 boot / `--skip-macos-root`）：保留全部硬件/解锁/非 userspace/无快照/256 GB 原厂 16 分区/96 MiB `boot`/活动槽一致门控，允许故障机 `no/yes/6` 或 `no/no/7` 仅重写当前活动槽 `boot_<slot>`，**不擦除 `metadata`/`userdata`、不切槽、不调用 `set_active`**（由 `fastboot flash boot_<slot>` 自动清除 `unbootable` 并复位 `retry=7`）。
- `mode="post_flash"`（写入 `boot` 后、重启前）：要求 `unbootable=no` 且 `retry` 在 `1..7`，接受 ABL 写入后的 `successful=no`。

### B-191 产物与离线回归

构建目录 `/home/dkl/UniXNU-TB520FU/build/tb520fu-dev/B191/`（保留 `B190/verified/` 原样未动）：
- 最小头修复 + 修正版无损恢复安装器（`zux-pass1` == `zux-verified`，镜像与 `B190/verified` 逐字节一致）：
  - `425a087255ba2095a690195b42bf929e2347e2117b4310be3f71596da953dd60  zux-verified/mini/boot.img`
  - `4fe592940d0ecbfd45c66586bc261149ca3ee21d5b96cffa62846c500d8df5e2  zux-verified/single/boot/macos-single-boot.img`
- 长期单系统候选（`0x1c0001a4` + RELEASE `LapisSlotSuccess` 内核 + `tb520fu-mark-slot-ok=1`，120 Hz / 23 项 addon / 零 CDC/SSH/诊断，`slot-pass1` == `slot-verified`）：
  - `ca305abacccb9d5018b2342b6717e812ad0dbd42662a0764c7e68b43be265af7  slot-verified/work/link/kernel.macho`
  - `8c37a3544e06834fb9a296541c08083b832a09778c23f01d1179f9e93be93dce  slot-verified/single/boot/macos-single-boot.img`

离线回归全部通过：ASan/UBSan 14 项实机 `gpt_main4/gpt_backup4` 用例、`arm64e` 编译与零未解析符号链接、B-186 `NativeUfs.cpp` 哈希锁定保留、56+4 组 ZUXOS .186 + 22 组 PixelOS ABL 元数据回放、`CmdFlash` 与 `FindBootableSlot` 7 次耗尽/20 次免疫回放、以及 WSL 与 Windows 内置 Python 3.12.9 双环境安装器与 B-189 无损恢复模拟。真机启动及 LUN 4 实机写入权限尚待授权验证。

```bash
set -eu
T=work/tb520fu
B190=$PWD/build/tb520fu-dev/B190
B191=$PWD/build/tb520fu-dev/B191
F=/mnt/e/TB520_ZUXOS_1.5.10.186_Tool/image
W=/mnt/e/TB520FU-macOS27.3-Dualboot-Release
export PATH=/usr/lib/llvm-18/bin:$PATH
PYTHONPATH="$B190/tools" python3 -B "$T/tests/check_lapis_zux_matrix.py" "$F" "$W" "$B191/zux-verified"
PYTHONPATH="$B190/tools" python3 -B "$T/tests/check_lapis_abl_extended.py" "$F" "$W" "$B190" "$B191/slot-verified/single"
python3 -B "$T/tests/check_lapis_boot_review.py" "$B191/zux-verified/single" "$W"
python3 -B "$T/tests/check_lapis_boot_review.py" "$B191/slot-verified/single" "$W"
```

## B-190（2026-12-31）

ZUXOS 1.5.10.186 ABL 离线指令回放复现了一个可同时解释 Invalid Parameter 与活动槽 unbootable 的版本字段缺失路径。B-148 单系统、B-157、B-188 四组对照在该路径被拒，B-190 mini 与单系统候选通过版本检查。尚无故障设备启动日志证明唯一根因，未验证真机启动。DroidSpaces 无可核验样本，不能归因。

B-189 已补齐时序。外部 256 GB 设备刷前为 ZUXOS 1.5.10.186，B 槽原已不可启动。首次写入 boot_a 后第一次 START 就回到 Fastboot，A 槽 no/yes/6，早于临时引导。后来 A 槽重新激活才出现 no/no/7。B-187 本机进入 Fastboot 是机主手动操作，两个案例分开记录。

在原厂 .186 的 abl.elf 中核实，加载器先尝试读取 boot 的 AVB 属性 com.android.build.boot.os_version 和 com.android.build.boot.security_patch。缺失时回退到 v4 镜像头偏移 16 的版本与补丁年月字段。B-148 单系统缺少这两个属性且头字段为零。回放返回 EFI_INVALID_PARAMETER（0x8000000000000002），多槽失败处理在模拟活动槽属性上置位 bit 55，保留成功位和重试计数。原厂 boot 的头字段同样为零，但其 AVB 属性可见时能通过。

候选只为独立 boot 补齐头字段 0x1c0001a4，取自 .186 原厂 boot 属性 14 和 2026-04-05，头部只编码年月。这里的 14 是原厂 boot 元数据，不能据此推断系统界面显示的版本或诊断内核的安全补丁水平。mini 沿用 B-157 的 FAT 与 DEBUG FD，仅三字节变化。单系统沿用 B-148 的 gzip、精简 DTB、菜单与 120 Hz 载荷，重新计算原 AVB NONE 哈希封装。未改设备固件、独立 vbmeta、回滚索引或双系统启动链。

测试分别回放镜像头检查和版本检查，跳过中间平台逻辑，模拟已加载的 AVB 对象、不可用的备用槽和内存中的 GPT 项，拦截实际存储更新。14 个镜像 × 两种 boot 属性可见性 × 两个活动槽初态共 56 组，另测 3 个缺字段负例。B-117 历史成功镜像在此模型也会被拒，故不能外推到所有设备。尚未覆盖完整认证、实际固件分支、GPT 落盘、UEFI 菜单、macOS 启动或多次启动后的成功标记。

从 WSL 工作区根目录运行以下离线复核。使用现有 Unicorn 2.1.4，保持 Python 断言开启。安装器测试拦截子进程，不连接设备。

```bash
set -eu
T=work/tb520fu
Y=$PWD/build/tb520fu-dev/B190
F=/mnt/e/TB520_ZUXOS_1.5.10.186_Tool/image
W=/mnt/e/TB520FU-macOS27.3-Dualboot-Release
export PATH=/usr/lib/llvm-18/bin:$PATH
(cd "$Y/verified" && sha256sum -c SHA256SUMS)
diff -u "$Y/pass1/SHA256SUMS" "$Y/verified/SHA256SUMS"
PYTHONPATH="$Y/tools" python3 -B "$T/tests/check_lapis_zux_matrix.py" "$F" "$W" "$Y/verified"
python3 -B "$T/tests/check_lapis_boot_review.py" "$Y/verified/single" "$W"
```

如需复建，向 scripts/build-lapis-zux-boot.py 依次传入发布包根目录、.186 原厂 image 目录和全新 dev 输出目录。不可覆盖 verified。保留 B-188 对照及 B-157 输入。

接手优先审查 board.toml 全局版本值对其他底层和构建入口的影响，评估是否限定为 .186 专用配置。核对实际加载流程能否看到 boot 属性。B-188 安装器保护会拒绝当前 successful=no 的反馈设备，尚无已验证的无损恢复流程。不要让用户重复全量安装、强制切槽或用 19 分区日用机测试单系统。mini 仅供诊断，禁止刷写。

## B-188 历史对照

原单系统安装器会接受与活动槽不同的目标，缺少设备型号、Fastboot 模式、快照、槽位健康、boot 容量和写后状态检查。即使只指定了不同槽也会显示为活动槽。默认还只检查系统镜像大小。B-188 生成的开发副本仅接受唯一且已在 Bootloader Fastboot 的设备，校验完整系统镜像（仅更新 boot 时无需系统镜像），在确认前后、写 boot 前及写后重查。检测异常即停，禁止自动切槽和重试。已完成的擦除或写入无法由后续检查撤销。正常单系统全量安装仍然清空 Android 数据。

槽位成功标记与启动重试不同。当前槽未标成功时，不能保证独立 macOS 会完成 Android 的成功标记。新安装器拒绝这种情况。即使写后查询正常也不能排除下次重新上电后状态变化。参见 [AOSP A/B 接口](https://source.android.com/docs/core/ota/ab/ab_implement)。

### 载荷与验证范围

发布单系统镜像与 B-110 的 BootShim 和 FD 逐字节一致。精简 DTB 为 2016 字节，缺少完整设备树中的 qcom,msm-id 和 qcom,board-id。对照只复制两组板级标识，不引入完整实机树。单系统主候选还使用未压缩 ARM64、v4 signature_size=0，保持原数据、默认菜单、120 Hz 和原有 AVB NONE 哈希封装。哈希校验通过不代表厂商认证或实际可启动。该差异不能解释使用完整设备树的 B-157 失败。

B-157 的 Invalid Parameter 发生在临时引导阶段。随后 A 槽 unbootable=yes，successful=yes 且重试计数未减少。[参考 CmdBoot](https://github.com/SHIFTPHONES/android_bootable_bootloader_edk2/blob/sos-3.x/QcomModulePkg/Library/FastbootLib/FastbootCmds.c#L2856-L2892) 在加载认证前处理槽标志。历史 A 槽 vbmeta flags=3，[AOSP libavb](https://android.googlesource.com/platform/external/avb/+/refs/heads/main/libavb/avb_slot_verify.c#982) 该分支会请求完整分区，预加载缓冲区返回长度也受检查。联想是否走该路径未知。保留两个 96 MiB 临时对照，一个只补零，另一个改用未压缩封装。未改签名策略、固件、vbmeta 或 GPT。禁止将 mini 写入设备。没有实机证据证明补齐长度能修复问题。

### 离线复现

在工作区根目录用已安装的 WSL 环境运行。输出必须使用新目录。程序不会调用真实 Fastboot。仅可单独发送反馈工具的三个文件，构建产物不公开分发。

```bash
set -eu
T=work/tb520fu
W=/mnt/e/TB520FU-macOS27.3-Dualboot-Release
O=build/tb520fu-dev/B188-replay
python3 -B "$T/scripts/build-lapis-boot-review.py" "$W" build/tb520fu-dev/B157/mini/boot.img "$O"
python3 -B "$T/tests/check_lapis_boot_review.py" "$O/single-overlay" "$W"
python3 -B "$T/tests/check_lapis_boot_images.py" "$W" "$O"
(cd "$O" && sha256sum -c SHA256SUMS)
```

仅在独立测试环境、具备可恢复备份及明确授权后评估候选。不要覆盖原发布包，不在 19 分区日用机验证单系统，不用全量安装修复已经写好的系统。优先取得 [反馈](scripts/lapis-boot-report.txt)，核对当前槽、首次报错及原包版本，区分设备拒绝加载和 UEFI 已经运行的情况。禁止默认执行 set_active、重刷或重新初始化 Data。
