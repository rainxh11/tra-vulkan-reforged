#include "dxvk_swapchain_blitter.h"

#include <dxvk_present_vert.h>
#include <dxvk_tra_smaa.h>
#include "shaders/smaa/AreaTex.h"
#include "shaders/smaa/SearchTex.h"

namespace dxvk {

  Rc<DxvkImageView> DxvkSwapchainBlitter::createSmaaView(
          VkExtent3D extent, VkFormat format, VkColorSpaceKHR space, bool lookup) {
    DxvkImageCreateInfo info = {};
    info.type = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
    info.extent = extent;
    info.numLayers = 1;
    info.mipLevels = 1;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT |
      (lookup ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    info.stages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    info.access = VK_ACCESS_SHADER_READ_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.layout = lookup ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
    info.colorSpace = space;
    info.debugName = lookup ? "SMAA lookup" : "SMAA intermediate";

    auto image = m_device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    DxvkImageViewKey key = {};
    key.viewType = VK_IMAGE_VIEW_TYPE_2D;
    key.usage = VK_IMAGE_USAGE_SAMPLED_BIT |
      (lookup ? VkImageUsageFlags(0) : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    key.format = format;
    key.layout = info.layout;
    key.aspects = VK_IMAGE_ASPECT_COLOR_BIT;
    key.mipCount = 1;
    key.layerCount = 1;
    return image->createView(key);
  }

  Rc<DxvkImageView> DxvkSwapchainBlitter::performSmaa(
    const Rc<DxvkCommandList>& ctx, const Rc<DxvkImageView>& source, VkRect2D rect) {
    const auto extent = source->mipLevelExtent(0);
    if (source->image()->info().sampleCount != VK_SAMPLE_COUNT_1_BIT ||
        rect.offset.x || rect.offset.y || rect.extent != VkExtent2D{extent.width, extent.height})
      return source;

    struct Parameters {
      float metrics[4];
      uint32_t sampler;
    };
    if (!m_smaaLayout) {
      const std::array<DxvkDescriptorSetLayoutBinding, 4> descriptors = {{
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT }
      }};
      m_smaaLayout = m_device->createBuiltInPipelineLayout(DxvkPipelineLayoutFlag::UsesSamplerHeap,
        VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(Parameters), descriptors.size(), descriptors.data());
      const auto upload = [&](VkExtent3D size, VkFormat format, const void* bytes, size_t length) {
        auto view = createSmaaView(size, format, VK_COLOR_SPACE_PASS_THROUGH_EXT, true);
        DxvkBufferCreateInfo info = {};
        info.size = length;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
        info.access = VK_ACCESS_TRANSFER_READ_BIT;
        auto buffer = m_device->createBuffer(info, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        std::memcpy(buffer->mapPtr(0), bytes, length);
        uploadTexture(ctx, view->image(), buffer);
        return view;
      };
      m_smaaArea = upload({AREATEX_WIDTH, AREATEX_HEIGHT, 1}, VK_FORMAT_R8G8_UNORM, areaTexBytes, sizeof(areaTexBytes));
      m_smaaSearch = upload({SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, 1}, VK_FORMAT_R8_UNORM, searchTexBytes, sizeof(searchTexBytes));
      Logger::info("TRA: SMAA Ultra (edge detection, blend weights and neighborhood blending)");
    }

    const auto space = source->image()->info().colorSpace;
    const bool srgb = source->formatInfo()->flags.test(DxvkFormatFlag::ColorSpaceSrgb);
    const std::array<VkFormat, 3> formats = {
      VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
      srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R16G16B16A16_SFLOAT
    };
    for (size_t i = 0; i < formats.size(); i++) {
      if (!m_smaaViews[i] || m_smaaViews[i]->image()->info().extent != extent ||
          m_smaaViews[i]->info().format != formats[i] ||
          m_smaaViews[i]->image()->info().colorSpace != space)
        m_smaaViews[i] = createSmaaView(extent, formats[i], space, false);
    }

    const auto commandBuffer = DxvkCmdBuffer::ExecBuffer;
    const Parameters params = { { 1.0f / extent.width, 1.0f / extent.height,
                                  float(extent.width), float(extent.height) },
                                m_samplerGamma->getDescriptor().samplerIndex };
    for (uint32_t pass = 0; pass < formats.size(); pass++) {
      auto& pipeline = m_smaaPipelines[pass == 2 && srgb ? 3 : pass];
      if (!pipeline) {
        const VkSpecializationMapEntry entry = { 0u, 0u, sizeof(pass) };
        const VkSpecializationInfo spec = { 1u, &entry, sizeof(pass), &pass };
        util::DxvkBuiltInGraphicsState state = {};
        state.vs = util::DxvkBuiltInShaderStage(dxvk_present_vert, nullptr);
        state.fs = util::DxvkBuiltInShaderStage(dxvk_tra_smaa, &spec);
        state.colorFormats[0] = formats[pass];
        pipeline = m_device->createBuiltInGraphicsPipeline(m_smaaLayout, state);
      }

      const auto& output = m_smaaViews[pass];
      VkImageMemoryBarrier2 barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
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
      VkDependencyInfo dependency = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
      dependency.imageMemoryBarrierCount = 1u;
      dependency.pImageMemoryBarriers = &barrier;
      ctx->cmdPipelineBarrier(commandBuffer, &dependency);

      VkRenderingAttachmentInfo attachment = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
      attachment.imageView = output->handle();
      attachment.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      attachment.loadOp = pass == 0 ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      VkRenderingInfo rendering = { VK_STRUCTURE_TYPE_RENDERING_INFO };
      rendering.renderArea.extent = rect.extent;
      rendering.layerCount = 1u;
      rendering.colorAttachmentCount = 1u;
      rendering.pColorAttachments = &attachment;
      ctx->cmdBeginRendering(commandBuffer, &rendering);
      const VkViewport viewport = { 0.0f, 0.0f, float(extent.width), float(extent.height), 0.0f, 1.0f };
      ctx->cmdSetViewport(1, &viewport);
      ctx->cmdSetScissor(1, &rect);
      ctx->cmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

      const auto& input = pass == 1 ? m_smaaViews[0] : source;
      const auto& weights = pass == 2 ? m_smaaViews[1] : source;
      const std::array<Rc<DxvkImageView>, 4> views = {input, weights, m_smaaArea, m_smaaSearch};
      std::array<DxvkDescriptorWrite, 4> descriptors = {};
      for (size_t i = 0; i < views.size(); i++) {
        descriptors[i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        descriptors[i].descriptor = views[i]->getDescriptor();
        ctx->track(views[i]->image(), DxvkAccess::Read);
      }
      ctx->bindResources(commandBuffer, m_smaaLayout, descriptors.size(), descriptors.data(), sizeof(params), &params);
      ctx->cmdDraw(3, 1, 0, 0);
      ctx->cmdEndRendering(commandBuffer);

      std::swap(barrier.srcStageMask, barrier.dstStageMask);
      std::swap(barrier.srcAccessMask, barrier.dstAccessMask);
      barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
      ctx->cmdPipelineBarrier(commandBuffer, &dependency);
      output->image()->trackLayout(output->imageSubresources(), VK_IMAGE_LAYOUT_GENERAL);
      ctx->track(output->image(), DxvkAccess::Write);
    }
    ctx->track(m_samplerGamma);
    return m_smaaViews[2];
  }

}
