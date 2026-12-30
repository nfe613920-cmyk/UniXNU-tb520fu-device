# TB520FU 三摄控制（dev，B-168）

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
out=build/tb520fu-dev/B168-check
bash work/tb520fu/tests/check_camera.sh "$out"
python3 -B work/tb520fu/tests/build_camera_objects.py "$out"
```

## 单帧接口与接入条件

由系统服务传入长期存活的 Services 并构造 Session。单个工作线程串行调用 probe(slot) 或 capture(slot, raw)。probe 不启动 CSI。capture 复用 CamX 配置和停流顺序，只有返回 Result::ok 后，调用者才能读取平台持有的 RAW10 缓冲区。任何其他结果都要丢弃图像。cleanup 要保持所有对象存活，重试 close()，不能复用尚未收回的资源。不能从中断上下文调用。

- Controller.cpp 根据 UniXNU-tb710fu@4c507c1 同芯片时序控制 Titan GDSC、CPAS 握手、CCI 复位、GPIO5、独立 RESET、19.2 MHz MCLK 以及 D-PHY v2.2.0 → CSID-lite0 → RDI0 → WM0。设备树 ife-lite0@acca000 的 reg 是 0xaccb000，不能用节点名推导寄存器地址。CCI 引脚按 113/114、117/118、115/116 分配，禁止顺带配置其他组。
- 主摄和前摄每行 2630 字节，步长 2640，1560 行，共 4118400 字节，WM 以 256 字节为单位向上取整至 4118528。微距步长 2000，1200 行，共 2400000 字节。行尾和帧尾对齐区不属于图像。只接受 40 位范围内的 256 字节对齐受限 IOVA。等待 SOF、EOF 和总线完成，最多 500 次轮询，每次间隔 1 ms。仅在写入停止且平台确认 DMA 已排空后解除映射。
- Session 串联 XnuMachine、Hardware、BoardIo 和 Sensor。成功时 raw 指向内核缓冲区，调用者只处理有效行，完成后调用 close() 释放并清零。close() 失败时不能销毁对象、交付帧或开始下一次采集。

## B-167 平台后端

- Hardware.cpp 复用设备仓 QcomRpmh、Iris 的 TCS2 互斥和 IRQ 更新机制，从 CMD DB 解析 mxc、mmcx、mx、MM1、MM0 及 ldoi2。共享投票由 Owner 提供聚合值和退出值。要求 ldoi2 初始空闲，CSI 使用 880 mV，1.2 V 的 ldoi3 由共享使用者维持，本驱动不关闭它。记录并逆序恢复 GCC、CAM_CC、PLL、引脚和路由改动。
- FrameDomain.cpp 使用设备仓 Sm8550AppsSmmu 与框架 dev 的 ArmSmmu4K。独占 IFE 和 SFE 后才可使用 DT 匹配的两条流 0x800、0x820，任一冲突均拒绝。仅将单帧按 4 KiB 取整后以读写、不可执行方式映射到 IOVA 0x200000。页表另行分配。禁止直通和物理地址回退。撤销路由后等待上下文禁用及 TLB 同步成功，再回收页表和同步帧缓存。重试时不再次修改已归还的流槽。
- XnuMachine.cpp 使用 IOKit 映射、物理连续的 IOBufferMemoryDescriptor 和 ARM64 缓存维护。要求完整 16 KiB 对齐分配，大块内存分配失败则退出。同步前后使用 DSB，交给设备前 CIVAC，排空写入后 IVAC。ArmSmmu4K 接口要求对齐的 64 位 TTBR 访问，与现有 Iris 拆分访问不同，必须先核实此机型的访问限制。
- 主机测试使用模拟寄存器、内存、CCI 和 Owner，运行真实控制、投票、页表及路由代码。三路分别连续模拟两次单帧，包含 TLB 超时后槽位被其他使用者占用、清理重试与错误帧丢弃。编译脚本检查 13 个 arm64e 对象、内部符号和缓存指令，不链接内核。

## B-168 会话所有权、隐私与停机

Session 内置 ServiceOwner。Services 只能由受信任的板级服务提供。缺少任一回调均拒绝启动。会话对象不可并发调用，不得向用户态开放回调指针或原始内核地址。

- reserve 在全局相机互斥下确认 IFE/SFE、摄像头时钟、引脚、电源和接收端中断状态，固定其他客户的 ARC 和 BCM 投票直到 release。聚合时分别比较 X、Y 带宽字段。共享资源无法保持稳定就拒绝。独占 SMMU bank 与中断需在整个启动期间保留，当前分配器选中其他 bank 时拒绝挂接。
- present 接收带黑色边框的 16×16 ARGB 绿点和会话编号。visible 必须确认在当前显示器上可见，直到 dismiss。可见性与错误查询需为快速、非阻塞操作。拒绝或丢失指示时不交付帧，仍允许停流和清理。不能把日志、寄存器状态、闪光灯或未经确认的 GPIO 当作隐私指示。
- 使用 ArmCpu@13a27d4 的 armcpu_spi_attach 和 armcpu_spi_mask。96 个 bank 的 INTID 逐项核对 live.dtb。常驻故障处理程序只记录事件并屏蔽中断，不引用临时映射或对象。receiverFault 负责报告 PHY、CSID、VFE 侧错误。中断、超时和撤销均丢弃当前帧。
- 参考 PixelOS camera.ko 的 cam880_cpas100_qchannel_info、cam_cpastop_qchannel_handshake 和 TB710FU 同芯片时钟顺序，启用 400 MHz ICP 时钟。单帧 WM 在提交后必须观察到总线完成位。停写后检查 CPAS 0x5c/0x60，两位状态为零才能继续撤销映射，拒绝或超时保持租约，等待 close() 重试。无完成事件时不强制回收。硬件上的排空语义仍需独立验证。
- 仅主机模型提供了 Services。当前工程未找到受保护的显示指示服务、完整的跨驱动投票快照与独占 bank 分配服务。需要补齐系统侧提供者、实际接收端错误源，并核实 TTBR、settle、单通道掩码和 WM 完成位。禁止把测试回调接入启动流程。
