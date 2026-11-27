struct LiveShadows {
  Vulkan& vk;
  std::vector<char> scratch;
  std::unique_ptr<FfxDenoiserContext> context;
  GiTexture mask, output;

  LiveShadows(Vulkan& device, uint32_t width, uint32_t height)
  : vk(device), mask(device), output(device) {
    scratch.resize(ffxGetScratchMemorySizeVK(vk.physical, FFX_DENOISER_CONTEXT_COUNT));
    VkDeviceContext native{vk.device, vk.physical, ffxShadowProc};
    FfxDenoiserContextDescription desc{};
    desc.flags = FFX_DENOISER_SHADOWS;
    desc.windowSize = {width, height};
    checkFfx(ffxGetInterfaceVK(&desc.backendInterface, ffxGetDeviceVK(&native),
      scratch.data(), scratch.size(), FFX_DENOISER_CONTEXT_COUNT), "live shadow backend");
    auto created = std::make_unique<FfxDenoiserContext>();
    checkFfx(ffxDenoiserContextCreate(created.get(), &desc), "live shadow context");
    context = std::move(created);
    mask.initialize((width + 7) / 8, (height + 3) / 4, VK_FORMAT_R32_UINT);
    output.initialize(width, height, VK_FORMAT_R32_SFLOAT, true);
  }

  ~LiveShadows() {
    vkDeviceWaitIdle(vk.device);
    if (context)
      ffxDenoiserContextDestroy(context.get());
  }

  void dispatch(VkCommandBuffer command, const FfxBrixelizerGIDispatchDescription& gi,
    const Matrix& sceneFromClip, const Matrix& previousClip, uint32_t frame) {
    FfxDenoiserShadowsDispatchDescription desc{};
    desc.commandList = ffxGetCommandListVK(command);
    desc.hitMaskResults = mask.getResource();
    desc.depth = gi.depth;
    desc.normal = gi.normal;
    desc.velocity = gi.motionVectors;
    desc.shadowMaskOutput = output.getResource(true);
    desc.motionVectorScale[0] = desc.motionVectorScale[1] = 1.0f;
    desc.normalsUnpackMul = 2.0f;
    desc.normalsUnpackAdd = -1.0f;
    desc.depthSimilaritySigma = 1.0f;
    desc.frameIndex = frame;
    std::copy_n(gi.cameraPosition, 3, desc.eye);
    Matrix projection{};
    std::copy_n(gi.projection, 16, projection.begin());
    const auto inverseProjection = invertMatrix(projection);
    std::copy(inverseProjection.begin(), inverseProjection.end(), desc.projectionInverse);
    std::copy(sceneFromClip.begin(), sceneFromClip.end(), desc.viewProjectionInverse);
    for (size_t col = 0; col < 4; col++)
      for (size_t row = 0; row < 4; row++)
        for (size_t k = 0; k < 4; k++)
          desc.reprojectionMatrix[col * 4 + row] += previousClip[k * 4 + row] * sceneFromClip[col * 4 + k];
    checkFfx(ffxDenoiserContextDispatchShadows(context.get(), &desc), "live shadow dispatch");
  }
};
