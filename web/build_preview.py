"""Package a Vibe Pod project for an offline browser preview."""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HOST_SOURCES = (
    "host/host_module_bridge.c", "host/host_video_backend.c", "host/host_clock.c",
    "host/host_asset_runtime.c", "src/runtime/raylib_lite_raylib_port.c",
    "src/renderer/raylib_lite_renderer.c", "src/renderer/raylib_lite_renderer_raylib.c",
    "src/renderer/raylib_lite_rgb565.c", "src/renderer/raylib_lite_raylib_impl.c",
    "src/renderer/raylib_lite_tilemap.c", "src/fx/raylib_lite_fx.c",
)
HOST_INCLUDES = (
    "host/include", "host", "examples/common_components/examples_common/include",
    "include/raylib_lite", "compat/raylib/include",
)
BOARD_INCLUDE = Path(__file__).resolve().parents[1] / "board/ports/vibe_pod_board/include"
EXPORTS = (
    "_vp_init", "_vp_width", "_vp_height", "_vp_tick_hz", "_vp_input", "_vp_update",
    "_vp_render", "_vp_state",
)


def build_author_preview(project, output, engine, compiler):
    """Package the authored game and its Host player into one offline browser preview."""
    import html
    from run_game import prepare_project_assets

    manifest = json.loads((project / "game.sim.json").read_text())
    site = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory(prefix="vibepod-preview-") as directory:
        stage = Path(directory)
        if (project / "assets_src").is_dir():
            shutil.copytree(project / "assets_src", stage / "assets_src")
            prepare_project_assets(stage)
        generated = stage / "assets/generated"
        command = [compiler, "-O3", "-std=c11", "-DRAYLIB_LITE_HOST_SIMULATION=1",
                   *(project / name for name in manifest["sources"]),
                   *(engine / name for name in HOST_SOURCES), site / "simulator_bridge.c",
                   *(f"-I{engine / name}" for name in HOST_INCLUDES),
                   f"-I{BOARD_INCLUDE}", f"-I{project / 'main'}", f"-I{generated}",
                   "--no-entry", "-sMODULARIZE=1",
                   "-sEXPORT_NAME=createVibeGame", "-sENVIRONMENT=web", "-sSINGLE_FILE=1", "-sSINGLE_FILE_BINARY_ENCODE=0",
                   "-sDYNAMIC_EXECUTION=0", "-sEXPORTED_FUNCTIONS=" + json.dumps(EXPORTS),
                   '-sEXPORTED_RUNTIME_METHODS=["UTF8ToString","HEAPU16"]']
        for asset in sorted(generated.rglob("*")):
            if asset.is_file() and asset.suffix not in {".json", ".h", ".sha256"}:
                command.extend(["--embed-file", f"{asset}@/assets/{asset.relative_to(generated)}"])
        glue = stage / "engine.js"
        subprocess.run([*command, "-o", glue], check=True)
        player = (site / "player.mjs").read_text(encoding="utf-8")
        cfg = json.loads((project / "vibepod.json").read_text())
        title = html.escape(cfg["name"] + " " + cfg["version"])
        keyboard = (' data-keyboard-profile="vibepod-gamepad-v1"'
                    if manifest.get("keyboardProfile") == "vibepod-gamepad-v1" else "")
        script = (glue.read_text() + "\n" + player).replace("</script", "<\\/script")
        sampling = "pixelated" if cfg.get("presentation", {}).get("filter") == "nearest" else "auto"
        page = f"""<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>{title}</title>
<style>body{{margin:1em auto;max-width:38rem;background:#15212b;color:#e8edf2;font:16px system-ui}}
canvas{{display:block;width:min(100%,72vh);margin:auto;image-rendering:{sampling};touch-action:none}}
button{{min-height:44px;padding:0 1em}}pre{{white-space:pre-wrap;overflow-wrap:anywhere}}</style>
<h1>{title}</h1><canvas id="screen"{keyboard} tabindex="0" aria-label="游戏画面"></canvas>
<p id="stats" role="status">准备试玩</p><button id="pause" disabled>暂停</button>
<button id="step" disabled>单步</button><button id="reset" disabled>重置</button>
<details><summary>调试状态</summary><pre id="state"></pre></details><script type="module">{script}</script></html>"""
        data = page.encode()
        if len(data) > 8 * 1024 * 1024:
            raise ValueError("预览超过平台 8 MiB 上限。")
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_bytes(data)


if __name__ == "__main__":
    import argparse
    parser = argparse.ArgumentParser()
    for name in ("project", "output", "engine"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--emcc", default="emcc")
    args = parser.parse_args()
    sys.path.insert(0, str(args.engine / "host"))
    build_author_preview(args.project, args.output, args.engine, args.emcc)
