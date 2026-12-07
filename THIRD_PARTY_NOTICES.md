# 第三方组件说明

- CO5300 驱动来自 Espressif 的 `esp_lcd_co5300` 2.2.0，原始许可位于 [`board/components/esp_lcd_co5300/upstream/license.txt`](board/components/esp_lcd_co5300/upstream/license.txt)。
- 板卡接口参考 [OSPTEK S31 开发板](https://gitee.com/osptek/devkit-fake_pod_nano_pro)。该参考项目的代码采用 Apache 2.0，硬件设计文件和文档遵循其独立许可。本 SDK 提供应用侧接口。
- ESP-IDF、ESP-Mosaico、ESP-Iris 和 Raylib Lite 按 [锁文件](toolchain.lock.json) 单独获取，适用各自的许可和第三方声明。分发构建产物时应遵守依赖和项目素材的条款。

- 标准 BLE HID 报告通过 [HIDDataInterpreter](https://github.com/o0Zz/HIDDataInterpreter/tree/d728679bde11507f29d2d010d5a7d765d559123b) 解码，版本和 MIT 许可随源码附在 `board/ports/vibe_pod_board/third_party/HIDDataInterpreter/`。
- 单侧 Joy-Con 横握输入依据 [SDL 的 Switch HIDAPI 驱动](https://github.com/libsdl-org/SDL/blob/main/src/joystick/hidapi/SDL_hidapi_switch.c) 适配。zlib 许可和改动标注保留在 `vibe_pod_gamepad_reports.h`。蓝牙连接使用锁定版本 ESP-IDF 的 HID Host 和 GAP 示例。

## 构建时应用的补丁

从锁定的上游源码生成本地构建副本。CMake 会运行仓内三个生成器并核对原始及输出文件的 SHA‑256。版本与文件不匹配会停止构建。对应代码和摘要可以在以下生成器中复核。

| 锁文件条目 | 基准 | 变动与构建凭据 |
| --- | --- | --- |
| `vibepod-sdmmc-errors-v1` | ESP-IDF `7b9cc1a` | 传播原始 SDMMC 传输错误。生成 `idf-backport.json`。[SDMMC 生成器](board/ports/vibe_pod_board/idf_sdmmc_backport.py) |
| `vibepod-fat-vfs-shutdown-v1` | ESP-IDF `7b9cc1a` | 关机时关停新的 FatFs 操作并处理已打开的句柄。生成 `fat-shutdown-backport.json`。[FatFs 生成器](board/ports/vibe_pod_board/idf_fat_shutdown_backport.py) |
| `vibepod-iris-shutdown-v1` | ESP-Mosaico Utils `be151ae` | 协调 ESP-Iris 文件服务的停止与清理。生成 `iris-shutdown-backport.json`。[ESP-Iris 生成器](board/ports/vibe_pod_board/idf_iris_shutdown_backport.py) |

[工具链版本锁](toolchain.lock.json) 提供完整基准提交。历史 USB 产品描述保留在该文件的设备匹配清单中，用于连接已经出货的旧固件；新构建使用 Vibe Pod 的 USB 产品名。
