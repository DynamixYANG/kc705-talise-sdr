# 交接文档索引

| 文档 | 内容 | 状态 |
|---|---|---|
| [talise-config-gui.md](talise-config-gui.md) | GUI 构建、控件、实时 C2H 瀑布图、固件接口与限制 | 当前 |
| [kc705-bench-acceptance.md](kc705-bench-acceptance.md) | 台架实测、已验证功能与 RTL 依赖 | 当前验收基线 |
| [m1-gui-support.md](m1-gui-support.md) | 初始 M1 固件功能与后续诊断增量 | 历史基线 |
| [bench-operations.md](bench-operations.md) | 台架操作：机器分工、BPI flash 启动、换比特流、XDMA 驱动、实测吞吐、瀑布图、注意事项 | 当前 |
| [bist-debug-plan.md](bist-debug-plan.md) | BIST 与调试功能设计：采集点、双点采集、数字环回、遥测、LO 在线重配，分 P0–P3 | 设计文档；P1 的 DBG/MON 块和 GUI 已上板（环回 B 除外，见 rtl-tasks T3） |
| [iio-oscilloscope-plan.md](iio-oscilloscope-plan.md) | 接入 ADI IIO Oscilloscope 的方案（libiio 后端 + iiod） | 存档，暂不实施 |
| [../calibration.md](../calibration.md) | Tx→ORx 校准测量（round 6） | 后续结果见 bench-operations §8 |
| [../host.md](../host.md) | 主机软件、Soapy 参数、链路限速、缓冲、实时调度 | 当前 |
| [../protocol.md](../protocol.md) | 包格式、UDP 控制、邮箱 RPC | 当前 |
| [../../fpga/README.md](../../fpga/README.md) | FPGA 构建、地址、GPIO、前面板、引脚 | 当前 |
| [../../fpga/docs/fft_plan.md](../../fpga/docs/fft_plan.md) | 可选的 FPGA 内 FFT | 方案 |
| [../../firmware/jesd-bringup/README.md](../../firmware/jesd-bringup/README.md) | 上板固件与控制台命令 | 当前 |
| [../../firmware/kc705-cfgd/README.md](../../firmware/kc705-cfgd/README.md) | RPC 固件，sim 与 Talise 后端，当前 v1.7 | 当前 |

| [rtl-tasks.md](rtl-tasks.md) | RTL 任务表 T1–T6（T1 已上板） | 当前 |
| [../build-records/](../build-records/) | 每次综合 / 固件 / GUI 编译前后的改动、预期、结果 | 当前，按日期 |

项目状态总览在仓库根目录 [README.md](../../README.md) 第 0 节。
