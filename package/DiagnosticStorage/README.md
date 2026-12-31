# B-186 · 仅 dev 的易失 Data 与只读 UFS 诊断构建

从工作区根目录运行。复用现有 26C5035r dev XNU 编译记录、B-148 FAT 和 dev payload。每次使用全新输出目录。测试机需至少 1 GiB 可用主机内存用于容量测试，打包还需临时 FAT 空间。不会运行设备工具。

```bash
set -eu
ulimit -c 0
export PATH=/usr/lib/llvm-18/bin:$PATH
T=work/tb520fu
out=$PWD/build/tb520fu-dev/B186-replay
bash "$T/tests/check_camera.sh" "$out"
python3 -B "$T/tests/build_camera_objects.py" "$out" --probe
mtype -i build/B148-full/macos_esp.fat ::/EFI/UniXNU/Payloads/scratch-data.img >"$out/seed"
g++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -no-pie -O1 -g \
  -I"$T/package" -Iwork/dev/drivers/RamBlock "$T/tests/test_isolated_storage.cpp" -o "$out/test-isolation"
"$out/test-isolation" "$out/seed"
python3 -B "$T/tests/build_isolated_storage.py" "$out"
python3 -B "$T/tests/link_camera_kernel.py" "$out" --isolated
python3 -B "$T/tests/prelink_isolated.py" "$out"
python3 -B "$T/tests/package_isolated_menu.py" "$out"
```

仅在所有检查成功时使用输出的 link/B186-menu.zip。生成文件的存在不代表通过。基线和恢复限制见 [RECOVERY.md](RECOVERY.md)。

- 编译脚本仅改写私有副本，固定上游 UFS 修订和板级补丁后的文件哈希。更换驱动需重审所有传输入口和缓存路径。常规内核及存储归档不变。
- 128 GiB 种子只读，4 KiB 私有页由原 RAM 设备锁串行管理。512 MiB 限制包含两级索引及私有页，不含种子、分配器开销和其他系统内存。读写跨页时按已完成前缀报告短传输。内存耗尽后仍允许读取，所有写请求失败。
- 禁用探测直通、WriteBooster 配置、持久化、日志、导出和 RPMB。请求提交前只放行 NOP、标准查询读、设备唤醒至 ACTIVE、LU0 就绪检查和方向及长度匹配的 READ(10)。控制器初始化、DMA 和 MMIO 仍属正常读盘所需。未证明固件和实机介质行为。
- 保留 B-184 身份诊断入口和 120 Hz。RAW10 仍受生产资源与权限检查限制。仅在独立授权后测试。
