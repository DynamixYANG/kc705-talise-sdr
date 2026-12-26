# 变更与预期记录：Tx Injection（DDR3 装载 / 回放）验证与 GUI 修正，编译前

日期：2026-12-14。分支 （开发分支，未随本 repo 发布），基于 （开发分支，未随本 repo 发布） 的 `59c29f2`。板上镜像 66c99bc bit + FW 08945ea，不改 RTL / 固件。

## 改了什么

| 项 | 内容 |
|---|---|
| 测试波形 | `tools/txinj/gen_waveforms.py`：CW、双音、TDD 门控 CW、WCDMA TM1 类、Wi-Fi 160 MHz 4096-QAM、NR TM1.1 / TM3.1 / TM3.1a 类（20 / 100 / 2×100 MHz，FDD 和 TDD），cf32 + `.json` |
| 回环比对 | `tools/txinj/loopback_check.py`：装载、回放、同一触发采集数字回环（`ORX.SRC`=2），与文件的理想插值比较 |
| GUI：插值 | 文件速率等于设备速率 / 1、2、4、8 时允许装载，Load / Play 时设置 `TX.INTERP`（原来要到 Tx 页手动设，否则报速率不匹配） |
| GUI：状态 | DDR3 卡片显示 `BURST.STATUS` / `TX_LEN` 实时值（原来一直是 not playing）；Stop 后 Active source 复位 |
| GUI：统计 | 分析整个文件（原来只取前 4 M 样点，10 ms 的 491.52 MSPS 文件时长和样点数显示错误） |
| GUI：时序 | Load / Play 前先停掉正在进行的回放（引擎忙时 LOAD / ARM 会被忽略） |
| GUI：小数点 | 主机区域设置为芬兰语时速率显示成 `1,92`，且 `atof` 读 sidecar 会截断小数；固定 `LC_NUMERIC=C` |
| GUI：通道数 | 打开文件时按 sidecar 的 `channels` 选 Tx1 或 Tx1+Tx2 |
| 波形：双通道 | 增加 `2t_cw`、`2t_nr100_tm31a_256qam_tdd`（Tx1/Tx2 交织），回环比对两路 |
| GUI：测试入口 | `talise-config --txinj 文件[,文件] 目录`：用真实控件装载、回放、停止并截图；确认框在该模式下跳过 |

## 预期

* `cmake` 编译 talise-config 通过，现有单元测试和 mock 截图自测通过。
* 上板：每个波形 Load、Play 无错误，DDR3 状态显示 playing，之后回环采集与文件一致。

## 脚本回环结果（编译 GUI 之前，`loopback_check.py`，PCIe H2C 装载）

25 个文件全部通过：`ERR_COUNT` 0，循环回放运行正常。×1 的文件（CW、2×100 MHz）逐样点一致；插值文件残差 -65 到 -69 dB，增益误差 < 0.01 dB。
插值时回环采集相对理想插值固定早 3 个 DAC 样点（约 6 ns），原因未查，做 DPD 对齐时要注意。回环只比对了 Tx1（只有一路 ORx 流）；射频端口未接线，ADRV9008 之后的链路未测。

## 结果（上板，2026-12-14）

* 编译通过；上板用 GUI 控件（`--txinj`）逐个装载、回放、停止，再用 `loopback_check.py --loaded` 比对：单通道 24 个全部通过，双通道 2 个改用 `ORX.SRC`=4 后通过（`ORX.SRC`=2 只有 Tx1）。
* 最终脚本整套回归：26 / 26 通过，引擎错误 0。
* GUI 截图看过：频谱、功率包络、CCDF、统计、DDR3 状态、速率匹配提示正常。
* 没做：FPGA DDS、Talise NCO（固件无对应 op）；ADRV9008 之后的链路（射频未接线）。
* 详见 [tools/txinj/README.md](../../tools/txinj/README.md)。

## DDS / Talise NCO：先测历史实现（编译固件前记录）

* 当前版本（flash 里的 kc705-cfgd v1.2）对 `TX_SRC` / `TX_DDS` / `TX_NCO` 回 `BAD_OPCODE`，GUI 按钮是 pending FW。
* 历史实现：`origin/（开发分支，未随本 repo 发布）（`e510c89`）的 kc705-cfgd M1。**原样编译**（不改源码；`ext/`、生成源码沿用 rtl-next 的），XSA 用 66c99bc，JTAG 临时加载到 MicroBlaze，不写 flash。
* 预期：三个 RPC 返回 OK。DDS：`ORX.SRC`=2 回环抓不到（DDS 在 TPL 里，在抓取点之后），用寄存器、GUI 状态和 ORx 泄漏观察；NCO 同样只能看 ORx 泄漏（射频未接线）。测完把 v1.2 的 ELF 重新 JTAG 加载回去。

## 固件修正与 DDS / NCO 移植（编译固件和 GUI 前记录）

历史固件实测（JTAG 加载，不写 flash）：DDS 和 NCO 都能在 ORx 泄漏上看到；DDS 频率符号反了（设 +17 MHz 出现在 -17 MHz），幅度正确（-6 dBFS 与 DDR3 回放的 -6 dBFS 单音差 0.3 dB）。
同时发现 **当前固件 v1.2 上电后射频上没有回放数据**：TPL 的 DAC 数据源复位值是内置 DDS（幅度 0），v1.2 从不改它。实测：数据源设为 DDS 时 ORx 上 DDR3 单音 -97 dBFS（底噪），设为 dp_core 时 -48 dBFS。数字回环抓取点在 TPL 之前，所以之前的回环比对发现不了。修复来自本机未推送的提交 `6b0a401`。

| 改动 | 内容 |
|---|---|
| 固件：数据源 | 时钟初始化时把两路 Tx 的 DAC 数据源设为 dp_core |
| 固件：新 op | `TX_SRC`（0x00B0）、`TX_DDS`（0x00B1，Q 相位改为滞后 I 90°）、`TX_NCO`（0x0085，Tx 流开着时回 BUSY，关闭后恢复衰减）；`FW_FEATURES` 加 bit5、bit6 |
| 仿真模型 / RPC 表 | `radio_sim.c`、`rpc.yaml`（重新生成头文件） |
| GUI | Play 前把数据源切回 dp_core |

预期：编译通过、ctest 通过；上板后 `CAPS` 带 bit5/6，GUI 的 DDS / NCO 按钮可用，DDS 正频率出现在正频率上，NCO 与历史固件一致，DDR3 回放从冷初始化起就能在 ORx 上看到。新固件先 JTAG 加载验证，再写 flash。

### 结果

* 固件编译通过（ELF md5 933d12b1c933db390ec84e701d919a08），ctest 88/88。JTAG 加载上板：`FW_FEATURES` 0x00030060。
* `dds_nco_check.py` 全部通过（含：冷状态的数据源被新固件改正、DDS 正负频率、NCO 开关、DDS / NCO 之后回放仍正常）。
* GUI 按钮实测：DDS 开（10 / 11 MHz，ORx -54.1 dBFS）/ 关、NCO 开（10 MHz，-19.0 dBFS）/ 关，均正常。
* 启动镜像已生成：host PC `~/kc705_builds/fd09ce1-m910x/flash/`。**还没写 flash**（需要热重启主机），上电后仍是旧固件。

## 发布与写 flash：固件版本号 v1.3（编译固件前记录）

| 改动 | 内容 |
|---|---|
| `rpc_server.h` | `KC705_FW_VERSION` 0x00010200 → 0x00010300，使发布版和 flash 里的旧 v1.2 能区分 |

预期：除版本号外与已实测的 `fd09ce1` 固件相同。重编后 JTAG 加载，`FW_VERSION` 读回 0x00010300，`dds_nco_check.py` 全部通过；然后打 GitHub release，再写 BPI flash（先备份整片），热重启 host PC。
回退：写 flash 前的整片备份 `.bin`，或重写 `~/kc705_builds/66c99bc-m910x/flash/`。

### 发布与写 flash：进度（2026-12-14 16:50 Helsinki）

* v1.3 编译完成（ELF md5 aab52fa98c928eba9e162ca862b00e70），与实测过的 `fd09ce1` ELF 只差 2 字节（版本号）。镜像在 host PC `~/kc705_builds/9e0c19c-m910x/flash/`。
* GitHub 预发布 `board-66c99bc-fw1.3` 已建。
* **上板复测和写 flash 没做**：15:24 起 FT2232H USB 设备从主机消失，PCIe 配置空间读出全 FF，JTAG 无目标（推断板子断电或线缆断开）。
* 恢复后：板子上电 → JTAG 加载 v1.3 并跑 `dds_nco_check.py` → 预发布转正式 → `backup_flash.tcl` → `program_flash.tcl ~/kc705_builds/9e0c19c-m910x/flash` → 热重启 host PC → 验证。

### 写 flash（2026-12-14 17:2x Helsinki）

* 板子重新上电后先整片备份：`~/kc705_builds/9e0c19c-m910x/flash_backup.bin`（md5 8ce39be822b6d6672c150107fdf55bd8，固件段与 66c99bc 镜像一致）。
* `program_flash.tcl` 写入 v1.3 镜像，Program/Verify 成功，从 flash 启动 DONE HIGH。写入的 MCS 与 release 里的一致（md5 1660f631e662bc71669d1442618bc095）。
* 写之前没有做 v1.3 的 JTAG 复测，改为热重启后直接按冷启动状态验证。
* 等用户同意后热重启 host PC，再验证。

### 热重启后（17:16）：板子又不在了

* host PC 重启正常；PCIe 上没有 FPGA，USB 上没有 Digilent（FT2232H）。
* 内核日志：FT2232H 在 **17:12:57** 断开，即 flash 写完、FPGA 从 flash 启动（17:11:43，DONE HIGH）约 74 秒后，早于热重启（17:15:40）。所以不是热重启造成的。
* 同样的现象在 15:24:40 出现过一次（当时 JTAG 加载的 `fd09ce1` 固件在跑）。原因未知：可能是供电 / 开关 / 保护动作；两次都在新固件运行时发生，是否相关还不能判断。
* v1.3 仍未验证，release 保持预发布。

### 掉电排查（17:34 重新上电）

* v1.3 从 flash 启动正常（READY，JESD linked，PCIe Gen2 x4）。**17:36:55 又掉电**。
* 掉电前 8 秒（17:36:47）读数正常：11 路电压在标称值，VCCINT 7.0 A，UCD9248 温度 46–48 °C，ADRV9008 59 °C。FPGA 结温读不到（XADC 不转换）。第一片 UCD9248 的 STATUS_WORD 为 0x2003（含 INPUT 位），其余两片 0x0003；是锁存位，不知道何时置位。
* 三次掉电（15:24、17:12、17:36）都发生在新固件运行时；旧固件当天跑了一个多小时没掉。比特流和引导程序没变。原因未定。
* 下一步：SW13 拨到 JTAG 模式（M[2:0]=101），确认空白 FPGA 时板子不掉电 → 写回旧镜像（`66c99bc-m910x/flash`）→ 拨回 BPI，长时间记录对比。

### JTAG 模式下装入 bit + v1.3（18:30）

* SW13 在 JTAG 模式（读到 M[2:0]=100），18:29:09 上电，18:30:48 装入 `system_top_boot.bit`，引导程序从 flash 读 v1.3，启动到 radio READY（UART 日志正常，之后无任何报错）。不做回放，PCIe 不使用。
* **18:36:40 掉电**（装入后约 6 分钟，上电后约 7.5 分钟）。
* XADC 经 JTAG 读出全 0（温度 -273.1 °C），和 AXI 侧一致，读不到 FPGA 结温。
* 下一步：同样方式装入旧固件（`66c99bc-m910x/flash/kc705_cfgd.elf`，JTAG，不写 flash）跑 20 分钟对比，并经 JTAG 记录 MON 里的电源轨和温度。

### UCD9248 故障记录（18:58，经 JTAG 读，只读）

旧固件运行中，MicroBlaze 短暂暂停后直接读三片 UCD9248（命令格式见 TI SLUU337：`LOGGED_FAULTS` 0xEA、`LOGGED_PEAKS` 0xE9）。

| 控制器 | `LOGGED_FAULTS`（不挥发，从未清过，无时间戳） |
|---|---|
| 0x34（VCCINT/VCCAUX/VCC3V3/VADJ） | VCCINT：FLT（电源模块故障脚）。其余三路读出 0xFFFF，无法解释 |
| 0x35（VCC2V5/VCC1V5/MGTAVCC/MGTAVTT） | VCC2V5：FLT + VOUT_UV；其余三路：VOUT_UV |
| 0x36 | 空 |

* 没有过流峰值记录；0x35 记录的故障时温度峰值 54–67 °C，OT 限值 90 °C。保护动作为直接关断、不重试（`*_RESPONSE`=0x80）。
* 0x34 page 0 的 `STATUS_INPUT`=0x08（输入电压未到 VIN_ON 时保持关断），是上电时的正常锁存；之前提到的“输入告警”就是它，不是掉电原因。
* 原始数据：`~/work/tx-inj-results/power/ucdlog_184702.txt`。

### 旧固件对比与二分（19:13）

* 同一 bit + 旧固件（`system_top.bit` + JTAG 装 `66c99bc` 的 ELF）：18:47–19:12 不掉电；19:03 起经 JTAG 把四个 `DAC_DDS_SEL` 改为 2（v1.3 的唯一启动行为差别），也不掉。
* 19:12 同样方式装 v1.3 ELF：19:13:06 radio READY，**19:13:08 掉电**。
* 作者 同意清空 UCD9248 的 `LOGGED_FAULTS`（清之前的内容见 `ucdlog_184702.txt`）；清空要等重新上电。

二分用固件（编译前记录）：当前源码临时去掉 `rt_clocks_init` 里的 `tx_source(ch, DMA)` 一行，版本号不变，只 JTAG 装载，不进分支、不写 flash。预期：若它不掉电，原因在“建链前切换数据源”；若仍掉，在改动的其余部分（代码布局 / 新 op）。

### 清空记录后复现（19:20）

* 19:18:35 三片 UCD9248 `LOGGED_FAULTS` 清零（清之前与 18:58 读数相同）。
* v1.3（JTAG ELF）19:20:46 启动，19:21:22 radio READY，**19:22:10 掉电**。掉电前 0.2 s 一次的记录里 11 路电压 / 电流 / 温度全部正常（`run_191824.log`）；ADRV9008 58 °C。
* 新旧固件的生成源码、`ext/`、编译器相同，差别只在 `firmware/` 源码（113 行）。

### UCD 无故障记录，转查 PMBus（19:23，编译前记录）

* 19:23 重新上电后读三片 `LOGGED_FAULTS`：全 0。即 19:22:10 的掉电不是 UCD9248 的过流 / 过压 / 欠压 / 过热保护。
* `run_191824.log`：v1.3 运行中三片控制器的 `STATUS_WORD.CML`（无效命令 / 数据）先后置位（19:21:23、19:21:38），19:22:10 掉电；旧固件运行 24 分钟没有自行置位。
* 推断（未证实）：固件轮询里的 PMBus 事务出错，被 UCD 当成别的写命令关掉了电源（命令关断不记故障）。
* 验证用固件：当前源码临时令 `have_pmbus = 0`（不访问 PMBus），只 JTAG 装载，不进分支。预期：不掉电。

### 结果与 v1.4（19:45，编译前记录）

* 无 PMBus 的 v1.3（JTAG）19:24:59–19:44:35 不掉电（ADRV9008 65 °C）。带轮询的 v1.3 五次都在约 10 分钟内掉电。结论：固件访问 UCD9248 会导致掉电；具体是哪种事务还没查清。
* 改动：`telemetry.c` 增加 `KC705_PMBUS_POLL`（默认 0），固件完全不访问 PMBus，`FW_FEATURES` 不置 PMBUS；版本号 0x00010400。其余同 v1.3。
* 预期：上板不掉电，DDS / NCO / 回放同 v1.3；GUI Monitor 页没有电源轨数据，`board_test.py` 的 pmbus 项会失败。

### v1.4 写 flash：写到了错误的地址区（19:50）

* v1.4（`6fa2ea8`，与无 PMBus 测试版只差版本号 2 字节）Program/Verify 成功，但引导程序随后读到的仍是 v1.3（长度 0x811e4）。写前备份里偏移 0x01000000 全 FF、内容与以往备份和镜像都不同。
* 结论：下载线访问的地址区和 FPGA 设计读的不是同一区，SW13 的 A25/A24（第 1/2 位）当前不为 0（和读到 M[2:0]=100 一起看，推断拨码顺序数反了）。v1.4 写进了另一区；原区的 bit + v1.3 没动。
* 被覆盖区域（该区偏移 0–0x8C598B、0x01000000–0x01081213）的原内容在 `~/kc705_builds/6fa2ea8-m910x/flash_backup.bin`（md5 40a1d1131c1287fcae1bd096c6de0560，整个 128MB 视图）。
* 19:55 起板上经 JTAG 运行 v1.4。待办：SW13 拨回 00010 后重新上电，立即把 v1.4 写入。

### 5G 100 MHz 发射 + ORx burst 抓取（20:05–20:20，v1.4 经 JTAG，host PC 热重启后）

* `tools/txinj/orx_capture.py`，`nr100_tm31a_256qam_fdd`，DDR3 循环回放，Tx1 衰减 10 dB，ORx ADC 抓取 491.52 MSPS、4194304 点。射频口接线状态未改，按板内泄漏看待。
* 结果：±49 MHz 带内明显高出底噪约 25 dB；带内功率 -35.1 dBFS（停止回放时 -54 到 -61 dBFS，不含 ±200 kHz 的直流 / LO 泄漏），峰值 -20.2 dBFS；与发射文件做 64 抽头拟合后残差 -21 dB；收发相位稳定（无频偏）。引擎错误 0。
* 直流处有很强的 LO 泄漏 / 直流分量（总量比信号还大），比较前已滤掉。

### v1.4 写入正确的 flash 区并发布（20:25–20:32）

* 作者 把 SW13 拨回 00010 并重新上电后：先整片备份（`~/kc705_builds/6fa2ea8-m910x/flash_backup_bank0.bin`，md5 182897cfd3f7ecb9eb0bbcb2ecbf0767，bit 和固件段与 v1.3 镜像一致），再写入 v1.4，Program/Verify 通过，DONE 高，从 flash 启动后 radio READY。
* GitHub 预发布 `board-66c99bc-fw1.4`；`board-66c99bc-fw1.3` 标题和说明标记为勿用。
