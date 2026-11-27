#include "dxvk_swapchain_blitter.h"
#include "../util/util_env.h"

#include <dxvk_present_vert.h>
#include <dxvk_tra_ao.h>

namespace dxvk {

  Rc<DxvkImageView> DxvkSwapchainBlitter::performTraAo(
    const Rc<DxvkCommandList>& ctx, const Rc<DxvkImageView>& source, VkRect2D rect,
    const Rc<DxvkImageView>& depth, const std::array<float, 6>& projection) {
    const auto full = source->mipLevelExtent(0);
    if (!depth || depth->mipLevelExtent(0) != full || rect.offset.x || rect.offset.y ||
        rect.extent != VkExtent2D{full.width, full.height} ||
        source->image()->info().sampleCount != VK_SAMPLE_COUNT_1_BIT)
      return source;

    struct Parameters {
      std::array<float, 6> projection;
      int32_t width, height;
    };
    static_assert(sizeof(Parameters) == 32);
    const Parameters params{projection, int32_t(full.width), int32_t(full.height)};
    static const auto mode = env::getEnvVar("TRA_NATIVE_AO");
    static const uint32_t algorithm = mode == "cacao" ? 1u : mode == "assao" ? 2u : mode == "gtao" ? 3u : 0u;

    if (!m_traAoLayout) {
      const std::array<DxvkDescriptorSetLayoutBinding, 3> descriptors = {{
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT}
      }};
      m_traAoLayout = m_device->createBuiltInPipelineLayout(0u, VK_SHADER_STAGE_FRAGMENT_BIT,
        sizeof(Parameters), descriptors.size(), descriptors.data());
      Logger::info(str::format("TRA: Vulkan ambient occlusion (", mode, ") using scene depth ", full.width, "x", full.height));
    }

    const auto space = source->image()->info().colorSpace;
    const bool srgb = source->formatInfo()->flags.test(DxvkFormatFlag::ColorSpaceSrgb);
    const std::array<VkExtent3D, 2> sizes = {{{(full.width + 1) / 2, (full.height + 1) / 2, 1}, full}};
    const std::array<VkFormat, 2> formats = {
      VK_FORMAT_R32G32_SFLOAT, srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R16G16B16A16_SFLOAT
    };

    const auto commands = DxvkCmdBuffer::ExecBuffer;
    for (uint32_t pass = 0; pass < sizes.size(); pass++) {
      const auto [width, height, layers] = sizes[pass];
      const auto format = formats[pass];
      auto& output = m_traAoViews[pass];
      if (!output || output->mipLevelExtent(0) != sizes[pass] || output->info().format != format ||
          output->image()->info().colorSpace != space)
        output = createSmaaView(sizes[pass], format, space, false);

      auto& pipeline = m_traAoPipelines[pass && srgb ? 2 : pass];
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
      std::array<DxvkDescriptorWrite, views.size()> descriptors = {};
      for (size_t i = 0; i < views.size(); i++) {
        descriptors[i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        descriptors[i].descriptor = views[i]->getDescriptor();
        ctx->track(views[i]->image(), DxvkAccess::Read);
      }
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
