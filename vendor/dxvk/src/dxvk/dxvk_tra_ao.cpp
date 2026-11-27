#include "dxvk_swapchain_blitter.h"
#include "dxvk_tra_imgui.h"
#include "../util/util_env.h"

#include <string>

#include <dxvk_present_vert.h>
#include <dxvk_tra_ao.h>

namespace dxvk {

  Rc<DxvkImageView> DxvkSwapchainBlitter::performTraAo(
    const Rc<DxvkCommandList>& ctx, const Rc<DxvkImageView>& source, VkRect2D rect,
    const Rc<DxvkImageView>& depth, const std::array<float, 6>& projection, const TraRtFrame& rayFrame,
    const Rc<DxvkImageView>& stencil) {
    const auto full = source->mipLevelExtent(0);
    if (!depth || depth->mipLevelExtent(0) != full || rect.offset.x || rect.offset.y ||
        rect.extent != VkExtent2D{full.width, full.height} ||
        source->image()->info().sampleCount != VK_SAMPLE_COUNT_1_BIT)
      return source;

    static const auto mode = env::getEnvVar("TRA_NATIVE_AO");
    static const auto view = env::getEnvVar("TRA_RT_VIEW");
    static const int32_t diagnostic = view == "ao" ? 1 : view == "lighting" ? 2 : view == "pathtrace" ? 3 : 0;
    const bool useRays = rayFrame.hierarchy && diagnostic != 0;
    if (!useRays && mode.empty())
      return source;
    TraAoParameters params{projection, int32_t(full.width), int32_t(full.height),
      rayFrame.sceneFromClip, 4, diagnostic};
    // Mirror-tag debug view (white = stencil 0x80 present). Gate:
    // TRA_RT_MIRROR_TEST=show displays only the material heuristic.
    static const int mirrorMode = [] {
      const auto test = env::getEnvVar("TRA_RT_MIRROR_TEST");
      if (test == "show") return 1;
      if (test == "trace") return 2;
      if (test == "refl") return 3;
      if (test == "material") return 4;
      return 0;
    }();
    params.mirrorMode = mirrorMode;
    // Explicit developer probe: compare compositor components with an unchanged camera.
    static const auto compare = env::getEnvVar("TRA_RT_COMPOSITE_TEST");
    if (useRays && compare == "cycle") {
      static uint32_t frame=0, previous=UINT32_MAX;
      const uint32_t phase=(frame++ / 240u) % 5u;
      const int modes[]{0,-1,-2,-3,-4};
      const char* names[]{"normal","base","no-reflections","no-gi","legacy"};
      params.mirrorMode=modes[phase];
      if (phase!=previous) { Logger::info(str::format("TRA visual compare: ",names[phase])); previous=phase; }
    }
    params.mirrorAvailable = rayFrame.mirrorTriangles.empty() ? 0u : 1u;
    bool useRadeon = false;
    const bool pathTrace = diagnostic == 3;
    if (useRays && rayFrame.mesh && !m_traRadeonUnavailable) {
      // Path tracing runs on a ray grid sized as a percentage of the render
      // resolution (grid_resolution_percent in tweaks.toml, 25 = 640x360 at
      // 1440p). Denser grids shrink silhouette stair-steps at rising ray and
      // memory cost; over-budget grids fall back to native traversal.
      static const unsigned gridPercent = [] {
        try {
          const auto probeOverride = env::getEnvVar("TRA_RT_GRID_OVERRIDE");
          const int parsed = std::stoi(probeOverride.empty()
            ? env::getEnvVar("TRA_RT_GRID_PERCENT") : probeOverride);
          return unsigned(std::max(1, std::min(parsed, 100)));
        } catch (...) {
          return 25u;
        }
      }();
      const uint32_t longest = std::max(full.width, full.height);
      params.rayStep = pathTrace ? std::max(1u, (100u + gridPercent - 1u) / gridPercent) :
                                   std::max(8u, (longest + 319u) / 320u);
      const uint32_t step = params.rayStep;
      const VkExtent2D grid{(full.width + step - 1) / step, (full.height + step - 1) / step};
      try {
        if (!m_traRadeon || !m_traRadeon->matches(rayFrame.mesh, grid, pathTrace))
          m_traRadeon = new TraRadeon(m_device, rayFrame.mesh, grid, {full.width, full.height}, pathTrace, rayFrame.sceneFromClip, std::move(m_traGiPrelaunch));
        m_traRadeon->setDynamic(rayFrame.dynamic);
        useRadeon = m_traRadeon->dispatch(ctx, depth, source, params);
        if (!useRadeon) {
          m_traRadeonUnavailable = true;
          m_traRadeon = nullptr;
        } else if (!m_traRadeonReported) {
          if (pathTrace)
            Logger::info(str::format("TRA RT: Radeon Rays path tracing, 3 lighting vertices, ",
              grid.width, "x", grid.height, " ray grid, scene depth ", full.width, "x", full.height,
              ", temporal/spatial denoising ", env::getEnvVar("TRA_RT_RAW_PATH") != "1" ? "on" : "off"));
          else
            Logger::info(str::format("TRA RT: live Radeon Rays, ", grid.width * grid.height * 6,
              " rays per frame, scene depth ", full.width, "x", full.height));
          m_traRadeonReported = true;
        }
      } catch (const DxvkError& e) {
        Logger::warn(e.message());
        m_traRadeonUnavailable = true;
        m_traRadeon = nullptr;
      }
      if (!useRadeon)
        params.rayStep = 4;
    } else if (!useRays && !pathTrace) {
      m_traRadeon = nullptr;
    }
    const bool usePath = useRadeon && pathTrace;
    auto fidelityFxGi = usePath ? m_traRadeon->fidelityFxGi() : Rc<DxvkBuffer>();
    const bool reprojectGi = fidelityFxGi && m_traRadeon->reprojectingGi(rayFrame.sceneFromClip);
    {
      auto& overlay = TraOverlayStats::instance();
      overlay.radeonOk = useRadeon;
      overlay.pathActive = usePath;
      overlay.giWorker = !!fidelityFxGi;
      overlay.giMotion = reprojectGi;
      if (fidelityFxGi)
        overlay.giFrames++;
      if (rayFrame.dynamic) {
        overlay.dynamicVerts = uint32_t(rayFrame.dynamic->vertices.size());
        overlay.dynamicTris = uint32_t(rayFrame.dynamic->indices.size() / 3u);
      } else {
        overlay.dynamicVerts = 0;
        overlay.dynamicTris = 0;
      }
    }
    params.pathPass = fidelityFxGi ? (reprojectGi ? 2u : 1u) : 0u;
    if (reprojectGi && !m_traGiMotionShown) {
      Logger::info(str::format("TRA GI: reprojecting FidelityFX lighting across camera motion at ",
        full.width, "x", full.height));
      m_traGiMotionShown = true;
    }
    if (fidelityFxGi && !m_traGiShown) {
      Logger::info(str::format("TRA GI: compositing FidelityFX diffuse and specular lighting at ",
        full.width, "x", full.height));
      m_traGiShown = true;
    }
    if (pathTrace && !usePath)
      params.diagnostic = 2;
    const auto algorithm = usePath ? 6u : useRadeon ? 5u : useRays ? 4u : mode == "cacao" ? 1u :
      mode == "assao" ? 2u : mode == "gtao" ? 3u : 0u;

    DxvkBufferCreateInfo planeInfo{};
    planeInfo.size = 32 + rayFrame.mirrorTriangles.size() * sizeof(rayFrame.mirrorTriangles[0]);
    planeInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    planeInfo.stages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    planeInfo.access = VK_ACCESS_SHADER_READ_BIT;
    planeInfo.debugName = "TRA reflection plane snapshot";
    auto planeBuffer = m_device->createBuffer(planeInfo,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    auto* planeData = static_cast<uint8_t*>(planeBuffer->mapPtr(0));
    if (!planeData) throw DxvkError("TRA: water coverage buffer is unmapped");
    std::memcpy(planeData, rayFrame.mirrorPlane.data(), 16);
    const std::array<uint32_t,4> counts{uint32_t(rayFrame.mirrorTriangles.size()/3),0,0,0};
    std::memcpy(planeData+16, counts.data(), 16);
    if (!rayFrame.mirrorTriangles.empty())
      std::memcpy(planeData+32, rayFrame.mirrorTriangles.data(), planeInfo.size-32);

    if (!m_traAoLayout) {
      const std::array<DxvkDescriptorSetLayoutBinding, 13> descriptors = {{
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT}
      }};
      m_traAoLayout = m_device->createBuiltInPipelineLayout(0u, VK_SHADER_STAGE_FRAGMENT_BIT,
        sizeof(TraAoParameters), descriptors.size(), descriptors.data());
      Logger::info(str::format("TRA: Vulkan ambient occlusion (", mode, ") using scene depth ", full.width, "x", full.height));
    }
    if (useRays && !useRadeon && !m_traAoPipelines[3])
      Logger::info(str::format("TRA RT: Vulkan BVH ambient visibility pass, scene depth ", full.width, "x", full.height));

    const auto space = source->image()->info().colorSpace;
    const bool srgb = source->formatInfo()->flags.test(DxvkFormatFlag::ColorSpaceSrgb);
    const uint32_t scale = useRays ? params.rayStep : 2;
    const std::array<VkExtent3D, 2> sizes = {{{(full.width + scale - 1) / scale, (full.height + scale - 1) / scale, 1}, full}};
    const std::array<VkFormat, 2> formats = {
      useRays ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R32G32_SFLOAT,
      srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R16G16B16A16_SFLOAT
    };

    const auto commands = DxvkCmdBuffer::ExecBuffer;
    for (uint32_t pass = 0; pass < sizes.size(); pass++) {
      const auto [width, height, layers] = sizes[pass];
      const auto format = formats[pass];
      auto& output = m_traAoViews[pass];
      if (!output || output->mipLevelExtent(0) != sizes[pass] || output->info().format != format ||
          output->image()->info().colorSpace != space)
        output = createSmaaView(sizes[pass], format, space, false);

      auto& pipeline = m_traAoPipelines[(usePath ? 9 : useRadeon ? 6 : useRays ? 3 : 0) + (pass && srgb ? 2 : pass)];
      if (!pipeline) {
        const std::array<uint32_t, 3> constants = {pass != 0, srgb, algorithm};
        const std::array<VkSpecializationMapEntry, 3> entries = {{{0, 0, 4}, {1, 4, 4}, {2, 8, 4}}};
        const VkSpecializationInfo spec{uint32_t(entries.size()), entries.data(), sizeof(constants), constants.data()};
        util::DxvkBuiltInGraphicsState state = {};
        state.vs = util::DxvkBuiltInShaderStage(dxvk_present_vert, nullptr);
        state.fs = util::DxvkBuiltInShaderStage(dxvk_tra_ao, &spec);
        state.colorFormats[0] = format;
        pipeline = m_device->createBuiltInGraphicsPipeline(m_traAoLayout, state);
      }

      VkImageMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
      barrier.srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
      barrier.srcAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
      barrier.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
      barrier.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
      barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
      barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.image = output->image()->handle();
      barrier.subresourceRange = output->imageSubresources();
      VkDependencyInfo dependency = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
      dependency.imageMemoryBarrierCount = 1;
      dependency.pImageMemoryBarriers = &barrier;
      ctx->cmdPipelineBarrier(commands, &dependency);

      VkRenderingAttachmentInfo attachment = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
      attachment.imageView = output->handle();
      attachment.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      VkRenderingInfo rendering = {VK_STRUCTURE_TYPE_RENDERING_INFO};
      rendering.renderArea.extent = {width, height};
      rendering.layerCount = 1;
      rendering.colorAttachmentCount = 1;
      rendering.pColorAttachments = &attachment;
      const VkViewport viewport{0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f};
      ctx->cmdBeginRendering(commands, &rendering);
      ctx->cmdSetViewport(1, &viewport);
      ctx->cmdSetScissor(1, &rendering.renderArea);
      ctx->cmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

      const std::array<Rc<DxvkImageView>, 3> views = {source, depth, pass ? m_traAoViews[0] : depth};
      // Binding 11: mirror-tag stencil mask (D24S8 stencil aspect, 0x80 =
      // water). Falls back to a 1x1 zero dummy if the depth has no stencil.
      Rc<DxvkImageView> mirrorView = stencil;
      if (!mirrorView) {
        if (!m_traMirrorDummy) {
          DxvkImageCreateInfo info{};
          info.type = VK_IMAGE_TYPE_2D;
          info.format = VK_FORMAT_R8_UINT;
          info.extent = {1, 1, 1};
          info.mipLevels = 1u;
          info.numLayers = 1u;
          info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
          info.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
          auto image = m_device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
          DxvkImageViewKey key{};
          key.viewType = VK_IMAGE_VIEW_TYPE_2D;
          key.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
          key.format = VK_FORMAT_R8_UINT;
          key.aspects = VK_IMAGE_ASPECT_COLOR_BIT;
          key.mipIndex = 0u;
          key.mipCount = 1u;
          key.layerIndex = 0u;
          key.layerCount = 1u;
          m_traMirrorDummy = image->createView(key);
        }
        mirrorView = m_traMirrorDummy;
      }
      std::array<DxvkDescriptorWrite, views.size() + 8 + 2> descriptors = {};
      for (size_t i = 0; i < views.size(); i++) {
        descriptors[i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        descriptors[i].descriptor = views[i]->getDescriptor();
        ctx->track(views[i]->image(), DxvkAccess::Read);
      }
      const std::array<Rc<DxvkBuffer>, 8> buffers = {
        // Binding 3: native BVH. Needed by the fallback AO passes AND by
        // the composite mirror bounce (algorithm 6), so bind whenever the
        // ray frame has one - not only when Radeon is off.
        useRays ? rayFrame.hierarchy : nullptr,
        usePath ? m_traRadeon->filteredLight() : useRadeon ? m_traRadeon->rays() : nullptr,
        useRadeon && !usePath ? m_traRadeon->hits() : nullptr,
        useRadeon && !usePath ? rayFrame.mesh->vertices : nullptr,
        useRadeon && !usePath ? rayFrame.mesh->indices : nullptr,
        pass ? fidelityFxGi : Rc<DxvkBuffer>(),
        pass && fidelityFxGi ? m_traRadeon->pathSamples() : Rc<DxvkBuffer>(),
        useRadeon ? m_traRadeon->gameLights() : Rc<DxvkBuffer>()
      };
      for (size_t i = 0; i < buffers.size(); i++) {
        auto& descriptor = descriptors[views.size() + i];
        descriptor.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        if (buffers[i]) {
          descriptor.buffer = buffers[i]->getSliceInfo();
          ctx->track(buffers[i], DxvkAccess::Read);
        }
      }
      {
        auto& descriptor = descriptors[views.size() + buffers.size()];
        descriptor.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        descriptor.descriptor = mirrorView->getDescriptor();
        ctx->track(mirrorView->image(), DxvkAccess::Read);
      }
      descriptors[12].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      descriptors[12].buffer = planeBuffer->getSliceInfo();
      ctx->track(planeBuffer, DxvkAccess::Read);
      ctx->bindResources(commands, m_traAoLayout, descriptors.size(), descriptors.data(), sizeof(params), &params);
      ctx->cmdDraw(3, 1, 0, 0);
      ctx->cmdEndRendering(commands);

      std::swap(barrier.srcStageMask, barrier.dstStageMask);
      std::swap(barrier.srcAccessMask, barrier.dstAccessMask);
      barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
      ctx->cmdPipelineBarrier(commands, &dependency);
      output->image()->trackLayout(output->imageSubresources(), VK_IMAGE_LAYOUT_GENERAL);
      ctx->track(output->image(), DxvkAccess::Write);
    }
    return m_traAoViews[1];
  }

}
