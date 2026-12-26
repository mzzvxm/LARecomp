"""Compile the dialog callbacks with fake tabs and a pending rejoin."""
from pathlib import Path
import subprocess
import tempfile
import sys

here = Path(__file__).parent
browser = (here / "server_browser/browser_ui.cpp").read_text(encoding="utf8")


def body(source, signature, end="\n    }"):
    return source.split(signature + " {", 1)[1].split(end, 1)[0]


hub = (here.parent / "ui/hub.h").read_text(encoding="utf8")
code = """
#include <chrono>
#define LARECOMP_APP_INFO(...)
namespace tabs {
""" + hub[hub.index("enum Tab"):hub.index("// Same size")] + """
int open = -1;
template<Tab tab> void add() {
    Register(tab, {[] { open = tab; }, [] { open = -1; }, [] { return open == tab; }});
}
}

#include <atomic>
#include <cassert>
namespace larecomp { bool online; bool OnlineEnabled() { return online; } }
bool list, details;
void servers() {
""" + body(browser, "void DrawServerList()", "std::vector") + """
    list = true;
}
void selection() {
""" + body(browser, "void DrawDetails()", "const br::ServerView") + """
    details = true;
}
namespace hub {
enum { kServers, kFriends, kProfile, kMods };
int current = -1;
void Show(int tab) { current = tab; }
}
std::atomic<bool> g_open, g_mod_open, g_open_asked;
bool FriendsCapturesInput() { return hub::current == hub::kFriends; }
bool ModBrowserCapturesInput() { return false; }
bool IdentityCapturesInput() { return false; }
bool VehicleRenameCapturesInput() { return false; }
bool ChatCapturesInput() { return false; }
bool DecalsCapturesInput() { return false; }
enum class Page { kManage };
void Open_(Page = Page::kManage) {}
void Close_() {}
bool ServerBrowserCapturesInput() {
""" + body(browser, "bool ServerBrowserCapturesInput()", "\n}") + """
}
namespace br { bool WorldReady() { return true; } }
namespace Clock { int now() { return 0; } }
bool SystemLinkOnlineConnected() { return true; }
struct Pending { bool valid() { return true; } } pending_;
int pending_until_ = 1;
bool pending_opened_ = false;
void draw() {
""" + body(browser, "void OnDraw(ImGuiIO& io) override", "DrawJoinStrip(io);") + """
}
int main() {
    {
        using namespace tabs;
        add<kServers>();
        add<kFriends>();
        add<kProfile>();
        Toggle();
        assert(OpenTab() == kServers);
        Show(kMods);
        assert(OpenTab() == kServers);
        assert(NextTab(kServers, -1) == kProfile && NextTab(kProfile, 1) == kServers);
        Toggle();
        assert(OpenTab() == -1);
        Get().last = kMods;
        Toggle();
        assert(OpenTab() == kServers);
        add<kMods>();
        assert(NextTab(kServers, -1) == kMods && NextTab(kProfile, 1) == kMods);
        Show(kMods);
        assert(OpenTab() == kMods);
    }
    servers();
    selection();
    assert(!list && !details);
    larecomp::online = true;
    servers();
    selection();
    assert(list && details);
    assert(!ServerBrowserCapturesInput());
    hub::Show(hub::kFriends);
    assert(ServerBrowserCapturesInput());
    draw();
    assert(hub::current == hub::kServers);
    hub::Show(hub::kMods);
    g_open_asked = true;
    draw();
    assert(hub::current == hub::kServers);
"""
for tab, source in [("kServers", browser),
                    ("kProfile", (here / "identity/identity_ui.cpp").read_text(encoding="utf8")),
                    ("kMods", (here.parent / "modloader/modsbrowser/mod_browser_ui.cpp").read_text(encoding="utf8"))]:
    code += "hub::Show(hub::kFriends);\n" + body(source, "void Toggle()")
    code += f"\nassert(hub::current == hub::{tab});\n"
code += "}"
if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / "test.cpp"
        source.write_text(code, encoding="utf8", newline="\n")
        exe = Path(folder) / "test.exe"
        subprocess.run([sys.argv[1] if len(sys.argv) > 1 else "clang++", "-std=c++20", source, "-o", exe], check=True)
        subprocess.run([exe], check=True)
