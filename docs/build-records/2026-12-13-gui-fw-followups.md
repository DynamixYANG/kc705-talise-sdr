# 随本次 bitstream 需要的固件 / GUI / 主机改动

对应 RTL 分支 （开发分支，未随本 repo 发布）。地址与位定义以 `docs/regmap/regmap.yaml` 和接口合同 v1.1 为准。

## 固件（MicroBlaze）

| 编号 | 改动 | 原因 | 不改的后果 |
|---|---|---|---|
| FW-1 | 启动后把遥测写进 MON（固件口 `0x7C02_0000 + 偏移`），按合同 §1.5 维护 `VALID` / `SEQ` | `FEATURES.MON` 本版置位 | GUI 会读到全 0 |
| FW-2 | 读 XADC（`axi_xadc`，`0x44B00000`）：温度、最高温度、VCCINT、VCCAUX、VCCBRAM，写入 MON | 本版新增 XADC Wizard | Monitor 页无温度和电压 |
| FW-3 | PMBus：`axi_iic_pmbus`（`0x41610000`，100 kHz）轮询三片 UCD9248（0x52 / 0x53 / 0x54），写 MON `0xC0–0xC8`、`0x100+`；ALERT 在 GPIO 位 17 | 本版新增第二个 AXI IIC，`FEATURES.PMBUS` 置位 | Monitor 页无电源轨数据 |
| FW-4 | 重新生成 BSP（用本版导出的 XSA） | 新增外设；基础工程的 EthernetLite 已删除（固件从未使用），中断 In1 接地 | 固件编译用到旧地址表 |

## GUI（talise-config-tool）

| 编号 | 改动 |
|---|---|
| G-1 | 环回 Enable 按所选环回类型写 `ORX.SRC`，不要一律写 2 |
| G-2 | Monitor 页先查 MON `VALID` / `SEQ` 和 fw_features，再显示数值 |
| G-4 | `ORX.PKT_BYTES` 默认值和上限改为 65504（硬件现在会限幅到 65504） |
| G-5 | `decim_log2` 范围收紧到 0–3 |
| G-6 | 状态栏读 `SYS.PCIE_LINK`（0x0044，协商速率 / 宽度）和 `SYS.PCIE_EVENTS`（0x0048），降速时告警 |
| G-7 | 瀑布图的丢包累计改用 `ORX.OVF_TOTAL`（0x4040），写 `ORX.OVERFLOWS` 不会清它 |
| G-8 | CFG 通道（`FEATURES.CFG_CHAN`）：ORxCap / RxCap / TxInj 走 `c2h_1` / `h2c_1` 或 UDP 49707 |
| G-9 | Transport → 1GbE：`E1G` 块（0xD000），只有静态地址（`FALLBACK_IP`，默认 192.168.50.254/24），没有 DHCP，`FEATURES.ETH1G_DHCP` 为 0；`CFG.CTRL.LINK = 3` |

## 主机库 / 工具（libkc705、kc705ctl、orx_drain）

| 编号 | 改动 |
|---|---|
| H-1 | CfgChannel：BURST_RB（type 4）接收按 word 7 偏移放置；BURST_LOAD（type 5）发送 + CFG_ACK（type 6）的 go-back-N。回读固定为 sc16 |
| H-2 | XDMA 现在有 2+2 个通道：确认现有工具仍只用 `c2h_0` / `h2c_0` |
| H-3 | 1GbE 发现：向 255.255.255.255:49705 发 DISCOVER，响应多出 word 7–11（IP、FEATURES、MAC、IP_CFG） |
