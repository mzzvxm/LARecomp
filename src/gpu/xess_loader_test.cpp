#include "xess_loader.h"

#include <cstdio>
#include <fstream>

namespace xess = mcla::gpu::xess;
namespace fs = std::filesystem;

int main(int argc, char** argv) {
  int failures = 0;
  auto check = [&](bool pass, const char* what) {
    if (!pass) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  };

  const auto version = xess::detail::CheckVersion("version query", 0, "1.2.3", "1.2.3");
  check(version.verdict == xess::Verdict::kReady, "reported component version matches");
  const auto old = xess::detail::CheckVersion("version query", 0, "1.2.2", "1.2.3");
  check(old.verdict == xess::Verdict::kWrongVersion && old.detail.find("1.2.2") != std::string::npos,
        "wrong version names the reported version");
  check(xess::detail::CheckVersion("version query", -1, "", "1.2.3").verdict == xess::Verdict::kFailed,
        "unsuccessful version query rejects the DLL");

#ifdef LARECOMP_XESS_ENABLED
  if (argc != 3) {
    std::fprintf(stderr, "Usage: larecomp_xess_loader_test <staged game folder> <new scratch folder>\n");
    return 2;
  }
  const fs::path scratch = fs::absolute(argv[2]);
  if (!fs::create_directory(scratch)) {
    std::fprintf(stderr, "The scratch folder must be new\n");
    return 2;
  }
  for (const auto& status : xess::Inspect(scratch)) {
    check(status.verdict == xess::Verdict::kMissing, "DLL missing from the requested directory");
  }
  std::ofstream(scratch / "libxell.dll", std::ios::binary) << "not the pinned DLL";
  const auto wrong = xess::Inspect(scratch);
  check(wrong[1].verdict == xess::Verdict::kWrongFile && wrong[1].detail.find("SHA-256") != std::string::npos,
        "wrong DLL bytes rejected before loading");
  check(wrong[0].verdict == xess::Verdict::kMissing && wrong[2].verdict == xess::Verdict::kMissing,
        "each DLL receives its own verdict");
  fs::remove(scratch / "libxell.dll");
  // A directory cannot be opened as a DLL. The diagnostic must retain the Windows error code.
  fs::create_directory(scratch / "libxell.dll");
  const auto denied = xess::Inspect(scratch);
  check(denied[1].verdict == xess::Verdict::kFailed && denied[1].detail.find("Windows error ") != std::string::npos,
        "unreadable DLL path reports a system error");
  fs::remove(scratch / "libxell.dll");
  fs::remove(scratch);
  const auto installed = xess::Inspect(fs::absolute(argv[1]));
  std::puts(xess::Describe(installed).c_str());
  for (const auto& status : installed) {
    check(status.verdict == xess::Verdict::kReady, "staged DLL has the required version and exports");
  }
#else
  (void)argc;
  (void)argv;
  const auto& statuses = xess::StartupStatus();
  const auto line = xess::Describe(statuses);
  std::puts(line.c_str());
  for (const auto& status : statuses) {
    check(status.verdict == xess::Verdict::kUnavailable, "stub reports each DLL unavailable");
#ifdef _WIN32
    check(status.detail == "not built with the XeSS SDK", "Windows build without XeSS reports the disabled kit");
#else
    check(status.detail == "requires Windows", "Linux stub reports the platform requirement");
#endif
  }
#endif
  return failures ? 1 : 0;
}
