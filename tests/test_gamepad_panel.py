"""Run the real modal input code with a controlled radio and with the preview adapter."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


class GamepadPanelTest(unittest.TestCase):
    @unittest.skipUnless(os.getenv("VIBEPOD_RAYLIB"), "load the pinned Raylib Lite toolchain")
    def test_actions_and_input_capture(self):
        tests = Path(__file__).resolve().parent
        sdk = tests.parent
        board = sdk / "board"
        engine = Path(os.environ["VIBEPOD_RAYLIB"])
        includes = [board / "ports/vibe_pod_board/include", engine / "compat/raylib/include",
                    engine / "examples/common_components/examples_common/include",
                    engine / "host/include", engine / "include/raylib_lite"]
        with tempfile.TemporaryDirectory() as directory:
            temp = Path(directory)
            (temp / "sdkconfig.h").write_text("#define CONFIG_BT_HID_HOST_ENABLED 1\n")
            for profile in ("preview", "device"):
                with self.subTest(profile=profile):
                    args = [os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror"]
                    if profile == "device":
                        args.extend(["-DESP_PLATFORM=1", "-I", temp])
                    for path in includes:
                        args.extend(["-I", path])
                    binary = temp / profile
                    subprocess.run([*args, tests / "gamepad_panel_input.c", "-o", binary], check=True)
                    subprocess.run([binary], check=True)


if __name__ == "__main__":
    unittest.main()
