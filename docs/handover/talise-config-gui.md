# Talise Config Tool 使用与对接

`talise-config` 是 KC705 + ADRV9008-2 的 C++17 / Qt Widgets 桌面工具。本页记录 （开发分支，未随本 repo 发布） 分支的本地 GUI 更新。寄存器与传输设计见 [协议说明](../protocol.md)，板卡和固件验收见 [台架记录](kc705-bench-acceptance.md)。详细扩展合同与 RTL 缺口分别在交接分支的 `docs/config-tool/interface_contract.md` 和 `docs/config-tool/RTL_BACKLOG.md`。

## 构建和运行

构建需要 CMake、支持 C++17 的编译器和 Qt Widgets 开发包。GTest 用于构建单元测试。Linux 上，实时瀑布图还需要可从 GUI 启动的 `python3`，以及 NumPy、pyqtgraph 和 pyqtgraph 支持的 Python Qt 绑定。台架验证使用 Qt 6 构建主 GUI，瀑布图使用 PyQt5 和 pyqtgraph 0.12.4。

```bash
cmake -S . -B build -DKC705_BUILD_GUI=ON -DKC705_BUILD_TALISE_CONFIG=ON
cmake --build build --target talise-config
./build/talise-config transport=pcie,dev=/dev/xdma0 --connect
```

构建目录包含 `talise-config`、`orx_drain` 和 `orx_waterfall.py`。打包时三者都放在同一 `bin`。使用 CMake 安装时先构建全部目标，再运行 `cmake --install build --prefix <prefix>`。GUI 的构建和安装不加载 FPGA bitstream 或 MicroBlaze 固件。

不连板可用 `./build/talise-config transport=mock --connect` 打开模拟 GUI。GUI 自检用模拟板卡；实时 C2H 瀑布图可单独使用模拟输入。

```bash
ctest --test-dir build -R talise_config_selftest --output-on-failure
python3 build/orx_waterfall.py --sim --lo 2400
```

## 上板使用

- **Init** 在 Reset 后先写入用例、ORx 输入和校准配置，再等待 `INIT` 作业成功，最后发 `SET_LO`。LO 输入以 MHz 显示，按整数 Hz 编码，保留六位小数。带 `LO_RETUNE` 能力的固件支持勾选自动校准。超过距上次校准频点 100 MHz 时运行相关校准。
- **Tx / Tx Injection** 的 TPL 源支持 DMA 和 DDS。DDS 停止时关闭两路音调，再恢复 DMA 源。DAC 满幅配置在下一次 Init 装载 Talise ARM 前生效。**PA alarm measurement** 可读回测量配置和告警，自动降低 RF 功率不在当前硅片/API 的支持范围内。
- **Tx 页（2026-12-18，bitstream 5be7b3f + 固件 v1.7）** 是数据手册风格的框图：左边 Host FPGA，右边 Transceiver Talise。每个通道的 **Source** 下拉有 External（Soapy / UHD 主机流）、DDR module、FPGA DDS、Talise NCO。External 和 DDR module 在这里直接生效：TPL 源设为 DMA，并写 `TX.SRC_SEL`（每通道是否取 DDR3 回放，bitstream 无 `SYS.FEATURES` 第 11 位时显示 RTL 标记，此时 DDR 回放同时驱动两个通道）。FPGA DDS 和 Talise NCO 只在这里认领通道，启动和停止在 **Tx Injection** 页（那里只作用于选了对应 Source 的通道；NCO 是 Talise 的整体开关，两路同频）。DDR module 文件只有一个通道（cf32，DDR3 里是 sc16），两个通道都选 DDR module 时同一份数据复制到两路；一路 DDR、一路 External 时，主机流必须是单通道，`TX.CHAN_MASK` 设为主机那一路。Power 方框读 `TX_SAMPLE_POWER`（`TALISE_getTxSamplePower`，数字域功率，满幅 = 0 dBFS），GUI 会在测量关闭时用 `PA_PROT_SET` 打开测量。DAC 速率按 491.52 MSPS 乘 profile 的插值倍数计算，尚未对照 ADI 文档核实。
- **启动检测** 打开 GUI、点 Rescan 和网口变化时，在主机侧检查接口是否存在，不写板卡：PCIe 看 `/dev/xdma0_*`；SFP+ 和 1GbE 向每个在线 IPv4 网口的广播地址发 UDP 发现请求，板卡来自 192.168.10.x 的应答算 SFP+，来自其他网段的应答算 1GbE（光看网口在线会误判：主机自己的局域网网段可能正好等于 1GbE 回退网段）。没有应答的传输方式在 Transport 下拉里灰掉，1GbE Settings 按钮也灰掉。PCIe 每 3 秒复查一次，UDP 发现只在启动、Rescan 和网口集合变化时发。
- **ORx** 能通过可用的固件切换 RF/AUX 本振，并设置 Framer B 测试模式。选择 `off` 恢复采样数据。
- **JESD / Clocks** 支持在相应能力可用时读取 MCS、调整共享的四 lane GTX 驱动值和显示两条 ORx lane 的 9×9 眼图。眼图轴使用 GTX 偏移码，单元格显示误码数与样本计数。**BIST** 的 PHY PRBS 测试会暂时中断正常 JESD 数据，结束后恢复链路。
- **Transport** 区域包含 **1GbE Settings…**。保存的本机 fallback 设置用于 DHCP 发现之后的静态地址回退。读写板卡的 RJ45 设置、DHCP 和独立 CFG 通道仍取决于 FPGA 特性位。旧 bitstream 的 RJ45 数据路径不可用。

## 实时 PCIe C2H 瀑布图

在 PCIe 已连接且 Radio 为 `READY` 时，选择 **Tools → PCIe C2H ORx Waterfall**，也可按 **Ctrl+Shift+W**。关闭瀑布图会释放 C2H。此功能占用 `c2h_0`，与 Soapy ORx 流和旧 DDR3 回读共用该通道。GUI 使用现有的 C2H ownership 锁；旧工具若绕过锁，仍需先结束对应采集。

默认使用 `/2` 降采样，即 491.52 MSPS 输入下的 245.76 MSPS。频谱和瀑布图的横轴跟随固件报告的实际 ORx LO。切换 RF/AUX 或调频后，窗口平移到新频点并清除旧频点历史和峰值保持。可切换频谱、瀑布图和时域 I/Q，也可调整 FFT、窗函数、平均帧数、峰值保持、参考电平、显示范围和瀑布色阶。FFT 长度受单个连续 C2H 包的样点数限制。**Freeze display** 冻结图形，C2H 读取继续运行；**PNG…** 可导出当前显示。

底栏约每秒更新吞吐和近期异常速率。**Stream statistics…** 展示从本次打开窗口起的精确累计值。读取进程把 32 位 FPGA overflow 寄存器的无符号差值累加到 64 位，处理正常回绕。一次读取间隔内跨过整整一圈、或其他工具重置 FPGA 计数器时，仅凭寄存器值无法还原真实增量。Sequence jumps 是序号异常次数，不能直接换算成丢失的包数。

### GUI 与读取进程

1. C++ 设备会话通过 `ORX_LO_SRC_GET` 获取生效频率。旧固件走用例与 RF/AUX PLL 读回的回退路径。Qt 通过子进程标准输入发送以换行分隔的十进制整数 Hz。
2. Python 使用 `QSocketNotifier` 接收频率更新。C2H 数据由独立的 `orx_drain` 进程读取，图形线程对部分完整包做 FFT。
3. 读取进程输出八个 64 位小端字，再跟对应的 I/Q 负载。字段依次为累计包数、序号异常、discontinuity、跳过字节数、累计 FPGA overflow、吞吐（千分之一 MB/s）、负载字节数、保留字。

## 固件兼容与验收

主 GUI 从 `SYS.CAPS`、`SYS.FEATURES` 和 RPC `CAPS_GET` 判断可用功能。采用新固件能力后，MCS、GTX drive、DC offset、tracking batch、external LOL reset、DAC 满幅、PA 测量、衰减模式和眼图均独立判断。仅根据 bitstream 或固件版本号无法确定菜单功能是否可用。

| 接口 | 与当前 GUI 对接的要点 |
|---|---|
| `TX_SRC`（`0x00B0`） | 零起始通道号。DDS=`0`，DMA=`2` |
| `LO_RETUNE`（`0x0023`） | LO 为低字、高字编码的整数 Hz。GUI 自动校准使用 flag 位 1，并等待作业完成 |
| `ORX_LO_SRC_SET/GET`（`0x0024/0x0025`） | RF=`0`，AUX=`1`。GET 回传当前源和整数 Hz |
| `GTX_DRIVE`（`0x0017`） | Tx 方向使用 `lane=0xFF`，对应四 lane 共享设置 |
| `XCVR_EYESCAN` / `XCVR_EYE_RESULT`（`0x0014/0x0018`） | ORx 方向为 `1`，lane 为 `0` 或 `1`。结果头为 lane、宽、高，后跟按行排列的样本数/误码数对 |

实机已验证分数 LO、RF/AUX 切换时频率轴更新、正常回绕下的累计方法，以及新窗口在 `c2h_0` 上采集。检查显示时台架仍出现实时流 discontinuity 和溢出，细节见窗口计数。射频和寄存器级验收的范围见 [台架验收记录](kc705-bench-acceptance.md)。

## ORx 页（框图风格，2026-12-19）

ORx 页改成和 Tx 页一样的 datasheet 风格框图：左边 Host FPGA，右边 Transceiver Talise，信号从右边的 ORx IN 流到左边的 Sink。控制都直接放在框图上：ORx 输入选择（ORx1/ORx2 + Select）、ORx ON、增益索引（TIA/Atten）、ORx LO（RF PLL/AUX PLL 选择、AUX 频率）、DC Offset（M）、QEC 跟踪、Framer B 测试数据，以及 FPGA 侧的 ORX.SRC、ORX.DECIM 和两个功率读数（JESD 口、DECIM 之后）。所有控件的 RPC 和读回逻辑没有改，只换了布局和绘制。代码在 `gui/pages/RadioPages.cpp` 的 `OrxSchematic`（固定 1620x430 的图，控件按设计坐标摆放）。Rx 页（ADRV9009 预览）仍用旧的 FlowDiagram。

（已被下一段取代）ORx 页的“模拟功率计”框曾接在混频器和 ADC 之间。Talise 驱动没有 ORx 模拟检波的 API（见 `docs/handover/bist-debug-plan.md` 4.2.1），所以框里现在显示的是 ADC 输出电平（取自 FPGA 的 ORX_JESD 功率计，相对 ADC 满量程，含峰值和削波计数）、输入估计（ADC 电平减去 ORx 增益，单位 dB re FS）和 `MON.ORX_IN_MDBM` 的 dBm 值（固件没填时显示 not calibrated）。框上的 `no API` 标记表示真正的模拟检波还没有数据来源。

ORx 页模拟功率计的 Talise 基带检波读数（未在板子上验证）：读 0x745/0x746（先写任意值锁存，单位 0.25 dB，dBFS = -读数/4）和过载标志 0x682/0x685。0x70B 复位值已是使能，不改。它是 Rx/ORx 共用的基带检波器，ORx 打开时是否反映 ORx，要用 Tx 回环 CW 扫衰减上板确认。只记寄存器名和地址，厂商原文不在仓库里。

2026-12-19 更新：Talise 检波读数改放在 Talise 侧的数字域框 “Level · Talise HB2 (digital)”，直接显示 dBFS 和过载标志，不再换算模拟功率，ADC 输入处的模拟框和输入估计已删除。

## 2026-12-23：Tx 页控件按硬件位置重排，ORx 核对，捕获走 RX 通道

**原则**：框图上每个控件画在硬件实际所在的那一级，不按功能分组。

Tx 页（`gui/pages/TxPage.cpp`，`TxSchematic`）：

| 控件 | 位置 | 依据 |
|---|---|---|
| Source（External / DDR module） | Host FPGA，TX.INTERP 之前 | TX.SRC_SEL 选主机流或 DDR3 回放，在 `kc705_dp_core.v` 的 `dac_src` |
| Host stream format（sc16 / sc12） | Host FPGA，Source 与 TX.INTERP 之间 | TX.FORMAT 是主机流/DDR 流的解包，在 TX.INTERP 之前 |
| TX.INTERP | Host FPGA | `tx_interp.v`，DAC 总线之前 |
| Tx 功率计（DBG 表 2/3） | TPL ch 框顶部 | 取的是 `dac_bus`，即 TPL 的输入 |
| TPL ch：DMA / DDS、Output on | TPL ch 框 | DAC_DDS_SEL 在 ADI Tx TPL，位于 INTERP 之后、JESD 之前，DDS 工作在 JESD 速率（491.52 MSPS）；Output on 是把 TPL 切到 DDS 且 DDS 关闭 |
| Tx NCO（On） | Talise 块，Deframer 与 PFIR 之间 | 见下 |
| QEC / LOL、DAC、混频器、DSA | Talise 块 | 不变 |

Tx 的占用关系：每路在 External / DDR module / TPL DDS / Talise NCO 四者中取一，`TxSource::sel[c]`。选 TPL ch = DDS 时 Source 框显示 “TPL DDS” 占位，勾 Tx NCO 时显示 “Talise NCO”，Source 选 External 或 DDR 会把 TPL 切回 DMA 并取消 NCO。Tx Injection 页的 DDS 启动作用于 TPL ch = DDS 的通道，NCO 启动作用于 Tx NCO 打开的通道（固件的 NCO 两路一起开）。`--attach-shots` 的 `dds` 项现在操作 `txTpl1/2`。

**Tx NCO 位置的依据**（ADI 公开的 Talise API，`third_party/no-OS/drivers/rf-transceiver/talise/api/talise_tx.c/.h`）：NCO 频率字按 `txInputRate_kHz` 换算，范围是输入速率的 ±Fs/2；代码注释写 “6dB digital back off to prevent the NCO from clipping the Tx PFIR filter”；函数说明写它在 Talise 数字部分产生 Tx1/Tx2 的测试 CW，并强制 Tx 衰减为最大模拟输出功率、数字侧回退 6 dB。结论：它在 PFIR 之前，即 Deframer 输出处，工作在 Tx 输入速率。之前 GUI 的提示 “绕过数字增益” 不准确，已改成 “强制最大模拟输出功率”。

ORx 页核对结果：ORX.SRC 在 JESD204B Rx 之后，ORX.DECIM 在其后，Framer B 测试图样、QEC 跟踪、LO、TIA/Atten、ORx1/2 选择和 ORx ON 都画在各自实际的一级，没有改动。未核对：DC offset、QEC 和 HB2 检波器在 Talise 内部的先后顺序（公开资料里没有说明）。

ORx 缓冲显示：T9 镜像（SYS.FEATURES bit 13 DDR_RING）上 Sink FIFO 显示 “当前 / 128 MiB”，旧镜像显示 512 KiB。ORx Capture 页在 bit 12（BURST_RX_LANE）存在时走 RX 通道（ARM_RX），不占 DDR3，也不再报 “DDR3 busy”；主机接口见 [host.md](../host.md) 的 “RX lane”。大读块的说明也在那里。
