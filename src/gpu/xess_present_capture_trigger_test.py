import json
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import xess_present_capture_trigger as trigger


class TriggerTest(unittest.TestCase):
    def test_waits_for_scene_and_drives_once_before_arming(self):
        with tempfile.TemporaryDirectory() as folder:
            output = Path(folder)
            (output / "director.json").write_text("{}")
            log = output / "larecomp.log"
            log.write_text("ENTERNORMAL\ngenerated-frame marks enabled\n")
            argv = ["trigger", str(output), "director.py"]
            result = SimpleNamespace(returncode=0, stdout=json.dumps({
                "ok": True, "result": {"accepted": True},
            }), stderr="")
            with patch.object(sys, "argv", argv), patch.object(trigger.subprocess, "run", return_value=result) as run, \
                    patch.object(trigger.time, "sleep"):
                self.assertEqual(trigger.main(), 0)
                self.assertFalse((output / "xess-present-capture.arm").exists())
                run.assert_not_called()
                log.write_text(log.read_text() + "[scene] refreshed the environment map after car and streaming readiness\n")
                self.assertEqual(trigger.main(), 0)
                run.assert_not_called()
                log.write_text(log.read_text() + "[scene] t=2.03 state\n")
                self.assertEqual(trigger.main(), 0)
                self.assertTrue((output / "xess-present-capture.arm").is_file())
                self.assertEqual(trigger.main(), 0)
                run.assert_called_once()


if __name__ == "__main__":
    unittest.main()
