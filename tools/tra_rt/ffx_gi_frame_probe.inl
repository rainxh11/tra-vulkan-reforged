// Standalone replay of one captured game frame through Brixelizer GI.

using Matrix = std::array<float, 16>;

Matrix invertMatrix(const Matrix& matrix) {
  double m[4][8]{};
  for (size_t row = 0; row < 4; row++) {
    for (size_t col = 0; col < 4; col++)
      m[row][col] = matrix[4 * col + row];
    m[row][4 + row] = 1.0;
  }
  for (size_t i = 0; i < 4; i++) {
    size_t pivot = i;
    for (size_t r = i + 1; r < 4; r++)
      if (std::abs(m[r][i]) > std::abs(m[pivot][i]))
        pivot = r;
    if (!(std::abs(m[pivot][i]) > 1e-12))
      throw std::runtime_error("Singular GI capture matrix");
    std::swap(m[i], m[pivot]);
    auto divisor = m[i][i];
    for (auto& v : m[i])
      v /= divisor;
    for (size_t row = 0; row < 4; row++) {
      if (row == i)
        continue;
      double scale = m[row][i];
      for (size_t col = 0; col < 8; col++)
        m[row][col] -= scale * m[i][col];
    }
  }
  Matrix result{};
  for (size_t row = 0; row < 4; row++)
    for (size_t col = 0; col < 4; col++)
      result[4 * col + row] = float(m[row][4 + col]);
  return result;
}

void setGiCamera(FfxBrixelizerGIDispatchDescription& desc, const Matrix& sceneFromClip) {
  const auto clip = invertMatrix(sceneFromClip);
  const auto dotRows = [&](size_t a, size_t b) {
    float sum = 0;
    for (size_t i = 0; i < 3; i++)
      sum += clip[4 * i + a] * clip[4 * i + b];
    return sum;
  };
  const float z2 = dotRows(3, 3);
  if (!(z2 > 0.0f))
    throw std::runtime_error("GI capture camera does not use perspective");
  Matrix view{}, projection{};
  view[15] = 1;
  for (size_t axis = 0; axis < 2; axis++) {
    const float shift = dotRows(axis, 3) / z2;
    const float scale = std::sqrt((dotRows(axis, axis) - shift * shift * z2) / z2);
    if (!(scale > 0.0f))
      throw std::runtime_error("Invalid GI projection scale");
    projection[axis * 5] = scale;
    projection[8 + axis] = shift;
    for (size_t i = 0; i < 4; i++)
      view[4 * i + axis] = (clip[4 * i + axis] - shift * clip[4 * i + 3]) / scale;
  }
  for (size_t i = 0; i < 4; i++)
    view[4 * i + 2] = clip[4 * i + 3];
  projection[10] = dotRows(2, 3) / z2;
  projection[14] = clip[14] - projection[10] * clip[15];
  projection[11] = 1;
  for (size_t i = 0; i < 3; i++) {
    if (std::abs(clip[4 * i + 2] - projection[10] * clip[4 * i + 3]) > 0.001f * std::sqrt(z2))
      throw std::runtime_error("GI capture projection cannot be separated from its view matrix");
  }
  // These column-major matrices for column vectors are the same bytes as
  // the SDK's row-major matrices for row vectors.
  std::copy(view.begin(), view.end(), desc.view);
  std::copy(view.begin(), view.end(), desc.prevView);
  std::copy(projection.begin(), projection.end(), desc.projection);
  std::copy(projection.begin(), projection.end(), desc.prevProjection);
  auto inverseView = invertMatrix(view);
  for (size_t i = 0; i < 3; i++)
    desc.cameraPosition[i] = inverseView[12 + i] / inverseView[15];
}

#include "vulkan_hardware_shadows.inl"

struct GiTexture {
  Vulkan& vk;
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};

  explicit GiTexture(Vulkan& device) : vk(device) {}
  ~GiTexture() {
    vkDestroyImage(vk.device, image, nullptr);
    vkFreeMemory(vk.device, memory, nullptr);
  }

  void initialize(uint32_t width, uint32_t height, VkFormat format, bool output = false, bool cube = false) {
    info.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {width, height, 1};
    info.mipLevels = 1;
    info.arrayLayers = cube ? 6 : 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (output)
      info.usage |= VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    check(vkCreateImage(vk.device, &info, nullptr, &image), "vkCreateImage GI");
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
      throw std::runtime_error("No device-local GI image memory");
    check(vkAllocateMemory(vk.device, &allocate, nullptr, &memory), "vkAllocateMemory GI");
    check(vkBindImageMemory(vk.device, image, memory, 0), "vkBindImageMemory GI");
  }

  VkImageSubresourceRange range() const {
    return {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, info.arrayLayers};
  }

  void transition(VkCommandBuffer command, VkImageLayout oldLayout, VkImageLayout newLayout,
    VkPipelineStageFlags src, VkAccessFlags srcAccess, VkPipelineStageFlags dst, VkAccessFlags dstAccess) const {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = srcAccess;
    barrier.dstAccessMask = dstAccess;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = range();
    vkCmdPipelineBarrier(command, src, dst, 0, 0, nullptr, 0, nullptr, 1, &barrier);
  }

  void copyIn(VkCommandBuffer command, VkBuffer source, VkDeviceSize offset) const {
    VkBufferImageCopy region{};
    region.bufferOffset = offset;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, info.arrayLayers};
    region.imageExtent = info.extent;
    vkCmdCopyBufferToImage(command, source, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  }

  void clear(VkCommandBuffer command, VkClearColorValue value) const {
    auto subresource = range();
    vkCmdClearColorImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &subresource);
  }

  FfxResource getResource(bool output = false) const {
    return ffxGetResourceVK(reinterpret_cast<void*>(image),
      ffxGetImageResourceDescriptionVK(image, info, output ? FFX_RESOURCE_USAGE_UAV : FFX_RESOURCE_USAGE_READ_ONLY),
      L"TRA capture GI image", FFX_RESOURCE_STATE_COMPUTE_READ);
  }
};

#include "ffx_vk_compat.inl"
#include "ffx_live_shadows.inl"

void checkGiOutput(Buffer& readback, size_t pixelCount, const char* name, std::ostream& report = std::cout) {
  void* mapped = nullptr;
  check(vkMapMemory(readback.vk.device, readback.memory, 0, pixelCount * 8, 0, &mapped), "vkMapMemory GI");
  const auto* pixels = static_cast<const uint16_t*>(mapped);
  size_t lit = 0, invalid = 0, untouched = 0;
  uint64_t checksum = 14695981039346656037ull;
  for (size_t i = 0; i < pixelCount; i++) {
    bool positive = false, finite = true;
    for (size_t c = 0; c < 3; c++) {
      uint16_t value = pixels[i * 4 + c];
      finite &= (value & 0x7c00u) != 0x7c00u;
      positive |= value > 0 && value < 0x7c00u;
      untouched += value == 0xbc00u;
      checksum = (checksum ^ value) * 1099511628211ull;
    }
    lit += positive && finite;
    invalid += !finite;
  }
  vkUnmapMemory(readback.vk.device, readback.memory);
  if (!lit || invalid || untouched)
    throw std::runtime_error(std::string("GI ") + name + " has " + std::to_string(lit) +
      " illuminated pixels, " + std::to_string(invalid) + " non-finite pixels, and " +
      std::to_string(untouched) + " unchanged sentinel channels");
  report << "GI " << name << ": " << lit << " illuminated pixels / " << pixelCount <<
    ", checksum " << std::hex << checksum << std::dec << '\n';
}

struct LiveMapping {
  tra_gi::Control* data = nullptr;
  ~LiveMapping() {
    if (data) {
      InterlockedExchange(&data->status, -1);
      UnmapViewOfFile(data);
    }
  }
};

void replayGiFrame(Vulkan& vk, FfxBrixelizerGIContext& gi, FfxBrixelizerContext& brixelizer,
  const Atlas& atlas, const Buffer& brickAabbs, const Buffer& aabbTree, const Buffer& brickMap,
  float voxelSize, const char* framePath, uint32_t width, uint32_t height, const LiveRequest* request,
  const std::vector<std::array<float, 3>>& sceneVertices, const std::vector<uint32_t>& sceneIndices) {
  Matrix sceneFromClip{};
  const size_t pixels = size_t(width) * height;
  constexpr size_t noiseSize = 128 * 128;
  const size_t noiseOffset = request ? 0 : pixels * 4;
  std::vector<uint32_t> uploads(noiseOffset + noiseSize);
  size_t depthSamples = 0;
  Handle parent(request ? OpenProcess(PROCESS_DUP_HANDLE | SYNCHRONIZE, FALSE, std::stoul(request->parent)) : nullptr);
  Handle mapping(request ? duplicate(parent.value, request->control) : nullptr);
  LiveMapping live;
  Handle memory(request ? duplicate(parent.value, request->memory) : nullptr);
  Handle semaphore(request ? duplicate(parent.value, request->timeline) : nullptr);
  Buffer shared(vk);
  Timeline exchange(vk);
  if (request) {
    live.data = static_cast<tra_gi::Control*>(MapViewOfFile(mapping.value, FILE_MAP_ALL_ACCESS, 0, 0,
      sizeof(tra_gi::Control)));
    if (!live.data || live.data->width != width || live.data->height != height)
      throw std::runtime_error("Invalid live GI control mapping");
    shared.initialize(true, memory.value, request->memoryType, request->allocationSize, tra_gi::byteSize(pixels));
    exchange.initialize(semaphore.value);
  } else {
    std::ifstream frame(framePath, std::ios::binary);
    std::array<char, 8> magic{};
    std::array<uint32_t, 2> dimensions{};
    readScene(frame, magic.data(), magic.size());
    readScene(frame, dimensions.data(), dimensions.size());
    readScene(frame, sceneFromClip.data(), sceneFromClip.size());
    if (std::string(magic.data(), magic.size()) != "TRAGBUF1" || dimensions != std::array{width, height})
      throw std::runtime_error("GI frame and exported scene must have matching dimensions");
    std::vector<std::array<uint32_t, 4>> capture(pixels);
    readScene(frame, capture.data(), capture.size());
    if (frame.peek() != EOF)
      throw std::runtime_error("Unexpected trailing GI frame bytes");
    for (size_t i = 0; i < pixels; i++) {
      uploads[i] = capture[i][0];
      uploads[pixels + i] = capture[i][1];
      uploads[2 * pixels + 2 * i] = capture[i][2];
      uploads[2 * pixels + 2 * i + 1] = capture[i][3];
      depthSamples += capture[i][0] < 0x3f800000u && (capture[i][1] >> 24) == 0xffu;
    }
    if (!depthSamples)
      throw std::runtime_error("GI frame has no usable depth and normal samples");
  }
  uint32_t noiseState = 0x87ab20cfu;
  for (size_t i = 0; i < noiseSize; i++) {
    noiseState ^= noiseState << 13;
    noiseState ^= noiseState >> 17;
    noiseState ^= noiseState << 5;
    uploads[noiseOffset + i] = noiseState;
  }

  Buffer upload(vk), diffuseReadback(vk), specularReadback(vk), motionReadback(vk), shadowReadback(vk), dynamicReadback(vk);
  stageGeometry(upload, uploads);
  wchar_t reportPath[32768];
  const auto reportLength = request ? GetEnvironmentVariableW(L"TRA_RT_GI_REPORT", reportPath, std::size(reportPath)) : 0;
  std::ofstream liveReport;
  if (reportLength && reportLength < std::size(reportPath))
    liveReport.open(reportPath, std::ios::app);
  std::unique_ptr<HardwareShadows> hardware;
  if (request && vk.rayQuery) {
    hardware = std::make_unique<HardwareShadows>(vk);
    hardware->initialize(sceneVertices, sceneIndices);
    if (liveReport.is_open())
      liveReport << "Vulkan hardware ray queries: " << sceneIndices.size() / 3 <<
        " triangles, shadow grid " << width << 'x' << height << '\n' << std::flush;
  }
  if (!request || liveReport.is_open()) {
    diffuseReadback.initialize(false, nullptr, 0, 0, pixels * 8);
    specularReadback.initialize(false, nullptr, 0, 0, pixels * 8);
  }
  if (liveReport.is_open()) {
    motionReadback.initialize(false, nullptr, 0, 0, pixels * 4);
    shadowReadback.initialize(false, nullptr, 0, 0, pixels * 4);
    dynamicReadback.initialize(false, nullptr, 0, 0, 4);
  }
  GiTexture depth(vk), normals(vk), lit(vk), roughness(vk), motion(vk), noise(vk), sky(vk), diffuse(vk), specular(vk);
  GiTexture altDepth(vk), altNormals(vk), altLit(vk);
  std::unique_ptr<LiveShadows> shadows;
  if (request)
    shadows = std::make_unique<LiveShadows>(vk, width, height);
  depth.initialize(width, height, VK_FORMAT_R32_SFLOAT);
  normals.initialize(width, height, VK_FORMAT_R8G8B8A8_UNORM);
  lit.initialize(width, height, VK_FORMAT_R16G16B16A16_SFLOAT);
  roughness.initialize(width, height, VK_FORMAT_R8_UNORM);
  motion.initialize(width, height, VK_FORMAT_R16G16_SFLOAT);
  noise.initialize(128, 128, VK_FORMAT_R8G8B8A8_UNORM);
  sky.initialize(1, 1, VK_FORMAT_R16G16B16A16_SFLOAT, false, true);
  diffuse.initialize(width, height, VK_FORMAT_R16G16B16A16_SFLOAT, true);
  specular.initialize(width, height, VK_FORMAT_R16G16B16A16_SFLOAT, true);
  if (request) {
    altDepth.initialize(width, height, VK_FORMAT_R32_SFLOAT);
    altNormals.initialize(width, height, VK_FORMAT_R8G8B8A8_UNORM);
    altLit.initialize(width, height, VK_FORMAT_R16G16B16A16_SFLOAT);
  }

  FfxBrixelizerGIDispatchDescription desc{};
  if (!request)
    setGiCamera(desc, sceneFromClip);
  desc.startCascade = desc.endCascade = 0;
  desc.rayPushoff = desc.specularRayPushoff = voxelSize * 0.5f;
  desc.sdfSolveEps = desc.specularSDFSolveEps = 0.2f;
  desc.tMin = voxelSize * 0.2f;
  desc.tMax = voxelSize * 70.0f;
  desc.environmentMap = sky.getResource();
  desc.prevLitOutput = lit.getResource();
  desc.depth = desc.historyDepth = depth.getResource();
  desc.normal = desc.historyNormal = normals.getResource();
  desc.roughness = roughness.getResource();
  desc.motionVectors = motion.getResource();
  desc.noiseTexture = noise.getResource();
  desc.normalsUnpackMul = 2.0f;
  desc.normalsUnpackAdd = -1.0f;
  desc.isRoughnessPerceptual = true;
  desc.roughnessThreshold = 0.9f;
  desc.environmentMapIntensity = 1.0f;
  desc.motionVectorScale = {1.0f, 1.0f};
  desc.sdfAtlas = ffxGetResourceVK(reinterpret_cast<void*>(atlas.image),
    ffxGetImageResourceDescriptionVK(atlas.image, atlas.info, FFX_RESOURCE_USAGE_UAV), L"TRA SDF atlas",
    FFX_RESOURCE_STATE_COMPUTE_READ);
  desc.bricksAABBs = ffxBuffer(brickAabbs, FFX_BRIXELIZER_BRICK_AABBS_STRIDE, false);
  desc.cascadeAABBTrees[0] = ffxBuffer(aabbTree, FFX_BRIXELIZER_CASCADE_AABB_TREE_STRIDE, false);
  desc.cascadeBrickMaps[0] = ffxBuffer(brickMap, sizeof(uint32_t), false);
  desc.outputDiffuseGI = diffuse.getResource(true);
  desc.outputSpecularGI = specular.getResource(true);
  checkFfx(ffxBrixelizerGetRawContext(&brixelizer, &desc.brixelizerContext), "ffxBrixelizerGetRawContext");

  Timeline completed(vk);
  completed.initialize();
  auto command = vk.begin();
  if (shadows) {
    shadows->mask.transition(command, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    shadows->output.transition(command, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
  }
  VkImageMemoryBarrier atlasBarrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  atlasBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  atlasBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  atlasBarrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
  atlasBarrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  atlasBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  atlasBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  atlasBarrier.image = atlas.image;
  atlasBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkMemoryBarrier sdfBarrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  sdfBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  sdfBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
    0, 1, &sdfBarrier, 0, nullptr, 1, &atlasBarrier);
  const std::array textures{&depth, &normals, &lit, &roughness, &motion, &noise, &sky, &diffuse, &specular};
  if (request) {
    for (const auto* texture : {&altDepth, &altNormals, &altLit})
      texture->transition(command, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
  }
  for (const auto* tex : textures)
    tex->transition(command, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
  if (!request) {
    depth.copyIn(command, upload.buffer, 0);
    normals.copyIn(command, upload.buffer, pixels * 4);
    lit.copyIn(command, upload.buffer, pixels * 8);
  }
  noise.copyIn(command, upload.buffer, noiseOffset * 4);
  roughness.clear(command, {{0.45f, 0.0f, 0.0f, 0.0f}});
  motion.clear(command, {});
  sky.clear(command, {{0.2f, 0.27f, 0.38f, 1.0f}});
  // A negative sentinel detects partially written output without treating it as illumination.
  diffuse.clear(command, {{-1.0f, -1.0f, -1.0f, -1.0f}});
  specular.clear(command, {{-1.0f, -1.0f, -1.0f, -1.0f}});
  for (const auto* tex : textures)
    tex->transition(command, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
  vk.submit(command, completed.value, 0, 1);
  vk.wait(completed.value, 1);

  const auto copyOutput = [&](VkCommandBuffer cmd, const GiTexture& texture, VkBuffer output, VkDeviceSize offset) {
    texture.transition(cmd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    VkBufferImageCopy copy{};
    copy.bufferOffset = offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = texture.info.extent;
    vkCmdCopyImageToBuffer(cmd, texture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, output, 1, &copy);
  };

  if (request) {
    // Retire submitted commands before reusing the single exchange slot.
    VkCommandPoolResetFlags resetFlags = 0;
    InterlockedExchange(&live.data->status, 1);
    bool reportedMotion = false;
    uint64_t previousGeometryHash = 0;
    uint32_t geometryUpdates = 0;
    for (uint64_t submitted = 1; ; submitted += 2) {
      VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
      wait.semaphoreCount = 1;
      wait.pSemaphores = &exchange.value;
      wait.pValues = &submitted;
      VkResult result;
      do {
        if (InterlockedCompareExchange(&live.data->stop, 0, 0) ||
            WaitForSingleObject(parent.value, 0) != WAIT_TIMEOUT)
          return;
        result = vkWaitSemaphores(vk.device, &wait, 25000000);
      } while (result == VK_TIMEOUT);
      check(result, "wait for live GI input");
      MemoryBarrier();
      const auto dynamicVertices = live.data->dynamicVertices;
      const auto dynamicIndices = live.data->dynamicIndices;
      if (dynamicVertices > tra_gi::maxDynamicVertices || dynamicIndices > tra_gi::maxDynamicIndices ||
          dynamicIndices % 3)
        throw std::runtime_error("Invalid dynamic scene counts");
      if (hardware) {
        uint64_t hash = 14695981039346656037ull;
        const auto hashBytes = [&](const void* data, size_t size) {
          const auto* bytes = static_cast<const uint8_t*>(data);
          for (size_t i = 0; i < size; i++)
            hash = (hash ^ bytes[i]) * 1099511628211ull;
        };
        hashBytes(live.data->vertices, size_t(dynamicVertices) * 12);
        hashBytes(live.data->indices, size_t(dynamicIndices) * 4);
        if (hash != previousGeometryHash) {
          auto points = sceneVertices;
          auto indices = sceneIndices;
          for (uint32_t i = 0; i < dynamicVertices; i++) {
            const auto* p = live.data->vertices[i];
            if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
              throw std::runtime_error("Non-finite dynamic vertex");
            points.push_back({p[0], p[1], p[2]});
          }
          for (uint32_t i = 0; i < dynamicIndices; i++) {
            if (live.data->indices[i] >= dynamicVertices)
              throw std::runtime_error("Invalid dynamic triangle");
            indices.push_back(uint32_t(sceneVertices.size()) + live.data->indices[i]);
          }
          auto updated = std::make_unique<HardwareShadows>(vk);
          updated->initialize(points, indices);
          updated->staticTriangles = uint32_t(sceneIndices.size() / 3);
          hardware = std::move(updated);
          previousGeometryHash = hash;
          if (liveReport.is_open() && geometryUpdates < 4) {
            liveReport << "Dynamic scene update " << ++geometryUpdates << ": " << dynamicVertices <<
              " vertices, " << dynamicIndices / 3 << " triangles, hash " << std::hex << hash << std::dec << '\n';
            liveReport.flush();
          }
        }
      }
      check(vkResetCommandPool(vk.device, vk.pool, resetFlags), "vkResetCommandPool");
      // The request matrix is published before the producer submits its signal.
      MemoryBarrier();
      const auto priorCamera = sceneFromClip;
      std::copy_n(live.data->sceneFromClip, sceneFromClip.size(), sceneFromClip.begin());
      Matrix previousView{}, previousProjection{};
      std::copy_n(desc.view, previousView.size(), previousView.begin());
      std::copy_n(desc.projection, previousProjection.size(), previousProjection.begin());
      setGiCamera(desc, sceneFromClip);
      if (submitted > 1) {
        std::copy(previousView.begin(), previousView.end(), desc.prevView);
        std::copy(previousProjection.begin(), previousProjection.end(), desc.prevProjection);
      }

      const bool useAlternate = (submitted & 2) != 0;
      const auto& currentDepth = useAlternate ? altDepth : depth;
      const auto& currentNormal = useAlternate ? altNormals : normals;
      const auto& currentLit = useAlternate ? altLit : lit;
      desc.depth = currentDepth.getResource();
      desc.normal = currentNormal.getResource();
      desc.historyDepth = (submitted == 1 ? depth : useAlternate ? depth : altDepth).getResource();
      desc.historyNormal = (submitted == 1 ? normals : useAlternate ? normals : altNormals).getResource();
      desc.prevLitOutput = (submitted == 1 ? lit : useAlternate ? lit : altLit).getResource();

      command = vk.begin();
      shared.ownership(command, true, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
      const std::array<const GiTexture*, 4> inputs{&currentDepth, &currentNormal, &currentLit, &motion};
      for (const auto* texture : inputs)
        texture->transition(command, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
      currentDepth.copyIn(command, shared.buffer, tra_gi::depthOffset(pixels));
      currentNormal.copyIn(command, shared.buffer, tra_gi::normalOffset(pixels));
      currentLit.copyIn(command, shared.buffer, tra_gi::colorOffset(pixels));
      motion.copyIn(command, shared.buffer, tra_gi::motionOffset(pixels));
      if (hardware)
        hardware->trace(command, shared, sceneFromClip, width, height);
      shadows->mask.transition(command, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
      shadows->mask.copyIn(command, shared.buffer, pixels * 20);
      shadows->mask.transition(command, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
      for (const auto* texture : inputs)
        texture->transition(command, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);

      checkFfx(ffxBrixelizerGIContextDispatch(&gi, &desc, ffxGetCommandListVK(command)), "ffxBrixelizerGIContextDispatch");
      shadows->dispatch(command, desc, sceneFromClip,
        invertMatrix(submitted == 1 ? sceneFromClip : priorCamera), uint32_t((submitted - 1) / 2));
      copyOutput(command, diffuse, shared.buffer, tra_gi::diffuseOffset(pixels));
      copyOutput(command, specular, shared.buffer, tra_gi::specularOffset(pixels));
      copyOutput(command, shadows->output, shared.buffer, tra_gi::shadowOffset(pixels));
      const bool verifyMotion = liveReport.is_open() && !reportedMotion && submitted > 7 && priorCamera != sceneFromClip;
      const bool verify = liveReport.is_open() && (submitted == 7 || verifyMotion);
      if (verify) {
        VkBufferCopy dynamicCounter{pixels * 24 - 4, 0, 4};
        vkCmdCopyBuffer(command, shared.buffer, dynamicReadback.buffer, 1, &dynamicCounter);
        dynamicReadback.finishReadback(command);
        VkBufferImageCopy shadowCopy{};
        shadowCopy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        shadowCopy.imageExtent = shadows->output.info.extent;
        vkCmdCopyImageToBuffer(command, shadows->output.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          shadowReadback.buffer, 1, &shadowCopy);
        shadowReadback.finishReadback(command);
        for (const auto& pair : {std::pair{&diffuse, &diffuseReadback}, std::pair{&specular, &specularReadback}}) {
          VkBufferImageCopy copy{};
          copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
          copy.imageExtent = pair.first->info.extent;
          vkCmdCopyImageToBuffer(command, pair.first->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, pair.second->buffer, 1, &copy);
          pair.second->finishReadback(command);
        }
      }
      if (verifyMotion) {
        VkBufferCopy plane{tra_gi::motionOffset(pixels), 0, pixels * 4};
        vkCmdCopyBuffer(command, shared.buffer, motionReadback.buffer, 1, &plane);
        motionReadback.finishReadback(command);
      }
      for (const auto* texture : {&diffuse, &specular})
        texture->transition(command, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
      shadows->output.transition(command, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
      shared.ownership(command, false, VK_ACCESS_TRANSFER_WRITE_BIT);
      vk.submit(command, exchange.value, submitted, submitted + 1);
      vk.wait(exchange.value, submitted + 1);
      if (verify) {
        void* dynamicData = nullptr;
        check(vkMapMemory(vk.device, dynamicReadback.memory, 0, 4, 0, &dynamicData), "dynamic hit readback");
        liveReport << "Dynamic shadow hits: " << *static_cast<const uint32_t*>(dynamicData) << '\n';
        vkUnmapMemory(vk.device, dynamicReadback.memory);
        void* shadowData = nullptr;
        check(vkMapMemory(vk.device, shadowReadback.memory, 0, pixels * 4, 0, &shadowData), "live shadow readback");
        size_t finite = 0, shadowed = 0, litPixels = 0, soft = 0;
        const auto* visibility = static_cast<const float*>(shadowData);
        for (size_t i = 0; i < pixels; i++) {
          finite += std::isfinite(visibility[i]) && visibility[i] >= -0.0001f && visibility[i] <= 1.0001f;
          shadowed += visibility[i] < 0.01f;
          litPixels += visibility[i] > 0.99f;
          soft += visibility[i] >= 0.01f && visibility[i] <= 0.99f;
        }
        vkUnmapMemory(vk.device, shadowReadback.memory);
        liveReport << "FidelityFX shadows: " << finite << " valid, " << shadowed << " shadowed, " <<
          litPixels << " lit, " << soft << " filtered pixels / " << pixels << '\n';
        liveReport << "GI live dispatch " << (submitted + 1) / 2 <<
          (verifyMotion ? " with camera motion\n" : "\n");
        try {
          checkGiOutput(diffuseReadback, pixels, "diffuse", liveReport);
          checkGiOutput(specularReadback, pixels, "specular", liveReport);
        } catch (const std::exception& e) {
          liveReport << e.what() << '\n';
        }
        if (verifyMotion) {
          void* mapped = nullptr;
          check(vkMapMemory(vk.device, motionReadback.memory, 0, pixels * 4, 0, &mapped), "vkMapMemory GI motion");
          const auto* vectors = static_cast<const uint32_t*>(mapped);
          size_t nonzero = 0;
          for (size_t i = 0; i < pixels; i++) {
            uint32_t x = vectors[i] & 0x7fffu, y = (vectors[i] >> 16u) & 0x7fffu;
            nonzero += (x >= 0x0800u || y >= 0x0800u) && x < 0x3c00u && y < 0x3c00u;
          }
          vkUnmapMemory(vk.device, motionReadback.memory);
          liveReport << "GI motion: " << nonzero << " pixels with measurable in-range motion / " << pixels << '\n';
          reportedMotion = nonzero >= pixels / 100;
        }
        liveReport.flush();
      }
    }
  }

  constexpr uint64_t replayCount = 4;
  for (uint64_t i = 0; i < replayCount; i++) {
    command = vk.begin();
    checkFfx(ffxBrixelizerGIContextDispatch(&gi, &desc, ffxGetCommandListVK(command)), "ffxBrixelizerGIContextDispatch");
    vk.submit(command, completed.value, i + 1, i + 2);
    vk.wait(completed.value, i + 2);
  }
  command = vk.begin();
  for (const auto& pair : {std::pair{&diffuse, &diffuseReadback}, std::pair{&specular, &specularReadback}}) {
    pair.first->transition(command, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = pair.first->info.extent;
    vkCmdCopyImageToBuffer(command, pair.first->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      pair.second->buffer, 1, &copy);
    pair.second->finishReadback(command);
  }
  vk.submit(command, completed.value, replayCount + 1, replayCount + 2);
  vk.wait(completed.value, replayCount + 2);
  checkGiOutput(diffuseReadback, pixels, "diffuse");
  checkGiOutput(specularReadback, pixels, "specular");
  std::cout << "GI replay: " << replayCount << " dispatches, " << depthSamples << " captured depth samples\n";
}
