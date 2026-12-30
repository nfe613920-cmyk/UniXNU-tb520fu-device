# TB520FU 三摄控制（dev，B-166）

当前是独立编译的控制代码。尚未链接进 XNU，没有开机探测、设备注册或应用预览。只支持 HA2437CC 上 Android 相机服务加载的这组三个模组。其他批次不要直接使用。

| 模组 | CCI / master / SID（7 位） | MCLK / GPIO / reset | PHY / lanes | RAW10 预览 |
| --- | --- | --- | --- | --- |
| LCE GC13A0 后主 | 0 / 0 / 0x11 | 0 / 100 / 7 | 4 / 4 | 2104×1560 |
| TXD GC13A2 前摄 | 1 / 0 / 0x39 | 3 / 103 / 109 | 0 / 4 | 2104×1560 |
| LCE SC202CS 微距 | 0 / 1 / 0x36 | 1 / 101 / 15 | 1 / 1 | 1600×1200 |

## 证据和边界

- 接线取自 HA2437CC 的 live.dtb。同机型 [linux-lapis](https://github.com/Lenovo-Yoga-Tab-Plus/linux-lapis/blob/HEAD/arch/arm64/boot/dts/qcom/sm8650-lenovo-tb520fu.dts) 交叉核对 CCI、MCLK、RESET、CSIPHY 与外部 LDO。不能直接套用 TB710FU 的电源、GPIO 或 DMA 设置。
- scripts/lapis-camera.py 按哈希选择本地 CamX 模组，校验设备树，读取 QTI V5 对象、上下电顺序、初始化、预览和流控表。寄存器表只生成在 build 目录。PixelOS 1795845872 的五个模组文件与参考仓逐字节相同。服务加载的库名和像素阵列支持此选择，尚无 macOS 上电实测。
- PixelOS vendor_dlkm 的 camera.ko（SHA-256 f9e09ac1521392651e56a934690e83bd1b715ab52f8cd1caef9b3721c99d3d56）中 cam_sensor_match_id 对 GC13A2 先读 0x13a2，再用 EEPROM 0x50 偏移 0x18 的单字节区分供应商。TXD 表号为 0x13ad，LCE 为 0x13ac。拒绝不匹配的前摄，不默认回退。
- cam_sensor_core_power_up 和 lapis_wl2868c_camera_power_up 对类型 13..19 依次选择 LDO1..7。类型 14 的配置值为零仍要启用前摄 LDO2。后主使用 5/7/1/4，前摄 7/2/3，微距 7/6。选择码按原驱动记录，不能当作电压。PMIC 仅允许原驱动支持的两个 ID，进入时各轨必须空闲。一次只允许一个相机持有域，SE6 的每次读改写和恢复均使用与背光同一个 lapis_qup 锁。
- Cci.h 的队列格式参照 UniXNU-tb710fu@4c507c1 的 Tb710fuCamera.cpp。仅适用于独占且已复位的 CCI，时序由本机 DT 校验。超时或异常后不得复用未复位的队列。

## 主机验证

从工作区根运行，选择新的输出目录。第二步需要已经准备好的 dev XNU 编译记录。

```bash
out=build/tb520fu-dev/B166-check
bash work/tb520fu/tests/check_camera.sh "$out"
python3 -B work/tb520fu/tests/build_camera_objects.py "$out"
```

## 单帧接口与接入条件

传入长期存活的 Platform，依次构造 BoardIo、Sensor。由单个工作线程串行调用 probe(slot) 或 capture(slot)。probe 不启动 CSI。capture 复用 CamX 配置和停流顺序，只有返回 Result::ok 后，调用者才能读取平台持有的 RAW10 缓冲区。任何其他结果都要丢弃图像。cleanup 要保持所有对象存活，重试 stop()，不能复用尚未收回的资源。不能从中断上下文调用。

- Controller.cpp 根据 UniXNU-tb710fu@4c507c1 同芯片时序控制 Titan GDSC、CPAS 握手、CCI 复位、GPIO5、独立 RESET、19.2 MHz MCLK 以及 D-PHY v2.2.0 → CSID-lite0 → RDI0 → WM0。设备树 ife-lite0@acca000 的 reg 是 0xaccb000，不能用节点名推导寄存器地址。CCI 引脚按 113/114、117/118、115/116 分配，禁止顺带配置其他组。
- 主摄和前摄每行 2630 字节，步长 2640，1560 行，共 4118400 字节，WM 以 256 字节为单位向上取整至 4118528。微距步长 2000，1200 行，共 2400000 字节。行尾和帧尾对齐区不属于图像。只接受 40 位范围内的 256 字节对齐受限 IOVA。等待 SOF、EOF 和总线完成，最多 500 次轮询，每次间隔 1 ms。仅在写入停止且平台确认 DMA 已排空后解除映射。
- 目前只有测试中的 Sim 实现 Platform。真机仍缺 RPMh/GCC/PLL 与共享时钟投票、隐私指示、受控 MMIO 和引脚复用、PHY 供电及路由、错误中断判定、SMMU 隔离及缓存同步。claim 必须确认 PMIC 未被使用，所有时钟及引脚变更在释放时恢复。禁止直通 DMA。需独立核实三路 settle、单通道掩码 0x81、时钟偏移与 WM 完成位，模拟参数不能当作实测。无平台实现时不注册相机。
- 主机模型模拟 CCI 队列和帧事件，在内存中生成测试字节，检查行尾、末行、DMA 边界与异常回收。未验证真实图像、颜色转换、连续采集或 macOS 相机接口。
