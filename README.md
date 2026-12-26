# kc705-talise-sdr

KC705 (XC7K325T) + ADRV9008-2 宽带发射/观测接收 SDR：FPGA 镜像、MicroBlaze 固件、主机库、SoapySDR 驱动和命令行配置工具。

*KC705 + ADRV9008-2 (Talise, 2 Tx + 1 ORx, no Rx) wideband SDR: FPGA image, MicroBlaze firmware, host library (libkc705), SoapySDR driver and the `kc705ctl` config tool. Status first, then design.*

---

## 0. 交付状态（2026-12-26）

![台架：KC705 + Talise Tx/ORx 评估卡 + Ubuntu 22.04 host PC](docs/img/bench-kc705-adrv9008.jpg)

> **验证范围（请先读这里）**
>
> * 设计面向 **ADRV9008-2**（Talise 系列，2 Tx + 1 个双输入共享观测接收机 ORx，没有 Rx）。板上验证用的是同系列的 Tx / ORx 器件，所有“板上验证”都指这块板、这条 Tx + ORx 通路。
> * **Rx 相关代码没有完整验证，AGC 等没有实现。** 下面第 0.0 节按代码逐项列出：哪些在板上验证过，哪些只有仿真或数字源验证，哪些没有实现。

**一句话：** 板上运行比特流 `board-6d79d02-t15`（RTL `6d79d02`，时序全部通过）+ v2 固件（`4c898af`）+ 主机库 / Talise Config GUI / SoapySDR / GNU Radio（本节点 `main`）。Tx 2 路、ORx 1 路（两个槽位）经 JESD204B 与 ADRV9008-2 互连，PCIe Gen2 x4 双向流，DDR3 回放 / 采集 / 环形缓冲，包头 v2，BIST/DBG，Soapy 与 GNU Radio 都能在真板上以 122.88 MSPS 同时收发。

### 0.0 验证范围（按代码核对，2026-12-26）

**A. 在板上验证过（Tx + ORx 通路）**

* Tx 2 路：JESD204B 4 lane、DDR3 回放 / 主机流、每通道源选择（`TX.SRC_SEL`）、DDS / NCO、衰减设置、`TX_SAMPLE_POWER` 读回、LO 设置与在线重调。
* ORx：ORx1 / ORx2 输入选择（带宽 ≤ 200 MHz 时可在线切换）、手动增益索引、RF PLL / AUX PLL 作 ORx LO、JESD204B 2 lane、`ORX.DECIM` /2…/8、两槽流、采集与回读、BIST 环回 A / C / D、PRBS 与眼图。
* 初始化校准和 ORx 反馈的 Tx 跟踪校准（只在 ORx 使能为低的窗口里运行）；Tx 校准质量有限，见 0.4。
* 主机侧：libkc705、Talise Config GUI（Tx、Receive 页的 ORx 部分、Capture、BIST）、SoapySDR / GNU Radio（Tx + ORx 同时 122.88 MSPS）。

**B. 只有仿真或数字源验证（没有真实 Rx 射频通路）**

* FPGA 的 Rx 槽位：两槽抽取、`ORX.MODE`、包头 v2 的 source / stream_id 字段、DBG 仪表和 STAT 计数器里的 Rx 槽位（T21）、每个 Rx 的 TDD 使能窗口（T23）。这些在板上只用 ORx 数据或数字源跑过；`ORX.MODE = 1`（Rx 模式）在板上读到的 Rx 槽位是 0，因为没有 Rx JESD 链路。
* 主机、GUI 和仿真器里的 Rx 接口：`RX_ENABLE`、`SET_RX_GAIN` / `GET_RX_GAIN`、`RX_GAIN_MODE`、`AGC_CFG`、`RX_DEC_POWER`、`RX_HD2_CFG`、`RX_DIG_DC`、`FRAMER_A_STATUS`。GUI 的 Receive 页下半部（Rx1 / Rx2）和 `kc705-sim` 里有这些调用的界面与模型，真实固件对它们一律返回 NOT_SUPPORTED。
* T29 / T30 / T31（流路由、触发采集、配置代数、滤波报告）：只在开发分支，RTL 在仿真，主机端只做了一半，**不在本 repo 的发布镜像里**。

**C. 没有实现**

* **AGC**：`AGC_CFG` 只是 RPC 编号和主机 API，固件没有任何 AGC 配置；ORx 也没有 AGC，只能手动设增益索引。
* Rx 增益控制（`RX_GAIN_MODE`）、Rx 数字直流校正（`RX_DIG_DC`）、Rx 二次谐波校正（`RX_HD2_CFG`）、Rx 抽取后功率读回（`RX_DEC_POWER`）：固件未实现。
* Rx JESD204B 链路（framer A）和 Rx 采样通路（FPGA T24、固件 profile）：没有；`ADRV9008-2` 本来也没有 Rx。
* Rx 相关校准（Rx QEC 初始化、Rx 跟踪校准）：没有启用。
* 自定义 ORx 增益表（`TALISE_programOrxGainTable` 未接）、AD9528 外部参考时钟、第二个 JESD profile（只编译了 `tx491_orx491`）、PMBus 电源轨遥测（固件轮询关闭，见 0.4）。

### 0.1 这个交付节点包含什么

| 部分 | 版本 | 在哪里 |
|---|---|---|
| FPGA 比特流 | `board-6d79d02-t15`：WNS +0.019 / WHS +0.011 / TNS 0，Async Groups 16 行、0 Timed（unsafe）；LUT 105,848、FF 151,038、BRAM36eq 256.5、DSP 605 | 本 repo 的 GitHub release（`system_top.bit`、`kc705_flash.mcs`、报告、`NOTES.md`） |
| 固件 | `kc705-cfgd` v2（`4c898af`，契约版本 0x00020000），PMBus 轮询关闭；**v2 固件和 v2 镜像必须一起装** | 同上（`kc705_cfgd.elf`、`kc705_cfgd_flash.bin`） |
| 主机、GUI、Soapy、GNU Radio | 本节点 `main`（取流修复 `0f6f842`、SSE2 转换和 64 KB 默认包长 `fcb2802` 以及 GNU Radio 工作） | 源码；GUI 二进制见 release `gui-pktv2-7b5ba0a`（由本节点的源码重新构建） |
| RTL 在做、**不在板上** | T29（流路由 / 触发采集）、T30（配置代数）、T31（半带报告）：RTL 在跑回归，没有综合，主机端只做了一半 | 不在本 repo |

`main` 只放已验证的状态；上面“在做”的部分不在 `main` 里，也不要当作板上镜像。

### 0.2 现在能做什么（板上验证过）

| 功能 | 说明 |
|---|---|
| JESD204B | Tx 4 lane、ORx 2 lane，9.8304 Gb/s，PRBS 无错误；AD9528 245.76 MHz 器件时钟 |
| PCIe Gen2 x4 XDMA | 双向流，BPI flash 启动；ORx /4、/8 双槽无丢包（见限制：/1、/2 受 PCIe 带宽限制） |
| DDR3 | Tx 回放、ORx 采集与读回、独立的 TX / RX 通道；Tx / ORx 载荷 FIFO 迁入 DDR3 环（Tx 64 MiB、ORx 128 MiB） |
| 每通道 Tx 源 | `TX.SRC_SEL`：外部流 / DDR3 模块，单通道波形可复制到两路 |
| ORx 双槽流 | `ORX.CHAN_MASK = 11`，两个槽位同索引同速率；`ORX.INPUT` 标记 ORx1 / ORx2 |
| 包头 v2 | source、stream_id、stride、epoch、lost 字段；`lost > 0` 时带 DISCONT 标志，`received + lost = 时间戳跨度`（板上验证） |
| BIST / DBG / STAT | 采集点、功率计、环回、守恒计数器、每端口峰值与削波；Rx 槽位进入 DBG 仪表（T21）、TDD 窗口（T23） |
| Talise Config GUI | Tx、Receive（ORx 与 Rx 合一）、Capture、BIST、Monitor 等页面；Tx 页每通道源选择与功率读回 |
| SoapySDR / GNU Radio / gqrx | 对真板 Tx + ORx 同时 122.88 MSPS，见下面截图（`docs/soapy-gnuradio-gqrx.md`） |

### 0.3 板测结果

**t15 比特流**（详见 [docs/board-tests/2026-12-26-t15-rtl-board-tests.md](docs/board-tests/2026-12-26-t15-rtl-board-tests.md)）：BIST 0 失败（2 次）；30 次启停 ×2；Tx 120 s 无异常；两槽 ORx /4、/8 无丢包；包头 v2 字段、epoch、lost / DISCONT 一致性；T21 仪表、T23 窗口通过。已查明的问题：每次开始取流后的第一次大读（多描述符）会少一个包，原因在 XDMA 读路径，FPGA 无丢包标记；已在 libkc705 里规避（从 64 KB 读开始并按 seq 重新同步），RTL 没改。

**Tx + ORx 同时 122.88 MSPS，5G NR 100 MHz 256-QAM（未编码）**，LO 3.2 GHz，Tx1 经 20 dB 衰减器接 ORx1，5 分钟运行：

| 项目 | 结果 |
|---|---|
| 原始速率 | 629 Mb/s |
| 丢失时隙 | 0 |
| 误码率 | 5.0e-06 |
| EVM | -33.4 dB |
| ORx 溢出 / Tx 欠载（FPGA） | 0 / 启动时 62 次，之后不再增加 |

解调是抽样的，不是连续的。数据界面、GNU Radio 框图和 Talise GUI Receive 页如下，条件见 [docs/img/nr256-captures.md](docs/img/nr256-captures.md)。

![256-QAM 数据界面](docs/img/nr256-data-window.png)
![GNU Radio 框图](docs/img/nr256-grc-flowgraph.png)
![Talise GUI Receive 页](docs/img/nr256-talise-gui.png)

**更早的版本**（`6f2d70a3`，时序 WNS +0.052）：T1 每通道源选择、Tx 注入 26/26 波形（CW、WCDMA、WiFi 160 MHz 4096QAM、5G TM 20 / 100 / 2x100 MHz，FDD / TDD）、BIST 环回 A / C / D。

### 0.4 已知限制

| 项目 | 说明 |
|---|---|
| ORx 速率 /1 和 /2 | 受 PCIe Gen2 x4 带宽限制（/1 需要 1966 MB/s，实测 1.36–1.63 GB/s），会溢出；/4、/8 无丢包 |
| 1024-QAM | 误码率 2.5e-3，**没有达到**；256-QAM 是目前验证过的最高阶 |
| KC705 偶发上电不启动 | 原因未明，没有可靠的复现方法 |
| PMBus 轮询必须关闭 | 固件 v1.3 的轮询会让 KC705 自行断电；v1.4 起默认关，GUI Monitor 页没有电源轨读数 |
| 环回 B 无信号 | T3，RTL 排查未做 |
| 真正的 Rx1 / Rx2 | 目标器件 ADRV9008-2 没有主 Rx；ADRV9009 卡的 Rx JESD 链路（T24）未做，Rx 槽位在 `ORX.SRC=0` 时读零 |
| 时序余量 | 设计整体余量很薄，换任何 RTL 都可能让不同的 0.0x ns 路径失败，需要换放置策略才收敛 |
| Tx 校准 | 暂停；Tx 镜像约 -54…-61 dBc，ORx 镜像 -25 dBc（分支 （开发分支，未随本 repo 发布）） |
| 许可证 | Vivado 2023.2 的 60 天评估许可 2027-02-08/09 到期 |

### 0.5 怎么用

* **不接板（仿真）**：`cmake -S . -B build -G Ninja && ninja -C build && (cd build && ctest)`；`SOAPY_SDR_PLUGIN_PATH=build SoapySDRUtil --probe="driver=kc705,transport=mock"`。
* **接板**：按顺序给 KC705 上电，等 DONE，再开主机；比特流和固件按 release 里的 `kc705_flash.mcs`、`kc705_cfgd_flash.bin` 写 BPI flash（SW13 = 0 0 0 1 0，A25/A24 保持 00），JTAG 触发 FPGA 从 flash 重载，主机热重启；XDMA 驱动开机自动加载。步骤见 [docs/handover/bench-operations.md](docs/handover/bench-operations.md)。写 flash 之前先整片备份并发一个 release。
* **GUI**：`./build/talise-config transport=pcie,dev=/dev/xdma0 --connect`，说明见 [docs/handover/talise-config-gui.md](docs/handover/talise-config-gui.md)。
* **Soapy / GNU Radio / gqrx**：[docs/soapy-gnuradio-gqrx.md](docs/soapy-gnuradio-gqrx.md)（第 2 节是 122.88 MSPS 的用法和结果）。
* **板上自动化测试**：`tools/board-test/board_test.py`（identity 这一项会因为期望旧的 CAPS 值而失败，其余通过）。
* RTL 任务表和状态：[docs/handover/rtl-tasks.md](docs/handover/rtl-tasks.md)；每次综合、固件、GUI 编译前后的记录：[docs/build-records/](docs/build-records/)。

### 0.6 版本和历史

本 repo 只有 `main`，这个交付节点是它的第一个提交；更早的开发历史、分支和发布不在这里。构建记录里的提交号、`board-*` 发布名和“分支”字样指向那段历史，只作为记录。回退用的旧镜像不随本 repo 发布。

### 0.7 之前的状态（2026-12-11 至 12-19）

早期的验证表（JESD、PCIe、吞吐、校准）和 PMBus 掉电调查保留在 [docs/handover/bench-operations.md](docs/handover/bench-operations.md) 和 [docs/build-records/](docs/build-records/)。

---

## 1. 设计目标与关键指标

**目标：** 用一块 KC705 和 ADRV9008-2 评估卡做 2 发 1 观测的宽带发射机平台，主要面向 DPD / 发射机线性化和宽带信号回放：两路 Tx 由主机实时流或 DDR3 回放驱动，ORx 观测 PA 输出，Tx 与 ORx 在同一时间基准上逐样点对齐。

| 指标 | 数值 |
|---|---|
| 通道 | Tx1、Tx2；ORx 一路（ORX1/ORX2 二选一，同一时刻只有一路工作） |
| 采样率（JESD 侧） | 491.52 MSPS（`tx491_orx491`）或 245.76 MSPS（`tx245_orx245`）；122.88 / 307.2 MSPS 本设计没有提供（JESD 链路速率和时钟固定） |
| 带宽 | Tx 400 MHz；ORx 450 MHz（491.52 档）/ 200 MHz（245.76 档） |
| 样点格式 | 16 bit I + 16 bit Q（sc16，4 B/样点）；可选 sc12 |
| JESD204B lane 速率 | 20 × IQ 速率：491.52 MSPS 时 9.8304 Gb/s；器件时钟 245.76 MHz，2 样点/时钟 |
| 主机接口 | PCIe XDMA（FPGA 按 Gen2 x8 生成，host PC 插槽实际 Gen2 x4）；SFP+ 10GbE UDP（未上板） |
| 主机速率变换 | FPGA 内 39 抽头半带级联，÷/× 1、2、4、8；通带 0–0.4×输出速率纹波 0.006 dB，阻带 ≥0.6× 处 -68 dB |
| 缓冲 | ORx 载荷 FIFO 512 KB，PCIe C2H FIFO 64 KB，Tx FIFO 256 KB，DDR3 突发区 960 MB |
| 包格式 | 32 B 包头 + 最多 65504 B 载荷 = 64 KB（一个 C2H 描述符） |
| 时间戳 | 64 bit，器件速率 tick；Tx 定时发送，ORx 每包首样点时间戳，PPS 对齐 |

连续流需求（sc16）：

| 场景 | 字节率 | Gen2 x4 实测 |
|---|---|---|
| ORx 1 路 491.52 MSPS | 1966 MB/s | 不够（1.36–1.63 GB/s） |
| ORx 491.52 /2 = 245.76 MSPS | 983 MB/s | 无丢包 |
| Tx 2 路 491.52 MSPS | 3932 MB/s | 不够，用 DDR3 回放或插值 |
| Tx 1 路 491.52 /2 | 983 MB/s | 无欠载 |

---

## 2. 硬件平台

| 设备 | 说明 |
|---|---|
| **Xilinx KC705**（Rev C+） | XC7K325T-2FFG900C；DDR3 SODIMM 1 GB（64 bit，1600 MT/s）；PCIe x8 金手指；SFP+；BPI flash；16x2 LCD、8 LED、拨码/按键 |
| **Talise 系列 Tx + ORx 评估卡**（目标器件 ADRV9008-2） | 接 KC705 **FMC HPC**；Talise 系列（与 ADRV9009 同一 API）；2 Tx + ORx1/ORX2，无 Rx；需外接电源（见所用评估卡的说明），VADJ 2.5 V |
| **AD9528**（卡上） | JESD 时钟芯片：OUT1 → FPGA GBTCLK1（245.76 MHz），OUT3 → FPGA SYSREF，OUT12/13 → ADRV9008 |
| **Si5324**（KC705 上） | SFP 参考时钟，固件经 I2C 配置为 156.25 MHz |
| **主机 Ubuntu 22.04 host PC** | i7-6700，Ubuntu 22.04，KC705 插 PCIe 槽（链路 Gen2 x4）；XDMA 驱动开机自动加载（`poll_mode`）；JTAG / UART 也接在这台 |
| **构建服务器 build machine** | i7-14700K（28 线程，Vivado 用 26），WSL2 Ubuntu 22.04，Vivado 2023.2 + 评估许可 |

FPGA 的寄存器窗口、DDR3 分区、中断、GPIO、SPI 片选、LED 含义见 [fpga/README.md](fpga/README.md)。

---

## 3. 系统架构

```
              ┌──────────── 主机 (Ubuntu 22.04 host PC, Ubuntu 22.04) ─────────────┐
              │  gqrx / GNU Radio / 应用                                         │
              │        │ SoapySDR API                                            │
              │  SoapyKC705 (driver=kc705)      kc705ctl (Python CLI)            │
              │        └──────────┬──────────────────┘                           │
              │              libkc705：传输层 (PCIe / UDP / mock)、包编解码、     │
              │              样点转换、RPC 客户端、burst 管理                     │
              │        /dev/xdma0_c2h_0, _h2c_0, _user         UDP 49705/49706   │
              └─────────────────┬──────────────────────────────────┬─────────────┘
                     PCIe Gen2 x4 (XDMA)                     SFP+ 10GbE
              ┌─────────────────┴──────────────────────────────────┴─────────────┐
              │ KC705 FPGA：kc705_dp_core（数据通路）+ ADI JESD204B + MIG DDR3      │
              │   + MicroBlaze（jesd-bringup / kc705-cfgd 固件）+ 前面板           │
              └─────────────────┬────────────────────────────────────────────────┘
                     FMC HPC：JESD204B 6 lane + SPI + GPIO + SYSREF
              ┌─────────────────┴────────────────────────────────────────────────┐
              │ ADRV9008-2 评估卡：ADRV9008-2（Talise）+ AD9528                          │
              └──────────────────────────────────────────────────────────────────┘
```

软件分层：

* **控制面**：主机 → (PCIe BAR0 / UDP 控制口) → 128 KB 寄存器窗口 → 邮箱 RPC → MicroBlaze 固件 → Talise API → SPI → ADRV9008。寄存器表和 RPC 唯一来源是 `docs/regmap/regmap.yaml` / `rpc.yaml`，生成主机、固件、FPGA 三方的头文件。
* **数据面**：FPGA 内全部由 `kc705_dp_core` 处理：Tx 流 / DDR3 回放 → 插值 → JESD Tx；JESD ORx → 源选择 → 抽取 → 打包 → PCIe/UDP；DDR3 突发采集。
* **固件**：`firmware/jesd-bringup`（早期建链固件，UART 控制台，仍用于台架调试）；`firmware/kc705-cfgd`（RPC 服务器，最终固件，v1.7，带真正的 Talise 后端，GUI / Soapy 通过它控制真板）。

---

## 4. 完整系统框图（速率、采样率、时钟域、采集点）

```mermaid
flowchart LR
  subgraph HOST["主机 host PC"]
    APP["Soapy / kc705ctl / orx-viewer"]
    LIB["libkc705<br/>RX 线程 32×64 KB<br/>TX AIO 16 并发"]
    APP --- LIB
  end

  subgraph FPGA["KC705 XC7K325T"]
    direction LR
    subgraph PCIE["PCIe 域 userclk2 250 MHz (userclk1 500)"]
      XDMA["XDMA Gen2 x8 IP<br/>(链路 Gen2 x4)<br/>C2H / H2C / BAR0"]
    end
    subgraph ETH["10GbE 域 156.25 MHz<br/>(SFP TX/RXOUTCLK 322.27)"]
      UDP["UDP 传输层<br/>verilog-ethernet"]
    end
    subgraph PKT["pkt_clk 250 MHz (CDC 枢纽)"]
      MUX["transport_mux"]
      C2HF["C2H FIFO 64 KB"]
      PKTZ["orx_packetizer<br/>32 B 头 + 65504 B"]
      TXE["tx_engine<br/>Tx FIFO 256 KB<br/>定时发送"]
      REGS["寄存器 128 KB 窗口<br/>邮箱 RPC"]
    end
    subgraph DEV["dev_clk 245.76 MHz（2 样点/时钟，128 bit/拍）"]
      ORXF["ORx 载荷 FIFO 512 KB<br/>(dev→pkt)"]
      DEC["orx_decim ÷1/2/4/8<br/>39 抽头半带"]
      SRC["ORX.SRC 选择<br/>0 JESD/1 斜坡/2 Tx 环回/3 DDR3"]
      INT["tx_interp ×1/2/4/8"]
      TSEL["Tx 源（每通道）：主机流 / DDR3 回放<br/>TX.SRC_SEL"]
      TK["timekeeper 64 bit<br/>TDD / PPS"]
      ADIJTX["ADI jesd204_tx + TPL(DAC)<br/>L=4 M=4 F=2"]
      ADIJRX["ADI jesd204_rx + TPL(ADC)<br/>L=2 M=2 F=2"]
    end
    subgraph UI["MIG ui_clk 200 MHz"]
      MIG["MIG DDR3 1600 MT/s<br/>burst 区 960 MB @0x84000000"]
      BURST["burst_engine<br/>回放 + 采集 + 回读"]
    end
    subgraph CPU["sys_cpu 100 MHz"]
      MB["MicroBlaze<br/>jesd-bringup / kc705-cfgd"]
      PANEL["前面板 LED / LCD"]
    end
  end

  subgraph CARD["ADRV9008-2 评估卡"]
    AD9528["AD9528<br/>VCXO 122.88 → 245.76 MHz<br/>SYSREF 960 kHz"]
    ADRV9008["ADRV9008-2 Talise<br/>Tx1/Tx2 400 MHz BW<br/>ORx1/ORx2 (单路)"]
  end

  LIB <-->|"PCIe Gen2 x4<br/>实测 C2H ≤983 MB/s 无丢包<br/>/1 链路上限 1.36–1.63 GB/s"| XDMA
  LIB <-->|"10GbE ≈1.24 GB/s"| UDP
  XDMA --- MUX
  UDP --- MUX
  MUX --> TXE --> TSEL --> INT --> ADIJTX
  ADIJTX == "4 lane × 9.8304 Gb/s<br/>2 × 491.52 MSPS" ==> ADRV9008
  ADRV9008 == "2 lane × 9.8304 Gb/s<br/>1 × 491.52 MSPS" ==> ADIJRX
  ADIJRX --> SRC --> DEC --> ORXF --> PKTZ --> C2HF --> MUX
  INT -. "SRC=2 数字环回" .-> SRC
  BURST <--> MIG
  BURST -- 回放 --> TSEL
  DEC -- "采集 (pk_data_r)" --> BURST
  BURST -- "回读 SRC=3" --> SRC
  MB -- "SPI / GPIO" --> ADRV9008
  MB -- SPI --> AD9528
  AD9528 -- "245.76 MHz GBTCLK1 + SYSREF" --> DEV
  REGS --- MB
  REGS --- MUX
```

### 4.1 每段速率

| 位置 | 采样率 | 每路字节率 | 时钟域 |
|---|---|---|---|
| ADRV9008 ↔ JESD lane | 491.52 MSPS（或 245.76） | lane 9.8304 Gb/s（8b/10b 后 7.86 Gb/s 有效） | 链路时钟 = 器件时钟 245.76 MHz |
| JESD TPL ↔ dp_core | 491.52 MSPS，2 样点/时钟 | 1966 MB/s / 通道 | dev_clk 245.76 MHz |
| 插值前 / 抽取后（主机速率） | 491.52 / N，N=1,2,4,8 | 1966 / N MB/s | dev_clk（带 valid） |
| ORx FIFO → 打包器 | 主机速率 | 同上 | dev → pkt 250 MHz |
| PCIe C2H / H2C | 主机速率 | Gen2 x4 理论 1.6 GB/s，实测见上 | userclk2 250 MHz |
| 10GbE | 主机速率 | ≈1.24 GB/s | 156.25 MHz |
| DDR3 突发 | 器件速率 | 写口 128 bit × 245.76 MHz = 3.93 GB/s；DDR3 峰值 12.8 GB/s | ui_clk 200 MHz |

### 4.2 时钟域

| 域 | 频率 | 来源 |
|---|---|---|
| dev_clk | 245.76 MHz | AD9528 OUT1 → GBTCLK1 → BUFG → axi_clkgen ×4/4；= JESD 链路时钟 |
| pkt_clk | 250 MHz | clk_wiz（来自 ui_clk）；dp_core 的 CDC 枢纽 |
| ui_clk | 200 MHz | MIG |
| sys_cpu | 100 MHz | MicroBlaze、AXI-Lite |
| PCIe userclk2 / userclk1 | 250 / 500 MHz | XDMA |
| eth | 156.25 MHz | Si5324 → 10G PCS/PMA coreclk_out |
| SFP TX/RXOUTCLK | 322.27 MHz | GTX |
| SYSREF / LMFC | 960 kHz / 15.36 MHz | AD9528（LMFC/16） |


### 4.3 采集点（capture taps）

现有（不改 FPGA，通过 `ORX.SRC` + `ORX.DECIM` + burst 采集）：

| 采集点 | 怎么选 | 速率 |
|---|---|---|
| ORx JESD 口（TPL 输出） | `ORX.SRC=0, DECIM=0` | 器件速率 |
| ORx 抽取后、送接口前（`pk_data_r`） | `ORX.SRC=0, DECIM=n` | 主机速率 |
| Tx JESD 口（插值后、送 TPL 前 `dac_bus`） | `ORX.SRC=2, DECIM=0` | 器件速率 |
| 时间斜坡（采集通路自检） | `ORX.SRC=1` | 器件速率 |
| DDR3 回读 | `ORX.SRC=3` / `BURST.CTRL.READBACK` | — |

BIST P1（FPGA `DBG` 块 0xB000，已上板；环回 B 除外）：TAP0 `ORX_JESD`、1 `ORX_SRC`、2 `ORX_HOST`、3 `TX_JESD`、4 `TX_HOST`（插值前）、5 `TX_LB_SRC`、6 `RAMP`，支持双点同时采集（如 `TX_JESD` + `ORX_JESD` 做 DPD 对齐）。详见 [bist-debug-plan.md §2](docs/handover/bist-debug-plan.md)。

### 4.4 JESD204B 参数

| 链路 | 角色 | L | M | F | K | S | Np | lane 映射 |
|---|---|---|---|---|---|---|---|---|
| Tx | ADRV9008 deframer A | 4 | 4 | 2 | 32 | 1 | 16 | tx_data[0..3] = SERDIN0/3/2/1 |
| ORx | ADRV9008 framer B | 2 | 2 | 2 | 32 | 1 | 16 | rx_data[0..1] = SERDOUT0/1 |

---

## 5. 目录

| 路径 | 内容 |
|---|---|
| `docs/regmap/regmap.yaml`, `rpc.yaml` | 寄存器表与 RPC，**唯一来源**；改完运行 `tools/regmap/gen_regmap.py .` |
| `docs/protocol.md` | 包头、UDP 控制协议、邮箱 RPC |
| `docs/host.md` | 主机构建、Soapy 参数、use case、链路限速、缓冲、实时调度 |
| `docs/calibration.md` | Tx→ORx 校准测量（round 6） |
| `docs/handover/` | 交接文档：台架操作、BIST 设计、IIO 方案、分支状态 |
| `common/include/kc705/` | 主机与固件共用头文件（regmap/RPC 为生成文件） |
| `host/libkc705/`, `host/soapy/`, `host/sim/` | 主机库、SoapySDR 模块、FPGA+固件软件模型与 `kc705-sim` |
| `firmware/jesd-bringup/` | 当前上板固件：建链、校准命令、`align`、`cw`、`lo` |
| `firmware/kc705-cfgd/` | RPC 配置固件（sim 与 Talise 两个后端，当前 v1.7） |
| `host/talise-config/` | Talise Config 图形工具（Qt）、`tcfg-*` 命令行检查工具 |
| `tools/board-test/`, `tools/txinj/` | 板上自动化测试（`board_test.py`、`t1_check.py`、`t1_mixed.py`）；Tx 注入波形与 ORx 采集脚本 |
| `docs/build-records/` | 每次综合 / 固件 / GUI 编译前后的改动、预期和结果记录 |
| `fpga/` | Vivado 2023.2 工程（ADI HDL hdl_2023_r2）、RTL、cocotb 仿真；见 [fpga/README.md](fpga/README.md) |
| `tools/kc705ctl/` | Python 配置工具 |
| `scripts/fetch_deps.sh` | 拉取固定版本的 ADI no-OS、XDMA 驱动、SoapySDR |

## 6. 快速开始

无硬件（仿真）：

```sh
cmake -S . -B build -G Ninja && ninja -C build && (cd build && ctest)
SOAPY_SDR_PLUGIN_PATH=build SoapySDRUtil --probe="driver=kc705,transport=mock"
```

FPGA：`fpga/README.md`（`cd fpga/projects/kc705_adrv9008 && make`，build machine 上约 1 小时）。
上板：`firmware/jesd-bringup/README.md`；台架步骤（flash、启动顺序、XDMA 驱动、瀑布图）：[docs/handover/bench-operations.md](docs/handover/bench-operations.md)。

## 7. Talise / ADRV9008 参考资料

**本仓库不收录 ADI 的受版权保护文档，只放公开链接。** ADRV9008-2（Tx + ORx）与 ADRV9009 同属 Talise 系列，公开资料：

| 资料 | 链接 |
|---|---|
| ADRV9009 产品页 / 数据手册 | <https://www.analog.com/en/products/adrv9009.html> · [ADRV9009.pdf](https://www.analog.com/media/en/technical-documentation/data-sheets/ADRV9009.pdf) |
| ADRV9008-2（发射 + 观测接收，最接近 ADRV9008-2） | <https://www.analog.com/en/products/adrv9008-2.html> · [ADRV9008-2.pdf](https://www.analog.com/media/en/technical-documentation/data-sheets/ADRV9008-2.pdf) |
| UG-1295 ADRV9008-1/ADRV9008-2/ADRV9009 硬件参考手册（Talise User Guide） | [ug-1295.pdf](https://www.analog.com/media/en/technical-documentation/user-guides/adrv9008-1-w-9008-2-w-9009-w-hardware-reference-manual-ug-1295.pdf) |
| ADI Linux 驱动文档 adrv9009 | <https://analogdevicesinc.github.io/linux/drivers/iio-transceiver/adrv9009.html> |
| ADI HDL（hdl_2023_r2）/ no-OS（Talise API 示例 `projects/adrv9009`） | <https://github.com/analogdevicesinc/hdl> · <https://github.com/analogdevicesinc/no-OS> |
| AD9528 时钟芯片 | <https://www.analog.com/en/products/ad9528.html> |
| KC705 用户指南 UG810 | <https://docs.amd.com/v/u/en-US/ug810_KC705_Eval_Bd> |
| XDMA PG195 / 驱动 | <https://docs.amd.com/r/en-US/pg195-pcie-dma> · <https://github.com/Xilinx/dma_ip_drivers> |

Talise API 与 ARM/stream 镜像使用 ADI 各自的许可证，不在仓库内，由 `firmware/jesd-bringup/scripts/fetch_talise.sh` 拉取。分发前请看 [LICENSES.md](LICENSES.md)。

## 许可证

| 范围 | 许可证 |
|---|---|
| 本仓库自有代码（`host/`、`firmware/`、`fpga/rtl`、`tools/`、`common/` 等） | MIT，见 [LICENSE](LICENSE)，版权人 DynamixYANG |
| `gnuradio/examples/ofdm/` | GPL-3.0-or-later，目录内有单独的 LICENSE，其中 `ofdm_txrx_qam.py` 来自 GNU Radio |
| `fpga/projects/kc705_adrv9008/` 中改自 ADI HDL 的 5 个文件 | ADI BSD，文件头保留了 ADI 版权声明，许可证文本在 `fpga/licenses/` |
| 第三方文件（如 verilog-ethernet 的 FIFO/以太网模块） | 保留文件内原有声明 |
| ADI Talise API、ARM/stream 镜像、ADI HDL（含 JESD204 核）、XDMA 驱动、SoapySDR | 不在仓库内，由脚本下载，各用各的许可证 |

分发综合后的比特流时，ADI JESD204 核（GPL-2.0）要求同时公开整个工程的源码并附带其许可证文本。
含 Talise ARM/stream 镜像的固件二进制不随仓库发布，请自行编译。细节见 [LICENSES.md](LICENSES.md)。
