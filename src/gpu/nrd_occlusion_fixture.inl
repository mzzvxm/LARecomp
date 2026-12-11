bool RunOcclusion(RenderDevice& device, RenderShaderFormat format) {
  constexpr uint16_t width = kFilterWidth, height = kFilterHeight;
  const char* directory = std::getenv("LARECOMP_NRD_DIRECTORY");
  const char* key = std::getenv("LARECOMP_NRD_TOOLCHAIN_KEY");
  if (!directory || !key) return Fail("occlusion fixture requires a local component");
  struct Exports { NrdOcclusionShaderExport shader = nullptr; };
  std::string error;
  const auto module = NrdModule::Open<Exports>(directory, key,
      [](const NrdModule& source, Exports& exports, std::string& reason) {
        exports.shader = reinterpret_cast<NrdOcclusionShaderExport>(source.Resolve("LarecompNrdOcclusionShaderV1"));
        if (exports.shader) return true;
        reason = "missing occlusion pack shader";
        return false;
      }, error);
  if (!module) return Fail(error.c_str());
  auto queue = device.createCommandQueue(RenderCommandListType::DIRECT);
  nrd::ReblurSettings settings;
  settings.hitDistanceParameters = {1.5f * 1024.0f, 0.0f, 1.0f};
  ConfigureWorldAoReblur(settings);
  auto dispatch = NrdDispatch::CreateOcclusion(device, format, kNrd, {}, width, height, settings, &std::cout);
  Consumer consumer;
  if (!queue || !dispatch || !consumer.Init(device, format)) return Fail("occlusion setup");
  FilterSlot slot(*queue);
  Image distance, input, output;
  if (!slot.Init(device, consumer, AllocationProbe(format), width, height) ||
      !distance.Init(device, kStorage, width, height, RenderFormat::R32_FLOAT) ||
      !input.Init(device, kStorage, width, height, RenderFormat::R16_FLOAT) ||
      !output.Init(device, kStorage, width, height, RenderFormat::R32_FLOAT)) return Fail("occlusion images");
  const uint32_t pitch = Align(width * sizeof(float), 256);
  const uint32_t half_pitch = Align(width * sizeof(uint16_t), 256);
  auto upload = device.createBuffer(RenderBufferDesc::UploadBuffer(pitch * height));
  auto readback = device.createBuffer(RenderBufferDesc::ReadbackBuffer(pitch * height));
  auto packed_readback = device.createBuffer(RenderBufferDesc::ReadbackBuffer(half_pitch * height));
  if (!upload || !readback || !packed_readback || !slot.images->Fill(0, {}, kDark, 8.0f)) return Fail("occlusion staging");
  auto* bytes = static_cast<std::byte*>(upload->map());
  if (!bytes) return Fail("occlusion upload map");
  for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) {
    const float value = x < width / 2 ? 0.3f : (y < height / 2 ? -1.0f : -2.0f);
    std::memcpy(bytes + y * pitch + x * sizeof(float), &value, sizeof(value));
  }
  upload->unmap();
  auto& list = *slot.list;
  list.begin();
  slot.images->Upload(list);
  list.barriers(RenderBarrierStage::COPY, RenderTextureBarrier(distance.texture.get(), RenderTextureLayout::COPY_DEST));
  const auto footprint = [&](RenderBuffer& buffer) {
    return RenderTextureCopyLocation::PlacedFootprint(&buffer, RenderFormat::R32_FLOAT, width, height, 1, pitch / sizeof(float), 0);
  };
  list.copyTextureRegion(RenderTextureCopyLocation::Subresource(distance.texture.get()), footprint(*upload));
  RenderDescriptorSetBuilder bindings;
  bindings.begin();
  const auto distance_slot = bindings.addTexture(0);
  const auto output_slot = bindings.addReadWriteTexture(1);
  bindings.end();
  RenderPipelineLayoutBuilder builder;
  builder.begin(false, false);
  builder.addDescriptorSet(bindings);
  builder.addPushConstant(0, 1, sizeof(float), RenderShaderStageFlag::COMPUTE);
  builder.end();
  auto layout = builder.create(&device);
  auto set = bindings.create(&device);
  uint32_t code_bytes = 0;
  const void* code = module->shader(format == RenderShaderFormat::SPIRV, &code_bytes);
  auto shader = code && code_bytes ? device.createShader(code, code_bytes, "Pack", format) : nullptr;
  auto pipeline = layout && shader ? device.createComputePipeline({layout.get(), shader.get(), 8, 8, 1}) : nullptr;
  if (!layout || !set || !pipeline) { list.end(); return Fail("occlusion pack setup"); }
  const RenderTextureBarrier pack_barriers[] = {{distance.texture.get(), RenderTextureLayout::SHADER_READ},
                                                {input.texture.get(), RenderTextureLayout::GENERAL}};
  list.barriers(RenderBarrierStage::COMPUTE, pack_barriers, 2);
  set->setTexture(distance_slot, distance.texture.get(), RenderTextureLayout::SHADER_READ, distance.view.get());
  set->setTexture(output_slot, input.texture.get(), RenderTextureLayout::GENERAL, input.view.get());
  constexpr float reach = 1.5f;
  list.setComputePipelineLayout(layout.get());
  list.setComputeDescriptorSet(set.get(), 0);
  list.setComputePushConstants(0, &reach, 0, sizeof(reach));
  list.setPipeline(pipeline.get());
  list.dispatch((width + 7) / 8, (height + 7) / 8, 1);
  auto common = CommonSettings(width, height);
  common.accumulationMode = nrd::AccumulationMode::CLEAR_AND_RESTART;
  auto planes = slot.images->Planes();
  NrdOcclusionPlanes occlusion{planes.motion, planes.normal_roughness, planes.view_z, input.Plane(), output.Plane()};
  auto recorded = dispatch->RecordOcclusion(list, common, occlusion, {slot.images});
  if (!recorded) { list.end(); return Fail("record diffuse occlusion"); }
  list.barriers(RenderBarrierStage::COPY, RenderTextureBarrier(input.texture.get(), RenderTextureLayout::COPY_SOURCE));
  list.copyTextureRegion(RenderTextureCopyLocation::PlacedFootprint(packed_readback.get(), RenderFormat::R16_FLOAT,
                                                                   width, height, 1, half_pitch / 2, 0),
                         RenderTextureCopyLocation::Subresource(input.texture.get()));
  list.barriers(RenderBarrierStage::COPY, RenderTextureBarrier(output.texture.get(), RenderTextureLayout::COPY_SOURCE));
  list.copyTextureRegion(footprint(*readback), RenderTextureCopyLocation::Subresource(output.texture.get()));
  list.end();
  queue->executeCommandLists(&list, slot.fence.get());
  recorded->MarkSubmitted();
  queue->waitForCommandFence(slot.fence.get());
  const auto* packed = static_cast<const std::byte*>(packed_readback->map());
  if (!packed) return Fail("occlusion pack readback map");
  const auto half_at = [&](uint32_t x, uint32_t y) {
    uint16_t value;
    std::memcpy(&value, packed + y * half_pitch + x * sizeof(value), sizeof(value));
    return value;
  };
  const auto packed_near = half_at(width / 4, height / 4);
  const auto packed_miss = half_at(3 * width / 4, height / 4);
  const auto packed_invalid = half_at(3 * width / 4, 3 * height / 4);
  packed_readback->unmap();
  if (packed_near != 0x0a66 || packed_miss != 0x3c00 || packed_invalid != 0x3c00)
    return Fail("occlusion pack: near, miss or invalid value");
  const auto* result = static_cast<const std::byte*>(readback->map());
  if (!result) return Fail("occlusion readback map");
  float near_value, miss_value;
  std::memcpy(&near_value, result + (height / 2) * pitch + (width / 4) * sizeof(float), sizeof(float));
  std::memcpy(&miss_value, result + (height / 2) * pitch + (3 * width / 4) * sizeof(float), sizeof(float));
  readback->unmap();
  std::cout << "occlusion output near=" << near_value << " miss=" << miss_value << '\n';
  if (!(std::isfinite(near_value) && std::isfinite(miss_value) && near_value < 0.1f && miss_value > 0.8f))
    return Fail("diffuse occlusion output lost the near/open distinction");

  // A plane at each distance has a known bounded-ray visibility. Accumulate
  // actual packed samples and compare the converged output with those draws.
  constexpr double distances[] = {0.1, 0.25, 0.5, 0.75};
  constexpr double expected[] = {0.323948, 0.639213, 0.903426, 0.988858};
  constexpr uint32_t frames = 128, warmup = 96;
  for (uint32_t band = 0; band < 4; ++band) {
    dispatch = NrdDispatch::CreateOcclusion(device, format, kNrd, {}, width, height, settings, &std::cout);
    if (!dispatch) return Fail("occlusion convergence setup");
    double sampled = 0.0, filtered = 0.0;
    uint64_t count = 0;
    for (uint32_t frame = 0; frame < frames; ++frame) {
      if (!slot.images->Fill(frame, {}, kDark, 8.0f)) return Fail("occlusion convergence guides");
      bytes = static_cast<std::byte*>(upload->map());
      if (!bytes) return Fail("occlusion convergence upload map");
      for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) {
        uint32_t h = x * 0x1f123bb5u ^ y * 0x5f356495u ^ frame * 0x9e3779b9u;
        h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
        const double u = double(h & 0xffffu) / 65536.0;
        h ^= 0x85ebca6bu; h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15;
        const double v = double(h & 0xffffu) / 65536.0;
        const double hit = reach * distances[band] / std::max(0.08, std::sqrt(1.0 - u));
        const bool miss = hit > reach * (1.0 - std::sqrt(v));
        const float value = miss ? -1.0f : float(hit);
        std::memcpy(bytes + y * pitch + x * sizeof(float), &value, sizeof(value));
        if (frame >= warmup && x >= 16 && x < width - 16 && y >= 16 && y < height - 16) {
          sampled += miss ? 1.0 : 0.0;
          ++count;
        }
      }
      upload->unmap();
      list.begin();
      slot.images->Upload(list);
      list.barriers(RenderBarrierStage::COPY, RenderTextureBarrier(distance.texture.get(), RenderTextureLayout::COPY_DEST));
      list.copyTextureRegion(RenderTextureCopyLocation::Subresource(distance.texture.get()), footprint(*upload));
      list.barriers(RenderBarrierStage::COMPUTE, pack_barriers, 2);
      list.setComputePipelineLayout(layout.get());
      list.setComputeDescriptorSet(set.get(), 0);
      list.setComputePushConstants(0, &reach, 0, sizeof(reach));
      list.setPipeline(pipeline.get());
      list.dispatch((width + 7) / 8, (height + 7) / 8, 1);
      common.frameIndex = frame;
      common.accumulationMode = frame ? nrd::AccumulationMode::CONTINUE : nrd::AccumulationMode::CLEAR_AND_RESTART;
      auto pass = dispatch->RecordOcclusion(list, common, occlusion, {slot.images});
      if (!pass) { list.end(); return Fail("occlusion convergence record"); }
      list.barriers(RenderBarrierStage::COPY, RenderTextureBarrier(output.texture.get(), RenderTextureLayout::COPY_SOURCE));
      list.copyTextureRegion(footprint(*readback), RenderTextureCopyLocation::Subresource(output.texture.get()));
      list.end();
      queue->executeCommandLists(&list, slot.fence.get());
      pass->MarkSubmitted();
      queue->waitForCommandFence(slot.fence.get());
      if (frame < warmup) continue;
      result = static_cast<const std::byte*>(readback->map());
      if (!result) return Fail("occlusion convergence readback map");
      for (uint32_t y = 16; y < height - 16; ++y) for (uint32_t x = 16; x < width - 16; ++x) {
        float value;
        std::memcpy(&value, result + y * pitch + x * sizeof(value), sizeof(value));
        filtered += value;
      }
      readback->unmap();
    }
    sampled /= double(count);
    filtered /= double(count);
    std::cout << "occlusion convergence band=" << band << " expected=" << expected[band]
              << " sampled=" << sampled << " filtered=" << filtered << '\n';
    if (!std::isfinite(filtered) || std::abs(sampled - expected[band]) > 0.005 ||
        std::abs(filtered - expected[band]) > 0.005)
      return Fail("occlusion convergence changed bounded visibility");
  }
  return true;
}
