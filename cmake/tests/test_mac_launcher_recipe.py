"""Check that the launcher recipe selects the game's Mac build preset."""
import json
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class MacLauncherRecipeTest(unittest.TestCase):
    def test_mac_preset_exists_and_codegen_keeps_its_fixed_input(self):
        recipe = json.loads((ROOT / "launcher-recipe.json").read_text(encoding="utf-8"))
        presets = json.loads((ROOT / "CMakePresets.json").read_text(encoding="utf-8"))
        name = recipe["presets"]["macos"]
        self.assertEqual(name, "mac-arm64-release")
        self.assertIn(name, [entry["name"] for entry in presets["configurePresets"]])
        self.assertEqual(recipe["codegen"]["place"]["default.xex"],
                         "out/build/win-amd64-release/assets/default.xex")


if __name__ == "__main__":
    unittest.main()
