#!/usr/bin/env python3
"""Vibe Pod V1 projects, builds and local ESP-Iris device operations."""

import argparse
from contextlib import contextmanager
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


SDK = Path(__file__).resolve().parent
FIRMWARE = SDK / "board"
LOCK = json.loads((SDK / "toolchain.lock.json").read_text())
BOARD = LOCK["board"]
PROJECT_FILE = "vibepod.json"
PROJECT_NAME = re.compile(r"[a-z][a-z0-9]*(?:-[a-z0-9]+)*")
VERSION = re.compile(r"[0-9][a-zA-Z0-9.-]{0,23}")
OPERATION_ID = re.compile(r"[0-9a-f-]{36}")
BUILD_ROOT = Path(os.environ.get("VIBEPOD_BUILD_ROOT",
                                 f"{tempfile.gettempdir()}/vibepod-sdk-{os.getuid()}")).resolve()


class SDKError(RuntimeError):
    def __init__(self, message, evidence=None):
        super().__init__(message)
        self.evidence = evidence or {}


def read_json(path):
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise SDKError(f"无法读取 {path.name}：{error}") from error


def write_json(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def run(args, *, cwd=None, env=None, timeout=600, output=None):
    try:
        result = subprocess.run([str(arg) for arg in args], cwd=cwd, env=env, timeout=timeout,
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    except subprocess.TimeoutExpired as error:
        raise SDKError(f"{Path(args[0]).name} 超时，请检查设备或构建日志。") from error
    if output:
        output.write_text(result.stdout, encoding="utf-8")
    return result


def checked(args, **kwargs):
    result = run(args, **kwargs)
    if result.returncode:
        raise SDKError(result.stdout.strip()[-9000:] or f"退出码 {result.returncode}")
    return result.stdout


def command_json(output):
    for line in reversed(output.splitlines()):
        try:
            value = json.loads(line)
        except ValueError:
            continue
        if isinstance(value, dict):
            return value
    try:
        start = next(index for index, line in enumerate(output.splitlines()) if line == "{")
        return json.loads("\n".join(output.splitlines()[start:]))
    except (ValueError, StopIteration):
        raise SDKError(output.strip()[-3000:] or "工具未返回 JSON。") from None


def toolchain():
    values = {
        "idf": os.environ.get("IDF_PATH"),
        "mosaico": os.environ.get("VIBEPOD_MOSAICO"),
        "engine": os.environ.get("VIBEPOD_RAYLIB"),
    }
    if missing := [key for key, value in values.items() if not value]:
        raise SDKError("请设置 IDF_PATH、VIBEPOD_MOSAICO 和 VIBEPOD_RAYLIB。缺少 " + ", ".join(missing))
    paths = {key: Path(value).expanduser().resolve() for key, value in values.items()}
    paths["utils"] = paths["mosaico"] / "submodule/esp-mosaico-utils"
    for key, path in paths.items():
        revision = checked(["git", "-C", path, "rev-parse", "HEAD"], timeout=15).strip()
        if revision != LOCK["pins"][key]:
            raise SDKError(f"{key} 固定版本为 {LOCK['pins'][key]}，当前为 {revision}。")
    paths["assets_python"] = os.environ.get("VIBEPOD_ASSET_PYTHON", sys.executable)
    checked([paths["assets_python"], "-c", "import PIL"], timeout=15)
    return paths


def project_config(project):
    cfg = read_json(project / PROJECT_FILE)
    if not isinstance(cfg, dict) or cfg.get("schema") != 1 or cfg.get("board") != BOARD["id"]:
        raise SDKError("项目需要 Vibe Pod SDK v1 的 vibepod.json。")
    for key, pattern in (("name", PROJECT_NAME), ("version", VERSION)):
        if not isinstance(cfg.get(key), str) or not pattern.fullmatch(cfg[key]):
            raise SDKError(f"无效的项目字段 {key}。")
    if len(cfg["name"]) > 32:
        raise SDKError("应用标识最多 32 个字符。")
    if cfg.get("input") not in (None, "imu"):
        raise SDKError("input 仅支持 imu 或省略。")
    presentation = cfg.get("presentation", {})
    if not isinstance(presentation, dict) or set(presentation) - {"filter", "rotation", "accelerator"}:
        raise SDKError("presentation 仅支持 filter、rotation、accelerator 字段。")
    filtering = presentation.get("filter", "nearest")
    rotation = presentation.get("rotation", 0)
    accelerator = presentation.get("accelerator", "auto")
    if type(filtering) is not str or filtering not in ("nearest", "bilinear"):
        raise SDKError("presentation.filter 仅支持 nearest 或 bilinear。")
    if type(rotation) is not int or rotation not in (0, 90, 180, 270):
        raise SDKError("presentation.rotation 必须是整数 0、90、180 或 270。")
    if type(accelerator) is not str or accelerator not in ("auto", "cpu"):
        raise SDKError("presentation.accelerator 仅支持 auto 或 cpu。")
    cfg["presentation"] = {"filter": filtering, "rotation": rotation, "accelerator": accelerator}
    manifest = read_json(project / "game.sim.json")
    if not isinstance(manifest, dict) or manifest.get("schema") != "raylib-lite-game-sim/v1":
        raise SDKError("需要 Raylib Lite 的 game.sim.json。")
    sources = manifest.get("sources")
    if not isinstance(sources, list) or not sources:
        raise SDKError("game.sim.json 必须声明共用的 C 源码。")
    for source in sources:
        if not isinstance(source, str) or not re.fullmatch(r"main/[a-zA-Z0-9_.\-/]+\.c", source):
            raise SDKError("游戏源文件必须是 main/ 下的相对 C 路径。")
        path = project / source
        if not path.resolve().is_relative_to((project / "main").resolve()) or not path.is_file():
            raise SDKError(f"找不到项目内源文件 {source}。")
    return cfg


def new_project(project):
    if len(project.name) > 32 or not PROJECT_NAME.fullmatch(project.name):
        raise SDKError("应用标识须以小写字母开头，最多 32 字符，可用小写字母、数字和短横线。")
    project.mkdir(parents=True)
    try:
        shutil.copytree(SDK / "templates/starter", project, dirs_exist_ok=True)
        cfg = {"schema": 1, "name": project.name, "version": "0.1.0", "board": BOARD["id"]}
        write_json(project / PROJECT_FILE, cfg)
        project_config(project)
    except Exception:
        shutil.rmtree(project)
        raise
    return {"project": str(project), **cfg}




def host_environment():
    env = os.environ.copy()
    include = str(FIRMWARE / "ports/vibe_pod_board/include")
    previous = env.get("C_INCLUDE_PATH")
    env["C_INCLUDE_PATH"] = os.pathsep.join([include, previous]) if previous else include
    if sys.platform == "darwin":
        env["VIBEPOD_REAL_CC"] = "/usr/bin/cc"
        env["PATH"] = str(SDK / "host-tools") + os.pathsep + env.get("PATH", os.defpath)
    return env


def preview(project, tc, frames=90, replay=None, interactive=False):
    project_config(project)
    args = [tc["assets_python"], tc["engine"] / "tools/game_cli.py", "sim", "--project", project]
    if interactive and read_json(project / "game.sim.json").get("keyboardProfile") == "vibepod-gamepad-v1":
        args = [tc["assets_python"], SDK / "host-tools/preview_gamepad.py", tc["engine"], "--project", project]
    if not interactive:
        args += ["--headless", "--frames", frames, "--json"]
    if replay:
        args += ["--replay", replay.resolve()]
    if interactive:
        return {"exit": subprocess.call([str(arg) for arg in args], cwd=tc["engine"],
                                        env=host_environment())}
    return command_json(checked(args, cwd=tc["engine"], env=host_environment()))


def workspace_for(project):
    tag = hashlib.sha256(str(project).encode()).hexdigest()[:12]
    return BUILD_ROOT / tag


@contextmanager
def build_lock(stage):
    stage.mkdir(mode=0o700, parents=True, exist_ok=True)
    with (stage / ".lock").open("w") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise SDKError("已有构建或安装在执行。") from None
        yield


def copy_project_files(source, target):
    for entry in source.iterdir():
        output = target / entry.name
        if entry.is_symlink():
            raise SDKError("项目源码和资源目录需要使用实际文件。")
        if entry.is_dir():
            output.mkdir(exist_ok=True)
            copy_project_files(entry, output)
        elif entry.is_file():
            copy_if_changed(entry, output)


def copy_if_changed(source, target):
    source, target = Path(source), Path(target)
    if not target.is_file() or target.read_bytes() != source.read_bytes():
        shutil.copyfile(source, target)


def configure(project, cfg, tc, stage):
    # ESP-IDF's build directory and archive paths retain Unix-safe names.
    native_dir = stage / "firmware"
    native_dir.mkdir(exist_ok=True)
    for part in ("main", "components", "ports"):
        shutil.copytree(FIRMWARE / part, native_dir / part, dirs_exist_ok=True, copy_function=copy_if_changed)
    game = stage / "game"
    game.mkdir(exist_ok=True)
    for part in ("main", "assets_src"):
        old = game / part
        if old.is_dir():
            shutil.rmtree(old)
        if (project / part).is_dir():
            old.mkdir()
            copy_project_files(project / part, old)
    copy_if_changed(project / "game.sim.json", game / "game.sim.json")
    engine = stage / "raylib-lite-engine"
    if not engine.exists():
        engine.symlink_to(tc["engine"], target_is_directory=True)
    if engine.resolve() != tc["engine"]:
        raise SDKError(f"构建目录 {stage} 已绑定另一份 Raylib Lite，请使用新的 VIBEPOD_BUILD_ROOT。")
    recovery = tc["utils"] / "esp-mosaico-vibe-mode"
    copy_if_changed(recovery / "firmware/vibe-mode/partitions.csv", native_dir / "partitions.csv")
    defaults = (recovery / "components/esp_mosaico_app_recovery/sdkconfig.defaults").read_text()
    defaults += "\n" + (FIRMWARE / "sdkconfig.iris").read_text()
    defaults += '\nCONFIG_ESP_IRIS_USB_PRODUCT="ESP-Iris Vibe Pod"\n'
    defaults_file = native_dir / "sdkconfig.defaults"
    if not defaults_file.is_file() or defaults_file.read_text() != defaults:
        # Pinned IDF components can keep objects compiled against the old Kconfig.
        (native_dir / "sdkconfig").unlink(missing_ok=True)
        build = native_dir / "build"
        if build.is_dir():
            shutil.rmtree(build)
        defaults_file.write_text(defaults)
    cmake = (FIRMWARE / "CMakeLists.txt").read_text()
    minimum, body = cmake.split("\n", 1)
    presentation = cfg.get("presentation", {})
    flags = {
        "VIBEPOD_VERSION": cfg["version"], "VIBEPOD_IRIS_UTILS_DIR": tc["utils"],
        "VIBEPOD_RAYLIB_DIR": engine, "VIBEPOD_ASSET_PYTHON": tc["assets_python"],
        "VIBEPOD_BOARD_V1": "ON", "VIBEPOD_GAME_DIR": game,
        "VIBEPOD_APP_ID": cfg["name"],
        "VIBEPOD_GAME_USES_IMU": "ON" if cfg.get("input") == "imu" else "OFF",
        "VIBEPOD_PRESENT_FILTER": {"nearest": 0, "bilinear": 1}[presentation.get("filter", "nearest")],
        "VIBEPOD_PRESENT_ROTATION": presentation.get("rotation", 0),
        "VIBEPOD_PRESENT_ACCELERATOR": {"auto": 0, "cpu": 1}[presentation.get("accelerator", "auto")],
    }
    cmake_settings = "".join(f'set({key} [==[{value}]==])\n' for key, value in flags.items())
    (native_dir / "CMakeLists.txt").write_text(minimum + "\n" + cmake_settings + body)
    return native_dir


def idf_build(project, tc, log_dir):
    runner = tc["utils"] / "mosaico-tools/skills/idf-low-noise-build/scripts/idf_low_noise_build.py"
    command = [sys.executable, runner, "--project", project, "--idf-path", tc["idf"],
               "--log-dir", log_dir]
    if not (project / "build/project_description.json").is_file():
        checked(command + ["doctor"], timeout=120)
    return checked(command + ["build"], timeout=720)


def make_bundle(project, tc, *, require_cover=False):
    cfg = project_config(project)
    stage = workspace_for(project)
    with build_lock(stage):
        native = configure(project, cfg, tc, stage)
        build_log = idf_build(native, tc, stage / "logs")
        binary = native / "build/vibepod_application.bin"
        partition_table = native / "build/partition_table/partition-table.bin"
        release = f"{cfg['name']}-{cfg['version']}"
        stage_dist = stage / "bundle"
        utility = tc["utils"] / "mosaico-tools/tools/prepare_system_update.py"
        checked([sys.executable, utility, "--partition-csv", native / "partitions.csv",
                 "--partition-table", partition_table, "--application", binary,
                 "--stage-dir", stage_dist, "--release", release])
        dist = project / "dist"
        dist.mkdir(exist_ok=True)
        tool = tc["utils"] / "ESP-Iris/components/esp_iris/tools/system_update_bundle.py"
        staged_bundle = stage / f"{release}.irisfw"
        checked([sys.executable, tool, stage_dist / "manifest.json", "--component-root", stage_dist,
                 "--target-layout", partition_table, "--output", staged_bundle])
        poster = dist / f"{release}-cover.png"
        if require_cover or poster.is_file():
            title = cfg.get("title", "")
            if not isinstance(title, str) or len(title.encode("utf-8")) > 64:
                raise SDKError("title 必须是最多 64 个 UTF-8 字节的作品名称。")
            checked([tc["assets_python"], SDK / "cover_asset.py", poster, "--bundle", staged_bundle,
                     "--title", title], timeout=60)
        bundle = dist / staged_bundle.name
        shutil.copyfile(staged_bundle, bundle)
        metadata = {"project": cfg["name"], "version": cfg["version"], "board": BOARD["id"],
                    "bundle": str(bundle), "sha256": hashlib.sha256(bundle.read_bytes()).hexdigest(),
                    "build_log": build_log, "idf_patch_level": LOCK["idf_patch_level"],
                    "local_backports": LOCK["local_backports"]}
        write_json(dist / "vibepod-build.json", metadata)
        return metadata




def iris(tc, *args, timeout=120, output=None):
    return run([sys.executable, tc["mosaico"] / "mosaico.py", "iris", *args],
               cwd=tc["mosaico"], env={**os.environ, "IDF_PATH": str(tc["idf"])},
               timeout=timeout, output=output)


def device(tc, requested=None):
    listing = iris(tc, "list", "--details", "--json")
    result = command_json(listing.stdout)
    candidates = [endpoint for endpoint in result.get("endpoints", [])
                  if endpoint.get("present") and endpoint.get("transport_name") == "usb"
                  and endpoint.get("link_role") == "control"
                  and endpoint.get("product") in BOARD["iris"]["usb_products"]]
    if requested:
        candidates = [e for e in candidates if e["endpoint"] == requested]
    if len(candidates) != 1:
        raise SDKError("请用 EM 面连接一台 Vibe Pod。多台设备时请在 CLI 指定 --endpoint。",
                       {"endpoints": [e["endpoint"] for e in candidates]})
    endpoint = candidates[0]["endpoint"]
    status = command_json(iris(tc, "device-status", "--endpoint", endpoint, "--inventory", "--json").stdout)
    info = status.get("device", {})
    contract = BOARD["iris"]
    if not status.get("ok") or (info.get("chip_target"), info.get("board_id"),
            info.get("product_contract"), info.get("recovery_abi")) != (
            BOARD["target"], contract["compatibility_board_id"], contract["product_contract"],
            contract["recovery_abi"]):
        raise SDKError("设备身份或恢复协议与 Vibe Pod V1 SDK 不匹配。")
    return {"endpoint": endpoint, **status}




def install(project, tc, endpoint=None, progress=lambda _: None, *, release=None):
    operation_dir = BUILD_ROOT / "iris-install"
    with build_lock(operation_dir):
        pending = operation_dir / "pending.json"
        if pending.is_file():
            original = read_json(pending)
            raise SDKError(f"项目 {original['project']} 有待核验的安装。请先核对上次安装。", original)
        if release is None:
            progress("构建项目")
            metadata = make_bundle(project, tc)
            return _install(project, tc, endpoint, progress, pending,
                            Path(metadata["bundle"]), metadata["version"])
        # The workbench passes the exact bytes it checked against the release digest.
        with tempfile.TemporaryDirectory(prefix="release-", dir=operation_dir) as snapshot:
            bundle = Path(snapshot) / release["filename"]
            bundle.write_bytes(release["bytes"])
            return _install(project, tc, endpoint, progress, pending, bundle, release["version"])


def _install(project, tc, endpoint, progress, pending, bundle, version):
    progress("核对目标设备")
    before = device(tc, endpoint)
    output = project / "dist/iris-install.log"
    output.parent.mkdir(parents=True, exist_ok=True)
    progress("写入并等待 Vibe Mode 重连")
    raw = iris(tc, "system-update", "--bundle", bundle, "--endpoint", before["endpoint"],
               "--device-id", before["device_id"], "--timeout", 90, "--json", timeout=115, output=output)
    result = command_json(raw.stdout)
    record = (result.get("operation") or {}).get("operation") or (result.get("details") or {}).get("result") or {}
    operation = record.get("operation_id")
    evidence = {"operation_id": operation, "device_id": before["device_id"],
                "endpoint": before["endpoint"], "boot_before": str(before["boot_id"]),
                "project": project.name,
                "log": str(output), "version": version}
    write_json(output.parent / "iris-operation.json", evidence)
    if raw.returncode or not result.get("ok"):
        if operation and record.get("status") in {"running", "queued", "outcome_unknown"}:
            write_json(pending, evidence)
        raise SDKError(result.get("message", "安装仍待设备核验。"), evidence)
    progress("核对新版本和启动状态")
    try:
        after = device(tc, before["endpoint"])
    except SDKError as error:
        write_json(pending, evidence)
        raise SDKError(str(error), evidence) from error
    installed = record.get("result") or {}
    digest = (installed.get("application_validation") or {}).get("expected")
    if (after["device_id"] != before["device_id"] or after["boot_id"] == before["boot_id"]
            or after["device"].get("app_version") != version
            or not installed.get("healthy") or digest != after["device"].get("firmware_sha256")):
        write_json(pending, evidence)
        raise SDKError("写入完成，尚未确认目标版本已启动。", evidence)
    return {**evidence, "boot_after": str(after["boot_id"]), "status": result["status"]}


def reconcile(project, tc):
    evidence = read_json(project / "dist/iris-operation.json")
    operation = evidence.get("operation_id")
    if not isinstance(operation, str) or not OPERATION_ID.fullmatch(operation):
        raise SDKError("当前项目没有可核验的操作 ID。")
    current = device(tc)
    if current["device_id"] != evidence["device_id"]:
        raise SDKError("请连接原安装操作的 Vibe Pod。")
    raw = iris(tc, "operation-status", operation, "--json")
    result = command_json(raw.stdout)
    record = result.get("operation", {})
    if raw.returncode or not record:
        raise SDKError(result.get("message", "安装操作仍无法核对。"), evidence)
    state = record.get("status")
    if state == "succeeded":
        installed = record.get("result") or {}
        digest = (installed.get("application_validation") or {}).get("expected")
        if (not installed.get("healthy") or digest != current["device"].get("firmware_sha256")
                or current["device"].get("app_version") != evidence["version"]):
            raise SDKError("该历史安装已完成，当前设备运行的是另一个镜像。", evidence)
        outcome, reason = "observed_success", "目标镜像与健康安装回执一致。"
    elif state in {"outcome_unknown", "interrupted"}:
        raw = iris(tc, "operation-reconcile", operation, "--json")
        result = command_json(raw.stdout)
        report = result.get("reconciliation", {})
        if raw.returncode or not report:
            raise SDKError(result.get("message", "安装操作仍无法核对。"), evidence)
        outcome, reason = report.get("outcome"), report.get("reason")
    else:
        outcome, reason = state, record.get("error")
    operation_dir = BUILD_ROOT / "iris-install"
    with build_lock(operation_dir):
        pending = operation_dir / "pending.json"
        if (pending.is_file() and read_json(pending).get("operation_id") == operation
                and outcome in {"observed_success", "observed_failure", "failed"}):
            pending.unlink()
    return {"operation_id": operation, "outcome": outcome,
            "reason": reason, "app_version": current["device"].get("app_version"),
            "boot_id": str(current["boot_id"])}


def logs(tc, endpoint=None):
    selected = device(tc, endpoint)
    result = iris(tc, "logs", "--endpoint", selected["endpoint"], "--snapshot")
    if result.returncode:
        raise SDKError(result.stdout)
    return {"logs": result.stdout[-24000:]}


def screenshot(tc, output, endpoint=None):
    selected = device(tc, endpoint)
    output.parent.mkdir(parents=True, exist_ok=True)
    result = iris(tc, "screenshot", output, "--endpoint", selected["endpoint"], "--path", "data", "--json")
    if result.returncode:
        raise SDKError(result.stdout)
    return command_json(result.stdout)


def web_preview(project, tc):
    cfg = project_config(project)
    output = project / "dist" / f"{cfg['name']}-{cfg['version']}.vpplay"
    compiler = shutil.which("emcc")
    if not compiler:
        raise SDKError("请先激活 Emscripten 4.0.23 环境，再生成浏览器预览。")
    checked([tc["assets_python"], SDK / "web/build_preview.py",
             project, output, tc["engine"], "--emcc", compiler])
    return {"path": str(output), "bytes": output.stat().st_size,
            "sha256": hashlib.sha256(output.read_bytes()).hexdigest()}


def package_project(project, tc, *, for_submission=False):
    cfg = project_config(project)
    if (not re.fullmatch(r"[a-z][a-z0-9]*(?:-[a-z0-9]+)*", cfg["name"])
            or not re.fullmatch(r"(?:0|[1-9]\d*)(?:\.(?:0|[1-9]\d*)){2}", cfg["version"])
            or any(int(n) > 65535 for n in cfg["version"].split("."))):
        raise SDKError("发布需要小写短横线项目名和三段数字版本，每段 0 到 65535。")
    cover = project / "dist" / f"{cfg['name']}-{cfg['version']}-cover.png"
    if for_submission and not cover.is_file():
        raise SDKError(f"投稿前请将本版实际画面的方形 PNG 保存为 {cover.name}，放在作品的 dist/ 目录。")
    preview_file = web_preview(project, tc)
    bundle = make_bundle(project, tc, require_cover=for_submission)
    return {"firmware": bundle["bundle"], "firmware_sha256": bundle["sha256"],
            "preview": preview_file["path"], "preview_sha256": preview_file["sha256"]}


def doctor(tc):
    return {"sdk": LOCK["sdk_version"], "board": BOARD, "pins": LOCK["pins"],
            "idf_patch_level": LOCK["idf_patch_level"],
            "local_backports": LOCK["local_backports"],
            "paths": {key: str(value) for key, value in tc.items()}}


def setup_gateway(tc):
    # Keep one upstream Gateway owner across builds, installs, and reconnects.
    path = tc["mosaico"] / ".mosaico.json"
    config = read_json(path)
    workspace = config["workspace"]
    configured = workspace.get("default_project")
    current = tc["mosaico"] / configured if configured else FIRMWARE
    if configured and not (current / "CMakeLists.txt").is_file():
        raise SDKError("Mosaico 默认工程无效，请检查其 .mosaico.json。")
    if not configured:
        workspace["default_project"] = str(FIRMWARE)
        updated = path.with_suffix(".vibepod.tmp")
        write_json(updated, config)
        updated.replace(path)
    return {"gateway_workspace": str(tc["mosaico"]), "default_project": str(current)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--endpoint", help="USB 设备的 Iris 端点")
    commands = parser.add_subparsers(dest="action", required=True)
    for action in ("doctor", "setup-gateway", "device", "logs"):
        commands.add_parser(action)
    commands.add_parser("screenshot").add_argument("output", type=Path)
    for action in ("new", "build", "web-preview", "install", "reconcile"):
        commands.add_parser(action).add_argument("project", type=Path)
    package = commands.add_parser("package")
    package.add_argument("project", type=Path)
    package.add_argument("--for-submission", action="store_true", help="核对投稿封面并将缩略图嵌入设备包")
    sim = commands.add_parser("preview")
    sim.add_argument("project", type=Path)
    sim.add_argument("--replay", type=Path)
    sim.add_argument("--frames", type=int, default=90)
    sim.add_argument("--interactive", action="store_true")
    args = parser.parse_args()
    try:
        if args.action == "new":
            result = new_project(args.project.resolve())
        else:
            tc = toolchain()
            operations = {
                "doctor": lambda: doctor(tc), "setup-gateway": lambda: setup_gateway(tc),
                "device": lambda: device(tc, args.endpoint), "logs": lambda: logs(tc, args.endpoint),
                "screenshot": lambda: screenshot(tc, args.output.resolve(), args.endpoint),
                "preview": lambda: preview(args.project.resolve(), tc, args.frames, args.replay, args.interactive),
                "build": lambda: make_bundle(args.project.resolve(), tc),
                "web-preview": lambda: web_preview(args.project.resolve(), tc),
                "package": lambda: package_project(args.project.resolve(), tc, for_submission=args.for_submission),
                "install": lambda: install(args.project.resolve(), tc, args.endpoint),
                "reconcile": lambda: reconcile(args.project.resolve(), tc),
            }
            result = operations[args.action]()
        print(json.dumps(result, ensure_ascii=False, indent=2))
        return result.get("exit", 0)
    except (SDKError, OSError) as error:
        print(json.dumps({"error": str(error), **getattr(error, "evidence", {})}, ensure_ascii=False), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
