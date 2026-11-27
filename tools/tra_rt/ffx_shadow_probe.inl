// Exercises the standalone FidelityFX shadow denoiser on the worker's Vulkan device.
int probeShadowDenoiser() {
  constexpr uint32_t width = 2560, height = 1440;
  constexpr size_t pixels = size_t(width) * height;
  Vulkan vk;
  vk.initialize("", true);
  std::vector<char> scratch(ffxGetScratchMemorySizeVK(vk.physical, FFX_DENOISER_CONTEXT_COUNT));
  VkDeviceContext device{vk.device, vk.physical, ffxShadowProc};
  FfxDenoiserContextDescription description{};
  description.flags = FFX_DENOISER_SHADOWS;
  description.windowSize = {width, height};
  checkFfx(ffxGetInterfaceVK(&description.backendInterface, ffxGetDeviceVK(&device),
    scratch.data(), scratch.size(), FFX_DENOISER_CONTEXT_COUNT), "shadow backend");
  auto context = std::make_unique<FfxDenoiserContext>();
  checkFfx(ffxDenoiserContextCreate(context.get(), &description), "shadow context");
  struct Cleanup {
    FfxDenoiserContext* context;
    Vulkan& vk;
    ~Cleanup() {
      vkDeviceWaitIdle(vk.device);
      ffxDenoiserContextDestroy(context);
    }
  } cleanup{context.get(), vk};

  GiTexture depth(vk), normal(vk), velocity(vk), mask(vk), output(vk);
  depth.initialize(width, height, VK_FORMAT_R32_SFLOAT);
  normal.initialize(width, height, VK_FORMAT_R8G8B8A8_UNORM);
  velocity.initialize(width, height, VK_FORMAT_R16G16_SFLOAT);
  mask.initialize((width + 7) / 8, (height + 3) / 4, VK_FORMAT_R32_UINT);
  output.initialize(width, height, VK_FORMAT_R32_SFLOAT, true);
  Buffer readback(vk);
  readback.initialize(false, nullptr, 0, 0, pixels * sizeof(float));
  Timeline completed(vk);
  completed.initialize();
  auto command = vk.begin();
  for (auto* texture : {&depth, &normal, &velocity, &mask, &output})
    texture->transition(command, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
  depth.clear(command, {{0.5f, 0, 0, 0}});
  normal.clear(command, {{0.5f, 0.5f, 0.0f, 1.0f}});
  velocity.clear(command, {});
  output.clear(command, {{-1.0f, 0, 0, 0}});
  for (auto* texture : {&depth, &normal, &velocity, &output})
    texture->transition(command, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
  vk.submit(command, completed.value, 0, 1);
  vk.wait(completed.value, 1);

  FfxDenoiserShadowsDispatchDescription dispatch{};
  dispatch.depth = depth.getResource();
  dispatch.normal = normal.getResource();
  dispatch.velocity = velocity.getResource();
  dispatch.hitMaskResults = mask.getResource();
  dispatch.shadowMaskOutput = output.getResource(true);
  dispatch.motionVectorScale[0] = dispatch.motionVectorScale[1] = 1.0f;
  dispatch.normalsUnpackMul = 2.0f;
  dispatch.normalsUnpackAdd = -1.0f;
  dispatch.depthSimilaritySigma = 1.0f;
  dispatch.eye[2] = -1.0f;
  const Matrix identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  std::copy(identity.begin(), identity.end(), dispatch.projectionInverse);
  std::copy(identity.begin(), identity.end(), dispatch.reprojectionMatrix);
  std::copy(identity.begin(), identity.end(), dispatch.viewProjectionInverse);

  for (uint32_t frame = 0; frame < 2; frame++) {
    command = vk.begin();
    if (frame)
      mask.transition(command, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkClearColorValue bits{};
    bits.uint32[0] = frame ? 0xffffffffu : 0u;
    mask.clear(command, bits);
    mask.transition(command, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    dispatch.commandList = ffxGetCommandListVK(command);
    dispatch.frameIndex = frame;
    checkFfx(ffxDenoiserContextDispatchShadows(context.get(), &dispatch), "shadow dispatch");
    output.transition(command, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = output.info.extent;
    vkCmdCopyImageToBuffer(command, output.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &copy);
    readback.finishReadback(command);
    output.transition(command, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    vk.submit(command, completed.value, frame + 1, frame + 2);
    vk.wait(completed.value, frame + 2);
    void* mapped = nullptr;
    check(vkMapMemory(vk.device, readback.memory, 0, pixels * sizeof(float), 0, &mapped), "shadow readback");
    const auto* values = static_cast<const float*>(mapped);
    size_t valid = 0;
    double sum = 0;
    for (size_t i = 0; i < pixels; i++) {
      valid += std::isfinite(values[i]) && values[i] >= 0 && values[i] <= 1;
      sum += values[i];
    }
    vkUnmapMemory(vk.device, readback.memory);
    if (valid != pixels)
      throw std::runtime_error("Shadow output contains invalid or unwritten pixels");
    const double expected = frame ? 0.0 : 1.0;
    if (std::abs(sum / pixels - expected) > 0.00001)
      throw std::runtime_error("Shadow output disagrees with the supplied occlusion mask");
    std::cout << "Shadow mask " << frame << ": " << valid << " valid pixels, mean " << sum / pixels << '\n';
  }
  return 0;
}
