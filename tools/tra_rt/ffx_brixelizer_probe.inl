// Included by vulkan_worker_probe.cpp when linked against the x64 FidelityFX SDK.

void checkFfx(FfxErrorCode code, const char* call) {
  if (code != FFX_OK)
    throw std::runtime_error(std::string(call) + " returned " + std::to_string(code));
}

template <typename T>
void readScene(std::ifstream& file, T* dst, size_t count) {
  if (!file.read(reinterpret_cast<char*>(dst), count * sizeof(T)))
    throw std::runtime_error("Incomplete TRASCNE1 scene");
}

template <typename T>
void stageGeometry(Buffer& buffer, const std::vector<T>& data) {
  const auto size = data.size() * sizeof(T);
  buffer.initialize(false, nullptr, 0, 0, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
  void* mapped = nullptr;
  check(vkMapMemory(buffer.vk.device, buffer.memory, 0, size, 0, &mapped), "vkMapMemory geometry");
  std::copy(data.begin(), data.end(), static_cast<T*>(mapped));
  vkUnmapMemory(buffer.vk.device, buffer.memory);
}

FfxResource ffxBuffer(const Buffer& buffer, uint32_t stride, bool writable) {
  auto desc = ffxGetBufferResourceDescriptionVK(buffer.buffer, buffer.createInfo,
    writable ? FFX_RESOURCE_USAGE_UAV : FFX_RESOURCE_USAGE_READ_ONLY);
  desc.stride = stride;
  return ffxGetResourceVK(reinterpret_cast<void*>(buffer.buffer), desc, L"TRA worker buffer",
    writable ? FFX_RESOURCE_STATE_UNORDERED_ACCESS : FFX_RESOURCE_STATE_COMPUTE_READ);
}

struct Atlas {
  Vulkan& vk;
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};

  explicit Atlas(Vulkan& device) : vk(device) {}
  ~Atlas() {
    vkDestroyImage(vk.device, image, nullptr);
    vkFreeMemory(vk.device, memory, nullptr);
  }

  void create() {
    constexpr uint32_t size = FFX_BRIXELIZER_STATIC_CONFIG_SDF_ATLAS_SIZE;
    info.imageType = VK_IMAGE_TYPE_3D;
    info.format = VK_FORMAT_R8_UNORM;
    info.extent = {size, size, size};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    check(vkCreateImage(vk.device, &info, nullptr, &image), "vkCreateImage SDF atlas");
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(vk.device, image, &requirements);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    for (; allocate.memoryTypeIndex < vk.properties.memoryTypeCount; allocate.memoryTypeIndex++) {
      if ((requirements.memoryTypeBits & (1u << allocate.memoryTypeIndex)) &&
          (vk.properties.memoryTypes[allocate.memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
        break;
    }
    if (allocate.memoryTypeIndex >= vk.properties.memoryTypeCount)
      throw std::runtime_error("No device-local SDF atlas memory");
    check(vkAllocateMemory(vk.device, &allocate, nullptr, &memory), "vkAllocateMemory SDF atlas");
    check(vkBindImageMemory(vk.device, image, memory, 0), "vkBindImageMemory SDF atlas");
  }
};

struct Effects {
  std::unique_ptr<FfxBrixelizerContext> brixelizer;
  std::unique_ptr<FfxBrixelizerGIContext> gi;
  ~Effects() {
    if (gi)
      ffxBrixelizerGIContextDestroy(gi.get());
    if (brixelizer)
      ffxBrixelizerContextDestroy(brixelizer.get());
  }
};

#include "ffx_gi_frame_probe.inl"

int probeBrixelizer(const char* scenePath, const char* framePath, const LiveRequest* request = nullptr) {
  if (request) {
    // The host may spawn the worker before the scene file is published.
    // Wait for a non-empty scene file; the host renames it into place only
    // once fully written, so existence implies completeness.
    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, std::stoul(request->parent));
    for (int waited = 0; waited < 3600; waited++) {
      std::ifstream probe(scenePath, std::ios::binary);
      if (probe && probe.peek() != std::ifstream::traits_type::eof())
        break;
      if (parent && WaitForSingleObject(parent, 0) != WAIT_TIMEOUT) {
        CloseHandle(parent);
        return 0;
      }
      if (waited == 3599)
        throw std::runtime_error("Timed out waiting for TRASCNE1 scene");
      Sleep(50);
    }
    if (parent)
      CloseHandle(parent);
  }
  std::ifstream file(scenePath, std::ios::binary);
  std::array<char, 8> magic{};
  std::array<uint32_t, 4> counts{};
  std::array<float, 16> matrix{};
  readScene(file, magic.data(), magic.size());
  readScene(file, counts.data(), counts.size());
  readScene(file, matrix.data(), matrix.size());
  const auto [vertexCount, indexCount, width, height] = counts;
  if (std::string(magic.data(), magic.size()) != "TRASCNE1" || !vertexCount ||
      vertexCount > 900000 || !indexCount || indexCount > 900000 || indexCount % 3 ||
      !width || !height || width > 8192 || height > 8192)
    throw std::runtime_error("Invalid TRASCNE1 scene header");
  std::vector<std::array<float, 3>> points(vertexCount);
  std::vector<uint32_t> indices(indexCount);
  readScene(file, points.data(), points.size());
  readScene(file, indices.data(), indices.size());
  if (*std::max_element(indices.begin(), indices.end()) >= vertexCount || file.peek() != EOF)
    throw std::runtime_error("Invalid TRASCNE1 triangle data");
  FfxBrixelizerAABB bounds{};
  for (int i = 0; i < 3; i++)
    bounds.min[i] = bounds.max[i] = points[0][i];
  for (const auto& point : points) {
    for (int i = 0; i < 3; i++) {
      if (!std::isfinite(point[i]))
        throw std::runtime_error("Invalid vertex coordinate");
      bounds.min[i] = std::min(bounds.min[i], point[i]);
      bounds.max[i] = std::max(bounds.max[i], point[i]);
    }
  }

  Vulkan vk;
  vk.initialize(request ? request->adapter : "", true);
  Buffer vertexBuffer(vk), indexBuffer(vk), brickAabbs(vk), brickMap(vk), aabbTree(vk), gpuScratch(vk), readback(vk);
  Timeline finished(vk);
  finished.initialize();
  Atlas atlas(vk);
  atlas.create();
  stageGeometry(vertexBuffer, points);
  stageGeometry(indexBuffer, indices);
  auto storage = [](Buffer& buffer, VkDeviceSize bytes) {
    buffer.initialize(false, nullptr, 0, 0, bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
  };
  storage(brickAabbs, FFX_BRIXELIZER_BRICK_AABBS_SIZE);
  storage(brickMap, FFX_BRIXELIZER_CASCADE_BRICK_MAP_SIZE);
  storage(aabbTree, FFX_BRIXELIZER_CASCADE_AABB_TREE_SIZE);
  readback.initialize(false, nullptr, 0, 0, FFX_BRIXELIZER_CASCADE_BRICK_MAP_SIZE);

  constexpr size_t contextCount = FFX_BRIXELIZER_CONTEXT_COUNT + FFX_BRIXELIZER_GI_CONTEXT_COUNT;
  std::vector<char> scratch(ffxGetScratchMemorySizeVK(vk.physical, contextCount));
  FfxInterface backend{};
  VkDeviceContext device{vk.device, vk.physical, vkGetDeviceProcAddr};
  checkFfx(ffxGetInterfaceVK(&backend, ffxGetDeviceVK(&device), scratch.data(), scratch.size(), contextCount),
    "ffxGetInterfaceVK");

  FfxBrixelizerContextDescription base{};
  base.backendInterface = backend;
  base.numCascades = 1;
  float span = 0.0f;
  for (int i = 0; i < 3; i++) {
    base.sdfCenter[i] = (bounds.min[i] + bounds.max[i]) * 0.5f;
    span = std::max(span, bounds.max[i] - bounds.min[i]);
  }
  base.cascadeDescs[0] = {FFX_BRIXELIZER_CASCADE_STATIC, std::max(span / 54.0f, 0.01f)};
  Effects effects;
  auto brix = std::make_unique<FfxBrixelizerContext>();
  checkFfx(ffxBrixelizerContextCreate(&base, brix.get()), "ffxBrixelizerContextCreate");
  effects.brixelizer = std::move(brix);
  FfxBrixelizerGIContextDescription gi{};
  gi.backendInterface = backend;
  gi.displaySize = {width, height};
  gi.internalResolution = FFX_BRIXELIZER_GI_INTERNAL_RESOLUTION_50_PERCENT;
  auto giContext = std::make_unique<FfxBrixelizerGIContext>();
  checkFfx(ffxBrixelizerGIContextCreate(giContext.get(), &gi), "ffxBrixelizerGIContextCreate");
  effects.gi = std::move(giContext);

  FfxBrixelizerInstanceDescription mesh{};
  std::array inputs{
    FfxBrixelizerBufferDescription{ffxBuffer(vertexBuffer, sizeof(points[0]), false), &mesh.vertexBuffer},
    FfxBrixelizerBufferDescription{ffxBuffer(indexBuffer, sizeof(indices[0]), false), &mesh.indexBuffer}
  };
  checkFfx(ffxBrixelizerRegisterBuffers(effects.brixelizer.get(), inputs.data(), uint32_t(inputs.size())),
    "ffxBrixelizerRegisterBuffers");
  FfxBrixelizerInstanceID instanceId{};
  mesh.aabb = bounds;
  mesh.transform[0] = mesh.transform[5] = mesh.transform[10] = 1;
  mesh.indexFormat = FFX_INDEX_TYPE_UINT32;
  mesh.triangleCount = indexCount / 3;
  mesh.vertexFormat = FFX_SURFACE_FORMAT_R32G32B32_FLOAT;
  mesh.vertexStride = sizeof(points[0]);
  mesh.vertexCount = vertexCount;
  mesh.outInstanceID = &instanceId;
  checkFfx(ffxBrixelizerCreateInstances(effects.brixelizer.get(), &mesh, 1), "ffxBrixelizerCreateInstances");
  FfxBrixelizerUpdateDescription update{};
  update.resources.sdfAtlas = ffxGetResourceVK(reinterpret_cast<void*>(atlas.image),
    ffxGetImageResourceDescriptionVK(atlas.image, atlas.info, FFX_RESOURCE_USAGE_UAV), L"TRA SDF atlas",
    FFX_RESOURCE_STATE_UNORDERED_ACCESS);
  update.resources.brickAABBs = ffxBuffer(brickAabbs, FFX_BRIXELIZER_BRICK_AABBS_STRIDE, true);
  update.resources.cascadeResources[0].aabbTree = ffxBuffer(aabbTree, FFX_BRIXELIZER_CASCADE_AABB_TREE_STRIDE, true);
  update.resources.cascadeResources[0].brickMap = ffxBuffer(brickMap, sizeof(uint32_t), true);
  std::copy(std::begin(base.sdfCenter), std::end(base.sdfCenter), update.sdfCenter);
  update.maxReferences = 4u << 20;
  update.triangleSwapSize = 64u << 20;
  update.maxBricksPerBake = 1u << 14;
  size_t size = 0;
  update.outScratchBufferSize = &size;
  auto bake = std::make_unique<FfxBrixelizerBakedUpdateDescription>();
  checkFfx(ffxBrixelizerBakeUpdate(effects.brixelizer.get(), &update, bake.get()), "ffxBrixelizerBakeUpdate");
  storage(gpuScratch, size);

  auto command = vk.begin();
  vkCmdFillBuffer(command, brickMap.buffer, 0, VK_WHOLE_SIZE, FFX_BRIXELIZER_INVALID_ID);
  VkMemoryBarrier transfer{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  transfer.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  transfer.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  VkImageMemoryBarrier layout{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  layout.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  layout.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  layout.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  layout.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  layout.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  layout.image = atlas.image;
  layout.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
    1, &transfer, 0, nullptr, 1, &layout);
  checkFfx(ffxBrixelizerUpdate(effects.brixelizer.get(), bake.get(), ffxBuffer(gpuScratch, sizeof(uint32_t), true),
    ffxGetCommandListVK(command)), "ffxBrixelizerUpdate");

  VkMemoryBarrier results{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  results.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  results.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
    0, 1, &results, 0, nullptr, 0, nullptr);
  const VkBufferCopy region{0, 0, FFX_BRIXELIZER_CASCADE_BRICK_MAP_SIZE};
  vkCmdCopyBuffer(command, brickMap.buffer, readback.buffer, 1, &region);
  readback.finishReadback(command);
  vk.submit(command, finished.value, 0, 1);
  vk.wait(finished.value, 1);
  void* mapped = nullptr;
  check(vkMapMemory(vk.device, readback.memory, 0, region.size, 0, &mapped), "vkMapMemory brick map");
  const auto* words = static_cast<const uint32_t*>(mapped);
  const auto count = region.size / sizeof(uint32_t);
  const auto occupied = std::count_if(words, words + count,
    [](uint32_t value) { return (value & FFX_BRIXELIZER_INVALID_ID) != FFX_BRIXELIZER_INVALID_ID; });
  vkUnmapMemory(vk.device, readback.memory);
  if (!occupied || uint64_t(occupied) >= count)
    throw std::runtime_error("Brixelizer brick map contains no meaningful occupancy");
  std::cout << "Brixelizer SDK GPU build verified: " << mesh.triangleCount << " triangles, "
    << occupied << " occupied cells / " << count << ", scene source " << width << 'x' << height
    << ", GI context initialized at half resolution\n";
  if (framePath || request)
    replayGiFrame(vk, *effects.gi, *effects.brixelizer, atlas, brickAabbs, aabbTree, brickMap,
      base.cascadeDescs[0].voxelSize, framePath, width, height, request, points, indices);
  return 0;
}
