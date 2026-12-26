# FPGA 架构复盘与 2Rx 方案（2026-12-20）

状态：**方案待 作者 评审，未实现、未综合。** 带完整架构图的版本：[fpga-architecture-review.html](fpga-architecture-review.html)（下载后用浏览器打开）。任务编号 T10 到 T25 已登记在 [rtl-tasks.md](rtl-tasks.md)。

数据来源：host PC `~/kc705_builds/t7-rx-lane/report/`（分支 （开发分支，未随本 repo 发布），提交 7108aa8，阶段 A 的第一次实现）的布局后资源报告和布线后时序报告。只读报告，没有启动构建。

## 1. 结论

| 资源 | 用量 | 占用 |
|---|---|---|
| Slice | 46,468 / 50,950 | **91.2 %** |
| Block RAM | 401 / 445 块 | **90.1 %** |
| LUT | 115,847 / 203,800 | 56.8 % |
| LUT 作 RAM / SRL | 13,481 / 64,000 | 21.1 % |
| DSP48 | 439 / 840 | 52.3 % |
| 触发器 | 161,465 / 407,600 | 39.6 % |
| GTX | 13 / 16 | 81 % |
| 时序 | WNS −0.139 ns，TNS −0.668，17 个端点 | 失败 |

* 两个流 FIFO（ORx 打包器 512 KB = 128 RAMB36，Tx 引擎 256 KB = 64 RAMB36）占 43 % 的 BRAM，而且最差的两类路径都是它们的满标志扇出到几十个 BRAM 使能（布线占 77 %）。
* slice 紧不是自研逻辑多：DDR 侧互联、ADI Tx TPL 的 DDS、DBG 功率计三项占 37 k LUT、52 k 触发器；另外控制集 4,516 个，实际接了同步复位的触发器 56.7 k（35 %）、接了使能的 97 k，平均每个 slice 只装 2.5 个 LUT、3.5 个触发器。（更正：初稿说 152 k 个带复位，那是按 FDRE 原语类型统计，并非都接了复位。）
* 所以先做 DDR 迁移（阶段 B）和寄存器清理，再上 2Rx。

## 1b. 实测分层资源（2026-12-20，Vivado 只读打开 T7 布线后检查点）

| 顶层模块 | LUT | 触发器 | RAMB36 | DSP |
|---|---|---|---|---|
| dp_core（自研） | 35,803 | 67,323 | 315 | 419 |
| XDMA | 21,921 | 22,893 | 33 | 0 |
| DDR 侧 SmartConnect（4 主口 → MIG） | 16,586 | 23,812 | 0 | 0 |
| ADI Tx TPL 核（含 16 个 CORDIC DDS） | 13,000 | 15,283 | 0 | 16 |
| MIG | 11,344 | 8,937 | 0 | 0 |
| JESD ×2 + 收发器 + ORx TPL | 5,287 | 6,648 | 0 | 0 |
| MicroBlaze + 本地存储 | 3,275 | 3,121 | 43 | 4 |

dp_core 内部（触发器实测，LUT 由单元数折算）：DBG 约 7.4 k LUT / 12.9 k FF / 36 DSP；10G UDP 约 6.1 k / 6.6 k；1GbE UDP 约 4.6 k / 5.5 k；突发 TX 约 2.8 k / 6.1 k；突发 RX 约 2.5 k / 5.6 k；寄存器约 3.1 k / 3.4 k；ORx 打包器约 2.1 k / 3.8 k / 130 RAMB36；Tx 插值 5.3 k FF / 252 DSP；ORx 抽取 4.1 k FF / 126 DSP；Tx 引擎 68 RAMB36。

控制集 4,516（最少 3,353），dp_core 占 1,224。时钟区域 X0Y0、X1Y0、X0Y1、X1Y5 的 BRAM 100 %；ORx 打包器的 130 块 BRAM 在最底部三行，它的逻辑在 Y2–Y5。原始报告：host PC `~/kc705_builds/t7-rx-lane/arch-review/`，汇总在 `~/Desktop/arch-review/summary/`。

新增优化项：O10 Tx TPL DDS 改多项式型或自研 NCO（T26，估计省 8–11 k LUT）；O11 DDR 侧 SmartConnect 随 ddr_hub 瘦身（并入 T9，估计省 6–9 k LUT、9–12 k FF）；O12 DBG 功率计分时复用（T27，估计省 4–5 k LUT、20 DSP）。

## 2. 系统结构

```mermaid
flowchart LR
  subgraph HOST[主机 PC host PC]
    GUI[Qt GUI] --- CTL[kc705ctl / libkc705] --- SOAPY[SoapySDR]
  end
  subgraph FPGA[XC7K325T]
    XDMA[XDMA PCIe Gen2<br/>核 x8，实际 x4<br/>userclk2 250]
    SFP[10G PCS/MAC/UDP<br/>156.25]
    G1[1GbE MAC/UDP<br/>125]
    SC[SmartConnect 控制<br/>100]
    MB[MicroBlaze kc705-cfgd<br/>100]
    subgraph DP[dp_core]
      REGS[kc705_regs pkt 250]
      TXP[Tx 通路 dev 245.76]
      ORXP[ORx 通路 dev 245.76]
      DBG[DBG 测量]
      BURST[突发引擎 TX + RX]
    end
    MIG[AXI 互联 512 bit → MIG<br/>ui 200]
    JESD[JESD204B<br/>Tx L=4 M=4 / ORx L=2 M=2<br/>9.8304 Gb/s]
  end
  CARD[ADRV9008-2 卡<br/>Tx1 Tx2 · ORx1/ORx2 单路 · AD9528]
  DDR[(DDR3 1 GB)]
  HOST <-- PCIe --> XDMA
  HOST <-- SFP+ --> SFP
  HOST <-- RJ45 --> G1
  XDMA <--> DP
  SFP <--> DP
  G1 --> DP
  SC -- AXI-Lite --> REGS
  MB --> SC
  BURST <--> MIG <--> DDR
  MB --> MIG
  TXP --> JESD --> CARD
  CARD --> JESD --> ORXP
  MB -- SPI/GPIO --> CARD
```

## 3. 数据通路和跨时钟

```mermaid
flowchart LR
  H2C[XDMA H2C] --> F1[u_h2c 64 KB<br/>pcie→pkt] --> XM[transport_mux]
  XM --> TXE[tx_engine<br/>载荷 256 KB pkt→dev<br/>64 RAMB36]
  TXE --> SPL[iq_split<br/>SRC_SEL] --> UNP[iq_unpack] --> INT[tx_interp ×1..8] --> DAC[DAC 选择] --> JTX[JESD Tx]
  BT[burst_engine TX] -- DDR 回放 --> SPL
  JRX[JESD ORx] --> SRC[ORX.SRC] --> PK[iq_pack / orx_decim<br/>只有 slot 0] --> PZ[orx_packetizer<br/>载荷 512 KB dev→pkt<br/>128 RAMB36]
  PZ --> MG[u_merge + credit_gen] --> XM --> F2[u_c2h 64 KB<br/>pkt→pcie] --> C2H[XDMA C2H]
  PK -- 采集 --> BR[burst_engine RX T7]
  BR -- 回读 --> PZ
  BT <--> D1[32 KB×2 dev↔ui] <--> DMA1[burst_dma] --> AXI[MIG]
  BR <--> D2[32 KB×2 dev↔ui] <--> DMA2[burst_dma] --> AXI
```

| 时钟 | 频率 | 端点 | WNS (ns) |
|---|---|---|---|
| dev_clk（JESD 器件） | 245.76 | 121,755 | **−0.139** |
| ui_clk（MIG） | 200 | 140,077 | +0.067 |
| XDMA userclk2 | 250 | 63,606 | +0.002 |
| sys_cpu | 100 | 55,596 | +0.581 |
| pkt_clk | 250 | 38,396 | **−0.043** |
| eth 156.25 | 156.25 | 23,738 | +0.346 |
| pkt_clkgen out2（1GbE） | 125 | 18,396 | +1.366 |
| XDMA userclk1 | 500 | 362 | +0.013 |

## 4. 布局

由时序报告里的单元位置估算（HTML 版有图）：JESD 在 quad 118（右上，Y6），10G SFP 在 quad 117（Y5），PCIe 在 quad 115/116（Y3–Y4），DDR3 在右下 bank 32–34（Y0–Y2），MicroBlaze 在左下。ORx 打包器的 BRAM 摊在 Y1–Y3，Tx 引擎在 Y3–Y5：数据从右上拖到中下部。准确的器件视图待 host PC 空闲后导出。

## 5. 时序失败路径

| 余量 | 时钟 | 路径 | 原因 |
|---|---|---|---|
| −0.139 / −0.098 | dev | `u_pz/u_pay` 读指针同步 → 载荷 BRAM `ENARDEN` | 满标志扇出 129 |
| −0.043 | pkt | `u_tx/u_pq` 读指针同步 → `u_hq` 写使能 | Tx FIFO 满判断扇出 |
| −0.027 … −0.010 | dev | `u_burst_rx` 状态机 → 512 bit 降宽器 CE | T7 新增 |
| −0.024 | pkt | 10G `u_txq` 写指针 → `u_merge` valid | 跨模块组合 |

## 6. 优化项

| # | 内容 | 收益（估计） | 任务 |
|---|---|---|---|
| O1 | 大 FIFO 迁入 DDR3 环（阶段 B） | BRAM −约 180 块，去掉失败路径根源 | T9（已批准） |
| O2 | 数据通路寄存器去复位、减少控制集 | slice −3 到 −8 个百分点 | T10 |
| O3 | 路内时间戳 16 bit 相对计数，64 bit 只进包头 | dev_clk 余量，2Rx 不翻倍 | T11 |
| O4 | 配置总线影子寄存器 + 装载脉冲 | 少约 1,000 个同步寄存器、降扇出 | T12 |
| O5 | ddr_hub：一个 MIG 主口按突发仲裁 | 不再每个客户端加主口 | 阶段 A/B |
| O6 | pkt_clk 并入 ui_clk 200 MHz | 少一个 MMCM 和一层跨时钟（PCIe 到 x8 后流路径可能要 256 bit） | T13（作者 已同意） |
| O7 | XDMA 保持 x8（作者：现在连接器只有 x4，以后改 x8）；userclk2 余量靠 pblock | 不改核 | T14 |
| O8 | 10G SFP 保留（作者），只按包长缩 FIFO | 约 8–12 BRAM | T15（改为缩 FIFO） |
| O9 | dp_core 拆分 + pblock | 可读、可布局、2Rx 前提 | T16 |

资源预估：阶段 B 后 BRAM 约 50 %；加 O2–O4 后 slice 约 78–85 %；加 2Rx 后 slice 约 80–88 %、BRAM 约 47 %、DSP 约 60 %。都以综合结果为准。

## 7. 2Rx

**作者已定（2026-12-20）：2Rx 用以后换上的 ADRV9009 卡**。ADI 参考设计（hdl_2023_r2，adrv9009 的 zc706 / zcu102 工程）默认链路 Tx L=4 M=4、Rx L=2 M=4（Rx1+Rx2，245.76 MSPS）、ORx L=2 M=2，都是 9.8304 Gb/s，器件时钟 245.76 MHz 与现在相同；KC705 FMC HPC 的 4 条 lane 收发两侧正好用满。Rx 每时钟每路 1 样点（ORx/Tx 是 2），rx_chan 要支持 SPC=1。ADRV9008-2 同一时刻只开一路 ORx（UG-1295 p.7、p.262），本板只能用数字源验证 2 路结构。RTL 按通用 N 路做：现在的 ORx 通路变成 `rx_chan[0]`，每路含源选择、抽取、功率计、采集写口、环写口，统一进 `ddr_hub`，经多流分包器（包头 stream id）到主机。FMC HPC 的 quad 118 Rx 侧还有 2 条空 lane，够一条 L=2 的 Rx 链路。

| # | 任务 |
|---|---|
| T17 | 通用 rx_chan 模块，NUM_RX 个实例 |
| T18 | 每路独立抽取（RX[n].DECIM） |
| T19 | 多流分包器（stream id，每路 seq / 计数），contract 小版本 +1 |
| T20 | CAP1 采集 + ORR1 环 |
| T21 | DBG 每路功率计和抽头 |
| T22 | RX[n] 寄存器块、SYS.CAPS.NUM_RX、FEATURES 位 |
| T23 | TDD 每路 Rx 使能 |
| T24 | ADRV9009 Rx 链路（framer A L=2 M=4）+ 固件 profile / 初始化 + 引脚按 ADRV9009-W/PCBZ 原理图核对 |
| T25 | 主机侧：Soapy 2 RX、GUI Rx 页、BIST |

带宽：2Rx 491.52 MSPS 采集进 DDR = 3.93 GB/s（规划 8.5 GB/s 的 46 %）；2 路各 245.76 MSPS 流到主机 = 1.97 GB/s，超过 PCIe Gen2 x4 实用约 1.5 GB/s，需各 /2 或 sc12；PCIe 跑到 x8（实用约 3 GB/s）后可以全速。

## 8. 路线图

1. 补数据（只读）：host PC 空闲后导出分层资源、控制集、时钟区域和器件布局图。
2. 阶段 A 收尾（T7 + T8），只修时序。
3. 阶段 B + 清理（T9 + T10–T12 + hub），一次综合，目标 BRAM ≤ 55 %、slice ≤ 85 %、WNS ≥ +0.1 ns。
4. 结构调整（T13–T16，看决定），一次综合，功能不变，全部回归。
5. 2Rx（T17–T24，主机侧 T25 并行）：本板用数字源验证，新卡到手后上板。

每次综合前写变更与预期记录；没有 作者 的 go 不综合、不烧写。

## 9. 进展（2026-12-20，只做 RTL 和仿真，未综合）

| 项 | 状态 | 说明 |
|---|---|---|
| T27 / O12 功率计分时复用 | RTL + 仿真完成 | 5 个功率计合用一个引擎（`pm_scan`），轮流各测一个窗口，只放在 JESD 口：ORx、Rx1、Tx1、Tx2、Rx2（Rx1/Rx2 等 T24 ADRV9009 接通）。寄存器不变；每个功率计约每 5 个窗口更新一次（LOG2N = 10 时约 21 µs）。粗估省约 4k LUT、5k FF、20 DSP，以综合为准。 |
| T12 / O4 配置影子寄存器 | RTL + 仿真完成 | `cdc_shadow`：配置、使能和 12 个命令一起作为一个整体快照跨到 dev_clk，命令不会再先于它之前写的配置到达；dev 域不再有 ASYNC_REG 寄存器直接扇出。省约 1,000 个 FF；配置生效延迟从 3 拍变成约 8–16 拍。 |
| T26 / O10 Tx DDS | 多项式（作者 2026-12-20 选定） | `DDS_TYPE 0`。位精确模型：单音最大杂散 -62.6 dBc（低于 Tx 模拟镜像 -54..-61 dBc），省约 12k LUT / 14k FF，多用约 64 DSP。寄存器不变，固件和 GUI 不用改。 |
| T10 / O2 去复位 | 审计完，不改 | 自有 RTL 只有约 2k 个带同步复位的寄存器（计数器、累加器、寄存器默认值），都需要；5.7 万个在 IP 里（SmartConnect、XDMA、MIG、ADI）。收益靠 T9/O11 和 T26。 |
| T11 / O3 时间戳瘦身 | 并入 T17 | 涉及 iq_pack、orx_decim、打包器、采集路径，T17 通用 rx_chan 会重写这些接口，一起做。 |
