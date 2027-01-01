// Check of the device-loss report's text (device_fault_format.h). A program of its own: it needs no
// renderer, no ReXGlue, no Vulkan and no GPU, and exits 0 when every check holds.
//
//   cmake --build <build dir> --target larecomp_device_fault_test     (src/gpu/CMakeLists.txt)
//   <build dir>/src/gpu/larecomp_device_fault_test
//
//   clang++ -std=c++23 -Wall -Wextra -O1 device_fault_format_test.cpp -o device_fault_format_test
//
// The expected strings are written out again here on purpose: a name or a wording changed in the
// header alone fails the check, and changing one on purpose means changing it here too.

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "crash_diag_rules.h"
#include "device_fault_format.h"
#include "dred_format.h"

#if defined(_WIN32)
#include "d3d12_query_readback.h"
#endif

using namespace mcla::gpu::device_fault;

namespace {

int g_checks = 0;
int g_failed = 0;

void CheckEq(const std::string& got, const std::string& want, const std::string& what) {
  ++g_checks;
  if (got != want) {
    ++g_failed;
    std::printf("FAILED: %s: got '%s', want '%s'\n", what.c_str(), got.c_str(), want.c_str());
  }
}

void CheckNum(uint64_t got, uint64_t want, const std::string& what) {
  ++g_checks;
  if (got != want) {
    ++g_failed;
    std::printf("FAILED: %s: got %llu, want %llu\n", what.c_str(), (unsigned long long)got,
                (unsigned long long)want);
  }
}

void CheckLines(const std::vector<std::string>& got, const std::vector<std::string>& want,
                const std::string& what) {
  ++g_checks;
  if (got != want) {
    ++g_failed;
    std::printf("FAILED: %s: %zu lines, want %zu\n", what.c_str(), got.size(), want.size());
    for (const std::string& line : got) {
      std::printf("  got:  '%s'\n", line.c_str());
    }
    for (const std::string& line : want) {
      std::printf("  want: '%s'\n", line.c_str());
    }
  }
}

void TestVkResultNames() {
  CheckEq(VkResultName(-4), "VK_ERROR_DEVICE_LOST", "-4 is the device loss");
  CheckEq(VkResultName(0), "VK_SUCCESS", "0");
  CheckEq(VkResultName(1), "VK_NOT_READY", "1: what an unsignalled fence says while the device is alive");
  CheckEq(VkResultName(-1), "VK_ERROR_OUT_OF_HOST_MEMORY", "-1");
  CheckEq(VkResultName(-2), "VK_ERROR_OUT_OF_DEVICE_MEMORY", "-2");
  CheckEq(VkResultName(-1000000000), "VK_ERROR_SURFACE_LOST_KHR", "the surface");
  CheckEq(VkResultName(-1000001004), "VK_ERROR_OUT_OF_DATE_KHR", "out of date");
  CheckEq(VkResultName(1000001003), "VK_SUBOPTIMAL_KHR", "suboptimal");
  CheckEq(VkResultName(-1000255000), "VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT",
          "full screen exclusive");
  CheckEq(VkResultName(-777), "VkResult -777", "an unknown number is printed as it is");
  CheckEq(VkResultName(INT32_MIN), "VkResult -2147483648", "the extreme");
}

void TestDxgiNames() {
  CheckEq(DxgiReasonName(0x887A0005u), "DXGI_ERROR_DEVICE_REMOVED", "removed");
  CheckEq(DxgiReasonName(0x887A0006u), "DXGI_ERROR_DEVICE_HUNG", "hung");
  CheckEq(DxgiReasonName(0x887A0007u), "DXGI_ERROR_DEVICE_RESET", "reset");
  CheckEq(DxgiReasonName(0x887A0020u), "DXGI_ERROR_DRIVER_INTERNAL_ERROR", "driver internal");
  CheckEq(DxgiReasonName(0x80070057u), "", "E_INVALIDARG has no name here");
}

void TestRemovedReasonText() {
  CheckEq(MetalCommandBufferErrorText(4), "Metal command buffer device access revoked (4)", "Metal access revoked");
  CheckEq(MetalCommandBufferErrorText(11), "Metal command buffer device removed (11)", "Metal removed");
  CheckEq(MetalCommandBufferErrorText(8), "Metal command buffer out of memory (8)", "Metal out of memory");
  CheckEq(MetalCommandBufferErrorText(-1), "Metal command buffer error -1", "Metal unknown domain");
  // D3D12 keeps the form the log line always had, and gains the name.
  CheckEq(RemovedReasonText(false, 0x887A0006ll), "0x887a0006 (DXGI_ERROR_DEVICE_HUNG)", "D3D12 hung");
  CheckEq(RemovedReasonText(false, 0x887A0005ll), "0x887a0005 (DXGI_ERROR_DEVICE_REMOVED)", "D3D12 removed");
  CheckEq(RemovedReasonText(false, 0x12345678ll), "0x12345678", "D3D12 unknown: the number alone");
  // The reason as the D3D12 backend returns it: the HRESULT's 32 bits in an int64.
  CheckEq(RemovedReasonText(false, static_cast<int64_t>(static_cast<uint32_t>(0x887A0007))),
          "0x887a0007 (DXGI_ERROR_DEVICE_RESET)", "D3D12 reset");
  CheckEq(RemovedReasonText(true, -4), "VK_ERROR_DEVICE_LOST (-4)", "Vulkan device lost");
  CheckEq(RemovedReasonText(true, -1000000000), "VK_ERROR_SURFACE_LOST_KHR (-1000000000)", "Vulkan surface");
  CheckEq(RemovedReasonText(true, -9999), "VkResult -9999 (-9999)", "Vulkan unknown");
}

void TestAddressTypes() {
  CheckEq(AddressTypeName(0), "no address", "none");
  CheckEq(AddressTypeName(1), "read of an invalid address", "read");
  CheckEq(AddressTypeName(2), "write to an invalid address", "write");
  CheckEq(AddressTypeName(3), "execution at an invalid address", "execute");
  CheckEq(AddressTypeName(6), "instruction pointer at the faulting instruction", "ip fault");
  CheckEq(AddressTypeName(99), "address of a kind this build does not know", "unknown");
}

void TestFaultReport() {
  // Nothing reported: the description and one line that says so.
  {
    FaultReport r;
    r.description = "Device lost";
    CheckLines(FormatFaultReport(r),
               {"device fault: Device lost",
                "  the driver reported no faulting address and no vendor code"},
               "an empty report");
  }
  // No description either.
  {
    FaultReport r;
    CheckLines(FormatFaultReport(r),
               {"device fault: the driver gave no description",
                "  the driver reported no faulting address and no vendor code"},
               "an empty report without a description");
  }
  // One address with a power-of-two precision: a range. One vendor entry. A crash dump.
  {
    FaultReport r;
    r.description = "GPU page fault";
    r.addresses.push_back({1, 0x00007ff612340000ull, 4096});
    r.address_count = 1;
    r.vendors.push_back({"Xid 31 MMU fault", 0x1f, 0x2});
    r.vendor_count = 1;
    r.vendor_binary_bytes = 65536;
    CheckLines(FormatFaultReport(r),
               {"device fault: GPU page fault",
                "  address 0: read of an invalid address, somewhere in 0x00007ff612340000 to "
                "0x00007ff612340fff (precision 4096 bytes)",
                "  vendor 0: Xid 31 MMU fault (code 0x1f, data 0x2)",
                "  the driver has a crash dump of 65536 bytes (not saved)"},
               "a full report");
  }
  // A precision that is not a power of two (or 0, or 1) is no range: the address alone.
  {
    FaultReport r;
    r.description = "x";
    r.addresses.push_back({2, 0x1000, 0});
    r.addresses.push_back({3, 0x2000, 3});
    r.addresses.push_back({4, 0x3000, 1});
    r.address_count = 3;
    CheckLines(FormatFaultReport(r),
               {"device fault: x",
                "  address 0: write to an invalid address at 0x0000000000001000",
                "  address 1: execution at an invalid address at 0x0000000000002000",
                "  address 2: instruction pointer at the fault (the fault's own address is unknown) at 0x0000000000003000"},
               "precision that makes no range");
  }
  // An entry of type none with no address.
  {
    FaultReport r;
    r.description = "x";
    r.addresses.push_back({0, 0, 0});
    r.address_count = 1;
    CheckLines(FormatFaultReport(r), {"device fault: x", "  address 0: none"}, "an empty address entry");
  }
  // More entries than are listed: the first max_entries, then a count of the rest (from the
  // driver's own count when it is bigger than what was read).
  {
    FaultReport r;
    r.description = "many";
    for (uint64_t i = 0; i < 3; ++i) {
      r.addresses.push_back({1, 0x10000 * (i + 1), 0});
    }
    r.address_count = 10;  // the driver has 10, 3 were read
    for (uint64_t i = 0; i < 2; ++i) {
      r.vendors.push_back({"v", i, i});
    }
    r.vendor_count = 2;
    const std::vector<std::string> lines = FormatFaultReport(r, 2);
    CheckNum(lines.size(), 1 + 2 + 1 + 2, "2 listed of each, one count line for the addresses");
    CheckEq(lines[3], "  ... and 8 more address entries", "the rest of the addresses, by the driver's count");
    CheckEq(lines[4], "  vendor 0: v (code 0x0, data 0x0)", "first vendor");
    CheckEq(lines[5], "  vendor 1: v (code 0x1, data 0x1)", "second vendor");
  }
  // Vendor entries past the limit.
  {
    FaultReport r;
    r.description = "many";
    for (uint64_t i = 0; i < 5; ++i) {
      r.vendors.push_back({"v", i, 0});
    }
    r.vendor_count = 5;
    const std::vector<std::string> lines = FormatFaultReport(r, 3);
    CheckNum(lines.size(), 1 + 3 + 1, "3 vendor lines, a count line");
    CheckEq(lines.back(), "  ... and 2 more vendor entries", "the rest of the vendor entries");
  }
  // A driver's text can hold anything: control bytes and non-ASCII become '?', white space one
  // space, the ends are trimmed, an all-blank description counts as none.
  {
    FaultReport r;
    r.description = "  bad\tline\nnext \x01 caf\xC3\xA9  ";
    r.vendors.push_back({"   ", 1, 2});
    r.vendor_count = 1;
    const std::vector<std::string> lines = FormatFaultReport(r);
    CheckEq(lines[0], "device fault: bad line next ? caf??", "cleaned description");
    CheckEq(lines[1], "  vendor 0: no description (code 0x1, data 0x2)", "blank vendor text");
  }
  {
    FaultReport r;
    r.description = " \t\n ";
    CheckEq(FormatFaultReport(r)[0], "device fault: the driver gave no description", "blank description");
  }
  // A vendor count bigger than the entries read, with nothing read.
  {
    FaultReport r;
    r.description = "x";
    r.vendor_count = 4;
    const std::vector<std::string> lines = FormatFaultReport(r, 8);
    CheckNum(lines.size(), 2, "only counted: the description and the rest");
    CheckEq(lines[1], "  ... and 4 more vendor entries", "all four were left out");
  }
}

void TestLabelTrail() {
  CheckEq(FormatLabelTrail({}, 8), "no passes recorded", "no labels");
  CheckEq(FormatLabelTrail({"a"}, 8), "a", "one label");
  CheckEq(FormatLabelTrail({"a", "b", "c"}, 8), "a > b > c", "few labels: all of them");
  CheckEq(FormatLabelTrail({"a", "b", "c"}, 3), "a > b > c", "exactly the limit");
  CheckEq(FormatLabelTrail({"a", "b", "c", "d", "e"}, 2), "(3 earlier) ... > d > e",
          "more than the limit: the end, with the count of the rest");
  CheckEq(FormatLabelTrail({"a", "b"}, 0), "(1 earlier) ... > b", "a limit of 0 keeps the last one");
}

void TestDredBreadcrumbs() {
  DredBreadcrumbs list{"graphics\nqueue", "frame slot 1 list 0", 12, 7, "DrawInstanced",
                       "Dispatch", {{0, "scene"}, {5, "ao\tdepth"}, {9, "present"}}};
  CheckEq(DescribeBreadcrumbs(list),
          "DRED breadcrumbs: queue 'graphics queue', list 'frame slot 1 list 0': "
          "7/12 operations completed; last completed op DrawInstanced; "
          "last completed pass 'scene'; first unfinished op Dispatch; possible faulting pass 'ao depth'",
          "progress in a named pass");
  list.completed = 5;
  list.first_unfinished_operation = "SetMarker";
  CheckEq(DescribeBreadcrumbs(list),
          "DRED breadcrumbs: queue 'graphics queue', list 'frame slot 1 list 0': "
          "5/12 operations completed; last completed op DrawInstanced; "
          "last completed pass 'scene'; first unfinished op SetMarker; possible faulting pass 'ao depth'",
          "all operations before the next pass marker completed");
  list.completed = 12;
  CheckEq(DescribeBreadcrumbs(list),
          "DRED breadcrumbs: queue 'graphics queue', list 'frame slot 1 list 0': "
          "12/12 operations completed; last completed op DrawInstanced; last completed pass 'present'",
          "fully completed list has no fault candidate");
  list.completed = 13;
  CheckEq(DescribeBreadcrumbs(list),
          "DRED breadcrumbs: queue 'graphics queue', list 'frame slot 1 list 0': progress unavailable",
          "invalid progress count");
  list.completed.reset();
  CheckEq(DescribeBreadcrumbs(list),
          "DRED breadcrumbs: queue 'graphics queue', list 'frame slot 1 list 0': progress unavailable",
          "missing progress counter");
  list = {};
  list.operation_count = 1;
  list.completed = 0;
  list.first_unfinished_operation = "Dispatch";
  CheckEq(DescribeBreadcrumbs(list),
          "DRED breadcrumbs: queue '<unnamed>', list '<unnamed>': "
          "0/1 operations completed; last completed op <unknown>; last completed pass '<unknown>'; "
          "first unfinished op Dispatch; possible faulting pass '<unknown>'",
          "older runtime with no contexts and zero progress");
}

void TestDredRecovery() {
  DredBreadcrumbs list{"graphics", "list 0", 5838, 5610, "ResourceBarrier", "ResourceBarrier", {}};
  const std::vector<std::string> labels{"(frame start)", "scene", "temporal upscale", "(frame end)"};
  const auto marker = [](uint32_t i) { return i == 1 || i == 20 || i == 5600 || i == 5837; };
  CheckNum(RecoverDredPasses(list, labels, marker), true, "match a complete marker stream");
  const auto expected = DescribeBreadcrumbs(list);
  CheckEq(expected, "DRED breadcrumbs: queue 'graphics', list 'list 0': 5610/5838 operations completed; "
                    "last completed op ResourceBarrier; last completed pass 'scene'; "
                    "first unfinished op ResourceBarrier; possible faulting pass 'temporal upscale'",
          "a synthetic pair of barriers inside a pass");
  list.markers = {{5837, "(frame end)"}, {5600, "temporal upscale"}, {1, "(frame start)"}, {20, "scene"}};
  CheckEq(DescribeBreadcrumbs(list), expected, "unordered contexts including a later marker");
  list.markers.clear();
  CheckNum(RecoverDredPasses(list, labels, [&](uint32_t i) { return marker(i) || i == 100; }),
           false, "foreign marker");
  CheckNum(RecoverDredPasses(list, labels, [&](uint32_t i) { return marker(i) && i != 20; }),
           false, "missing marker");
  CheckNum(list.markers.empty(), true, "rejected matches leave no guessed names");
  list.operation_count = 65537;
  CheckNum(RecoverDredPasses(list, labels, marker), false, "wrapped history cannot match by order");
}

void TestDredHistory() {
  CheckEq(std::string(DredPassLabel("SetMarker: LARecomp pass: hdr scene")), "hdr scene",
          "pass name in a decorated context");
  CheckEq(std::string(DredPassLabel("LARecomp pass: ao depth")), "ao depth", "decode pass context");
  CheckEq(std::string(DredPassLabel("PIX marker: ao depth")), "", "ignore other markers");
  auto indices = DredHistoryIndices(100, 0);
  CheckNum(indices.last_completed.has_value(), false, "no last operation at zero progress");
  CheckNum(indices.first_unfinished.value_or(UINT32_MAX), 0, "first operation at zero progress");
  indices = DredHistoryIndices(100, 100);
  CheckNum(indices.last_completed.value_or(UINT32_MAX), 99, "last operation after completion");
  CheckNum(indices.first_unfinished.has_value(), false, "fully completed history");
  indices = DredHistoryIndices(65539, 2);
  CheckNum(indices.last_completed.has_value(), false, "last completed op overwritten");
  CheckNum(indices.first_unfinished.has_value(), false, "first unfinished op also overwritten");
  indices = DredHistoryIndices(65539, 3);
  CheckNum(indices.last_completed.has_value(), false, "the previous op was overwritten");
  CheckNum(indices.first_unfinished.value_or(UINT32_MAX), 3, "oldest retained op");
  indices = DredHistoryIndices(65539, 65536);
  CheckNum(indices.last_completed.value_or(UINT32_MAX), 65535, "last op before wrap");
  CheckNum(indices.first_unfinished.value_or(UINT32_MAX), 0, "first op after wrap");
  indices = DredHistoryIndices(10, 11);
  CheckNum(indices.last_completed.has_value(), false, "invalid completed count");
  CheckNum(indices.first_unfinished.has_value(), false, "invalid first unfinished index");
}

void TestDredPageFault() {
  CheckLines(DescribePageFault(0, {}), {"DRED page fault: no GPU virtual address reported"},
             "no GPU page fault VA");
  CheckLines(DescribePageFault(0x4400, {}),
             {"DRED page fault VA: 0x0000000000004400",
              "  DRED found no matching existing or recently freed allocation"},
             "unmapped page fault VA");
  CheckLines(DescribePageFault(0x4400, {{"skin\ncache", "resource", false}, {"", "heap", true}}),
             {"DRED page fault VA: 0x0000000000004400",
              "  existing allocation: resource 'skin cache'",
              "  recently freed allocation: heap '<unnamed>'"},
             "existing and freed allocation matches");
}

void TestCrashDiagnostics() {
  CheckNum(CrashDiagnosticsEnabled("auto", false), false, "auto on a normal launch");
  CheckNum(CrashDiagnosticsEnabled("auto", true), true, "auto after a device loss");
  CheckNum(CrashDiagnosticsEnabled("on", false), true, "on without a device loss");
  CheckNum(CrashDiagnosticsEnabled("on", true), true, "on after a device loss");
  CheckNum(CrashDiagnosticsEnabled("off", false), false, "off without a device loss");
  CheckNum(CrashDiagnosticsEnabled("off", true), false, "off after a device loss");
  CheckNum(CrashDiagnosticsEnabled("invalid", true), false, "unknown mode");
}

void TestLossMarkerHandoff() {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto fixture = std::filesystem::temp_directory_path() /
      std::format("larecomp_device_fault_test_{}", stamp);
  std::error_code error;
  const bool created = std::filesystem::create_directory(fixture, error);
  CheckNum(created, true, "create an isolated marker directory");
  if (!created) {
    return;
  }

  // A device opening successfully still leaves swap chain, renderer resources
  // and render thread startup ahead. Only the usable renderer retires the marker.
  struct Case {
    const char* name;
    std::string_view mode;
    bool game;
    bool seed;
    std::vector<bool> opens;
    bool renderer_ready;
    bool fresh_loss;
    bool device_lost;
    bool diagnostics;
    bool retired;
    bool remains;
  };
  const Case cases[] = {
      {"clean Auto",                 "auto", true,  false, {true},         true,  false, false, false, false, false},
      {"first usable Auto",          "auto", true,  true,  {true},         true,  false, false, true,  true,  false},
      {"Vulkan retry opens",         "auto", true,  true,  {false, true},  true,  false, false, true,  true,  false},
      {"fallback backend opens",    "auto", true,  true,  {false, false, true}, true, false, false, true, true, false},
      {"all opens fail",             "auto", true,  true,  {false, false}, false, false, false, true,  false, true },
      {"renderer fails after open",  "auto", true,  true,  {true},         false, false, false, true,  false, true },
      {"fresh loss during startup",  "auto", true,  true,  {true},         true,  true,  false, true,  false, true },
      {"only a fresh loss",          "auto", true,  false, {true},         true,  true,  false, false, false, true },
      {"startup device already lost", "auto", true, true,  {true},         true,  false, true,  true,  false, true },
      {"prebuild or machine probe",  "on",   false, true,  {true},         true,  false, false, false, false, true },
      {"explicit On succeeds",       "on",   true,  false, {true},         true,  false, false, true,  false, false},
      {"explicit On fails",          "on",   true,  true,  {false},        false, false, false, true,  false, true },
      {"explicit Off succeeds",      "off",  true,  true,  {true},         true,  false, false, false, true,  false},
      {"explicit Off fails",         "off",  true,  true,  {false},        false, false, false, false, false, true },
  };
  const auto marker = fixture / "gpu-device-lost";
  for (const Case& test : cases) {
    const std::string name(test.name);
    if (test.seed) {
      CheckNum(bool(std::ofstream(marker)), true, name + ": seed the legacy marker");
    }
    auto pending = ObserveLossMarker(test.game, marker, error);
    CheckNum(bool(error), false, name + ": observe marker");
    const bool requested = test.game && CrashDiagnosticsEnabled(test.mode, pending.has_value());
    CheckNum(requested, test.diagnostics, name + ": diagnostics before first open");
    bool opened = false;
    for (bool succeeds : test.opens) {
      CheckNum(std::filesystem::exists(marker), test.seed, name + ": marker at each open");
      if (succeeds) {
        opened = true;
        break;
      }
    }
    if (test.fresh_loss) {
      CheckNum(WriteLossMarker(marker), true, name + ": persist new loss");
    }
    bool retired = false;
    if (opened && test.renderer_ready) {
      retired = RetireLossMarker(marker, pending, test.device_lost, error);
    }
    CheckNum(bool(error), false, name + ": complete startup");
    CheckNum(retired, test.retired, name + ": successful handoffs");
    CheckNum(std::filesystem::exists(marker), test.remains, name + ": marker count after startup");

    auto next = ObserveLossMarker(true, marker, error);
    CheckNum(CrashDiagnosticsEnabled("auto", next.has_value()), test.remains,
             name + ": next game uses Auto");
    CheckNum(RetireLossMarker(marker, next, false, error), test.remains, name + ": next game handoff");
    CheckNum(RetireLossMarker(marker, next, false, error), false, name + ": one handoff per marker");
    auto later = ObserveLossMarker(true, marker, error);
    CheckNum(CrashDiagnosticsEnabled("auto", later.has_value()), false,
             name + ": later game no longer reports the old loss");
  }

  CheckNum(WriteLossMarker(marker), true, "seed overlapping game starts");
  auto first = ObserveLossMarker(true, marker, error);
  auto second = ObserveLossMarker(true, marker, error);
  CheckNum(RetireLossMarker(marker, first, false, error), true, "first usable renderer retires old loss");
  CheckNum(WriteLossMarker(marker), true, "recreate marker after another loss");
  CheckNum(RetireLossMarker(marker, second, false, error), false, "overlapping startup preserves recreated marker");
  CheckNum(std::filesystem::exists(marker), true, "recreated marker count");
  auto next = ObserveLossMarker(true, marker, error);
  CheckNum(RetireLossMarker(marker, next, false, error), true, "next renderer retires recreated marker");
  auto lock_path = marker;
  lock_path += ".lock";
  std::filesystem::remove(marker, error);
  std::filesystem::remove(lock_path, error);
  CheckNum(std::filesystem::remove(fixture, error), true, "remove isolated marker fixture");
}

#if defined(_WIN32)
void TestD3D12QueryReadback() {
  using mcla::gpu::backend::d3d12::ReadQueryBytes;
  struct FakeReadback {
    HRESULT status = S_OK;
    void* mapped = nullptr;
    size_t read_bytes = 0;
    bool unmapped = false;

    HRESULT Map(UINT subresource, const D3D12_RANGE* read, void** data) {
      CheckNum(subresource, 0, "map query readback subresource");
      CheckNum(read != nullptr && read->Begin == 0, true, "read range starts at zero");
      read_bytes = read ? read->End : 0;
      *data = mapped;
      return status;
    }

    void Unmap(UINT subresource, const D3D12_RANGE* written) {
      CheckNum(subresource, 0, "unmap query readback subresource");
      CheckNum(written != nullptr && written->Begin == 0 && written->End == 0, true,
               "unmap declares no CPU writes");
      unmapped = true;
    }
  };

  std::array<uint64_t, 2> results{7, 8};
  std::array<uint64_t, 2> gpu_data{100, 900};
  FakeReadback buffer{DXGI_ERROR_DEVICE_REMOVED};
  CheckNum(ReadQueryBytes(buffer, results), DXGI_ERROR_DEVICE_REMOVED, "preserve map failure HRESULT");
  CheckNum(buffer.unmapped, false, "failed map is not unmapped");
  CheckNum(results[0], 7, "failed map leaves the previous values alone");

  buffer.status = S_OK;
  CheckNum(ReadQueryBytes(buffer, results), E_POINTER, "successful map without an address fails");
  CheckNum(buffer.unmapped, true, "successful map is balanced even without an address");
  CheckNum(results[0], 7, "null address leaves the previous values alone");

  buffer.unmapped = false;
  buffer.mapped = gpu_data.data();
  CheckNum(ReadQueryBytes(buffer, results), S_OK, "mapped query data reads successfully");
  CheckNum(buffer.read_bytes, sizeof(gpu_data), "map covers every query");
  CheckNum(results[0], 100, "first query read");
  CheckNum(results[1], 900, "last query read");
  CheckNum(buffer.unmapped, true, "successful read unmaps");
}
#endif

}  // namespace

int main() {
  TestVkResultNames();
  TestDxgiNames();
  TestRemovedReasonText();
  TestAddressTypes();
  TestFaultReport();
  TestLabelTrail();
  TestDredBreadcrumbs();
  TestDredHistory();
  TestDredRecovery();
  TestDredPageFault();
  TestCrashDiagnostics();
  TestLossMarkerHandoff();
#if defined(_WIN32)
  TestD3D12QueryReadback();
#endif
  if (g_failed != 0) {
    std::printf("%d of %d checks FAILED\n", g_failed, g_checks);
    return 1;
  }
  std::printf("device_fault_format_test: %d checks passed\n", g_checks);
  return 0;
}
