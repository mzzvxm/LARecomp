// Standalone, from this folder: clang++ -std=c++20 -pthread relay_state_test.cpp
// ../../../../thirdparty/monocypher/monocypher.c -o relay_state_test
// On Windows link ws2_32 instead of -pthread.
#define main larecomp_relay_program_main
#include "relay_server.cpp"
#undef main
#include "../test_log_capture.h"

int main() {
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) { std::printf("FAIL: %s\n", name); ++failures; }
  };
  const fs::path dir = fs::temp_directory_path() /
      ("larecomp_relay_state_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  g_state_path = (dir / "relay_state.txt").string();
  bool loaded = false;
  uint32_t next = 0;
  check(LoadState(&loaded, &next) && !loaded && next == kVipFirst, "new relay starts at first address");
  fs::create_directory(g_state_path + ".tmp");
  check(!PrepareState(&loaded, &next), "relay refuses startup when state cannot be saved");
  fs::remove(g_state_path + ".tmp");
  check(PrepareState(&loaded, &next) && !loaded && next == kVipFirst,
        "relay starts when its state can be saved");
  fs::remove(g_state_path);
  std::ofstream(g_state_path, std::ios::binary) << "next_vip 167772163\n";
  check(LoadState(&loaded, &next) && loaded && next == kVipFirst + 1,
        "load relay state in the existing text format");
  fs::remove(g_state_path);
  check(SaveState(kVipFirst + 1) && SaveState(kVipFirst + 2), "two state saves succeed");
  fs::create_directory(g_state_path + ".tmp");
  check(!SaveState(kVipFirst + 3), "failed relay state save reports failure");
  fs::remove(g_state_path + ".tmp");
  check(LoadState(&loaded, &next) && loaded && next == kVipFirst + 2,
        "failed relay state save leaves the previous value");
  std::ofstream(g_state_path, std::ios::trunc) << "damaged";
  check(LoadState(&loaded, &next) && loaded && next == kVipFirst + 1,
        "damaged relay state restores the backup");
  std::ofstream(g_state_path, std::ios::trunc) << "damaged";
  std::ofstream(g_state_path + ".bak", std::ios::trunc) << "damaged";
  check(!LoadState(&loaded, &next), "two damaged relay state files prevent startup");
  {
    uint32_t first = 0, last = 0;
    check(ParseVipRange("10.20.0.2 10.20.255.254", &first, &last) && first == 0x0A140002u &&
              last == 0x0A14FFFEu,
          "parse vip_range with a space");
    check(ParseVipRange("10.20.0.2, 10.20.255.254", &first, &last) &&
              ParseVipRange("10.20.0.2-10.20.255.254", &first, &last) &&
              ParseVipRange("10.20.0.2..10.20.255.254", &first, &last),
          "parse vip_range separators");
    check(!ParseVipRange("10.20.10.2 10.20.0.2", &first, &last) &&
              !ParseVipRange("192.168.0.2 192.168.0.9", &first, &last) &&
              !ParseVipRange("10.20.0.2", &first, &last),
          "reject invalid vip_range");
    check(ParseVipRange("10.20.0.2 10.20.255.254", &first, &last), "set test vip_range");
    g_vip_first = first;
    g_vip_last = last;
    fs::remove(g_state_path);
    fs::remove(g_state_path + ".bak");
    {
      std::ofstream out(g_state_path, std::ios::binary);
      out << "next_vip " << 0x0A150002u << "\n";  // 10.21.0.2, inside 10/8 but outside the range
    }
    check(!LoadState(&loaded, &next) && !PrepareState(&loaded, &next),
          "state outside vip_range is refused");
    {
      std::ofstream out(g_state_path, std::ios::binary | std::ios::trunc);
      out << "next_vip " << 0x0A140506u << "\n";  // 10.20.5.6
    }
    check(LoadState(&loaded, &next) && loaded && next == 0x0A140506u,
          "state inside vip_range loads");
    {
      const VipBlock b1 = PlanVipBlock(0x0A140002u);
      check(b1.start == 0x0A140002u && b1.end == 0x0A140101u && b1.after == 0x0A140102u,
            "vip block reserves 256 addresses");
      const VipBlock b2 = PlanVipBlock(b1.after);
      check(b2.start == 0x0A140102u && b2.end == 0x0A140201u && b2.after == 0x0A140202u,
            "vip blocks advance in order");
      const VipBlock wrap = PlanVipBlock(0x0A14FF00u);
      check(wrap.end == 0x0A14FFFEu && wrap.after == 0x0A140002u,
            "vip block wraps at the end of the range");
    }
    g_vip_first = kVipFirst;
    g_vip_last = kVipLast;
  }
  {
    Bucket b;
    check(b.TakeCopies(10, 1000, 4), "budget charges one token per copy");
    check(!b.TakeCopies(10, 1000, 7), "budget refuses more copies than tokens left");
    check(b.TakeCopies(10, 1000, 6), "budget charges exactly the remaining copies");
    check(!b.TakeCopies(10, 1000, 1), "budget is empty after copies are charged");
    Bucket cap;
    check(cap.TakeCopies(10, 1000, 25), "bucket holds one packet larger than its limit");
    check(!cap.TakeCopies(10, 1000, 25), "bucket refuses a second oversized packet");
    Bucket staged;
    check(staged.TakeCopies(10, 1000, 1), "precharge takes the base token");
    check(staged.TakeRemainingCopies(10, 1000, 30), "oversized remaining copies carry debt once");
    check(!staged.TakeCopies(10, 1000, 1), "debt blocks the next packet");
    Bucket rem_ok;
    check(rem_ok.TakeCopies(10, 1000, 1) && rem_ok.TakeRemainingCopies(10, 1000, 5),
          "remaining copies succeed with enough tokens");
    Bucket rem_fail;
    check(rem_fail.TakeCopies(10, 1000, 6) && !rem_fail.TakeRemainingCopies(10, 1000, 5),
          "remaining copies fail with too few tokens");
    check(!rem_fail.TakeCopies(10, 1000, 1), "failed remaining copies carry debt");
  }
  {
    auto write_text = [](const fs::path& p, const std::string& text) {
      fs::create_directories(p.parent_path());
      std::ofstream out(p, std::ios::binary | std::ios::trunc);
      out << text;
    };
    auto reset_config = [&] {
      g_have_applied_config = false;
      g_toml_configured = false;
      g_last_config_error.clear();
      g_last_seen_sig = ReloadSignature{};
      g_have_last_seen_sig = false;
      g_last_warned_sig = ReloadSignature{};
      g_have_warned_sig = false;
      g_icon_file = "relay_icon.png";
      g_identity_names_raw.clear();
      g_server_name.clear();
      g_ident = Identity{};
      g_icon.clear();
      g_icon_crc = 0;
      g_log_full_addresses.store(false);
      g_http_per_ip = 16;
      g_vip_first = kVipFirst;
      g_vip_last = kVipLast;
    };
    // The production relay's server.toml and state file shapes.
    const fs::path prod = dir / "prod";
    write_text(prod / "server.toml",
               "name = \"Example Relay\"\n"
               "description = \"Example description\"\n"
               "region = \"EU\"\n"
               "tags = \"Example, Tags\"\n"
               "icon = \"relay-icon.png\"\n"
               "\n"
               "# Public address: players reach this relay here.\n"
               "public_address = \"203.0.113.10:443\"\n"
               "\n"
               "# Master server for the server list (port 31003).\n"
               "master = \"198.51.100.20:31003\"\n"
               "\n"
               "# Nick check: gamertags must be proved on the master above\n"
               "# (key from http://198.51.100.20:31003/identity/v1/pubkey).\n"
               "identity_master_key = \"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"\n"
               "identity_grace_sec = 20\n");
    write_text(prod / "relay_state.txt", "next_vip 167773000\n");
    reset_config();
    g_dir = prod.string() + "/";
    check(LoadIdentity(true), "production server.toml shape loads");
    check(g_server_name == "Example Relay" && g_ident.description == "Example description" &&
              g_ident.region == "EU" && g_ident.tags == "Example, Tags",
          "production server.toml fields load");
    check(g_ident.public_host == "203.0.113.10" && g_ident.public_port == 443 &&
              g_ident.master_host == "198.51.100.20" && g_ident.master_port == 31003,
          "production addresses load");
    check(g_ident.id_enforce && g_ident.id_grace_sec == 20 && g_icon_file == "relay-icon.png",
          "production nick check and icon name load");
    check(g_ident.id_master_host == "198.51.100.20" && g_ident.id_master_port == 31003,
          "production identity master falls back to master");
    g_state_path = (prod / "relay_state.txt").string();
    loaded = false;
    next = 0;
    check(PrepareState(&loaded, &next) && loaded && next == 167773000u,
          "production state file loads unchanged");

    // Old reader's lenient lines and clamped numbers are accepted at start.
    const fs::path lenient = dir / "lenient";
    write_text(lenient / "server.toml",
               "[section]\n"
               "empty_key =\n"
               "name = \"first\"\n"
               "name = \"second\" trailing text\n"
               "http_per_ip = 99\n"
               "identity_grace_sec = 999\n"
               "limit_peer_pps = -5\n"
               "limit_discovery_pps = 99999999\n"
               "public_http_port = 99999\n"
               "drain_max_sec = 0\n"
               "max_peers_per_ip = 0\n"
               "description = \"kept\"\n");
    reset_config();
    g_dir = lenient.string() + "/";
    check(LoadIdentity(true), "lenient old server.toml loads at start");
    check(g_server_name == "second", "duplicate keys last wins and trailing text is ignored");
    check(g_http_per_ip == 16, "invalid http_per_ip falls back to 16");
    check(g_ident.id_grace_sec == 120 && g_ident.limit_peer_pps == 0 &&
              g_ident.limit_discovery_pps == 10000000 && g_ident.public_http_port == 0,
          "out-of-range numbers are clamped");
    check(g_ident.description == "kept" && g_ident.drain_max_sec == 4 * 3600 &&
              g_ident.max_peers_per_ip == 1,
          "empty key lines, sections and zero drain deadline are accepted");

    const fs::path empty = dir / "empty";
    write_text(empty / "server.toml", "");
    reset_config();
    g_dir = empty.string() + "/";
    check(LoadIdentity(true) && g_server_name.empty() && g_ident.id_grace_sec == 20,
          "empty server.toml is accepted at start");

    const fs::path badcap = dir / "badcap";
    write_text(badcap / "server.toml", "max_peers_per_ip = \"abc\"\n");
    reset_config();
    g_dir = badcap.string() + "/";
    check(LoadIdentity(true) && g_ident.max_peers_per_ip == 128,
          "non-numeric max_peers_per_ip keeps the default");

    const fs::path badkey = dir / "badkey";
    write_text(badkey / "server.toml", "identity_master_key = \"zzzz\"\n");
    reset_config();
    g_dir = badkey.string() + "/";
    const fs::path badkey_log = dir / "badkey.log";
    {
      TestLogCapture capture(badkey_log);
      check(!LoadIdentity(true), "malformed identity_master_key refuses start");
      const std::string log = capture.Finish();
      check(log.find("ERROR server.toml: identity_master_key must be 64 hex digits") != std::string::npos &&
                log.find("refusing to start") != std::string::npos,
            "malformed identity_master_key refusal names the reason");
    }

    const std::string key64(64, 'a');
    const fs::path wr = dir / "warn";
    write_text(wr / "server.toml", "name = \"W\"\nidentity_master_key = \"" + key64 + "\"\n");
    reset_config();
    g_dir = wr.string() + "/";
    check(LoadIdentity(true), "warning fixture starts");
    write_text(wr / "server.toml", "http_per_ip = 99\nvip_range = \"bad\"\n");
    check(LoadIdentity(false), "changed invalid config polls");
    const fs::path warn_log = dir / "warn-reload.log";
    {
      TestLogCapture capture(warn_log);
      for (int i = 0; i < 5; ++i) check(!LoadIdentity(false), "changed invalid config stays error");
      const std::string log = capture.Finish();
      size_t count = 0, pos = 0;
      const std::string needle = "WARNING server.toml: invalid http_per_ip";
      while ((pos = log.find(needle, pos)) != std::string::npos) {
        ++count;
        ++pos;
      }
      check(count == 1, "changed config warning is logged once per file signature");
      check(log.find("identity_master_key omitted") == std::string::npos,
            "no false omitted-key warning while another field is invalid");
    }

    // Reload: wait for a settled file, keep omitted fields, reject broken ones.
    const fs::path rel = dir / "reload";
    write_text(rel / "server.toml",
               "name = \"A\"\n"
               "description = \"D\"\n"
               "region = \"R\"\n"
               "tags = \"T\"\n"
               "master = \"master.example:31003\"\n"
               "public_address = \"relay.example:443\"\n"
               "public_http_port = 444\n"
               "mods_dir = \"modsA\"\n"
               "limit_peer_pps = 123\n"
               "identity_master_key = \"" + key64 + "\"\n"
               "identity_grace_sec = 7\n"
               "drain_max_sec = 30\n");
    reset_config();
    g_dir = rel.string() + "/";
    check(LoadIdentity(true) && g_server_name == "A" && g_ident.id_enforce, "reload fixture starts");
    write_text(rel / "server.toml", "name = \"B\"\n");
    check(LoadIdentity(false), "changed server.toml is accepted for polling");
    check(g_server_name == "A", "reload waits for the file to settle");
    check(LoadIdentity(false) && g_server_name == "B", "settled reload applies the new name");
    check(g_ident.description == "D" && g_ident.region == "R" && g_ident.tags == "T" &&
              g_ident.master_host == "master.example" && g_ident.master_port == 31003 &&
              g_ident.public_http_port == 444 && g_ident.mods_dir == "modsA" &&
              g_ident.limit_peer_pps == 123 && g_ident.id_grace_sec == 7 &&
              g_ident.drain_max_sec == 30 && g_ident.id_enforce,
          "omitted fields keep their values on reload");
    write_text(rel / "server.toml", "master = \"newmaster.example:31004\"\n");
    check(LoadIdentity(false) && LoadIdentity(false), "master reload settles");
    check(g_ident.master_host == "newmaster.example" && g_ident.master_port == 31004 &&
              g_ident.id_master_host == "newmaster.example" && g_ident.id_master_port == 31004,
          "identity master follows master when identity_master is absent");
    write_text(rel / "server.toml", "http_per_ip = 99\n");
    check(LoadIdentity(false), "clamped reload change polls");
    const fs::path reload_log = dir / "reload-warn.log";
    {
      TestLogCapture capture(reload_log);
      check(LoadIdentity(false), "clamped reload change settles");
      const std::string log = capture.Finish();
      check(log.find("WARNING server.toml: invalid http_per_ip") != std::string::npos,
            "reload warnings are logged when a changed config applies");
    }
    check(g_http_per_ip == 16, "clamped reload value is applied");
    write_text(rel / "server.toml", "name = \"Cut\"\ndescription = \"Partial\"\n");
    check(LoadIdentity(false) && LoadIdentity(false), "truncated line-boundary reload settles");
    check(g_server_name == "Cut" && g_ident.description == "Partial" &&
              g_ident.region == "R" && g_ident.tags == "T" &&
              g_ident.master_host == "newmaster.example" && g_ident.master_port == 31004 &&
              g_ident.id_master_host == "newmaster.example" && g_ident.id_master_port == 31004 &&
              g_ident.public_http_port == 444 &&
              g_ident.mods_dir == "modsA" && g_ident.id_enforce,
          "half-written line-boundary reload does not reset omitted fields");
    write_text(rel / "server.toml", "name = \"Bad");
    check(LoadIdentity(false) && !LoadIdentity(false), "unterminated reload is refused");
    check(g_server_name == "Cut" && g_ident.description == "Partial" && g_ident.region == "R" &&
              g_ident.id_enforce,
          "malformed reload keeps the last good settings");
    fs::remove(rel / "server.toml");
    check(!LoadIdentity(false) && g_server_name == "Cut" && g_ident.id_enforce,
          "missing server.toml keeps the last good settings");

    const fs::path nk = dir / "nick";
    write_text(nk / "server.toml",
               "name = \"On\"\ndescription = \"Keep\"\nidentity_master_key = \"" + key64 + "\"\n");
    reset_config();
    g_dir = nk.string() + "/";
    check(LoadIdentity(true) && g_ident.id_enforce, "nick fixture starts");
    write_text(nk / "server.toml", "name = \"Missing\"\ndescription = \"Keep\"\n");
    check(LoadIdentity(false) && LoadIdentity(false), "missing key on reload settles");
    check(g_server_name == "Missing" && g_ident.id_enforce && g_ident.description == "Keep",
          "missing key on reload keeps the previous key and other fields");
    write_text(nk / "server.toml", "name = \"Off\"\nidentity_master_key = \"\"\n");
    check(LoadIdentity(false) && LoadIdentity(false), "explicit empty key settles");
    check(g_server_name == "Off" && !g_ident.id_enforce && g_ident.description == "Keep",
          "explicit empty key turns the check off and keeps omitted fields");
    g_state_path.clear();
    reset_config();
  }
  fs::remove_all(dir);
  std::printf("relay state durability: %d failure(s)\n", failures);
  return failures ? 1 : 0;
}
