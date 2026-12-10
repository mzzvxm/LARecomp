"""Arm a native-present capture after the Director scene is ready."""

import argparse
import json
import subprocess
import sys
import time
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("scene_tool", type=Path)
    args = parser.parse_args()
    log = args.output / "larecomp.log"
    info = args.output / "director.json"
    if not log.is_file() or not info.is_file():
        print("waiting for game and Director")
        return 0
    text = log.read_text(encoding="utf-8", errors="replace")
    if not all(word in text for word in (
        "[scene] refreshed the environment map after car and streaming readiness",
        "[scene] t=2.", "generated-frame marks enabled",
    )):
        print("waiting for scene readiness, scene frames and XeSS marks")
        return 0
    arm = args.output / "xess-present-capture.arm"
    if arm.exists():
        print("already armed")
        return 0
    wire = json.dumps({"cmd": "input.hold", "args": {"hold_ms": 5000, "rt": 255, "lx": 18000}})
    reply = subprocess.run([sys.executable, "-B", str(args.scene_tool), "cmd", wire,
                            "--attach", str(info), "--json", "--timeout-s", "20"],
                           capture_output=True, text=True, timeout=25, check=False)
    data = json.loads(reply.stdout)
    if reply.returncode or not data.get("ok") or not data.get("result", {}).get("accepted"):
        raise RuntimeError(f"driving input refused: {reply.stdout} {reply.stderr}")
    time.sleep(1)
    arm.write_text("capture", encoding="utf-8")
    print(f"armed: {arm}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
