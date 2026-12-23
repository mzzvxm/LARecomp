void ReadArgument() {
    g_phase = Phase::kOff;
    const std::string text = larecomp::cvar::GetFlagByName("join_server");
    const bool from_command_line =
        larecomp::cvar::GetFlagSource("join_server") == larecomp::cvar::Source::kCommandLine;
    const js::StartPlan plan = js::PlanStart(text, from_command_line);
    if (plan.action == js::StartAction::kNone) {
        // No join this run: a status file of an earlier run is not this run's answer.
        std::error_code ec;
        std::filesystem::remove(StatusPath(), ec);
        return;
    }
    if (plan.action == js::StartAction::kIgnoredSource) {
        LARECOMP_APP_WARN("[join_server] ignored: --join_server is a command line option, larecomp.toml and the environment do not take it");
        std::error_code ec;
        std::filesystem::remove(StatusPath(), ec);
        return;
    }
    g_started = Clock::now();
    if (plan.action == js::StartAction::kBadArgument) {
        LARECOMP_APP_WARN("[join_server] --join_server=\"{}\" is not valid: {}", text, plan.parsed.error);
        FailWith(js::reason::kBadArgument, plan.parsed.error);
        return;
    }
    g_target = plan.parsed.target;
    {
        const larecomp::online_version::PreflightResult refusal = larecomp::online_version::Preflight(
            [&] { return larecomp::relay_info::CachedQueryRange(larecomp::server_alias::DialHost(g_target.host), g_target.port, 400); });
        if (refusal) {
            LARECOMP_APP_WARN("[join_server] --join_server=\"{}\": {}", text,
                              refusal.message);
            FailWith(refusal.reason);
            return;
        }
    }
    g_phase = Phase::kWaitCity;
    SetState(js::State::kWaiting, "",
             "Waiting for you to press Start and the game to reach the city, to join: " + js::Describe(g_target) + " (up to " +
                 std::to_string(std::chrono::duration_cast<std::chrono::minutes>(kCityWait).count()) + " minutes).");
}
