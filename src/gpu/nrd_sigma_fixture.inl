namespace sigma_disc_fixture {
float max(float a, float b) { return std::max(a, b); }
float saturate(float v) { return std::clamp(v, 0.0f, 1.0f); }
#include "hlsl/nrd_sigma_limits.hlsli"
}

// SIGMA_SHARED_CONSTANTS begins with four matrices and three float4 vectors.
bool CheckSigmaDirection(const nrd::CommonSettings& common, const float (&world)[3], const float (&view)[3]) {
  constexpr nrd::Identifier id = 1;
  constexpr nrd::DenoiserDesc denoiser{id, nrd::Denoiser::SIGMA_SHADOW};
  nrd::Instance* raw = nullptr;
  if (nrd::CreateInstance({{}, &denoiser, 1}, raw) != nrd::Result::SUCCESS || !raw) return false;
  const std::unique_ptr<nrd::Instance, decltype([](nrd::Instance* p) { nrd::DestroyInstance(*p); })> instance(raw);
  const auto constants = [&](const float (&direction)[3], std::array<float, 4>& result) {
    nrd::SigmaSettings settings;
    std::ranges::copy(direction, settings.lightDirection);
    const nrd::DispatchDesc* passes = nullptr;
    uint32_t count = 0;
    if (nrd::SetCommonSettings(*instance, common) != nrd::Result::SUCCESS ||
        nrd::SetDenoiserSettings(*instance, id, &settings) != nrd::Result::SUCCESS ||
        nrd::GetComputeDispatches(*instance, &id, 1, passes, count) != nrd::Result::SUCCESS) return false;
    constexpr size_t offset = (4 * 16 + 3 * 4) * sizeof(float);
    for (const auto& pass : std::span(passes, count)) {
      if (pass.constantBufferDataSize >= offset + sizeof(result)) {
        std::array<float, 16> rotation;
        std::memcpy(rotation.data(), pass.constantBufferData, sizeof(rotation));
        if (!std::ranges::equal(rotation, common.worldToViewMatrix)) continue;
        std::memcpy(result.data(), pass.constantBufferData + offset, sizeof(result));
        return true;
      }
    }
    return false;
  };
  const auto matches = [&](const std::array<float, 4>& result) {
    for (size_t i = 0; i < 3; ++i) {
      if (!(std::abs(result[i] - view[i]) <= 1e-5f)) return false;
    }
    return result[3] == 0.0f;
  };
  std::array<float, 4> correct{}, wrong{};
  if (!constants(world, correct) || !constants(view, wrong)) return Fail("read NRD SIGMA light constants");
  if (!matches(correct) || matches(wrong)) return Fail("SIGMA light constant must use world-space input");
  std::cout << "SIGMA light in view: " << correct[0] << ' ' << correct[1] << ' ' << correct[2]
            << "; view-space input rejected by direction check\n";
  return true;
}

bool RunSigma(RenderDevice& device, RenderShaderFormat format) {
  constexpr uint16_t width = 128, height = 96;
  constexpr uint32_t pitch = 512, slice = pitch * height;
  constexpr auto r8 = RenderFormat::R8_UNORM;
  constexpr auto r16f = RenderFormat::R16_FLOAT;
  constexpr auto rgba8 = RenderFormat::R8G8B8A8_UNORM;
  const bool spirv = format == RenderShaderFormat::SPIRV;
  struct Exports {
    const NrdSigmaDispatchApi* dispatch = nullptr;
    NrdSigmaShaderExport shader = nullptr;
  };
  const char* directory = std::getenv("LARECOMP_NRD_DIRECTORY");
  const char* key = std::getenv("LARECOMP_NRD_TOOLCHAIN_KEY");
  if (!directory || !key) return Fail("SIGMA requires the local component directory and toolchain key");
  std::string error;
  const auto module = NrdModule::Open<Exports>(directory, key,
      [](const NrdModule& module, Exports& exports, std::string& reason) {
        const auto load = reinterpret_cast<NrdSigmaDispatchExport>(module.Resolve("LarecompNrdSigmaDispatchV1"));
        exports.dispatch = load ? load() : nullptr;
        exports.shader = reinterpret_cast<NrdSigmaShaderExport>(module.Resolve("LarecompNrdSigmaShaderV3"));
        const auto* api = exports.dispatch;
        if (api && api->plume_abi && std::string_view(api->plume_abi) == LARECOMP_NRD_PLUME_ABI && api->create &&
            api->destroy && api->record && api->submitted && api->release && exports.shader) return true;
        reason = "missing SIGMA export or mismatched Plume ABI";
        return false;
      }, error);
  if (!module) return Fail(error.c_str());
  const auto* api = module->dispatch;
  const std::unique_ptr<void, decltype(api->destroy)> sigma(api->create(device, width, height, spirv), api->destroy);
  auto queue = device.createCommandQueue(RenderCommandListType::DIRECT);
  if (!sigma || !queue) return Fail("create SIGMA instance and queue");
  auto list = queue->createCommandList();
  auto fence = device.createCommandFence();
  auto upload = device.createBuffer(RenderBufferDesc::UploadBuffer(3 * slice));
  auto readback = device.createBuffer(RenderBufferDesc::ReadbackBuffer(3 * slice));
  if (!list || !fence || !upload || !readback) return Fail("create fixture staging");

  Consumer consumer;
  FilterImages guides(width, height);
  Image distance, legacy, penumbra, encoded, midshadow, resolved;
  if (!consumer.Init(device, format) || !guides.Init(device, consumer, AllocationProbe(format)) || !guides.Fill(0) ||
      !distance.Init(device, RenderTextureFlag::NONE, width, height, RenderFormat::R32_FLOAT) ||
      !legacy.Init(device, RenderTextureFlag::NONE, width, height, rgba8) ||
      !penumbra.Init(device, kStorage, width, height, r16f) ||
      !encoded.Init(device, kStorage, width, height, r8) ||
      !midshadow.Init(device, RenderTextureFlag::NONE, width, height, r8) ||
      !resolved.Init(device, kStorage, width, height, rgba8)) return Fail("create fixture planes");
  auto* initial = static_cast<uint8_t*>(upload->map());
  if (!initial) return Fail("map fixture upload");
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const float metres = y < 8 ? 0.0f : (x < width / 2 ? 4.0f : 65504.0f);
      std::memcpy(initial + y * pitch + 4 * x, &metres, sizeof(metres));
      const bool car_shadow = y < 8 ? x < 64 : y < 32 && x >= 64;
      uint8_t weight = 255;
      if (y == 40 && x == 17) weight = 128;
      if (y == 40 && x == 18) weight = 64;
      const uint8_t pixel[] = {255, uint8_t(car_shadow ? 48 : 255), uint8_t(y < 8 ? 0 : 255), weight};
      std::memcpy(initial + slice + y * pitch + 4 * x, pixel, sizeof(pixel));
      initial[2 * slice + y * pitch + x] = 128;
    }
  }
  upload->unmap();

  RenderDescriptorSetBuilder bindings;
  bindings.begin();
  const auto signal_slot = bindings.addTexture(0);
  const auto legacy_slot = bindings.addTexture(1);
  const auto output_slot = bindings.addReadWriteTexture(2);
  bindings.end();
  RenderPipelineLayoutBuilder builder;
  builder.begin();
  builder.addDescriptorSet(bindings);
  builder.addPushConstant(0, 1, sizeof(float), RenderShaderStageFlag::COMPUTE);
  builder.end();
  auto layout = builder.create(&device);
  std::array<std::unique_ptr<RenderPipeline>, 2> pipelines;
  std::array<std::unique_ptr<RenderDescriptorSet>, 3> sets;
  for (uint32_t i = 0; i < pipelines.size(); ++i) {
    uint32_t bytes = 0;
    const void* binary = module->shader(i, spirv, &bytes);
    auto shader = binary ? device.createShader(binary, bytes, i ? "Resolve" : "Pack", format) : nullptr;
    if (layout && shader) pipelines[i] = device.createComputePipeline({layout.get(), shader.get(), 8, 8, 1});
    if (!pipelines[i]) return Fail("load player-local SIGMA shader");
  }
  for (auto& set : sets) {
    set = bindings.create(&device);
    if (!set) return Fail("create SIGMA fixture bindings");
  }
  const auto footprint = [&](RenderBuffer& buffer, RenderFormat image_format, uint32_t offset) {
    return RenderTextureCopyLocation::PlacedFootprint(
        &buffer, image_format, width, height, 1, pitch / RenderFormatSize(image_format), offset);
  };
  const auto send = [&](Image& image, RenderFormat image_format, uint32_t offset) {
    list->barriers(RenderBarrierStage::COPY, RenderTextureBarrier(image.texture.get(), RenderTextureLayout::COPY_DEST));
    list->copyTextureRegion(RenderTextureCopyLocation::Subresource(image.texture.get()), footprint(*upload, image_format, offset));
  };
  const auto copy = [&](Image& image, RenderFormat image_format, uint32_t offset) {
    list->barriers(RenderBarrierStage::COPY, RenderBufferBarrier(readback.get(), RenderBufferAccess::WRITE),
                   RenderTextureBarrier(image.texture.get(), RenderTextureLayout::COPY_SOURCE));
    list->copyTextureRegion(footprint(*readback, image_format, offset),
                            RenderTextureCopyLocation::Subresource(image.texture.get()));
  };
  float sigma_tangent = 0.04f;
  const auto run = [&](uint32_t id, Image& signal, Image& out) {
    const RenderTextureBarrier barriers[] = {
        {signal.texture.get(), RenderTextureLayout::SHADER_READ}, {legacy.texture.get(), RenderTextureLayout::SHADER_READ},
        {out.texture.get(), RenderTextureLayout::GENERAL}};
    list->barriers(RenderBarrierStage::COMPUTE, barriers, 3);
    auto& set = *sets[id];
    set.setTexture(signal_slot, signal.texture.get(), RenderTextureLayout::SHADER_READ, signal.view.get());
    set.setTexture(legacy_slot, legacy.texture.get(), RenderTextureLayout::SHADER_READ, legacy.view.get());
    set.setTexture(output_slot, out.texture.get(), RenderTextureLayout::GENERAL, out.view.get());
    list->setComputePipelineLayout(layout.get());
    list->setComputeDescriptorSet(&set, 0);
    list->setPipeline(pipelines[id != 0].get());
    list->setComputePushConstants(0, &sigma_tangent, 0, sizeof(sigma_tangent));
    list->dispatch(width / 8, height / 8, 1);
  };

  auto settings = CommonSettings(width, height);
  // Rotate 90 degrees about view Z and hold the pose for both frames.
  const std::array<float, 16> rotation{0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  std::ranges::copy(rotation, settings.worldToViewMatrix);
  std::ranges::copy(rotation, settings.worldToViewMatrixPrev);
  const float to_sun_view[] = {0.6f, 0.0f, 0.8f};
  float to_sun_world[3];
  if (!SigmaWorldDirection(rotation, to_sun_view, to_sun_world) || !IsSigmaUnitDirection(to_sun_world) ||
      !CheckSigmaDirection(settings, to_sun_world, to_sun_view)) return false;

  const auto planes = guides.Planes();
  const auto image = [](const NrdPlane& value) { return NrdBounceImage{value.texture, value.view}; };
  const NrdBounceImage images[] = {image(planes.motion), image(planes.normal_roughness), image(planes.view_z),
                                 image(penumbra.Plane()), image(encoded.Plane())};
  for (uint32_t i = 0; i < 2; ++i) {
    const NrdBounceFrame frame{settings.viewToClipMatrix, settings.worldToViewMatrix, settings.viewToClipMatrixPrev,
        settings.worldToViewMatrixPrev, settings.cameraJitter, settings.cameraJitterPrev, width, height, i,
        settings.timeDeltaBetweenFrames, i ? NrdBounceHistory::kContinue : NrdBounceHistory::kClearAndRestart};
    list->begin();
    if (i == 0) {
      guides.Upload(*list);
      send(distance, RenderFormat::R32_FLOAT, 0);
      send(legacy, rgba8, slice);
      send(midshadow, r8, 2 * slice);
      const float bad_directions[][3] = {{0, 0, 0}, {2, 0, 0}, {std::numeric_limits<float>::quiet_NaN(), 0, 0}};
      for (const auto& bad : bad_directions) {
        if (auto* invalid = api->record(sigma.get(), *list, frame, bad, images)) {
          api->release(invalid);
          list->end();
          return Fail("SIGMA accepted an invalid light direction");
        }
      }
      run(0, distance, penumbra);
    }
    const std::unique_ptr<void, decltype(api->release)> recorded(
        api->record(sigma.get(), *list, frame, to_sun_world, images), api->release);
    if (!recorded) {
      list->end();
      return Fail("record SIGMA shadow");
    }
    run(1, encoded, resolved);
    list->barriers(RenderBarrierStage::GRAPHICS_AND_COMPUTE,
                   RenderTextureBarrier(resolved.texture.get(), RenderTextureLayout::SHADER_READ));
    if (i == 1) {
      copy(penumbra, r16f, 0);
      copy(resolved, rgba8, slice);
      run(2, midshadow, resolved);
      copy(resolved, rgba8, 2 * slice);
    }
    list->end();
    queue->executeCommandLists(list.get(), fence.get());
    api->submitted(recorded.get());
    queue->waitForCommandFence(fence.get());
  }
  std::cout << "SIGMA CLEAR_AND_RESTART and CONTINUE submitted\n";

  const auto* result = static_cast<const uint8_t*>(readback->map());
  if (!result) return Fail("map SIGMA readback");
  const auto half_at = [&](uint32_t x, uint32_t y) {
    uint16_t value;
    std::memcpy(&value, result + y * pitch + 2 * x, sizeof(value));
    return value;
  };
  const auto at = [&](uint32_t offset, uint32_t x, uint32_t y, uint32_t channel) {
    return result[offset + y * pitch + 4 * x + channel];
  };
  const auto hit = half_at(16, 40);
  const auto weighted_hit = half_at(17, 40);
  const auto clamped_hit = half_at(18, 40);
  const auto miss = half_at(112, 40);
  const auto excluded = half_at(16, 2);
  const auto dark = at(slice, 16, 40, 1);
  const auto open = at(slice, 112, 40, 1);
  const auto mid = at(2 * slice, 16, 40, 1);
  const auto fallback = at(2 * slice, 16, 2, 1);
  const auto neither = at(2 * slice, 112, 2, 1);
  const auto both = at(2 * slice, 112, 16, 1);
  std::vector<Pixel> picture(size_t(width) * height), control(picture.size());
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const float value = at(slice, x, y, 1) / 255.0f;
      const float middle = at(2 * slice, x, y, 1) / 255.0f;
      picture[size_t(y) * width + x] = {value, value, value, 1.0f};
      control[size_t(y) * width + x] = {middle, middle, middle, 1.0f};
      if (at(2 * slice, x, y, 0) != 255 || at(2 * slice, x, y, 2) != (y < 8 ? 0 : 255) ||
          at(2 * slice, x, y, 3) != 255) {
        readback->unmap();
        return Fail("decode changes the legacy layout");
      }
    }
  }
  readback->unmap();
  std::cout << "penumbra half codes (hit, miss, excluded): " << hit << ' ' << miss << ' ' << excluded << '\n'
            << "legacy green (shadow, lit, half-encoded, fallback): " << int(dark) << ' ' << int(open) << ' '
            << int(mid) << ' ' << int(fallback) << '\n'
            << "openness (city, car, both, neither): " << int(mid) << ' ' << int(fallback) << ' '
            << int(both) << ' ' << int(neither) << '\n';
  if (!WriteImage("sigma-shadow.ppm", picture.data(), width, height) ||
      !WriteImage("sigma-midshadow.ppm", control.data(), width, height)) return false;
  // A typed R16F store may differ by one half code from rounding the ideal value to nearest.
  if (std::abs(int(hit) - 0x33ae) > 1 || miss != 0x7bff || excluded != 0)
    return Fail("directional penumbra units, miss or exclusion");
  if (std::abs(int(weighted_hit) - 0x2fb6) > 1)
    return Fail("the packed radius must follow the per-pixel weight");
  if (std::abs(int(clamped_hit) - 0x2bb6) > 1)
    return Fail("the packed radius must preserve a small per-pixel weight");
  if (dark > 2 || open < 253 || fallback != 48) return Fail("SIGMA shadow, open, or excluded receiver");
  if (both != 48 || neither != 255) return Fail("SIGMA changed the car shadow or untraced openness");
  if (mid != 64) return Fail("half-encoded shadow must decode to quarter openness");

  // A vertical blocker and a uniformly sampled disc give a known 10-90 edge.
  // Its centre is on a SIGMA tile boundary, where a centre ray cuts the edge.
  if (!guides.Fill(0, {}, kDark, 10.0f)) return Fail("disc fixture guides");
  const float disc_view[] = {0.6f, 0.0f, -0.8f};
  float disc_world[3];
  if (!SigmaWorldDirection(rotation, disc_view, disc_world)) return Fail("disc light direction");
  sigma_tangent = 8.0f / 38.4f;  // 8 m blocker, 10 m depth, 96 rows.
  for (uint32_t sampled = 0; sampled < 2; ++sampled) {
    std::array<double, 128> profile{};
    for (uint32_t i = 0; i < 48; ++i) {
      auto* input = static_cast<uint8_t*>(upload->map());
      if (!input) return Fail("disc upload");
      for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) {
        const float s = std::clamp((float(x) + 0.5f - 80.0f) / 8.0f, -1.0f, 1.0f);
        const float visible = 0.5f + (std::asin(s) + s * std::sqrt(std::max(0.0f, 1.0f - s*s))) / 3.14159265358979323846f;
        uint32_t hash = x * 0x1f123bb5u ^ y * 0x5f356495u ^ (19u + i) * 0x9e3779b9u;
        hash ^= hash >> 16; hash *= 0x7feb352du; hash ^= hash >> 15; hash *= 0x846ca68bu; hash ^= hash >> 16;
        const float u = float(hash >> 8) / 16777216.0f;
        const bool hit = sampled ? u >= visible : x < 80;
        const float metres = hit ? 8.0f : 65504.0f;
        std::memcpy(input + y*pitch + 4*x, &metres, sizeof(metres));
        const uint8_t pixel[]{255, 255, 255, uint8_t(sigma_disc_fixture::kSigmaSampledDiscWeight * 255.0f + 0.5f)};
        std::memcpy(input + slice + y*pitch + 4*x, pixel, sizeof(pixel));
      }
      upload->unmap();
      const NrdBounceFrame frame{settings.viewToClipMatrix, settings.worldToViewMatrix, settings.viewToClipMatrixPrev,
          settings.worldToViewMatrixPrev, settings.cameraJitter, settings.cameraJitterPrev, width, height, i,
          settings.timeDeltaBetweenFrames, i ? NrdBounceHistory::kContinue : NrdBounceHistory::kClearAndRestart};
      list->begin();
      if (i == 0) guides.Upload(*list);
      send(distance, RenderFormat::R32_FLOAT, 0); send(legacy, rgba8, slice); run(0, distance, penumbra);
      const std::unique_ptr<void, decltype(api->release)> recorded(api->record(sigma.get(), *list, frame, disc_world, images), api->release);
      if (!recorded) { list->end(); return Fail("disc SIGMA record"); }
      if (i >= 32) copy(encoded, r8, 0);
      list->end(); queue->executeCommandLists(list.get(), fence.get()); api->submitted(recorded.get());
      queue->waitForCommandFence(fence.get());
      if (i >= 32) {
        const auto* output = static_cast<const uint8_t*>(readback->map());
        if (!output) return Fail("disc readback");
        for (uint32_t y = 16; y < 80; ++y) for (uint32_t x = 0; x < width; ++x) {
          const double v = output[y*pitch + x] / 255.0;
          profile[x] += v*v / (16.0 * 64.0);
        }
        readback->unmap();
      }
    }
    const auto crossing = [&](double target) {
      for (uint32_t x = 1; x < width; ++x) if (profile[x-1] < target && profile[x] >= target)
        return double(x-1) + (target-profile[x-1]) / (profile[x]-profile[x-1]);
      return -1000.0;
    };
    if (!sampled) {
      if (profile[80] - profile[79] < 0.9) return Fail("disc centre control must expose the tile edge");
    } else {
      const double width_10_90 = crossing(0.9) - crossing(0.1);
      double step = 0.0;
      for (uint32_t x = 68; x <= 92; ++x) step = std::max(step, std::abs(profile[x] - profile[x-1]));
      std::cout << "sampled disc 10-90 width " << width_10_90 << ", maximum step " << step << '\n';
      if (std::abs(width_10_90 / 10.992781 - 1.0) > 0.1 || step > 0.2)
        return Fail("sampled disc width or tile continuity");
    }
  }
  return true;
}
