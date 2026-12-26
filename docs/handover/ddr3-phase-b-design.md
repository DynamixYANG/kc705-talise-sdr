# DDR3 阶段 B（T9）：Tx / ORx 载荷 FIFO 迁入 DDR 环

状态：设计，未实现。基线 = board-67e8f82-t7（阶段 A，已上板）。依据 `ddr3-rework-plan.md` §4 和 作者 2026-12-19/21 的决定（环 Tx 64+64 MiB、ORx 128+128 MiB，只迁 FIFO，不动滤波器）。

## 1. 插入点：一个替换模块 `ddr_ring_fifo`
现有两个大 FIFO 都是 128 bit 的跨时钟 AXIS FIFO，外部只用 tdata/tvalid/tready 和深度：
* ORx：`orx_packetizer.u_pay`（clk 写，pkt_clk 读，512 KB，`pay_depth` 给 room 判断）。
* Tx：`tx_engine.u_pq`（pkt_clk 写，clk 读，256 KB，`pq_depth` 给 `fifo_level_bytes` 和信用）。

`ddr_ring_fifo` 保持同样的口：`s_clk/s_axis(128 b)`、`m_clk/m_axis(128 b)`、`depth_words`（写侧时钟域），外加一个 ui_clk 侧 AXI 客户端口。包头 FIFO 不动。打包器和 tx_engine 的逻辑几乎不改，只把容量参数改成环容量。

内部：
1. 写侧小 BRAM 异步 FIFO（16 KB，s_clk → ui_clk，128 → 512 bit 上宽）。
2. `ring_wr`（ui_clk）：暂存区攒够一个突发（最多 64 拍 x 64 B = 4 KB，不跨 4 KB 边界）或空闲超时（约 1 µs）就发 AW + W。环写指针按 64 B 拍对齐。
3. DDR 环（区内偏移，字节）：TXR0 0x2400_0000 64 MiB、TXR1 0x2800_0000、ORR0 0x2C00_0000 128 MiB、ORR1 0x3400_0000（2Rx 预留）。
4. `ring_rd`（ui_clk）：已提交且读侧暂存区有空间（预留的 16 KB 余量）才发 AR；读数据进读侧小 BRAM FIFO（ui_clk → m_clk，512 → 128 bit 下宽）。

## 2. 尾部字不卡住（关键设计）
DDR 以 64 B 拍为单位，而流以 16 B 字为单位，一个突发的字数 n 可能不是 4 的倍数。做法：
* 写突发在 DDR 里占 ceil(n/4) 拍（尾拍补零），环指针前进该拍数。
* 每个已提交（B 响应回来）的突发在 ui_clk 域压入一个**描述符 FIFO**（深度 64，存字数 n）。
* 读侧弹描述符，读 ceil(n/4) 拍，下宽器只输出 n 个字，丢掉补零。
* 因此超时冲刷可在任意字边界，数据既不卡尾，也不会混入垃圾字。

## 3. 深度、信用和溢出
* `depth_words`（写侧 s_clk 域）= 暂存区深度 + 环里（已写 − 已读）字数，环计数用格雷码从 ui_clk 同步，更新延迟几个时钟，保守（只会高估占用），所以信用不会超发。
* ORx：`free_words = RING_WORDS − depth` 仍然给 `room_r`；`win_max` 改为按环容量，但打包窗口仍限制在 64 K 字以内。环满 → 现有溢出/丢包计数。
* Tx：`credit_gen` 的信用 = 环剩余空间（窗口字段位宽要核对主机协议：64 MiB = 4 M 字，需 22 bit 以上；如果现协议窗口 ≤ 16 bit，窗口封顶到协议最大值，环只用作深缓冲）。**这一项要先查 `credit_gen` 和 UDP 控制消息的位宽。**
* flush / rst：与现有 `fifo_rst` 同步，复位环指针并丢弃在途数据（在途 AXI 突发等响应后再清）。

## 4. DDR 访问仲裁（hub）
`axi_lane_mux`（2 路）扩成 N 路 `ddr_hub`：现有 TX lane、RX lane，加 TXR 写/读、ORR 写/读（阶段 B 单通道共 4 个新客户端，2Rx/2Tx 时再翻倍）。仍是对 MIG 单个 AXI 主口：
* 写：突发级串行授权（沿用 lane mux 的 IDLE → AW → DATA）。
* 读：按请求仲裁，rid 低位路由回客户端（N ≤ 8 用 3 bit，需确认 SmartConnect 的 ID 宽度）。
* 优先级：PLAY > CAPTURE > 环读（Tx）> 环写（ORx）> 环写（Tx）> 环读（ORx）> LOAD/READBACK，加防饿死计数。
* 全部授权结果打一拍，W 通路热码选择。

## 5. 变更与预期（综合前记录）
* 预期 BRAM：约 192 RAMB36 降到约 40–50（暂存 + 描述符 + 包头），省约 140，BRAM 90 % → 约 60 %。
* 预期 slice：hub 和两个 ring 控制器增加 4–6 k LUT，大 FIFO 的 RAM 胶合逻辑减少约 2 k，slice 基本持平（约 89 %）。这是风险点：阶段 A 就是 WNS +0.029。
* 时序要求：所有时钟建立 WNS ≥ 0、TNS = 0，保持 WHS ≥ 0、THS = 0。
* 功能预期：ORx 瀑布和 Tx 流模式行为不变（吞吐不降）；`ORX.OVERFLOWS` 不增；Tx DDR 回放 + ORx Capture 并发测试仍通过。

## 6. 实施步骤
1. `ring_wr` / `ring_rd` / 描述符，独立 cocotb：回绕、环满、环空、超时冲刷、尾字（n mod 4 = 1,2,3）、随机 AXI 停顿。
2. `ddr_hub`（N 路）+ 压力仿真（8.5 GB/s 限速模型，公平性/延迟直方图）。
3. 接入 `orx_packetizer`，再接入 `tx_engine`，每次跑原有 cocotb 回归（`test_orx_packetizer`、`test_tx_engine`、`test_dp_core`）。
4. 变更/预期记录 → build machine 综合（26 线程）→ 时序全正才 release、烧写、板测（环在 PCIe 极限速率 10 分钟、瀑布 /2 溢出为 0）。

## 7. 待确认的两点
* 主机流量窗口位宽（见 §3）：决定 Tx 环能否对主机显示成 64 MiB 的信用窗口。
* ID 宽度：SmartConnect 的 AXI ID 位宽是否够 8 个客户端。
