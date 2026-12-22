"""Player help should still work after rebinding the online window."""
from pathlib import Path
import re

online = Path(__file__).parent
settings = online.parents[1] / "settings"
for path in [online / "friends/friends_ui.cpp", online / "identity/identity_ui.cpp",
             online / "online_tool/README.md", online / "online_tool/README-identity.md",
             settings / "generated/settings_multiplayer.h", settings / "launcher_rows.toml"]:
    for line in path.read_text(encoding="utf8").splitlines():
        if not line.lstrip().startswith("//") and re.search(r"\bF[568]\b", line):
            raise AssertionError(f"{path.name} still names a shortcut: {line}")
