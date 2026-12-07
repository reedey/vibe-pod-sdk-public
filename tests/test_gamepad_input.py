"""Exercise production Joy-Con and BLE mappings on a host with a C++ compiler."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


class GamepadInputTest(unittest.TestCase):
    def test_host_decoders(self):
        tests = Path(__file__).resolve().parent
        board = tests.parent / "board/ports/vibe_pod_board"
        hid = board / "third_party/HIDDataInterpreter"
        flags = []
        if sys.platform == "darwin" and "CXX" not in os.environ:
            sdk = subprocess.check_output(["xcrun", "--show-sdk-path"], text=True).strip()
            headers = Path(sdk) / "usr/include/c++/v1"
            if headers.is_dir():
                flags.extend(["-isystem", headers])
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / "gamepad_input"
            subprocess.run([
                os.environ.get("CXX", "c++"), *flags, "-std=c++17", "-I", board, "-I", board / "include",
                "-I", hid, tests / "gamepad_input_host.cpp", board / "vibe_pod_gamepad_decode.cpp",
                *sorted(hid.glob("*.cpp")), "-o", binary,
            ], check=True)
            subprocess.run([binary], check=True)


if __name__ == "__main__":
    unittest.main()
