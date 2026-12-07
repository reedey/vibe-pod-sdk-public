"""Build the published starter from this checkout, without a device or platform account."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from zipfile import ZipFile


SDK = Path(__file__).resolve().parents[1]


def smoke(directory):
    env = {**os.environ, "VIBEPOD_BUILD_ROOT": str(directory / "build")}
    project = directory / "starter-smoke"

    def run(*args, check=True):
        return subprocess.run([sys.executable, SDK / "sdk.py", *args], cwd=directory,
                              env=env, text=True, stdout=subprocess.PIPE,
                              stderr=None if check else subprocess.PIPE, check=check)

    run("doctor")
    run("new", project)
    replay = directory / "tap.json"
    replay.write_text(json.dumps([{"frame": 1, "type": "tap", "x": 87, "y": 143}]))
    state = json.loads(run("preview", project, "--frames", "30", "--replay", replay.name).stdout)["result"]
    assert (state["width"], state["height"], state["frames"]) == (460, 460, 30)
    assert (state["x"], state["y"], state["pressed"]) == (87, 143, False)
    dist = project / "dist"
    dist.mkdir()
    # A local build may omit a cover. A submission needs this version's actual frame.
    missing = run("package", project, "--for-submission", check=False)
    release = "starter-smoke-0.1.0"
    assert missing.returncode == 1 and f"{release}-cover.png" in json.loads(missing.stderr)["error"]
    shutil.copyfile(state["frame"], dist / f"{release}-cover.png")
    result = json.loads(run("package", project, "--for-submission").stdout)
    for name, extension in (("firmware", "irisfw"), ("preview", "vpplay")):
        artifact = dist / f"{release}.{extension}"
        assert artifact == Path(result[name])
        assert hashlib.sha256(artifact.read_bytes()).hexdigest() == result[name + "_sha256"]
    with ZipFile(result["firmware"]) as bundle:
        manifest = json.loads(bundle.read("manifest.json"))
        assert manifest["release"] == release
        assert b"VPC1" in bundle.getinfo("manifest.json").extra
        assert any(component["kind"] == "application" for component in manifest["components"])
        for component in manifest["components"]:
            assert hashlib.sha256(bundle.read(component["file"])).hexdigest() == component["sha256"]
    print(json.dumps({"frames": state["frames"], "screen": [state["width"], state["height"]],
                      "firmware_sha256": result["firmware_sha256"],
                      "preview_sha256": result["preview_sha256"]}, indent=2))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="vibepod-starter-") as stage:
        smoke(Path(stage).resolve())
