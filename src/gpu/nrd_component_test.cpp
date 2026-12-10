#include "nrd_component.h"
#include "nrd_bounce_api.h"
#include "nrd_dispatch.h"
#include "nrd_sigma_api.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <span>

namespace mcla::gpu {
namespace {

template <typename Function>
bool Resolve(const NrdModule& module, const char* name, Function& function, std::string& error) {
  function = reinterpret_cast<Function>(module.Resolve(name));
  if (function) return true;
  error = std::string("missing NRD export ") + name;
  return false;
}

bool IsSpirv(const nrd::ComputeShaderDesc& shader) {
  return shader.bytecode && shader.size >= 20 && shader.size % 4 == 0 &&
         std::memcmp(shader.bytecode, "\x03\x02\x23\x07", 4) == 0;
}

#ifdef _WIN32
uint32_t ReadWord(const unsigned char* bytes) {
  uint32_t word;
  std::memcpy(&word, bytes, sizeof(word));
  return word;
}

bool IsDxil(const nrd::ComputeShaderDesc& shader) {
  const auto* bytes = static_cast<const unsigned char*>(shader.bytecode);
  if (!bytes || shader.size < 32 || std::memcmp(bytes, "DXBC", 4) != 0) return false;
  const auto chunks = ReadWord(bytes + 28);
  if (chunks > (shader.size - 32) / 4) return false;
  for (uint32_t i = 0; i < chunks; ++i) {
    const auto offset = ReadWord(bytes + 32 + size_t(i) * 4);
    if (offset <= shader.size - 8 && std::memcmp(bytes + offset, "DXIL", 4) == 0 &&
        ReadWord(bytes + offset + 4) != 0 && ReadWord(bytes + offset + 4) <= shader.size - offset - 8) {
      return true;
    }
  }
  return false;
}
#endif

template <typename DispatchExport, typename ShaderExport>
bool CheckAdapter(const NrdModule& module, const char* dispatch_name, const char* shader_name, std::string& error,
                  uint32_t variants = 2) {
  DispatchExport dispatch = nullptr;
  ShaderExport shader = nullptr;
  if (!Resolve(module, dispatch_name, dispatch, error) || !Resolve(module, shader_name, shader, error)) return false;
  const auto* table = dispatch();
  if (!table || !table->plume_abi || std::string_view(table->plume_abi) != NRD_PLUME_ABI ||
      !table->create || !table->record || !table->submitted || !table->release || !table->destroy) {
    error = std::string("invalid NRD dispatch table ") + dispatch_name;
    return false;
  }
  for (uint32_t resolve = 0; resolve != variants; ++resolve) {
    uint32_t bytes = 0;
    const auto* spirv = shader(resolve, 1, &bytes);
    if (!IsSpirv({spirv, bytes})) { error = std::string("invalid SPIR-V: ") + shader_name; return false; }
#ifdef _WIN32
    const auto* dxil = shader(resolve, 0, &bytes);
    if (!IsDxil({dxil, bytes})) { error = std::string("invalid DXIL: ") + shader_name; return false; }
#endif
  }
  return true;
}

bool Probe(const NrdModule& module, NrdApi& api, std::string& error) {
  if (!Resolve(module, "GetLibraryDesc", api.get_library_desc, error) ||
      !Resolve(module, "CreateInstance", api.create_instance, error) ||
      !Resolve(module, "DestroyInstance", api.destroy_instance, error) ||
      !Resolve(module, "GetInstanceDesc", api.get_instance_desc, error) ||
      !Resolve(module, "SetCommonSettings", api.set_common_settings, error) ||
      !Resolve(module, "SetDenoiserSettings", api.set_denoiser_settings, error) ||
      !Resolve(module, "GetComputeDispatches", api.get_compute_dispatches, error)) return false;

  if (!CheckAdapter<NrdBounceDispatchExport, NrdBounceShaderExport>(
          module, "LarecompNrdBounceDispatchV1", "LarecompNrdBounceShaderV2", error, 3) ||
      !CheckAdapter<NrdSigmaDispatchExport, NrdSigmaShaderExport>(
          module, "LarecompNrdSigmaDispatchV1", "LarecompNrdSigmaShaderV3", error) ||
      !CheckAdapter<NrdSigmaDispatchExport, NrdSigmaShaderExport>(
          module, "LarecompNrdSigmaDispatchV1", "LarecompNrdLocalSigmaShaderV3", error)) return false;

  const auto* library = api.get_library_desc();
  if (!library || library->versionMajor != NRD_VERSION_MAJOR ||
      library->versionMinor != NRD_VERSION_MINOR || library->versionBuild != NRD_VERSION_BUILD) {
    error = "NRD library ABI/version mismatch";
    return false;
  }
  if (library->normalEncoding != nrd::NormalEncoding::R10_G10_B10_A2_UNORM ||
      library->roughnessEncoding != nrd::RoughnessEncoding::LINEAR) {
    error = "NRD library normal/roughness encoding mismatch";
    return false;
  }
  if (!library->supportedDenoisers || library->supportedDenoisersNum != 19) {
    error = "NRD library denoiser inventory mismatch";
    return false;
  }
  const auto denoisers = std::span(library->supportedDenoisers, library->supportedDenoisersNum);
  if (std::ranges::find(denoisers, nrd::Denoiser::REFERENCE) == denoisers.end()) {
    error = "NRD library is missing the REFERENCE denoiser";
    return false;
  }

  const nrd::DenoiserDesc reference{0, nrd::Denoiser::REFERENCE};
  const nrd::InstanceCreationDesc create{{}, &reference, 1};
  nrd::Instance* instance = nullptr;
  if (api.create_instance(create, instance) != nrd::Result::SUCCESS || !instance) {
    error = "NRD could not create a REFERENCE instance";
    return false;
  }
  const auto destroy = [&api](nrd::Instance* ptr) { api.destroy_instance(*ptr); };
  const std::unique_ptr<nrd::Instance, decltype(destroy)> instance_lease(instance, destroy);
  const auto* desc = api.get_instance_desc(*instance);
  if (!desc || !desc->pipelines || !desc->pipelinesNum || desc->pipelinesNum > 32) {
    error = "NRD REFERENCE pipeline inventory mismatch";
    return false;
  }
  unsigned reference_passes = 0;
  uint64_t spirv_bytes = 0;
  uint64_t dxil_bytes = 0;
  for (const auto& pipeline : std::span(desc->pipelines, desc->pipelinesNum)) {
    if (!std::string_view(pipeline.shaderIdentifier, sizeof(pipeline.shaderIdentifier)).starts_with("REFERENCE_")) {
      continue;
    }
    if (!IsSpirv(pipeline.computeShaderSPIRV) || pipeline.computeShaderDXBC.size != 0) {
      error = "NRD REFERENCE SPIR-V/DXBC shader inventory mismatch";
      return false;
    }
#ifdef _WIN32
    if (!IsDxil(pipeline.computeShaderDXIL)) {
      error = "NRD REFERENCE DXIL shader is missing or invalid";
      return false;
    }
    dxil_bytes += pipeline.computeShaderDXIL.size;
#else
    if (pipeline.computeShaderDXIL.size != 0) {
      error = "NRD Linux REFERENCE pipeline contains DXIL";
      return false;
    }
#endif
    ++reference_passes;
    spirv_bytes += pipeline.computeShaderSPIRV.size;
  }
  if (reference_passes != 2) {
    error = "NRD REFERENCE pass count mismatch";
    return false;
  }
  std::cout << "NRD " << unsigned(library->versionMajor) << '.' << unsigned(library->versionMinor) << '.'
            << unsigned(library->versionBuild) << ", " << library->supportedDenoisersNum
            << " denoisers, encodings " << unsigned(library->normalEncoding) << '/'
            << unsigned(library->roughnessEncoding) << ", " << reference_passes
            << " REFERENCE passes, SPIR-V " << spirv_bytes << " bytes, DXIL " << dxil_bytes << " bytes\n";
  return true;
}

}  // namespace
}  // namespace mcla::gpu

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
  if (argc != 2) {
    std::cerr << "usage: larecomp_nrd_component_test <absolute local component directory>\n";
    return 2;
  }
  std::string error;
  if (!mcla::gpu::NrdModule::Open<mcla::gpu::NrdApi>(
          argv[1], NRD_TOOLCHAIN_KEY, mcla::gpu::Probe, error)) {
    std::cerr << "NRD unavailable: " << error << '\n';
    return 1;
  }
  return 0;
}
