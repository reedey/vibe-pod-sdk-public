# Vibe Pod 创作者 SDK

基于 ESP32-S31、ESP-IDF 和 Raylib Lite 开发 Vibe Pod V1 应用。一个工程用同一份 C 源码生成电脑预览、网页试玩和设备安装包。用本仓库就能完成开发与打包，发布时使用平台管理者发放的创作者账号。

[V1 板级资料](hardware/v1/README.md) · [引擎来源与构建补丁](THIRD_PARTY_NOTICES.md) · [Agent 规则](AGENTS.md) · [作品投稿与版本更新](PUBLISHING.md) · [设备与安装排查](TROUBLESHOOTING.md)

## 配置工具链

在 macOS 准备 Git、Python 3.10+、CMake、Ninja 和 Xcode Command Line Tools。在 SDK 根目录执行以下命令，把依赖放在自己可写的独立目录。ESP-IDF 安装脚本会下载 S31 工具链，Mosaico 的子模块记录给出了 Utils 与 Raylib Lite 的精确提交。

```sh
vp_sdk_root="$PWD"
vp_deps="$HOME/vibepod-deps"
mkdir -p "$vp_deps"
vp_pin() { python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["pins"][sys.argv[2]])' "$vp_sdk_root/toolchain.lock.json" "$1"; }

git clone https://github.com/espressif/esp-idf.git "$vp_deps/esp-idf"
export IDF_PATH="$vp_deps/esp-idf"
git -C "$IDF_PATH" checkout --detach "$(vp_pin idf)"
git -C "$IDF_PATH" submodule update --init --recursive
"$IDF_PATH/install.sh" esp32s31
. "$IDF_PATH/export.sh"
export VIBEPOD_PYTHON="$IDF_PYTHON_ENV_PATH/bin/python"

git clone https://github.com/esp-mosaico/esp-mosaico-vibe.git "$vp_deps/mosaico"
export VIBEPOD_MOSAICO="$vp_deps/mosaico"
git -C "$VIBEPOD_MOSAICO" checkout --detach "$(vp_pin mosaico)"
git -C "$VIBEPOD_MOSAICO" submodule update --init --recursive submodule/esp-mosaico-utils submodule/raylib-lite-engine
export VIBEPOD_RAYLIB="$VIBEPOD_MOSAICO/submodule/raylib-lite-engine"

"$VIBEPOD_PYTHON" -m venv "$vp_deps/assets-venv"
export VIBEPOD_ASSET_PYTHON="$vp_deps/assets-venv/bin/python"
"$VIBEPOD_ASSET_PYTHON" -m pip install Pillow
"$VIBEPOD_PYTHON" sdk.py doctor
```

网页试玩使用 Emscripten 4.0.23。在 emsdk 中执行 `./emsdk install 4.0.23`、`./emsdk activate 4.0.23`，在同一终端加载 `emsdk_env.sh`。再次开发时加载 IDF、Emscripten 环境，并恢复上述 `VIBEPOD_*` 路径。[Emscripten 安装指南](https://emscripten.org/docs/getting_started/downloads.html)

## 新建、试玩和打包

```sh
"$VIBEPOD_PYTHON" sdk.py new projects/my-app
"$VIBEPOD_PYTHON" sdk.py preview projects/my-app --interactive
"$VIBEPOD_PYTHON" sdk.py package projects/my-app
```

在 `main/` 实现游戏或应用，在 `game.sim.json` 声明 C 源文件。触碰起步模板画面时，圆点会跟随指针。素材放进 `assets_src/`；`vibepod.json` 声明应用标识、三段数字版本和板型。标识最多 32 个字符，使用小写字母、数字和短横线，以字母开头。新增板载加速度输入时可设置 `"input": "imu"`，并在应用事件处理函数中处理 IMU 事件。

`package` 在项目的 `dist/` 生成 `.irisfw` 和 `.vpplay`，同时给出各自的 SHA‑256。单独构建设备安装包用 `build`，单独生成网页试玩用 `web-preview`。

默认画布为 460×460 方形全屏。App 和游戏的布局、手势、文案及原尺寸验收见[小屏 App 与游戏设计规范](GAME_DESIGN.md)。

## 手柄输入

SDK 0.1.2 提供[游戏内公共手柄面板](GAMEPAD_PANEL.md)。支持手柄的游戏在开始页提供 **Start game** 和 **Gamepad**。玩家可以直接用触屏开始，也可以先搜索、配对，再返回开始页。切换应用会重启设备并断开当前连接。游戏会在首帧后尝试回连已保存的手柄，包括旧版 Vibe Mode 保存的记录。手柄休眠时按一下普通按键唤醒。旧作品接入面板后需要重新打包发布。

在游戏 C 文件包含 `vibe_pod_actions.h`，在 `RAYLIB_LITE_GAME_INPUT_ACTION` 分支用 `event->code` 判断动作，用 `event->pressed` 分别处理按下和松开。配对和重连由 SDK 处理。

| 用途 | 动作 |
| --- | --- |
| 四向移动，可组合成斜向 | `VIBE_POD_ACTION_LEFT`、`RIGHT`、`UP`、`DOWN`（均带 `VIBE_POD_ACTION_` 前缀） |
| 跳跃、射击等游戏主动作 | `VIBE_POD_ACTION_PRIMARY` |
| 开始或确认 | `VIBE_POD_ACTION_START`，初代左 Joy-Con 对应减号，右 Joy-Con 对应加号 |
| 暂停（手柄上有对应键时） | `VIBE_POD_ACTION_PAUSE` |

移动应保留每个方向的按住状态，松开时只清除对应方向。向上与主动作是两个独立输入，分别为 `UP`（6）和 `PRIMARY`（2）。初代单侧 Joy-Con 默认横握。应用可同时保留触摸、IMU 或自动开火。

新游戏可在 `game.sim.json` 加入 `"keyboardProfile": "vibepod-gamepad-v1"`。在 SDK 默认的本机交互预览和网页试玩中，用方向键或 WASD 移动，空格触发主动作，Enter 开始，P 暂停。自定义 Host 试玩页面负责自己的键盘映射。旧作品可沿用原键位。真机验收需从 Vibe Mode 启动游戏，依次验证回连、四向移动、松手停止和主动作。

## 上传和真机验收

- 按[投稿规则](PUBLISHING.md)准备海报、介绍和同版本的两份包。审核通过后，在作品详情点「在模拟器试玩」验证线上效果。
- 网页 USB 安装使用桌面版 Chrome 或 Edge。用 EM 面连接设备，在作品详情点「USB 安装」，按提示授权 ESP‑Iris 串口。已启用无线发布的作品可在设备上输入原六位编号。Vibe Mode 0.6.17 可下拉顶部横杆选择 **Add app**，也可横滑到应用库末尾点 **+**。
- 本机 SDK 通过 Mosaico 的 ESP-Iris Gateway 连接设备。首次使用时，按锁定版本的 `$VIBEPOD_MOSAICO/submodule/esp-mosaico-utils/ESP-Iris/components/esp_iris/tools/README.md` 配置 Gateway 及其 Python 依赖，再运行 `sdk.py setup-gateway`，然后运行 `sdk.py install projects/my-app`。核对版本、启动 ID 和健康结果。有问题时按[设备与安装排查](TROUBLESHOOTING.md)检查。

## 项目广场和设备恢复

在[项目广场](https://vibe-pod-workbench.hi-1c67188776.chatgpt.site/)浏览已审核的作品并试玩。投稿和网页 USB 安装需要登录。

设备首装或底座恢复请联系维护者获取适用的 Recovery 镜像、校验文件和恢复步骤。

## 应用侧板级接口

[`board/ports/vibe_pod_board/include`](board/ports/vibe_pod_board/include) 包含显示、触摸、音频、IMU、RTC、TF 卡和电源接口。`presentation` 可设置 `filter`（`nearest` 或 `bilinear`）、`rotation`（`0`、`90`、`180` 或 `270`）及 `accelerator`（`auto` 或 `cpu`）。常规游戏使用 Raylib Lite 的 RGB565 软件渲染。S31 通用呈现路径在 230×230 双线性放大至 460×460、460×460 顺时针 90° 旋转时可选择 PPA，并在需要时回退 CPU。真机运行时查看实际后端与帧耗时。ESP-GSP 专用工程需自行接入对应工具链；通用模板没有 GSP 编译步骤。

应用自行打开文件或创建持有文件的任务时，使用 `vibe_pod_power_activity_begin()` 和 `vibe_pod_power_activity_end()` 追踪整个持有周期。收到 `vibe_pod_power_shutdown_pending()` 后停止接收新工作，关闭文件和目录句柄，再结束活动。

普通应用按住实体下键约一秒后松手回到 Vibe Mode。电源键短按熄屏或唤醒，熄屏时应用逻辑继续，暂停绘制和触屏操作。熄屏且无后台任务时，两分钟后安全关机。电源键长按约三秒可主动安全关机。

使用新版 SDK 的应用在下键长按松手后会立即显示 **Entering Vibe Mode**，由 SDK 处理静态过渡页和安全切换。旧安装包重新构建后可获得这一过渡。

音乐、录音或其他需要熄屏工作的功能，在开始时取得 `vibe_pod_power_background_begin()`，成功后在暂停、结束和出错时用 `vibe_pod_power_background_end()` 释放。它只延迟自动关机，持有文件的任务仍使用活动接口。板载 DAC 的有效 PCM 播放会刷新待机计时，使用其他输出或需跨静音继续播放时显式取得后台保护。自行接管 LCD 的原生工程读取 `vibe_pod_power_screen_on_requested()`，等待显示传输结束，切换面板成功后调用 `vibe_pod_power_screen_applied()`。已安装应用重新打包后才会应用这套按键策略。


## 维护与验收

SDK 团队维护本仓的应用 BSP、Raylib Lite 适配器、模板与投稿工具。依赖更新时核对工具链锁及补丁摘要，在 SDK 根目录运行以下回归。

```sh
"$VIBEPOD_PYTHON" -m unittest discover -s tests -v
"$VIBEPOD_PYTHON" tests/smoke_starter.py
```

第二条命令在临时目录新建模板，回放点按，检查 460×460 首屏，将画面作为封面，生成并校验真机包、网页试玩包及安装包内各组件的 SHA‑256。它会清理本轮构建缓存。发布前另按投稿指南核对浏览器操作，以及已审核作品的 USB 或无线真机安装。回退 SDK 时检出作品记录中的 SDK 提交，使用该提交的工具链锁重建；已发布作品按原应用 ID 提交更高的修复版本。

## 应用存档和卸载

Vibe Mode 0.6.27 的应用目录按 SDK 工程的固定 ID 命名。例如 TF 卡上的 `apps/terra-observatory/1.1.0.irisfw` 是安装包，`apps/terra-observatory/data/` 保存用户数据。版本号和六位分享码都不参与存档目录命名。应用在 Flash 中运行；切换作品只更换执行镜像。

通过 `vibe_pod_tf_mount()` 挂载 TF 后，使用 `vibe_pod_app_save("progress", bytes, length)` 保存，用 `vibe_pod_app_load("progress", buffer, capacity, &length)` 读取。SDK 同步并复读校验新档，保留上一份有效档。读取时自动选择最新有效档。缓冲区不足时返回 `ESP_ERR_INVALID_SIZE` 并给出所需大小。应用应在写入失败时提示用户。

直接管理文件的应用可继续使用 `vibe_pod_app_data_dir()`。旧版自定义文件或 NVS 存档由作品在更新时迁移。

使用配套网页 USB 安装器或设备 Wi-Fi 下载可归档作品。旧版 Recovery、旧网页和卡根目录或 `ideas/` 的历史包沿用旧流程。SDK 的 `install` 是开发调试直写 Flash；它核对启动回执，不会自动生成应用库副本。

Vibe Mode 的删除确认会清除选中的新格式应用目录，包括全部版本和存档。也可在 USB U 盘模式删除这个目录；先在电脑安全弹出，设备重新挂载并扫描。卡上的 `music/` 是共享音乐库。首次恢复底包只在需要修复 Recovery 时执行，先备份可读数据。设备在完整扫描时记住当前作品的镜像和卡身份。同卡上的已识别作品目录被移除后返回 Vibe Mode；缺卡、换卡或读取失败时保留启动选择。已发布的旧包可在应用库点安装，具有有效 ID、三段版本的包会归入对应目录。
