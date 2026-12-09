"""Exercise pipeline autosave and setup against scratch files with a fake clock."""

import argparse
from pathlib import Path
import subprocess
import tempfile


FIXTURE = Path(__file__).with_name("cache_autosave_fixture.cpp").resolve()
ROOT = FIXTURE.parents[2]


def slice_source(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin + len(start))]


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"source text must match exactly once: {old!r}")
    return source.replace(old, new)


def extract():
    cpp = (ROOT / "src/gpu/pipelines.cpp").read_text(encoding="utf-8")
    header = (ROOT / "src/gpu/pipelines.h").read_text(encoding="utf-8")
    draw_state = (ROOT / "src/gpu/draw_state.h").read_text(encoding="utf-8")
    prebuild = (ROOT / "src/gpu/pipeline_prebuild.cpp").read_text(encoding="utf-8")
    native = (ROOT / "src/gpu/vulkan_pipeline_cache.cpp").read_text(encoding="utf-8")
    native_header = (ROOT / "src/gpu/vulkan_pipeline_cache.h").read_text(encoding="utf-8")
    status_name = slice_source(prebuild, "const char* PrebuildStatusName(", "\nPrebuildResult PrebuildPipelines(")
    write_methods = slice_source(cpp, "std::vector<uint8_t> Pipelines::SerializeRecords(", "\nvoid Pipelines::Report(")
    signature = "Pipelines::SerializeRecords(bool prioritize_slow) const {"
    write_methods = replace_once(write_methods, signature, signature + "\n  fixture::Snapshot();")
    write_methods = replace_once(write_methods, "larecomp::os::WriteFileReplacing(", "fixture::Publish(")
    return "\n".join([
        slice_source(cpp, "constexpr char kCacheMagic", "// Reads what the file holds"),
        slice_source(draw_state, "inline constexpr uint32_t kColorTargetCount", "\n"),
        slice_source(header, "struct PipelineKey {", "// The blend words"),
        "struct Pipelines {",
        slice_source(header, "  struct StoredLayout {", "\n  void Report("),
        slice_source(header, "  static void SerializeLayout(", "\n  // The description of"),
        slice_source(header, "  bool Autosaving() const", "\n  // Stop taking new work"),
        """
        void Autosave();
        void Shutdown();
        size_t StopForProcessExit();
        void FinishSession();
        void StopPrecache() {}
        void RequestPrecacheStop() {}
        void LogAndClearDrawUses() {}
        PipelineKey PersistentKey(const PipelineKey& key, uint32_t stored) const;
        void LearnCost(const PipelineKey& key, uint32_t stored, uint64_t elapsed) {
        """,
        slice_source(cpp, "        auto& cost = warm_costs_[PersistentKey", "\n      }"),
        """
        }
        size_t initial_records = 0, other_records = 0, prebuild_starts = 0;
        Device* device_ = nullptr;
        ShaderStore* shaders_ = nullptr;
        const void* layout_ = nullptr;
        bool dynamic_depth_bias_ = false;
        std::atomic<bool> persist_{false};
        bool persistence_started_ = false, setup_mode_ = false;
        fs::path cache_path_, other_cache_path_, starter_path_;
        std::deque<std::string> names_;
        sync_build_log::Counters sync_log_;
        Memo build_key_memo_, pipeline_lookup_memo_;
        int handovers_ = 0, made_here_too_ = 0;
        uint64_t frame_ = 0;
        std::vector<int> precached_, pipelines_, level_dependent_, level_dependent_index_,
            prebuild_requests_, prebuild_precached_, setup_copy_source_;
        std::vector<Record> setup_copies_;
        std::vector<std::thread> workers_;
        std::atomic<uint32_t> precache_finished_{0}, precache_ready_{0}, precache_failed_{0};
        std::mutex precache_mutex_;
        std::condition_variable precache_done_;
        void LoadPersistent() { LoadRecords(); }
        uint64_t HashRecords() const;
        void MakeStartupCopies(const std::vector<uint32_t>&) {}
        void StartPrecache(uint32_t) {
          ++prebuild_starts;
          precached_.resize(records_.size());
          precache_ready_ = uint32_t(precached_.size());
          precache_finished_ = precache_ready_.load();
        }
        """,
        slice_source(header, "  std::vector<std::unique_ptr<StoredLayout>> stored_layouts_;", "\n  // Precache:"),
        slice_source(header, "  struct SetupList {", "\n  // The second half of the start"),
        "SetupResult PrecacheForSetup(ShaderStore& shaders, const SetupOptions& options);",
        "};",
        slice_source(cpp, "size_t PipelineKeyHash::operator()", "\nPipelines::~Pipelines"),
        slice_source(cpp, "void Pipelines::Shutdown()", "\n// -----"),
        slice_source(cpp, "void Pipelines::SerializeLayout(", "\nuint32_t Pipelines::StoreLayout("),
        slice_source(cpp, "PipelineKey Pipelines::PersistentKey(", "\nvoid Pipelines::RecordPipeline("),
        slice_source(cpp, "void Pipelines::RecordStored(", "\n// -----"),
        slice_source(cpp, "void Pipelines::LoadRecords()", "\nsize_t Pipelines::LoadFile("),
        write_methods,
        "uint32_t Pipelines::UsableProcessors() { return 4; }",
        slice_source(cpp, "uint64_t Pipelines::HashRecords()", "\nvoid Pipelines::MakeStartupCopies("),
        slice_source(cpp, "Pipelines::SetupResult Pipelines::PrecacheForSetup(", "\nvoid Pipelines::Shutdown()"),
        slice_source(prebuild, "PrebuildResult Fail(", "\n}  // namespace"),
        replace_once(status_name, "PrebuildStatusName(", "ExtractedPrebuildStatusName("),
        """
        PrebuildResult DispatchSetupOutcome(const Pipelines::SetupResult& run,
                                            vulkan_pipeline_cache::PrebuildStamp stamp) {
          using vulkan_pipeline_cache::PrebuildStamp;
          std::unique_ptr<int> holder;
          PrebuildResult result;
        """,
        slice_source(prebuild, "  switch (run.outcome)", "\n  if (run.ready == 0)"),
        "  return Fail(result, PrebuildStatus::kBuilt, {});\n}",
        slice_source(native_header, "class VulkanPipelineCache {", "\n}  // namespace"),
        slice_source(native, "template <typename RenderDevice>", "\n}  // namespace"),
        slice_source(native, "bool VulkanPipelineCache::Initialize(", "\nvoid VulkanPipelineCache::LogSummary("),
    ]).replace("std::chrono::steady_clock", "fixture::Clock").replace("plume::RenderDevice&", "NativeCacheDevice&")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    parser.add_argument("--plume", type=Path, required=True, help="pinned Plume header directory")
    parser.add_argument("--xxhash", type=Path, required=True, help="xxHash header directory")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix="pipeline-cache-autosave-") as temp:
        scratch = Path(temp)
        (scratch / "cache_autosave_source.inc").write_text(extract(), encoding="utf-8")
        exe = scratch / "cache_autosave_fixture.exe"
        command = [args.cxx, "-std=c++23", "-DNOMINMAX", "-DLARECOMP_GPU_HAS_D3D12=1", "-DLARECOMP_GPU_HAS_VULKAN=1"]
        for include in (scratch, ROOT / "src", args.plume.resolve(), args.xxhash.resolve()):
            command.extend(["-I", str(include)])
        command.extend([str(FIXTURE), str(ROOT / "src/os/file_replace.cpp"), "-o", str(exe)])
        subprocess.run(command, cwd=scratch, check=True, timeout=60)
        return subprocess.run([str(exe), str(scratch)], cwd=scratch, timeout=15).returncode


if __name__ == "__main__":
    raise SystemExit(main())
