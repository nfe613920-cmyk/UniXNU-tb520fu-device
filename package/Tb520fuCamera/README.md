# TB520FU 三摄与 Virtual UVC

RELEASE 通过内核虚拟 USB 主控向系统 UVCAssistant 提供后主摄 GC13A0、前摄 GC13A2 和微距 SC202CS。仅后主摄使用 GT9772B 自动对焦，关流时缓慢回位。微距采用固定焦距，未引入 B-220 的图像处理实验。

## 构建与运行

按 [BUILD.md](../../BUILD.md) 准备匹配的 CamX 文件和 live DTB。构建脚本校验模组与硬件布局并生成本地寄存器表。汇编沿用 arm64e 内核 ABI。无需安装用户态插件。

- 每个端口声明自供电、50 mA。枚举后用 `system_profiler SPCameraDataType` 检查三路名称，用 `sysctl -n hw.tb520fu_cam_uvc` 读取状态。
- 在 Photo Booth 逐一预览、切换并退出。确认关流后无活动流、无残留 DMA 映射，再次打开能恢复预览。同步检查 120 Hz 显示和系统响应。

## 共享资源

- 相机路径自行请求 LDOI3 并检查 RPMh 完成状态。关流保留显示共享的 MXC、MMCX、MM0、MM1 投票。
- 在 Apps SMMU 锁内保留相机 bank，其他分配器跳过该 bank。停止 DMA 后至少排空 40 ms 再卸载页表。
- 修改端口或硬件时序后在工作区根目录指定新输出目录并运行 `bash work/tb520fu-main/tests/check_camera.sh build/tb520fu-dev/camera-check-01`，并在设备上复测三摄。主机模型只覆盖协议、状态机和故障处理。
