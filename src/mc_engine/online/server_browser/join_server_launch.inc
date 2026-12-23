// --join_server=host[:port][,cruise|race|room:<gamertag>]: the game goes online on that server for this run, as
// --mcla_online_enable=true --mcla_online_server=host:port would, at the command line layer (never written to larecomp.toml, and a
// larecomp.toml line cannot undo it). What the game does about the join once it runs is mc_engine/online/server_browser/join_server.cpp;
// an argument that does not parse changes nothing here (it is reported there, in the log and in logs/join_server.txt).
void LarecompApp::ApplyJoinServerLaunch(rex::SettingsRegistry& settings) {
  namespace cli = larecomp::cli;
  namespace js = larecomp::browser::joinserver;
  const std::optional<std::string> value = cli::LastValueOf(cli_options_, "join_server");
  if (!value) return;
  const js::LaunchSettings plan = js::LaunchSettingsFor(*value);
  if (!plan.accepted) return;
  const js::ParseResult parsed = js::Parse(*value);
  if (!parsed.ok) return;
  const larecomp::online_version::PreflightResult refusal = larecomp::online_version::Preflight(
      [&] {
        return larecomp::relay_info::CachedQueryRange(larecomp::server_alias::DialHost(parsed.target.host), parsed.target.port, 400);
      });
  if (refusal) {
    cli_notes_.push_back(refusal.message);
    return;
  }
  const std::string address = larecomp::server_alias::DialAddress(plan.server);
  // The same two settings typed on the command line lose to it: the join has to go where the argument says.
  if (const auto typed = cli::LastValueOf(cli_options_, "mcla_online_server"); typed && larecomp::server_alias::DialAddress(*typed) != address) {
    cli_notes_.push_back("--mcla_online_server=" + *typed + " is overridden by --join_server (" + address + ")");
  }
  if (const auto typed = cli::LastValueOf(cli_options_, "mcla_online_enable"); typed && *typed != "true") {
    cli_notes_.push_back("--mcla_online_enable=" + *typed + " is overridden by --join_server (online is on for this run)");
  }
  const auto apply = [&](const char* flat_name, const std::string& text) {
    if (auto set = settings.SetText(rex::SettingLayer::kCommandLine, ls::ResolveName(flat_name), text); !set) {
      cli_notes_.push_back(std::string("--join_server: ") + flat_name + " not set: " + set.error().GetDescription());
    }
  };
  apply("mcla_online_server", address);
  apply("mcla_online_enable", plan.enable);
}
