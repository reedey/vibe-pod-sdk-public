# Vibe Pod V1 板级接口

板型 `vibepod-v1`，目标 `esp32s31`。下表来自当前应用侧 BSP，供选择外设和定位实现。应用通过 BSP 访问板载设备，Host 和网页负责验证玩法、交互与软件渲染。

| 功能 | V1 接线或约定 | 接口 |
| --- | --- | --- |
| 显示、触摸 | CO5300，460×460，QSPI。CST820，I²C0 地址 `0x15`，中断 GPIO45 | [显示与触摸](../../board/ports/vibe_pod_board/include/vibe_pod_display.h) |
| 耳机、麦克风 | CS43131，I²C1 地址 `0x30`。PDM 时钟 GPIO6，数据 GPIO2 | [音频流和主音量](../../board/ports/vibe_pod_board/include/vibe_pod_board.h) |
| 动作、电源、时钟 | QMI8658 地址 `0x6B`、AXP2101 地址 `0x34`、RTC 地址 `0x51` | [运动、RTC 与按键](../../board/ports/vibe_pod_board/include/vibe_pod_board.h) |
| TF 卡 | SDMMC 时钟 GPIO24、命令 GPIO25，D0–D3 为 GPIO20–23 | [挂载与安全关机](../../board/ports/vibe_pod_board/include/vibe_pod_board.h) |
| 实体按键 | 下键 GPIO61，电源键事件由 PMU 上报 | [电源生命周期](../../board/ports/vibe_pod_board/include/vibe_pod_power.h) |
| 手柄 | 虚拟动作由 SDK 统一映射 | [游戏内配对面板](../../GAMEPAD_PANEL.md) |

原理图暂未随 SDK 发布。硬件团队补充时，在本目录注明 PCB 修订号、适用设备和分发范围；接口变动同步更新这张表和受影响的 BSP。
