# TB520FU 三摄控制（dev，B-165）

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
out=build/tb520fu-dev/B165-check
bash work/tb520fu/tests/check_camera.sh "$out"
python3 -B work/tb520fu/tests/build_camera_objects.py "$out"
```

## 后续接入

BoardIo 仍是抽象类。平台需补齐排他电源域、隐私指示、PMIC 使能、时钟、复位、CCI 中断与接收端。接入前必须确认实际 PMIC 型号及各轨的安全条件。先验证受控的只读 ID，故障时保持关闭；再验证 CSIPHY、CSID、IFE、受限 DMA 映射及单帧回收。采集、转换和 macOS 相机接口未经验证。不得默认开流。关闭出错时保留会话并重试清理，禁止在上一个接收器仍活动时复用域。
