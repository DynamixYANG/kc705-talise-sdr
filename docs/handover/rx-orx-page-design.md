# Rx 与 ORx 合并页面：设计方案（2026-12-24，待 作者 确认，尚未实现）

要求（作者，2026-12-24）：ORx 和 Rx 放到一个页面；ADC 之前的框图分两块（ORx，2 通道 Rx），上下放置；加一个开关在 Rx 和 ORx 之间切换；Rx 和 ORx 的 capture 共用；整条链路的采样率随“双通道 Rx / 单通道 ORx”切换；正在做的 2Rx RTL 要考虑进去。示意图：[shots/rx-orx-page-mock.png](../shots/rx-orx-page-mock.png)。

## 1. 依据

来源：ADI 公开的 Talise API（`third_party/no-OS/drivers/rf-transceiver/talise/api/*.h`）、ADI ADRV9009 评估软件的界面截图和分析（`ADRV9009_GUI_分析.md`，项目库文件）、2Rx RTL 任务文档（分支 （开发分支，未随本 repo 发布） 的 `docs/handover/rtl-tasks.md`、`2rx-external-review-response.md`）、本仓库固件和 GUI 代码。UG-1295 在本机没有，下面标“待文档”的地方需要它确认。

### 1.1 Talise（硬件和 API）

* **Rx 和 ORx 不能同时使能。** `TALISE_setRxTxEnable(rxOrxChannel, txChannel)` 的说明写明 “Rx and ORx channels can not be enabled at the same time”；ORx1 和 ORx2 也不能同时（宽带 ORx 用 ADC stitching，占用两个 ADC）。取值：`TAL_RX1_EN / RX2_EN / RX1RX2_EN / ORX1_EN / ORX2_EN`（`talise_radioctrl_types.h`）。所以“开关”是硬件事实，不是 GUI 的约定。
* **两条独立的 JESD 链路。** Rx 走 framer A，ORx 走 framer B（`init->rx.framerSel`、`init->obsRx.framerSel`）。问卷 Q09：Rx framer A L=2 M=4（Rx1、Rx2 的 I/Q 四路），ORx framer B L=2 M=2，各占两条 lane，TDD 自动切换。
* **速率。** Q02：Talise profile 固定最大速率，Rx 245.76、ORx 491.52、Tx 491.52 MSPS，其余倍率在 FPGA 里做（RX.DECIM）。ADI 评估软件里 ObsRx Fs 也是单独显示的（截图 `03_ObsRxData.jpg` 为 245.76，随 profile 变）。
* **ORx 独有的控件**：ORx 输入选择（ORx1/ORx2）、TIA/衰减（增益索引）、ORx LO 源（RF PLL 或 AUX PLL）、DC offset 的 M；Rx 独有：Rx1/Rx2 增益（MGC/AGC）、HD2 跟踪、数字 DC、DDC/NCO；两边共有：QEC 跟踪、Framer 测试数据。
* **跟踪校准依赖 ORx**：Tx LOL/QEC 的跟踪校准要用 ORx。Rx 模式下 ORx 关闭，这些校准不能运行（固件已有 “ORx-off 窗口” 机制处理类似情况）。ADI 评估软件的 TDD/FDD 页也是按路给 Tx1/Tx2/Rx1/Rx2/ORx1/ORx2 各自的使能窗口。
* **ADRV9008-2 没有 Rx。** 板上只有 Tx1/Tx2/ORx，所以 Rx 部分在本板上是“not fitted”，只有换 ADRV9009 卡（T24）才有真实数据。

### 1.2 RTL（2Rx 任务）

* T17–T22：通用 `rx_chan`、`RX[n]` 寄存器块、`SYS.CAPS.NUM_RX` 和 FEATURES 位；T18（Q03 修订）：两个 Rx 共用一个 RX.DECIM 和时间戳，交织成一个流（一个包两个槽）；ORx 仍是单槽。
* T20 / T29：采集（CAP0/CAP1）和环形缓冲作为 `ddr_hub` 客户端，采集复用环区间。T7 的第二条 DDR3 通道（ARM_RX）已经在板上。
* T32：每个 JESD 口（ORx、Rx1、Rx2、Tx1、Tx2）连续峰值和削波计数，在 STAT 块（0xE000），GUI 可直接显示。
* T24 才有 Rx 的 JESD 链路和 TPL；在此之前 2 路结构只能用数字源验证。

## 2. 方案

### 2.1 页面

* 侧栏里 “ORx”“ORx capture”“Rx (not fitted)”“Rx capture (not fitted)” 合成 **“Receive”** 和 **“Receive capture”** 两项。
* 顶部有一个分段开关 **Rx (Rx1+Rx2) | ORx**，只有一个处于激活状态；没有 Rx 通路的板子（NUM_RX = 0）上 Rx 一侧置灰，并标 “not fitted”，开关锁定在 ORx。
* 框图左边 Host FPGA，右边 Talise。Talise 一侧 ADC 之前分上下两块：上面 ORx 通路（ORx IN → TIA/Atten → 混频器 → ADC → DC/QEC → Framer B），下面 Rx1、Rx2 两条并排的通路（Rx IN → 增益/AGC → 混频器 → ADC → DC/QEC/HD2 → DDC → Framer A）。当前不用的一块整体变暗，控件禁用但保留数值（切换后不丢设置）。
* Host FPGA 一侧：两个 JESD 口（Rx 口 A、ORx 口 B）→ 流源选择（`RX.SRC`：JESD Rx/ORx、斜坡、Tx 回环、DDR3 回读）→ `RX.DECIM` → Sink（C2H/Burst，FIFO / 128 MiB 环）。每个 JESD 口显示电平、峰值、削波（STAT）。
* 采样率链路面板：随模式显示每一级的速率（Rx：ADC 245.76 → JESD A → DECIM → 主机流；ORx：ADC 491.52 → JESD B → DECIM → 主机流），并按链路带宽（PCIe 速度/宽度、10G、1G）把放不下的倍率置灰（Q02），例如 x4 上 Rx 双通道不能选 /1。

### 2.2 模式切换的动作

1. 停止流和采集（`ORX.CTRL`、ARM/ABORT）。
2. 固件：`TALISE_setRxTxEnable`（新增或扩展 `CHAN_ENABLE_SET`，现有的 `ORX_ENABLE` 和 `RX_ENABLE` 只管一边）；Rx 模式下暂停 Tx LOL/QEC 跟踪并在 Tx 页给出提示，回到 ORx 时恢复。
3. FPGA：写流源和槽数（Rx 两槽、ORx 一槽）、DECIM 允许范围，读回每路速率。
4. GUI：刷新框图的速率标注和置灰状态，再重新启动流。

### 2.3 共用 capture

* “Receive capture” 的 Source 跟随当前模式（可手动选斜坡、Tx 回环、DDR3 回读做测试）；通道选择 Rx1 / Rx2 / 两路 / ORx；两路时频谱和瀑布图画两条曲线，保存文件按通道交织（.cf32 多通道）。
* 采集走 T7 的 RX 通道（ARM_RX），主机读取规则不变（先对齐、再读大块）。

## 3. 分阶段

* **A. 现在可做（不依赖新 RTL）**：合并页面、开关、框图、速率面板、共用 capture 的界面和仿真模型（mock 加 Rx 通道，用数字源），固件加 `CHAN_ENABLE_SET`（Rx/ORx 互斥）。ADRV9008-2 上 Rx 置灰。
* **B. RTL 的 T17–T22 合入后**：真实的两槽 Rx 流、每口 STAT 显示、采集带通道选择。
* **C. ADRV9009 卡（T24）到位**：Rx 通路真实数据、TDD 窗口页（照 ADI 的 TDD/FDD 界面，按路设置使能时间）。

## 4. 需要确认的问题

给 作者：

1. Rx 模式下 Tx 的 LOL/QEC 跟踪会停（ORx 被占用）。可以接受 “切到 Rx 时自动暂停，切回 ORx 时恢复，并在 Tx 页提示”，还是希望固件按 TDD 时隙自动轮流（ADI 的做法，复杂得多，放到 C 阶段）？
2. 采样率链路面板要不要同时显示两种模式的速率（上下各一行），还是只显示当前模式？
3. 本板 ADRV9008-2 上，是否允许 Rx 一侧用“数字源”（斜坡、Tx 回环）演示 2 通道 capture，用来提前验证 RTL？

给 2Rx RTL 线程：

1. 流源选择：Rx 和 ORx 的流是否共用 `ORX.SRC`（扩展成 `RX.SRC`），还是每条流自己的源选择？Rx 流和 ORx 流能否同时跑（两条 JESD 链路物理上独立）？
2. `SYS.CAPS.NUM_RX` 和 FEATURES 里的 2Rx 位的编号；每路速率（Rx、ORx、Tx）有没有单独的寄存器（现在只有 `SYS.SAMPLE_RATE`，是 Tx 速率）？
3. 采集（CAP0/CAP1、ARM_RX）的数据源是否包含 Rx1/Rx2，多通道文件的交织格式；包头里的 stream id 和槽数字段。
4. 一个共用的 `RX.DECIM` 在 ORx 一槽和 Rx 两槽之间切换时，是否需要先停流再写。

## 5. RTL 线程的回答（2026-12-24，方案已定，RTL 还没写）

1. **一个流引擎、两个槽**（沿用打包器，槽 0 / 槽 1，同采样序号、同倍率，Q03）。新增 `RX.MODE`：0 = ORx（槽 0 = ORx JESD，槽 1 空），1 = Rx（槽 0 = Rx1，槽 1 = Rx2）。`ORX.SRC` 保留，按模式决定每槽来源（JESD / 斜坡 / Tx 环回 / DDR 回读），不另做 `RX.SRC`。第一版 Rx 流和 ORx 流**不能同时跑**（共用打包器），同时跑要等多流包头（T19）。
2. `NUM_RX` 放 `SYS.CAPS` 的空闲位段；`SYS.FEATURES` 暂定 bit 15 = MULTI_RX，落地后以 `regmap.yaml` 生成的头文件为准。新增只读 `SYS.RATE_RX`、`SYS.RATE_ORX`（固件写，同 `SAMPLE_RATE`），`SYS.SAMPLE_RATE` 仍是 Tx。
3. 采集（CAP0/CAP1、ARM_RX）取流引擎的输入，随 `RX.MODE` 含 Rx1 / Rx2；槽按现有 128 bit 字交织（每字 2 样点 × 2 路，单路 4 样点）；包头已带通道掩码（槽数），stream id 随 T19 加，同时 `CONTRACT_VERSION` 升主版本（Q14）。
4. `RX.DECIM`（现 `ORX.DECIM`）、`RX.MODE`、通道掩码在启动时采样：切换前必须先停流，顺序是 停流 → 写 MODE / DECIM / 采样率 → 启动。

对方案的影响：2.2 的第 3 步按此执行（停流后写 `RX.MODE`、`ORX.DECIM`，读 `SYS.RATE_RX` / `SYS.RATE_ORX` 刷新速率面板）；不需要同时显示两种模式的流；第一版“开关”同时也是流引擎的互斥开关，和 Talise 的互斥一致。寄存器名和位在 RTL 落地前都是暂定。

## 6. 第一批接口（RTL 线程，分支 （开发分支，未随本 repo 发布），0b6e2d3 起；回归在跑，未综合、未上板）

以 `regmap.yaml` 重新生成的头文件为准，下面是通知里的摘要：

* `ORX.MODE`（ORX 块偏移 0x44，即 0x4004 + 0x44）：0 = ORx，1 = Rx1 / Rx2；启动时采样，先停流再写。
* `SYS.RATE_RX`（0x5C）、`SYS.RATE_ORX`（0x60）：由 kc705-cfgd 加载 profile 后写。**固件要加这两个写入**（待做，见下）。
* `SYS.CAPS.NUM_RX` = bits 20:17（现为 2）；`SYS.FEATURES` bit 15 = MULTI_RX（`Contract.hpp` 里已有 `RTL_MULTI_RX`）。
* `ORX.CHAN_MASK` = 11 且 `ORX.DECIM` ≠ 0 现在是两槽抽取，包头 `chan_mask` = 3。
* 本卡没有 Rx JESD：`MODE` = 1 时只有 `ORX.SRC` ≠ 0（斜坡 / Tx 环回）有数据，`SRC` = 0 时 Rx 槽读零。所以 ADRV9008-2 上的两通道 capture 只能用数字源演示，这正好对应问题 3。
* stream id、CAP1 / ORR1、TDD、DBG 每路在下一批。

对实现的影响：主机和 GUI 先按这个接口做，Rx 页在 `NUM_RX` = 0 或没有 MULTI_RX 时保持置灰；固件在 profile 加载后写 `SYS.RATE_RX` / `SYS.RATE_ORX`（Rx 取 profile 的 Rx 输出速率，ORx 取 ORx 输出速率）。

## 7. Checked against UG-1295 (ADRV9008/9009 Hardware Reference Manual, Rev. 0, public on analog.com), 2026-12-24

- Enable: `TALISE_setRxTxEnable(rxOrxChannel, txChannel)` offers Rx1/Rx2/Rx1Rx2/ORx1/ORx2/ORx1ORx2 as one enum, so Rx and ORx are one selection (p96). The manual calls the observation receiver and Rx paths "shared" (p95, quick transition between receive and observation modes).
- Tx tracking calibrations (LOL, QEC) use the observation receiver path: they run only while the user is not using it (ORX_ENABLE low), and if ORx is enabled continuously they cannot run (p96, p98, p175). Fig 54 (ADRV9009, 2 Rx, 2 Tx, 1 ORx) shows Tx cals time-sharing the "Rx/ORx1" path with Rx data. So continuous Rx also starves the cals: pausing tracking in Rx mode is the right default. Needs about 10 % of Tx time for the cals (p175).
- ORx datapath (Fig 134, p206): ADC → DEC5 or RHB3+RHB2 → RHB1 → RFIR → DC CORR → DIG GAIN → QEC & ADC stitching → IF conversion → JESD. DC offset before QEC is as drawn on the ORx page. The HB2 baseband detector reads at the RHB2 output, i.e. before RHB1/RFIR/DC, so its tap on the ORx page (after DC Offset) is slightly late; to fix when the page is merged.
- Rx datapath (Fig 124, p196): ADC → DEC5/RHB3+RHB2 → RHB1 → PFIR → QEC CORR → DC CORR → DC gain → JESD (Rx has QEC before DC, ORx has DC before QEC).

## 8. Mode control changed to two on/off switches (the author, 2026-12-24)

The Rx|ORx segmented switch is replaced by two independent switches, "ORx on" and "Rx on".
- Both off is a valid state: Talise has neither path enabled (`TAL_RXOFF_EN`), so the Tx tracking calibrations (LOL, QEC) get their gap and can run (UG-1295 p96, p98). Turning either one on or off therefore always passes through a period with both off.
- Both on is not allowed (API enum and RTL `ORX.MODE`). Turning one on while the other is on turns the other off first, then enables the new one (stream/capture stopped first, then `ORX.MODE` / `CHAN_MASK` / `DECIM`, then `setRxTxEnable`).
- The tracking mask stays set the whole time; no pause/resume logic is needed. The Tx page notice says: Tx tracking cals run only while both Rx and ORx are off; use the ORx/Rx switches (or the ORx-off window) to give them time.
- The host side `ORX.MODE` follows whichever switch is on (both off keeps the last mode and the stream stays stopped).
- Firmware: `CHAN_ENABLE_SET` needs an Rx enable bit next to ORx; `TRACK_CAL_RUN_WINDOW` also switches Rx off for the window.
