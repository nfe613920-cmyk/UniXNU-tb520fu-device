# B-188 单系统开机回到 Fastboot 与临时引导失败

## 当前结论

用户提供的是开机返回 Fastboot 的现象。未知具体设备容量、原系统、安装日志、是否见过菜单、首次失败时点和实际 A/B 标志。不要据截图断言两个槽都坏了。B-187 的模式变化经机主确认是手动操作，不计为故障。

原单系统安装器会接受与活动槽不同的目标，缺少设备型号、Fastboot 模式、快照、槽位健康、boot 容量和写后状态检查。即使只指定了不同槽也会显示为活动槽。默认还只检查系统镜像大小。B-188 生成的开发副本仅接受唯一且已在 Bootloader Fastboot 的设备，校验完整系统镜像（仅更新 boot 时无需系统镜像），在确认前后、写 boot 前及写后重查。检测异常即停，禁止自动切槽和重试。已完成的擦除或写入无法由后续检查撤销。正常单系统全量安装仍然清空 Android 数据。

槽位成功标记与启动重试不同。当前槽未标成功时，不能保证独立 macOS 会完成 Android 的成功标记。新安装器拒绝这种情况。即使写后查询正常也不能排除下次重新上电后状态变化。参见 [AOSP A/B 接口](https://source.android.com/docs/core/ota/ab/ab_implement)。

## 载荷与验证范围

发布单系统镜像与 B-110 的 BootShim 和 FD 逐字节一致。精简 DTB 为 2016 字节，缺少完整设备树中的 qcom,msm-id 和 qcom,board-id。对照只复制两组板级标识，不引入完整实机树。单系统主候选还使用未压缩 ARM64、v4 signature_size=0，保持原数据、默认菜单、120 Hz 和原有 AVB NONE 哈希封装。哈希校验通过不代表厂商认证或实际可启动。该差异不能解释使用完整设备树的 B-157 失败。

B-157 的 Invalid Parameter 发生在临时引导阶段。随后 A 槽 unbootable=yes，successful=yes 且重试计数未减少。[参考 CmdBoot](https://github.com/SHIFTPHONES/android_bootable_bootloader_edk2/blob/sos-3.x/QcomModulePkg/Library/FastbootLib/FastbootCmds.c#L2856-L2892) 在加载认证前处理槽标志。历史 A 槽 vbmeta flags=3，[AOSP libavb](https://android.googlesource.com/platform/external/avb/+/refs/heads/main/libavb/avb_slot_verify.c#982) 该分支会请求完整分区，预加载缓冲区返回长度也受检查。联想是否走该路径未知。保留两个 96 MiB 临时对照，一个只补零，另一个改用未压缩封装。未改签名策略、固件、vbmeta 或 GPT。禁止将 mini 写入设备。没有实机证据证明补齐长度能修复问题。

## 离线复现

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
