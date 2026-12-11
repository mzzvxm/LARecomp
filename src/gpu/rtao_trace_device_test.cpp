// Device fixture for the production world-AO trace.
#define NOMINMAX
#define main parity_fixture_main
#include "rt_as_parity_test.cpp"
#undef main
#include "rtao_rules.h"
#include "rtao_trace_clean.h"
#include "rtao_trace_plant.h"
namespace {
using mcla::gpu::rtao::RtAoPush;
constexpr auto kTextureFlags = RenderTextureFlag::STORAGE | RenderTextureFlag::UNORDERED_ACCESS;
struct Image {
  std::unique_ptr<RenderTexture> texture;
  std::unique_ptr<RenderTextureView> view;
  bool Init(RenderDevice& d, RenderFormat f, RenderTextureFlags flags = kTextureFlags) {
    texture = d.createTexture(RenderTextureDesc::Texture2D(1, 1, 1, f, flags));
    if (texture) view = texture->createTextureView(RenderTextureViewDesc::Texture2D(f));
    return bool(view);
  }
};
std::unique_ptr<RenderBuffer> Data(RenderDevice& d, const void* source, size_t bytes) {
  auto b = d.createBuffer(RenderBufferDesc::UploadBuffer(bytes, RenderBufferFlag::STORAGE));
  if (!b) return {};
  void* p = b->map();
  if (!p) return {};
  std::memcpy(p, source, bytes);
  b->unmap();
  return b;
}
struct Mesh {
  As as;
  std::unique_ptr<RenderBuffer> vertices, indices;
};
bool MakeMesh(RenderDevice& d, Commands& c, Mesh& mesh, float near_z, float far_z,
              bool near_opaque, bool split) {
  const float vertices[][3] = {
    {-50,-50,far_z}, {50,-50,far_z}, {0,50,far_z},
    {-50,-50,near_z}, {50,-50,near_z}, {0,50,near_z}};
  const uint32_t indices[] = {0,1,2, 3,4,5};
  mesh.vertices = Upload(d, vertices, sizeof(vertices));
  mesh.indices = Upload(d, indices, sizeof(indices));
  if (!mesh.vertices || !mesh.indices) return false;
  using F = RenderFormat;
  const RenderBottomLevelASMesh geometry[] = {
    {{mesh.indices.get(),0}, {mesh.vertices.get(),0}, F::R32_UINT, F::R32G32B32_FLOAT,
     split ? 3u : 6u, 6, 12, true},
    {{mesh.indices.get(),12}, {mesh.vertices.get(),0}, F::R32_UINT, F::R32G32B32_FLOAT,
     3, 6, 12, near_opaque}};
  RenderBottomLevelASBuildInfo info;
  d.setBottomLevelASBuildInfo(info, geometry, split ? 2 : 1, false, true, false);
  mesh.as = AllocateAs(d, RenderAccelerationStructureType::BOTTOM_LEVEL, info.accelerationStructureSize);
  auto scratch = d.createBuffer(RenderBufferDesc::DefaultBuffer(info.scratchSize, kScratch));
  if (!mesh.as.structure || !scratch) return false;
  c.list->begin();
  c.list->barriers(kBuild, RenderBufferBarrier(scratch.get(), kReadWrite));
  c.list->buildBottomLevelAS(mesh.as.structure.get(), {scratch.get(),0}, info);
  c.list->barriers(kBuild, RenderBufferBarrier(mesh.as.buffer.get(), RenderBufferAccess::READ));
  c.Submit();
  return true;
}
bool RunTrace(RenderDevice& d, const std::vector<char>& code) {
  Commands c;
  Mesh city, car;
  if (!c.Init(d) || !MakeMesh(d, c, city, 3.0f, 2.0f, false, true) ||
      !MakeMesh(d, c, car, 3.0f, 4.0f, true, false)) return Fail("fixture geometry");
  RenderTopLevelASInstance instances[] = {
      {{car.as.buffer.get(),0}, 0, 1, 0, true, {}},
      {{city.as.buffer.get(),0}, 0x800000, 0x80, 0, true, {}}};
  instances[0].bottomLevelASObject = car.as.structure.get();
  instances[1].bottomLevelASObject = city.as.structure.get();
  RenderTopLevelASBuildInfo top_info;
  d.setTopLevelASBuildInfo(top_info, instances, 2, false, true);
  auto top_upload = Upload(d, top_info.instancesBufferData.data(), top_info.instancesBufferData.size());
  auto top = AllocateAs(d, RenderAccelerationStructureType::TOP_LEVEL, top_info.accelerationStructureSize);
  auto scratch = d.createBuffer(RenderBufferDesc::DefaultBuffer(top_info.scratchSize, kScratch));
  if (!top_upload || !top.structure || !scratch) return Fail("fixture TLAS");
  c.list->begin();
  c.list->barriers(kBuild, RenderBufferBarrier(scratch.get(), kReadWrite));
  c.list->buildTopLevelAS(top.structure.get(), {scratch.get(),0}, {top_upload.get(),0}, top_info);
  c.list->barriers(kBuild, RenderBufferBarrier(top.buffer.get(), RenderBufferAccess::READ));
  c.Submit();

  // The city data has two triangles, first opaque and then alpha-tested.
  // Positions and indices match the BLAS; texture coordinates are constant.
  std::array<uint32_t, 64> pool{};
  pool[0]=0; pool[1]=1; pool[2]=2; pool[3]=3; pool[4]=4; pool[5]=5;
  const float positions[] = {-50,-50,2, 50,-50,2, 0,50,2, -50,-50,3, 50,-50,3, 0,50,3};
  std::memcpy(pool.data()+6, positions, sizeof(positions));
  // Corners at bytes 96..143 and run IDs at 144; run table at 148.
  pool[37] = 0; pool[38] = 2; // material 0; run has UVs
  pool[39] = 0; pool[40] = 0x3c003c00u; // bias zero, scale one
  const uint32_t sectors[] = {0,24,96,144, 148,2,1,7};
  const uint32_t materials[8] = {};
  const uint32_t textures[] = {2, 0x00010001, 1, 0};
  const uint32_t rows[4] = {};
  const uint32_t indices[] = {0,1,2,3,4,5};
  // Shading normal differs from geometry so the secondary ray can re-enter
  // the snapped primary triangle; it must not be reported as contact.
  const float normals[] = {-.995f,0,-.1f, -.995f,0,-.1f, -.995f,0,-.1f,
                           -.995f,0,-.1f, -.995f,0,-.1f, -.995f,0,-.1f};
  auto bpool = Data(d, pool.data(), sizeof(pool));
  auto bsectors = Data(d, sectors, sizeof(sectors));
  auto bmaterials = Data(d, materials, sizeof(materials));
  auto btextures = Data(d, textures, sizeof(textures));
  auto brows = Data(d, rows, sizeof(rows));
  auto bindices = Data(d, indices, sizeof(indices));
  auto bnormals = Data(d, normals, sizeof(normals));
  if (!bpool || !bsectors || !bmaterials || !btextures || !brows || !bindices || !bnormals)
    return Fail("fixture scene buffers");
  RenderDescriptorSetBuilder heap_builder, out_builder, scene_builder;
  heap_builder.begin(); heap_builder.addTexture(0, 32768); heap_builder.end(true,32768);
  out_builder.begin();
  for (uint32_t i = 0; i < 4; ++i) out_builder.addReadWriteTexture(i);
  out_builder.addReadWriteByteAddressBuffer(4); out_builder.addReadWriteTexture(5); out_builder.end();
  scene_builder.begin();
  scene_builder.addAccelerationStructure(0); scene_builder.addStructuredBuffer(1);
  scene_builder.addByteAddressBuffer(2); scene_builder.addByteAddressBuffer(3);
  scene_builder.addByteAddressBuffer(4); scene_builder.addStructuredBuffer(5);
  scene_builder.addByteAddressBuffer(6); scene_builder.addStructuredBuffer(7);
  scene_builder.addStructuredBuffer(8); scene_builder.addStructuredBuffer(9);
  scene_builder.addStructuredBuffer(10); scene_builder.addStructuredBuffer(11); scene_builder.end();
  auto heap = heap_builder.create(&d), out = out_builder.create(&d), scene = scene_builder.create(&d);
  if (!heap || !out || !scene) return Fail("fixture descriptor sets");
  scene->setAccelerationStructure(0, top.structure.get());
  RenderBufferStructuredView stride(16);
  scene->setBuffer(1, brows.get(), sizeof(rows), &stride);
  scene->setBuffer(2, bindices.get(), sizeof(indices));
  scene->setBuffer(3, bnormals.get(), sizeof(normals));
  scene->setBuffer(4, bindices.get(), sizeof(indices));
  scene->setBuffer(5, bmaterials.get(), sizeof(materials), &stride);
  scene->setBuffer(6, bpool.get(), sizeof(pool));
  scene->setBuffer(7, bsectors.get(), sizeof(sectors), &stride);
  scene->setBuffer(8, bmaterials.get(), sizeof(materials), &stride);
  scene->setBuffer(9, btextures.get(), sizeof(textures), &stride);
  scene->setBuffer(10, brows.get(), sizeof(rows), &stride);
  scene->setBuffer(11, brows.get(), sizeof(rows), &stride);
  Image depth, normal, alpha, signal, out_depth, out_normal, share, distance;
  using F = RenderFormat;
  if (!depth.Init(d,F::R32G32B32A32_FLOAT) || !normal.Init(d,F::R32G32B32A32_FLOAT) ||
      !alpha.Init(d,F::R32G32B32A32_FLOAT) || !signal.Init(d,F::R16G16B16A16_FLOAT) ||
      !out_depth.Init(d,F::R32_FLOAT) || !out_normal.Init(d,F::R16G16B16A16_FLOAT) ||
      !share.Init(d,F::R16G16_FLOAT) || !distance.Init(d,F::R32_FLOAT)) return Fail("fixture images");
  Image* inputs[] = {&depth,&normal,&alpha};
  for (uint32_t i=0;i<3;++i) heap->setTexture(i,inputs[i]->texture.get(),RenderTextureLayout::SHADER_READ,inputs[i]->view.get());
  Image* outputs[] = {&signal,&out_depth,&out_normal,&share,&distance};
  for (uint32_t i=0;i<5;++i) out->setTexture(i<4?i:5,outputs[i]->texture.get(),RenderTextureLayout::GENERAL,outputs[i]->view.get());
  auto stats = d.createBuffer(RenderBufferDesc::DefaultBuffer(28,RenderBufferFlag::STORAGE|RenderBufferFlag::UNORDERED_ACCESS));
  auto upload = d.createBuffer(RenderBufferDesc::UploadBuffer(768));
  auto readback = d.createBuffer(RenderBufferDesc::ReadbackBuffer(256));
  if (!stats || !upload || !readback) return Fail("fixture staging buffers");
  out->setBuffer(4,stats.get(),28);
  RenderPipelineLayoutBuilder layout_builder;
  layout_builder.begin(false,false);
  for (int i=0;i<4;++i) layout_builder.addDescriptorSet(heap_builder);
  layout_builder.addDescriptorSet(out_builder); layout_builder.addDescriptorSet(scene_builder);
  layout_builder.addPushConstant(0,6,sizeof(RtAoPush),RenderShaderStageFlag::COMPUTE);
  layout_builder.end();
  auto layout=d.createPipelineLayout(layout_builder.layoutDesc);
  auto shader=d.createShader(code.data(),code.size(),"main",RenderShaderFormat::DXIL);
  auto pipeline=layout && shader ? d.createComputePipeline({layout.get(),shader.get(),8,8,1}) : nullptr;
  if (!pipeline) return Fail("production trace pipeline");
  float result[5] = {};
  for (uint32_t test=0; test<5; ++test) {
    auto* data=static_cast<uint8_t*>(upload->map());
    if (!data) return Fail("fixture upload map");
    std::memset(data,0,768);
    const uint32_t depth_bits=std::bit_cast<uint32_t>(4.0f) | (test==3 ? 1u : 0u);
    std::memcpy(data,&depth_bits,sizeof(depth_bits));
    const float normal_data[] = {1,1,0,0};
    const float alpha_data[] = {0,0,0,test==2 ? 0.0f : 1.0f};
    std::memcpy(data+256,normal_data,sizeof(normal_data));
    std::memcpy(data+512,alpha_data,sizeof(alpha_data));
    upload->unmap();
    RtAoPush push{};
    push.slots[0]=0; push.slots[1]=1; push.slots[2]=0xffffffffu;
    push.slots[3]=1u|(3u<<4u)|(128u<<12u)|(1u<<24u);
    push.sizes[0]=push.sizes[1]=push.sizes[2]=push.sizes[3]=1;
    push.trace[1]=test==0?0u:test==3?1u:0x80u;
    // The farther triangle must also lie within the sampled bounded ray.
    push.lens[0]=push.lens[1]=0.001f; push.lens[2]=50; push.lens[3]=50;
    push.look[2]=5;
    push.box_min[0]=push.box_min[1]=push.box_min[2]=1;
    if (test==4) {
      for (int i=0; i<3; ++i) { push.box_min[i]=-10; push.box_max[i]=10; }
      push.look[2]=0.4f;
    }
    push.rate[0]=push.rate[1]=0xffffffffu;
    c.list->begin();
    for (uint32_t i=0;i<3;++i) {
      c.list->barriers(RenderBarrierStage::COPY,RenderTextureBarrier(inputs[i]->texture.get(),RenderTextureLayout::COPY_DEST));
      c.list->copyTextureRegion(RenderTextureCopyLocation::Subresource(inputs[i]->texture.get()),
          RenderTextureCopyLocation::PlacedFootprint(upload.get(),F::R32G32B32A32_FLOAT,1,1,1,16,i*256));
      c.list->barriers(kBuild,RenderTextureBarrier(inputs[i]->texture.get(),RenderTextureLayout::SHADER_READ));
    }
    for (Image* image:outputs) c.list->barriers(kBuild,RenderTextureBarrier(image->texture.get(),RenderTextureLayout::GENERAL));
    c.list->barriers(kBuild,RenderBufferBarrier(stats.get(),kReadWrite));
    c.list->setComputePipelineLayout(layout.get());
    for (uint32_t i=0;i<4;++i) c.list->setComputeDescriptorSet(heap.get(),i);
    c.list->setComputeDescriptorSet(out.get(),4); c.list->setComputeDescriptorSet(scene.get(),5);
    c.list->setPipeline(pipeline.get()); c.list->setComputePushConstants(0,&push,0,sizeof(push));
    c.list->dispatch(1,1,1);
    c.list->barriers(RenderBarrierStage::COPY,RenderTextureBarrier(distance.texture.get(),RenderTextureLayout::COPY_SOURCE));
    c.list->copyTextureRegion(RenderTextureCopyLocation::PlacedFootprint(readback.get(),F::R32_FLOAT,1,1,1,64,0),
                              RenderTextureCopyLocation::Subresource(distance.texture.get()));
    c.Submit();
    auto* mapped=static_cast<const float*>(readback->map());
    if (!mapped) return Fail("fixture readback");
    result[test]=*mapped; readback->unmap();
  }
  std::printf("miss=%g near=%g cutout=%g self=%g car-near=%g\n",result[0],result[1],result[2],result[3],result[4]);
  if (result[0]!=-1 || !(result[1]>1 && result[1]<2) ||
      !(result[2]>result[1]*1.8f && result[2]<result[1]*2.2f) || result[3]!=-1 ||
      std::abs(result[4]-result[1]) > 0.001f)
    return Fail("production trace results");
  std::puts("PASS production trace miss, closest accepted, real alpha cutout and self-hit");
  return true;
}
} // namespace
int main(int argc,char** argv) {
  if (argc > 2 || (argc == 2 && std::strcmp(argv[1], "--plant-miss") != 0)) {
    std::fprintf(stderr, "usage: %s [--plant-miss]\n", argv[0]);
    return 2;
  }
  if (!EnableD3D12Validation()) return 1;
  auto render_interface=CreateD3D12Interface();
  auto device=render_interface ? render_interface->createDevice("") : nullptr;
  if (!device || !device->getCapabilities().rayQuery) return Fail("ray query device") ? 0 : 1;
  const auto* data = argc == 2 ? rtao_trace_plant : rtao_trace_clean;
  const size_t size = argc == 2 ? sizeof(rtao_trace_plant) : sizeof(rtao_trace_clean);
  const std::vector<char> code(data, data + size);
  const bool pass=!code.empty() && RunTrace(*device,code);
  return pass && CheckD3D12Validation(*device) ? 0 : 1;
}
