"""The XeSS reason facts must describe what producers and shared rules use."""
import json
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
CASES = (
    ("features.upscalers.xess_reason", "src/gpu/gpu.h", "XeSSSrReasonText"),
    ("features.frame_generation.xess_reason", "src/gpu/fg_xess_status.h", "XessFgReasonText"),
    ("features.latency.xell_reason", "src/gpu/latency_xell_status.h", "XellReasonText"),
)


class XeSSReasonFactsTest(unittest.TestCase):
    def test_dictionary_covers_producer_and_rule_values(self):
        dictionary = json.loads((ROOT / "documentation/contract/fact-dictionary.json").read_text(encoding="utf-8"))
        rules = (ROOT / "src/settings/ui_rules.toml").read_text(encoding="utf-8")
        for fact, source, function in CASES:
            with self.subTest(fact=fact):
                text = (ROOT / source).read_text(encoding="utf-8")
                body = text.split(function + "(", 1)[1].split("\n}", 1)[0]
                produced = set(re.findall(r'return "([^"]*)";', body))
                self.assertTrue(produced)
                allowed = set(dictionary["facts"][fact]["enum"])
                self.assertEqual(produced, allowed)
                compared = set(re.findall(re.escape(fact) + r" == '([^']*)'", rules))
                self.assertLessEqual(compared, allowed)


if __name__ == "__main__":
    unittest.main()
