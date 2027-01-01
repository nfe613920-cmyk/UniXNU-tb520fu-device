# TB520FU 三摄控制与 Virtual UVC

B-202 独立集成分支通过常规内核构建链接三摄及显示、SMMU 协作接口。输入见 [构建说明](../../BUILD.md)。使用同一台 HA2437CC 的 live.dtb 和 CamX 模组，生成的寄存器表仅放在构建输出目录。

B-201 曾在 Photo Booth 验证三摄预览。用户随后报告关闭相机时卡死并进入骁龙救援模式。该故障发生在 B-202 上机前，原因尚未确定。请勿将离线编译通过视作关流安全验证。

## B-184 历史记录

开发验证内核已离线链接相机和只读 IOKit 登记服务。未在实机运行，没有开机探测、采集或应用预览。只支持 HA2437CC 上 Android 相机服务加载的这组三个模组。其他批次不要直接使用。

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

从工作区根运行，选择新的输出目录。第一步需要 B165/dlkm/lib/modules/ 下的 camera.ko 和 qti-ocp-notifier.ko、本地 CamX、build/PixelOS-1128/vendor_boot.img 与 liblz4.so.1。后两步使用现有 dual 目录的 dev XNU 目标、编译记录和链接归档。

```bash
out=build/tb520fu-dev/B184-check
bash work/tb520fu/tests/check_camera.sh "$out"
python3 -B work/tb520fu/tests/build_camera_objects.py "$out"
python3 -B work/tb520fu/tests/link_camera_kernel.py "$out"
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
- 主机测试使用模拟寄存器、内存、CCI 和 Owner，运行真实控制、投票、页表及路由代码。三路分别连续模拟两次单帧，包含 TLB 超时后槽位被其他使用者占用、清理重试与错误帧丢弃。编译脚本检查 27 个 arm64e 对象、内部符号、TTBR 访问指令、注册调用和缓存指令。第三步单独链接。

## B-168 会话所有权、隐私与停机

Session 内置 ServiceOwner。Services 只能由受信任的板级服务提供。缺少任一回调均拒绝启动。会话对象不可并发调用，不得向用户态开放回调指针或原始内核地址。

- reserve 在全局相机互斥下确认 IFE/SFE、摄像头时钟、引脚、电源和接收端中断状态，固定其他客户的 ARC 和 BCM 投票直到 release。聚合时分别比较 X、Y 带宽字段。共享资源无法保持稳定就拒绝。独占 SMMU bank 与中断需在整个启动期间保留，当前分配器选中其他 bank 时拒绝挂接。
- present 接收带黑色边框的 16×16 ARGB 绿点和会话编号。visible 必须确认在当前显示器上可见，直到 dismiss。可见性与错误查询需为快速、非阻塞操作。拒绝或丢失指示时不交付帧，仍允许停流和清理。不能把日志、寄存器状态、闪光灯或未经确认的 GPIO 当作隐私指示。
- 使用 ArmCpu@13a27d4 的 armcpu_spi_attach 和 armcpu_spi_mask。96 个 bank 的 INTID 逐项核对 live.dtb。常驻故障处理程序只记录事件并屏蔽中断，不引用临时映射或对象。receiverFault 负责报告 PHY、CSID、VFE 侧错误。中断、超时和撤销均丢弃当前帧。
- 参考 PixelOS camera.ko 的 cam880_cpas100_qchannel_info、cam_cpastop_qchannel_handshake 和 TB710FU 同芯片时钟顺序，启用 400 MHz ICP 时钟。单帧 WM 在提交后必须观察到总线完成位。停写后检查 CPAS 0x5c/0x60，两位状态为零才能继续撤销映射，拒绝或超时保持租约，等待 close() 重试。无完成事件时不强制回收。硬件上的排空语义仍需独立验证。

## B-169 板级服务

BoardCamera 用独立 XnuMachine 保持指示与诊断窗口，直至 Session 完成清理。close() 失败时须保留对象并重试。errors() 在停机后保留本次接收状态，下一次成功预留时重置。

- 仅支持平台独占的线性 GOP。检查背光 DAC 缓存、面板状态、双 VIG、CTL 和绿点像素，等待 INTF1 至少两次物理垂直同步。覆盖、超时或切换扫描面时拒绝交帧，退出只恢复仍匹配的像素。没有多层合成或 UBWC 支持，回读不能证明人眼可见。
- GPU 和 Iris 发布启动期确认的 MX、MXC、MMCX 与 MM1 投票。链接 CDC 时还要确认 USB 电源及 SMMU 初始化已结束。仅支持这些投票保持不变的配置。板级所有者需独占相机子系统，提供有效的 BoardPolicy，保证 MM0、LDOI2、LDOI3、中断屏蔽和显示独占在会话内成立。
- 在 Apps SMMU 锁内为 0x800 和 0x820 选定 bank，保留至关机。Iris、音频、传感器、Wi-Fi、OTG 和 CDC 分配器跳过它。实际映射时仍检查占用。遇冲突拒绝，不能改挂其他中断。
- 依据 PixelOS camera.ko 的 cam_ife_csid_lite_880 和 csiphy_v2_2_0，复位清状态后开始记录 RX、RDI、VFE 及 PHY 11 个状态字。时序和通道证据见 B-170。没有可直接启用的板级策略，禁止把模型参数用于真机。

## B-170 策略、时序与开发内核

- lapis-camera.py 校验三个模组的 V5 模式字 22、25 及独立的 16 位 laneAssign 对象 2661、4926、597。前两者为 0x3210，微距为 0x0010，单通道只消费低四位。camera.ko 的 __cam_csiphy_parse_lane_info_cmd_buf 按通道累加非组合 D-PHY 使能位，分别得到 0xd5、0xd5、0x81。
- camera.qcom.so 0x360a14..0x360a64 将计数乘以 200000000 写入命令偏移 8，camera.ko 0x1576dc 存入偏移 0x268，0x158498..0x1584a4 除以相同系数。预览 settle 采用 26、26、20。控制器和路由均拒绝旧模型值 36。tests/check_camera_phy.py 绑定输入哈希并校验关键表。0x102c..0x1054 是 IRQ 使能字，不能用作错误分类。缺少 0x10b0 起各状态字的错误语义。
- BoardPolicy 的量产入口默认拒绝。B-170 时 PolicyBlockers 为 0x3f，按位表示电源独占及共享电压、MM0 聚合、接收端独占与中断、显示独占、PHY 错误分类、bank 的 64 位访问许可。仍缺系统侧动态租约提供者。只有主机测试能构造放行条件。不得用启动参数、IORegistry 属性或测试掩码放行。
- ArmSmmu4KProgram.h 要求原生对齐 64 位访问。仅允许当前上下文 +0x20/+0x28，校验 TTBR0 页表根和 ASID、TTBR1 仅含 ASID，再接通流。已检查指令与故障模型。Iris 的拆分访问无法证明本机 XPU 允许原生 64 位操作，禁止探读其他 bank。
- link_camera_kernel.py 在新目录复制并更新归档，复用 XNU 的 .LDFLAGS、link.filelist 和 linkarchives。仅验证构建打开 LAPIS_CAMERA_INVENTORY，按现有 preModLoad/postModLoad 顺序延迟构造元类，在 IOResources 下登记 TB520FUCamera，CaptureEnabled=false，无用户客户端。产物 link/kernel.camera.noctf 不含启动封装和签名，不能用于引导。IOKit 实际注册仍未验证。

## B-171 运行时租约与单帧验证

- BoardServices 从预留至最后一次清理持有相机互斥和 GOP 写入权。仅验证内核在 NativeLegacyDisplay 的 kickOnce 加入非阻塞写入保护，等待期间延迟至后续刷新，stop/free 撤销线性显示资格。直接扫描、应用表面和 UBWC 均拒绝。普通构建输出已和原缓存源码逐字对比。
- 核对设备树后，在申请时检查 GICD 的 CCI、所用 PHY、CSID-lite0、IFE-lite0 中断未使能、未活动且无挂起。会话内继续检查使能与活动位，不更改中断控制器。该检查不能排除外部固件并发操作。身份探测仅检查 CCI，不申请 PHY、IFE 或 SMMU 窗口，不授权 DMA。
- 在 RPMh 互斥下检查 CMD DB、TCS2 空闲及 GPU、Iris 和 CDC 常驻投票。LDOI3 需 CDC 已确认 1200 mV。模拟验证恢复原 MM0 值以及超时保持租约。TCS2 空闲无法证明 APSS 的 MM0 基线或 LDOI2 初始关闭。系统侧未提供两项证据，不能将模型中的数值带到设备。
- tests/check_camera_smmu.py 只读解析固定哈希的 vendor_boot 和 arm_smmu.ko。qsmmuv500_impl 的前四项无覆盖，普通路径在 0x16bc/0x16f8、0x78b0/0x7900 使用 writeq_relaxed/readq_relaxed。只接受策略指定的单个 bank，禁止择其他 bank 重试。此证据没有给出 XNU 在目标 bank 的 XPU 授权。
- camera.ko 的 cam_csiphy_irq 调用 cam_csiphy_common_status_reg_dump，再进行应答。11 个使能字没有给出事件分类。ReceiverReport.unknownPhy 单独保留未经解释的状态，出现任何未知位均丢弃帧。正常事件也可能被拒绝。
- 当前 PolicyBlockers=0x33，显示和接收端改为每次申请检查。电源、MM0、PHY 语义和 bank 权限仍缺，生产策略禁止探测及采集。IOKit 仅作离线登记。主机联合测试使用模拟 MMIO、PMIC 与事件，不代表采到真实图像。

## B-172　板级凭据校验（仅离线）

- 量产 BoardPolicy::platform() 没有可信的本次启动记录，继续拒绝。ProbeBlockers=0x02 表示 CCI 身份探测缺 APSS MM0 原票，运行时仍检查显示、共享电源和中断。探测不解析 LDOI2，不启用 CSI。PolicyBlockers=0x33 表示采集还缺 LDOI2、PHY 分类和 XPU 许可。只有非内核、非 Apple 主机测试能注入模拟凭据。
- live.dtb 的 pm_v8_l2 初始电压 880000 µV、上限 912000 µV、set=3 和过流通知绑定只描述配置。PixelOS rpmh-regulator.ko 的 rpmh_regulator_is_enabled 在 0x21c8 读取驱动缓存。采集要求独占、APSS 关闭投票及实际输出关闭三项证明，不能从电压或缓存推断。
- qnoc-pineapple.ko 的五个 bcm_mm0 节点分别关联 HLOS、显示及三路 IFE 的 qns_mem_noc_hf。必须由受信任的投票管理方在相机投票前保存 DRV-2 的原始 MM0 命令并在租约内保持有效。TCS 空闲和其他投票方不能提供原票。申请与上电分别核对 CMD DB 地址。
- camera.ko 的 cam_csiphy_irq 调用状态转储和应答。11 个 IRQ 使能字没有提供逐位错误语义。策略区分正常、错误与未分类事件，掩码冲突拒绝申请，未知事件和错误都拒帧。主机中的分类只用于测试。
- SMMU handoff-smrs 为 0x1c00/2，IFE/SFE 对应 0x800/0x820。校验授权的 ID1、上下文物理地址、SID、APSS 上下文读写和 TTBR0/1 原生 64 位读写许可。申请与 DMA 映射前均复核 ID1。模拟 bank 71 仅为测试值。实际授权须来自平台 XPU 配置或可信交接，不能用空闲 bank、IRQ 数量或访问试探替代。
- 沿用 B-171 的三步测试，输出到新的 build/tb520fu-dev/B172/final。增加设备树篡改拒绝、权限缺失、资源错配及相同模拟事件在不同分类下的交帧检查。未接通量产凭据来源、设备探测或预览。

## B-173　MM0 读回和身份探测（仅离线）

- 静态 ProbeBlockers=0，采集 PolicyBlockers=0x31。CameraState 保持 offline，CaptureEnabled=false。没有自动探测、外部控制入口或硬件实测。内部串行调用 BoardCamera::probe(slot, &id)，只有 Result::ok 才交付芯片、模块、槽号及前摄 EEPROM 厂商字节。退出异常时输出清零，调用者须保留对象并重试 close()。
- 原因与来源。PixelOS camera.ko 的 cam_cci_init 先调用 cam_cpas_start，再启用平台资源，不能仅凭探测不传帧就跳过带宽管理。参考 Linux [RPMh RSC](https://github.com/torvalds/linux/blob/master/drivers/soc/qcom/rpmh-rsc.c)、[BCM voter](https://github.com/torvalds/linux/blob/master/drivers/interconnect/qcom/bcm-voter.c) 与 [VRM](https://github.com/torvalds/linux/blob/master/drivers/regulator/qcom-rpmh-regulator.c)。仅使用本板 CMD DB 的资源地址，校验 DRV-2、通道布局和 RSC 3.2。
- 在 TCS2 互斥内提交单地址 READ（MSGID 0x108），不写 CMD_DATA。核对新中断和命令完成后取 +0x44。连续两次 MM0 X/Y 一致才聚合，按 Linux tcs_cmd_gen 重建 VALID/COMMIT，不声称逐位还原原始命令。写后读回，退出前拒绝覆盖第三方投票，恢复后再核对 X/Y。外部固件不受本地锁约束，无法排除两次读取间的并发修改。未完成的读取保留租约，只有完全匹配的迟到完成才允许回收。
- LDOI2 的 ENABLE（资源地址 +4）在申请采集电源、实际启用前都必须读到零，启停后核对 APSS 投票。仍需独立证明物理关闭与独占。探测不访问 LDOI2。PHY 状态转储仅见读取、写入和日志路径，未取得逐位定义。cam_hf_qtb 覆盖 0x800 起的 0x400 个 SID，36 位 IOVA。cam-secure 代理 ID 0 无法证明 IFE/SFE 的 APSS bank ACL。
- 三路探测均使用平台静态策略和模拟总线。验证 MM0 零值、满量程、陈旧 IRQ、无应答、读回变化、恢复失败重试、迟到应答、LDOI2 拒绝及身份失败清零。模拟芯片 ID 依槽号为 0x13a0、0x13a2、0xeb52，前摄模块 ID 为 0x13ad。RAW10 仍依赖测试凭据。复现见上方主机验证，使用全新输出目录。

## B-174　LDOI2 租约、接收错误与 RAW10 行读取（离线）

- ProbeBlockers=0，PolicyBlockers=0x31。系统登记保持 offline。没有实机授权、自动探测或外部调用入口。下列检查均不能替代真实板级凭据。
- live.dtb 将 PM8550VE SID 8、过流通知 periph-8c2 和六个 CSIPHY 的 0.9 V 供电关联到 LDOI2。生成脚本校验六个 SPI 和单 phandle 供电引用，排除新增消费者。采集检查全部六路 IRQ。IRQ 安静、OCP 通知、APSS 关断票和 SPMI APID 的写所有者都不能证明物理输出已关或所有投票方均被独占。
- CaptureLease.h 定义受信任的板级电源管理接口。申请 PPID 0x8c2 和消费者集 0x3f，验证当前租约下的物理关断、启用和 DMA 前输出。清理时确认关断票后等待实际放电，超时保留租约及隐私指示，close 重试只复核放电。只有主机模型实现了该接口。缺少经授权的硬件反馈和跨投票方仲裁服务，不发送 SPMI 探测命令。
- tests/check_camera_phy.py 解析固定 camera.ko 的 .rela.rodata 及描述符表。CSID-lite 880 RX 位 14 为 ECC 警告，15 至 18 为各 lane FIFO 溢出，19 为 CRC 错误，20 为 ECC 错误。核对 27 个 RX、30 个路径描述符，保留未知位并拒帧。CSIPHY v2.2.0 的通用转储读 20 字，只对前 11 字执行清除。驱动仅跟踪前 11 字，将已知错误、已知正常和未知事件分别记录。没有从 CSID、测试模式或使能表推断 PHY 错误位。
- BankWindow.h 限制两次选取 bank 时的读地址和 ID1。即使全局预留钩子不可用也不读取其他 bank。可从根目录运行 `python3 -B work/tb520fu/tests/check_camera_firmware.py /mnt/e/TB520_ZUXOS_1.5.10.186_Tool/image`，核验 B-161 对应的三个固件哈希。XBL 配置偏移 0x13b30 的 IORT 给出基址 0x15000000、Span 0x80000，96 个上下文中断与 live.dtb 一致。模拟 bank 71 的 INTID 为 433。devcfg 节点名称和 IORT 均不能授权上下文页及两组 TTBR 读写。未读取真机寄存器。
- capture 成功后、close 前，串行调用 readRow(row, dst, pixels) 读取一行 10 位样本，dst 为独立 uint16_t 缓冲区。按 [Linux packed RAW10 格式](https://kernel.org/doc/html/v4.10/media/uapi/v4l/pixfmt-srggb10p.html) 解包，暂按 RDI 透传假设，不推断 Bayer 色序。主摄与前摄 2104×1560、行跨度 2640，微距 1600×1200、行跨度 2000。三路模拟图共校验 8484480 个像素，另测低位顺序、行尾填充、短缓冲及释放后拒绝读取。真实 WM 格式和图像质量仍需实测。

## B-175　RAW10 打包与帧交付条件（离线）

B-174 的透传假设已由本节替代。对照同 SoC 的 [RDI 格式选择](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8650/blob/oneplus/sm8650_v_15.0.0_oneplus12/vendor/qcom/opensource/camera-kernel/drivers/cam_isp/isp_hw_mgr/isp_hw/ife_csid_hw/cam_ife_csid_common.c#L197-L275)、[lite880 RDI0 描述符](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8650/blob/oneplus/sm8650_v_15.0.0_oneplus12/vendor/qcom/opensource/camera-kernel/drivers/cam_isp/isp_hw_mgr/isp_hw/ife_csid_hw/cam_ife_csid_lite880.h#L706-L759) 和本机 PixelOS camera.ko，切换到 RAW10 解码 2、MIPI 打包位 15，WM 不重复打包。启用行数和像素数测量，对比 0x584 与 0x588 对应的期望及实际尺寸。参考 [WM 地址回执](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8650/blob/oneplus/sm8650_v_15.0.0_oneplus12/vendor/qcom/opensource/camera-kernel/drivers/cam_isp/cam_isp_context.c#L2234-L2243)，完成时 0x1478 须匹配目标 IOVA 右移 8 位。其他地址不能排空 DMA。缓存同步后校验 256 字节对齐载荷至映射页末的哨兵。此检查只覆盖尾部越界，不能证明帧内每个字节已更新。

- 电源采样核验租约代次、递增序号、PPID、六路消费者、投票锁定、外部投票和物理输出。DMA 完成时失去独占则隔离写入、丢帧并进入清理。AOP 表 0x2880 中 ldoi2 指针后的值为零，相邻的 vrm.qlnk 字符串无法证明存在物理反馈或独占接口。仅模拟器提供采样。
- [v2.2.0 PHY 自测表](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8650/blob/oneplus/sm8650_v_15.0.0_oneplus12/vendor/qcom/opensource/camera-kernel/drivers/cam_sensor_module/cam_csiphy/include/cam_csiphy_2_2_0_hwreg.h#L2158-L2197) 的 0x10 掩码与普通采集 0x10b0 起的状态字分属不同寄存器。固定模块数据区 0x75c50 和 0x7bef8 已加入测试。通用中断中未知位仍拒帧。
- ArmSmmu4K 回调限制 32 位寄存器地址及方向，TTBR 只接受指定上下文原生 64 位访问。配置、故障检查和撤销前复核 ID1 与 bank，布局漂移保留已占用的映射。软件地址检查无法授予 XPU 权限。模拟 bank 71 不作为生产凭据。
- ProbeBlockers=0，PolicyBlockers=0x31，仍为 offline。未采集真实图像。验证脚本和固件核对命令见上文。

## B-176　启动写入前复核与 RAW10 漏写检测（离线）

- tests/check_camera_firmware.py 核对 live.dtb 的 34 个 VADC 和 6 个 GLINK ADC 通道。SID 8 仅列出 PM8550VE 芯片温度 0x803，GLINK ADC 仅列出两颗 SMB1396，GLINK 调试总线 0 仅列出 SID 7。独立 SPMI debug 节点存在不代表已授予观测或仲裁权限。
- CaptureLease.h 要求含测量不确定度的电压区间。使用 DT 调压范围 880000 至 912000 µV 作为保守模拟准入条件，尚无实测容差。关断必须由提供方确认放电，低于工作电压本身不能证明放电完成。Hardware.cpp 在写 WM CFG 前重新采样并检查接收端、隐私和 SMMU，失败时不启动写入。
- 对照 PixelOS camera.ko 的 .rodata 0x92a8 和 [SM8650 lite880 中断描述符](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8650/blob/oneplus/sm8650_v_15.0.0_oneplus12/vendor/qcom/opensource/camera-kernel/drivers/cam_isp/isp_hw_mgr/isp_hw/ife_csid_hw/cam_ife_csid_lite880.h#L262-L292)，CSID TOP 位 1、18、19、20 分别报告传感器切换、投票撤销、投票过晚和行缓冲冲突。记录 RX 的 EOT/SOT，微距出现 DL1 至 DL3 事件或 D-PHY 收到 C-PHY 标志时拒帧。未将这些定义移植到 CSIPHY。
- BoardPolicy.h 区分全局读取、bank 配置、上下文、原生 TTBR 与 SMR/S2CR 路由写权限。预留和映射时要求相同的两条流槽位，发生变化则拒绝分配。模拟 bank 71 和槽位 16、17 不具有生产授权。参见 [Qualcomm 访问控制说明](https://www.qualcomm.com/content/dam/qcomm-martech/dm-assets/documents/an-introduction-to-access-control-on-qualcomm-snapdragon-platforms.pdf#page=10)。
- Raw10.h 在每行有效区每隔 64 字节及行尾预置 16 字节标记。匹配目标的 DONE 到达且缓存同步后，若任何标记完整保留则拒帧。抽样可检出模拟空帧、漏行和末行截断，可能漏掉局部缺写或误拒恰好匹配标记的图像。
- ProbeBlockers=0，PolicyBlockers=0x31，保持 offline。尚缺真实电源反馈与跨投票方独占服务、普通 CSIPHY 事件定义和本机 XPU 授权，未采集真机图像。

## B-177　PHY 事件使能与 RAW10 写入前路由复核（离线）

- 原路径直接释放 PHY 复位，只轮询状态。对照 [SM8650 事件配置](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8650/blob/oneplus/sm8650_v_15.0.0_oneplus12/vendor/qcom/opensource/camera-kernel/drivers/cam_sensor_module/cam_csiphy/cam_csiphy_core.c#L1153-L1190) 及固定 PixelOS camera.ko，0x15b45c 配置先于 0x15b498 释放复位，数据表 0x75cf8 的最后一项延时为 100 µs。现在预检 0x102c 至 0x1054，拒绝覆盖已有使能。写 11 字后等待并读回，停机时仅关闭本端，关闭失败保留资源供重试。GIC 保持屏蔽，不清除其他端或全局 pending。实际读回能力、停机后 pending 及重复启动仍待验证。使能表只限定可分类范围，普通中断位语义仍未知，未知事件拒帧。
- qti-ocp-notifier.ko 在 0x488 读取 NVMEM，在 0x7a8 和 0x858 通知调压器。此故障记录无法证明 LDOI2 已放电。ZUXOS XBL 的 17 个 VADC 项只引用 SID 1 和 7。新增 ownsVote，在 TCS2 锁内非阻塞核验该代租约是否持续独占实际资源，丢失授权时不发关断票，保留租约和指示，等待清理重试。仅模型实现仲裁，仍缺真实反馈。
- XBL 的 NAMEDNODE_Camera 有 16 项指向 Apps SMMU，设备地址宽度 36 位。首项 OutputBase 0x00200800 与 live.dtb 的 SID 0x800、掩码 0x20 对应。Controller.cpp 限制整个载荷落在设备树地址池 [0x100000, 2^36−0x100000) 内。FrameDomain.cpp 在 WM 启动前和轮询中检查两条 SMR/S2CR、上下文启用和故障状态。路由变化则拒绝写入，撤销前再次校验。IORT 不描述本机 bank 的 XPU 许可，模拟 bank 71 不用于生产。
- 三路离线测试覆盖外部 PHY 占用、使能读回不符、禁用重试、越界地址、写入前路由变化和回滚时投票权丢失。ProbeBlockers=0，PolicyBlockers=0x31，保持 offline，未取得真机帧。

## B-178　跨固件核对、供电回滚与帧错误处理（离线）

- ZUXOS 1.5.10.186 的 super_8.img（SHA-256 ce37de5bbfbc6811413ed8354783a9ea0a5cdb6c9295e93da0836b0a3327afab）为 EROFS。与 PixelOS 比较，camera.ko 整体哈希不同，.text、相关重定位、只读数据及 .data 前 0x8fb00 字节一致，后部存在构建标识差异。两套普通 CSIPHY 处理代码相同，未获得独立错误位表。逐位模拟 11×8 个状态输入，测试中仅第 0 字位 1 被指定为模拟错误，其他位均按未知拒帧。
- 两套 vendor_boot 的 rpmh-regulator.ko、arm_smmu.ko 逐字节一致。电压和模式查询使用缓存，分别读取 0x154 和 0x168 字段。Hardware.cpp 原先关闭 ENABLE 后留下 7 和 880 mV 两个请求。现在在已获独占的前提下两次读 MODE 和 VOLTAGE，检查稳定性，验证启用值，关闭后恢复并核对原票。代码仅接受 0、4、7 的模式值，模拟从模式 4、904 mV 恢复原票，实际 VRM 读回语义仍需验证。出现第三方值时保留资源等待清理，不覆盖外部投票。回滚不能替代物理放电证明。
- FrameDomain.cpp 在 WM 启用前和退出时持锁检查 ID、全局使能、未匹配流故障策略及其他有效 SMR/S2CR。额外匹配相机 SID 的掩码条目和指向同一 bank 的其他流均拒绝。软件检查不授予 XPU 权限。
- 依据 [SM8650 VFE bus v3 错误处理](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8650/blob/oneplus/sm8650_v_15.0.0_oneplus12/vendor/qcom/opensource/camera-kernel/drivers/cam_isp/isp_hw_mgr/isp_hw/vfe_hw/vfe17x/cam_vfe_bus_ver3.c#L2843-L2878) 及两套模块表，在 0x1228 检查位 31、30、28，分别对应图像大小、CCIF、约束违规，另查 0x1270。即使同时收到正确目标 DONE 也不交付错误帧。
- ProbeBlockers=0，PolicyBlockers=0x31，仍缺真实反馈、跨投票方仲裁、普通 PHY 位定义与 XPU 许可。生产采集禁用，无真机结果。

在根目录复核两套固件，提取时选择新的输出目录，保留原包。

```bash
fw=/mnt/e/TB520_ZUXOS_1.5.10.186_Tool/image
dst=build/tb520fu-dev/B178/zux
build/tb520fu-dev/B165/host/usr/bin/fsck.erofs --extract="$dst" "$fw/super_8.img"
python3 -B work/tb520fu/tests/check_camera_phy.py "$dst/lib/modules"
python3 -B work/tb520fu/tests/check_camera_smmu.py "$fw/vendor_boot.img"
python3 -B work/tb520fu/tests/check_camera_firmware.py "$fw"
```

## B-179　RAW10 长包与 DMA 边界检查

- 对照 PixelOS、ZUXOS camera.ko 和 [CSID 长包捕获](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8650/blob/oneplus/sm8650_v_15.0.0_oneplus12/vendor/qcom/opensource/camera-kernel/drivers/cam_isp/isp_hw_mgr/isp_hw/ife_csid_hw/cam_ife_csid_hw_ver2.c#L1127-L1157)、[lite880 寄存器表](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8650/blob/oneplus/sm8650_v_15.0.0_oneplus12/vendor/qcom/opensource/camera-kernel/drivers/cam_isp/isp_hw_mgr/isp_hw/ife_csid_hw/cam_ife_csid_lite880.h#L495-L567)。清除旧锁存后选择 VC0、DT 0x2b。帧完成时要求 CSID RX bit 8、稳定的包头和包尾、匹配的计算与接收 CRC。主摄及前摄 WC 为 2630 字节，微距为 2000 字节，均不含 DMA 对齐填充。只检查一个长包，不能据此判断逐行完整性或解释 CSIPHY 普通错误位。
- 写入器启动前复核物理反馈接口和 APSS 投票归属、使能、模式 7、880 mV。live.dtb 中 PM8550VE SID 8 的调试总线选择熔丝 bit 18，两套系统的 spmi-pmic-arb-debug.ko 都有禁用时返回 ENODEV 的分支。未读取熔丝，节点存在不能证明电压可测或其他投票方均已退出。
- 写入器启动前和撤销流路由前，在共享锁内核对 SMMU 上下文、ACTLR、ASID 和两个 TTBR。上下文被替换时保留映射等待恢复，避免覆盖其他所有者。该检查依赖既有访问许可，不能证明 XPU 授权。
- 复核命令沿用 B-178。ProbeBlockers=0，PolicyBlockers=0x31，保持 offline。模拟反馈、故障注入和内核重链均不能证明真机已出帧。

## B-180　独立身份诊断内核（未上机）

默认构建仍然只登记服务。仅在主机验证第二步给 build_camera_objects.py 的输出目录后追加 `--probe`，才编入 ProbeDiagnostic 和 ProbeSysctl。每种构建使用新目录。链接脚本核验两个 SYSCTL 启动项只在诊断内核出现。注册成功后只初始化常驻对象，启动、状态查询和读取命令值均不会触发相机上电。

默认 GOP 直接扫描路径会令 linearReady 为假，隐私点无法显示在正被扫描的表面。仅诊断内核把图层选择与 startDirect 固定为现有复制路径，配套启动参数 dpu-scanout=1、vsync=120、vsync-fixed=1。实际线性布局、背光和物理边沿仍须通过运行时校验。额外检查三路 CCI、CPAS、六路 PHY、五对 CSID/IFE 和三路 SFE 的 23 条中断，进入时全部必须静默。运行中只允许当前通道预期的 pending 位，不清除其他设备中断。

### 验证顺序与停止条件

未经独立授权不引导、不写控制项。此前 B-153 和 B-157 临时引导失败后曾需恢复 A 槽。此镜像沿用 dev v4 封装，未解决引导器问题。首先应在 Android 现状下核实已有日志及受支持的板级证据，不尝试未授权 MMIO。

- 诊断系统的 hw.tb520fu_camera_status 只查询软件状态。missing 各位 1、2、4、8、16、32、64 依次表示缺线性 GOP、LDOI3、GPU MX、Iris ARC、背光、近期垂直同步、显示写入互斥。零值不授予硬件权限。
- kern.tb520fu_camera_probe 仅允许特权写入。1、2、3 分别为后主、前摄、微距的寄存器只读预检，申请临时互斥并只读 GIC、Titan、RSC、CMD DB 和显示配置，不触发 TCS 或写入帧缓冲。成功后 checked 为对应编号，stage 为 checked。预检不验证真实 MM0 投票。
- 11、12、13 必须紧随对应预检，执行一次真实上电、CCI 身份读取和下电，涉及寄存器及共享电源变更。仅限另行授权。重新获取全部租约，显示隐私点并确认两个物理边沿。不会配置 CSI、LDOI2、SMMU 或帧 DMA。每模组每次启动至多尝试一次。result=0、pending=0、votes=7 时才发布 ID。votes 的 1、2、4 分别表示原票双读、升票回读、回滚校验。期望芯片/模块号依次为 13a0/13a0、13a2/13ad、eb52/eb52（十六进制）。
- 任一探测失败立即停止。stopped=1 时不再启动下一路。pending=1 表示清理尚未完成，保留对象和租约，99 仅重试 close，不再次探测。清理成功也不补发 ID。无图像输出入口。生产采集 PolicyBlockers=0x31，仍需 LDOI2 物理测量与全投票方仲裁、CSIPHY 普通采集位定义、指定 bank XPU 许可。

## B-181　Android 只读核验与 Apps SMMU 几何修正（2026-12-31）

- HA2437CC 在同一 Android 启动内多次读到 pm_v8_l2（本次 regulator.70）disabled、num_users=0、requested_microamps=0、microvolts=880000、opmode=fast。六个 CSIPHY 供电链接，另有过流通知依赖。链接 active 表示驱动依赖，不能当作启用票。880000 是软件设定值。未找到 LDOI2 独立电压采样通道，没有跨投票方锁定证明。SPMI 调试节点未绑定，历史 console-ramoops 有 disabled by fuse 字样且局部损坏。未测熔丝。
- 当前日志可见窗口内未发现有效 PHY 故障记录。六个 CSIPHY、五对 IFE/CSID、三路 SFE 和 CPAS 中断计数都为零，CCI0/1/2 为 47/38/0。未启动相机。没有普通采集事件样本，不能据此定义 PHY 错误位。
- IFE/SFE 的设备实例归属 apps-smmu、IOMMU group 43、DMA，iommus 为 0x51/0x800/0x20。group 编号随启动分配，不代表 bank。按 DT 中断向量与 /proc/interrupts 交叉匹配，bank 0–44 的故障处理程序已登记，计数全零。不推断其他 bank 空闲或已授权。Android 保留 IOVA 区间为 0–0xfffff、0x8000000–0x80fffff（MSI）、0xffff00000 起，当前单帧映射从 0x200000 开始，长度至多 4 MiB。
- 本机 B-039 wifi2/boot2.log 与 boot3.log 实测 ID0/1/2 为 0x4c017e6b/0x60000047/0x5111，107 个流匹配槽、71 个 bank、128 个全局寄存器页、36 位物理地址。历史 Android 日志独立印证前两项。LapisSmmu.h 固定该几何，排除低 5 和高 8 个 bank，拒绝不匹配的 ID、地址与槽号。旧测试 bank 71 越界。新模型仅模拟 bank 62、INTID 375、ASID 190，生产策略没有授权任何 bank。
- 依据 B-142、firmware/dualboot/sm8650_stream.h 与 ArmSmmu4KContext，停流、撤路由、禁用和 TLB 同步后保留 Stage-1 属性 0x1f300/1，避免写 CBAR.TYPE=0。再次采集要求原 FrameDomain 所有权并比对禁用态、ACTLR、TCR、MAIR 和两个 TTBR。SMMU 启动期预留持续有效。33 项复用冲突注入均在提交 DMA 和写 SMMU 前被拦截。另测保留 bank、旧布局、邻接 bank、外来 Stage-1 及 Iris 通用分配器。内核编译和复现命令沿用 B-180。
- ProbeBlockers=0，PolicyBlockers=0x31。生产 RAW10 仍关闭。不得从 Android 的驱动绑定、故障 IRQ、历史日志或模拟 bank 推导 XPU 授权。

## B-182　Android 手动切换镜头（2026-12-31）

- HA2437CC 同一启动，用户操作相机。内核日志覆盖 13 次启停。后摄 GC13A0 走 PHY4，11 次启动，速率字段 1180800000（7 次）或 604800000（4 次）。前摄 GC13A2 走 PHY0，2 次启动，1190400000。两者均为 DPHY、lane_assign 0x3210、lane_enable 0xd5、Settletime 5200000000（26）。未见 SC202CS 或 PHY1 启动。
- 416 次非原子采样（uptime 80272.92–80438.79，最大间隔 1.78 秒，首次开流在采样前）。pm_v8_l2 软件设定 880000 µV。后摄对应 148 次 fast/1/37900 µA，前摄 176 次 fast/1/32000 µA，另 92 次 idle/0/0，最后连续停用逾 32 秒。请求负载与 DT 一致，不能排除短暂重叠或其他执行环境投票。PHY1 的 32200 µA 仅来自 DT，PHY2/3/5 也用相同负载。
- 基线至结束 PHY4/0 IRQ 增量 13/2，其他 PHY 为零。CSID2 增加 31170，Lite0 为零。可见分配日志指向 Single IFE[2]，不能验证本驱动的 IFE-lite0。保留日志中有 9 条停流附近 ISP evt:1 告警及 1 条 ICP 调度延迟，未见 CSIPHY 错误位快照。不能按 IRQ 数分类。
- IFE 始终显示 IOMMU group 43 DMA。Apps SMMU bank 0–44 的故障 IRQ 注册集合未变，计数均为零，无法确定 IFE 所用 bank 或 XPU 许可。PolicyBlockers 仍为 0x31，真实 RAW10 关闭。
- 构建检查六路供电顺序、负载和 30000 µA 模式阈值。模拟三摄各从 880 mV 低功耗和高性能两种初始票采集，检查关闭后精确恢复，原票相同则不重复写入。未把 Android 软件状态作为硬件授权。

## B-183　CSID2 和 IFE2 单帧路径评估（2026-12-31）

- B-182 的 isp.log 有两条后摄 Single IFE[2] 分配（2 RDI）和一条前摄分配（1 RDI），CSID2 IRQ 增加 31170，IFE2 IRQ 为零。日志未说明具体 RDI 通道或写入格式。本次建模选择 RDI0、VC0、DT 0x2b，未确认 Android 使用 WM23 输出 RAW10。微距仍无开流记录。
- live.dtb 节点 csid2@acbb000 的实际 reg 是 0xacbc000，另有共享 TOP 0xacb6000。VFE2 从 0xac80000 开始，独立 GDSC 在 0xadf2054。按 PixelOS 与 ZUXOS 的 camcc-pineapple.ko 核对 CSID 400/480 MHz、IFE2 466/594/675/785 MHz 及五个门控。设备树地址、时钟、供电父子关系有反例测试。
- 对照同 SoC 的 [CSID880](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8650/blob/oneplus/sm8650_v_15.0.0_oneplus12/vendor/qcom/opensource/camera-kernel/drivers/cam_isp/isp_hw_mgr/isp_hw/ife_csid_hw/cam_ife_csid880.h#L668-L775)、[TOP 路由](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8650/blob/oneplus/sm8650_v_15.0.0_oneplus12/vendor/qcom/opensource/camera-kernel/drivers/cam_isp/isp_hw_mgr/isp_hw/ife_csid_hw/cam_ife_csid_hw_ver2.c#L4984-L5026) 和 [VFE880](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8650/blob/oneplus/sm8650_v_15.0.0_oneplus12/vendor/qcom/opensource/camera-kernel/drivers/cam_isp/isp_hw_mgr/isp_hw/vfe_hw/vfe17x/cam_vfe880.h#L1789-L1820)，再用两套本机 camera.ko 描述表交叉验证。RX 布局相同，VFE 写入器不同。Lite0 为 WM0、组 1、完成位 1。IFE2 为 WM23（0xac82500）、组 12、完成位 14，消费地址在 WM+0x78。主机模型要求 TOP+8 为 0x101、TOP+0x14 为零，在映射前、启用前、等帧和退出时核对。拒绝路由漂移、遗留状态、第二组中断和混合完成。
- 仅主机测试构造器可选 IFE2。两版 XNU 固定 Lite0，未扩大 MMIO 范围或更改 GIC。切换前还需统一 IFE2 电源与时钟租约、CPAS 及共享 TOP 的保存恢复、IRQ 归属、写入器排空和错误报告，验证 RDI0 选择与实际数据。禁止只换基址。
- DMA 完成后再次核对 LDOI2 物理反馈接口、独占、使能、模式及电压投票。漂移时丢帧并保留清理责任。CSIPHY 报告单列使能掩码外的状态，未知位仍拒绝。ZUXOS hypvm.mbn 含虚拟 bank 转换和相机安全预览 Stage-2 诊断，不能据此确定当前虚拟化模式、物理 bank 或 XPU 授权。未获 LDOI2 物理反馈与全投票方独占、普通 PHY 位定义、指定 bank 授权，PolicyBlockers=0x31，生产 RAW10 仍关闭。

## B-184　IFE2 资源管理、排空与独立身份诊断（2026-12-31）

- 取代 B-183 的测试构造器开关。BoardPolicy 的目标为 IFE2，BoardServices 申请可信 Ife2Authority，ServiceOwner 将本次租约交给 Hardware 和 Controller。探测不申请此租约。生产环境尚无 CRM 提供者，PolicyBlockers 从 0x31 变为 0x35，新增 0x04 表示缺接收端资源管理。ProbeBlockers 仍为 0。缺授权时在映射前拒绝，无运行时选路参数，不回退到 Lite0。
- 以 live.dtb 和 PixelOS、ZUXOS vendor_boot 中相同的 gdsc-regulator.ko 与 camcc-pineapple.ko 核对 CFG_GDSCR 完成位、CAMCC 时钟表和重定位。IFE2 独立 GDSC 0xadf2054 从软件关断态申请，+4 位 16/15 分别确认开启/关闭。仿真约定 CRM 提供者固定 PLL5-even、IFE2 466 MHz、CSID 400 MHz 及五个分支，驱动校验选择器和门控。档位取自 DT 最低档，吞吐和实物时序未验证。未直接写 CRM、改 PLL5 或伪造授权。
- 前摄 CSI0 定时器例外。旧公式算出 0x150e4，模块实际为 0x150e0，定时器门控 0x150f8、PHY0 门控 0x150fc，0x15100 属于共享 CSID RX。两条路径均已修正，CSI1/4 保留原值。
- 全局互斥覆盖 TOP、CPAS、显示和回滚。CPAS 要求空闲，检查 27 个写入器后仅将 TOP+8 从 1 切到 0x101。双路同步或路由漂移时暂停恢复，不覆盖外来值。GIC 保持屏蔽，轮询本次 CSID2/IFE2（463/720）及所选 PHY 的状态。CRM 153 和 Lite0 637/638 作为外部中断排除。记录 VFE 状态、帧时序和第二组总线错误，SMMU 故障继续走专用中断。
- 只有 WM23 完成位 14 和目标地址匹配才确认写入完成。再次核对全部写入器、关停请求与 CPAS 应答，之后撤销 SMMU 映射并同步缓存。未排空时保留映射与租约，等待清理重试。恢复 TOP、停止 CRM 时钟、确认域关断后释放资源。模拟三槽逐像素回读，覆盖缺权限、投票冲突、未知 PHY 位、错误时钟、迟到完成、外部写入器及清理重试。
- LDOI2 仍缺独立的物理反馈与全投票方仲裁。CSIPHY 普通 IRQ 仅见状态转储与清除，不能使用 BIST 或 CSID 位表代替。SMMU 安全代理及虚拟 bank 记录没有给出指定物理 bank 的 APSS/XPU 许可。真实 RAW10 关闭，微距无 Android 开流记录。
- 独立镜像在 build/tb520fu-dev/B184/image，沿用 B-180 的身份诊断顺序、停止条件及 B-181 的打包脚本。仅供另行授权后的预检和身份诊断，不包含相机预览入口。此前 fastboot boot 返回 Invalid Parameter 并影响 A 槽，本轮未验证引导或解决该问题。
