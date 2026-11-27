#include "dxvk_tra_imgui.h"

#include "imgui/imgui.h"

#include <dxvk_tra_imgui_vert.h>
#include <dxvk_tra_imgui_frag.h>

#include "../util/util_env.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace dxvk {

  TraOverlayStats& TraOverlayStats::instance() {
    static TraOverlayStats stats;
    return stats;
  }


  TraCapturedLights& TraCapturedLights::instance() {
    static TraCapturedLights lights;
    return lights;
  }


  void TraCapturedLights::store(bool lightingOn, bool hasSun,
    const float* sunDir, const float* sunColor, const float* ambient,
    const TraCapturedLight* points, uint32_t pointCount) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_data.lightingOn = lightingOn;
    m_data.hasSun = hasSun;
    std::memcpy(m_data.sunDir, sunDir, sizeof(m_data.sunDir));
    std::memcpy(m_data.sunColor, sunColor, sizeof(m_data.sunColor));
    std::memcpy(m_data.ambient, ambient, sizeof(m_data.ambient));
    m_data.pointCount = std::min<uint32_t>(pointCount, 7u);
    for (uint32_t i = 0; i < m_data.pointCount; i++)
      m_data.points[i] = points[i];
    m_data.version++;
  }


  TraCapturedLights::Snapshot TraCapturedLights::load() {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_data;
  }


  namespace {

    std::atomic<bool>& overlayVisible() {
      static std::atomic<bool> visible{ true };
      return visible;
    }

    int64_t queryUs() {
#ifdef _WIN32
      static int64_t frequency = 0;
      if (!frequency)
        QueryPerformanceFrequency(reinterpret_cast<LARGE_INTEGER*>(&frequency));
      int64_t counter = 0;
      QueryPerformanceCounter(reinterpret_cast<LARGE_INTEGER*>(&counter));
      return frequency ? (counter * 1000000) / frequency : 0;
#else
      return 0;
#endif
    }

    const char* viewName(const std::string& view) {
      if (view == "pathtrace") return "pathtrace (full)";
      if (view == "lighting")  return "lighting preview";
      if (view == "ao")        return "ambient occlusion";
      if (view == "albedo")    return "albedo capture";
      return "game (normal)";
    }

  }


  TraImGui::TraImGui(const Rc<DxvkDevice>& device)
  : m_device(device) {
    DxvkSamplerKey samplerInfo = { };
    samplerInfo.setFilter(VK_FILTER_LINEAR, VK_FILTER_LINEAR,
      VK_SAMPLER_MIPMAP_MODE_NEAREST);
    samplerInfo.setAddressModes(
      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    samplerInfo.setUsePixelCoordinates(false);
    m_fontSampler = m_device->createSampler(samplerInfo);
    m_samplerIndex = m_fontSampler->getDescriptor().samplerIndex;

    TraOverlayStats::instance().setRendererName(
      std::string("D3D9 (DXVK) on ") + m_device->adapter()->info().deviceName);
  }


  void TraImGui::pollHotkey() {
#ifdef _WIN32
    // Polled on the present thread: no hook thread, no focus requirements,
    // no installation failure modes.
    const bool down = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0 &&
                      (GetAsyncKeyState(VK_F12) & 0x8000) != 0;
    const int64_t now = queryUs();
    if (down && !m_wasHotkeyDown && now - m_lastToggleUs > 300000) {
      m_lastToggleUs = now;
      overlayVisible().store(!overlayVisible().load());
    }
    m_wasHotkeyDown = down;
#endif
  }


  TraImGui::~TraImGui() {
    for (const auto& entry : m_pipelines)
      m_device->vkd()->vkDestroyPipeline(m_device->vkd()->device(), entry.second, nullptr);
  }


  void TraImGui::prepare(
    const Rc<DxvkCommandList>& ctx,
    VkExtent2D                 extent) {
    pollHotkey();
    if (!overlayVisible().load())
      return;

    if (!extent.width || !extent.height)
      return;

    ensureContext(double(extent.width), double(extent.height));
    if (!m_contextReady)
      return;

    // Frame pacing from present-to-present deltas.
    const int64_t now = queryUs();
    if (m_lastFrameUs) {
      const double deltaMs = double(now - m_lastFrameUs) / 1000.0;
      if (deltaMs > 0.0 && deltaMs < 1000.0) {
        const double alpha = 0.05;
        m_frameMs = m_frameMs > 0.0 ? m_frameMs + alpha * (deltaMs - m_frameMs) : deltaMs;
        m_fps = 1000.0 / m_frameMs;
      }
    }
    m_lastFrameUs = now;

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(extent.width), float(extent.height));
    // No keyboard/mouse backend: display-only overlay, hotkey only.
    ImGui::NewFrame();
    buildUi(double(extent.width), double(extent.height));
    ImGui::Render();

    ImDrawData* draw = ImGui::GetDrawData();
    if (!draw || !draw->TotalVtxCount || !draw->TotalIdxCount) {
      static bool logged = false;
      if (!logged) {
        logged = true;
        Logger::info("TRA ImGui: no draw data");
      }
      return;
    }

    ensureFont();
    if (!m_fontView) {
      static bool logged = false;
      if (!logged) {
        logged = true;
        Logger::info("TRA ImGui: font view missing");
      }
      return;
    }

    // Font upload issues barriers and copies: only legal outside a pass.
    if (!m_fontUploaded)
      uploadFont(ctx);

    const VkDeviceSize vertexBytes = VkDeviceSize(draw->TotalVtxCount) * sizeof(ImDrawVert);
    const VkDeviceSize indexBytes = VkDeviceSize(draw->TotalIdxCount) * sizeof(ImDrawIdx);
    ensureBuffers(vertexBytes, indexBytes);

    uint8_t* vtx = reinterpret_cast<uint8_t*>(m_vertexBuffer->mapPtr(0));
    uint8_t* idx = reinterpret_cast<uint8_t*>(m_indexBuffer->mapPtr(0));
    if (!vtx || !idx)
      return;
    for (int n = 0; n < draw->CmdListsCount; n++) {
      const ImDrawList* list = draw->CmdLists[n];
      std::memcpy(vtx, list->VtxBuffer.Data, size_t(list->VtxBuffer.Size) * sizeof(ImDrawVert));
      std::memcpy(idx, list->IdxBuffer.Data, size_t(list->IdxBuffer.Size) * sizeof(ImDrawIdx));
      vtx += size_t(list->VtxBuffer.Size) * sizeof(ImDrawVert);
      idx += size_t(list->IdxBuffer.Size) * sizeof(ImDrawIdx);
    }
    m_hasFrame = true;
  }


  void TraImGui::draw(
    const Rc<DxvkCommandList>& ctx,
    const Rc<DxvkImageView>&   dstView) {
    const bool visible = overlayVisible().load();
    if (visible != m_lastVisible) {
      m_lastVisible = visible;
      Logger::info(str::format("TRA ImGui overlay ", visible ? "shown" : "hidden"));
    }
    if (!visible || !m_hasFrame)
      return;
    m_hasFrame = false;

    const auto extent = dstView->mipLevelExtent(0);
    ImDrawData* draw = ImGui::GetDrawData();
    if (!draw || !draw->TotalVtxCount || !draw->TotalIdxCount)
      return;

    ctx->track(m_vertexBuffer, DxvkAccess::Read);
    ctx->track(m_indexBuffer, DxvkAccess::Read);
    ctx->track(m_fontImage, DxvkAccess::Read);
    ctx->track(m_fontSampler);

    const VkDeviceSize vertexBytes = VkDeviceSize(draw->TotalVtxCount) * sizeof(ImDrawVert);
    const VkDeviceSize indexBytes = VkDeviceSize(draw->TotalIdxCount) * sizeof(ImDrawIdx);

    ensurePipeline(dstView->info().format);
    auto pipeline = m_pipelines.find(dstView->info().format);
    if (pipeline == m_pipelines.end() || !pipeline->second) {
      static bool logged = false;
      if (!logged) {
        logged = true;
        Logger::info("TRA ImGui: pipeline missing");
      }
      return;
    }
    {
      static bool logged = false;
      if (!logged) {
        logged = true;
        Logger::info(str::format("TRA ImGui: drawing ", draw->TotalVtxCount,
          " verts, ", draw->TotalIdxCount, " indices"));
      }
    }

    // ImGui uses a top-left origin with Y pointing down; the projection
    // in the vertex shader already maps that to clip space, so the
    // viewport stays a plain full-extent viewport here.
    const VkViewport viewport{ 0.0f, 0.0f,
      float(extent.width), float(extent.height), 0.0f, 1.0f };
    ctx->cmdSetViewport(1, &viewport);

    const std::array<VkRect2D, 1> fullScissor = { VkRect2D{ { 0, 0 }, { extent.width, extent.height } } };
    ctx->cmdSetScissor(1, fullScissor.data());
    ctx->cmdBindPipeline(DxvkCmdBuffer::ExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->second);

    struct Push { float sx, sy, tx, ty; uint32_t sampler; uint32_t pad; };
    Push push{ 2.0f / float(extent.width), 2.0f / float(extent.height),
      -1.0f, -1.0f, m_samplerIndex, 0u };

    DxvkDescriptorWrite binding = { };
    binding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    binding.descriptor = m_fontView->getDescriptor();

    const auto vtxSlice = m_vertexBuffer->getSliceInfo();
    const auto idxSlice = m_indexBuffer->getSliceInfo();
    VkBuffer vertexHandle = vtxSlice.buffer;
    VkDeviceSize vertexOffset = vtxSlice.offset;
    VkDeviceSize vertexSize = vertexBytes;
    // Static strides come from the pipeline vertex input state; sizes must
    // still be provided. Only strides may be null for static bindings.
    ctx->cmdBindVertexBuffers(0, 1, &vertexHandle, &vertexOffset, &vertexSize, nullptr);
    ctx->cmdBindIndexBuffer2(idxSlice.buffer, idxSlice.offset,
      indexBytes, sizeof(ImDrawIdx) == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);

    uint32_t vtxOffset = 0, idxOffset = 0;
    for (int n = 0; n < draw->CmdListsCount; n++) {
      const ImDrawList* list = draw->CmdLists[n];
      for (int c = 0; c < list->CmdBuffer.Size; c++) {
        const ImDrawCmd* cmd = &list->CmdBuffer[c];
        if (cmd->UserCallback)
          continue;
        VkRect2D scissor = { };
        scissor.offset.x = int32_t(std::max(cmd->ClipRect.x - draw->DisplayPos.x, 0.0f));
        scissor.offset.y = int32_t(std::max(cmd->ClipRect.y - draw->DisplayPos.y, 0.0f));
        scissor.extent.width = uint32_t(std::max(cmd->ClipRect.z - draw->DisplayPos.x, 0.0f)) - scissor.offset.x;
        scissor.extent.height = uint32_t(std::max(cmd->ClipRect.w - draw->DisplayPos.y, 0.0f)) - scissor.offset.y;
        if (!scissor.extent.width || !scissor.extent.height)
          continue;
        if (scissor.offset.x + int32_t(scissor.extent.width) > int32_t(extent.width))
          scissor.extent.width = extent.width - scissor.offset.x;
        if (scissor.offset.y + int32_t(scissor.extent.height) > int32_t(extent.height))
          scissor.extent.height = extent.height - scissor.offset.y;
        ctx->cmdSetScissor(1, &scissor);
        ctx->bindResources(DxvkCmdBuffer::ExecBuffer, m_layout, 1, &binding, sizeof(push), &push);
        ctx->cmdDrawIndexed(cmd->ElemCount, 1, cmd->IdxOffset + idxOffset, int32_t(cmd->VtxOffset + vtxOffset), 0);
      }
      idxOffset += list->IdxBuffer.Size;
      vtxOffset += list->VtxBuffer.Size;
    }
  }


  void TraImGui::ensureContext(double width, double height) {
    if (m_contextReady)
      return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    io.DisplaySize = ImVec2(float(width), float(height));
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
    io.Fonts->AddFontDefault();
    // No renderer backend NewFrame runs here, so build the atlas explicitly.
    // (Without this, NewFrame asserts IsBuilt/IsLoaded.)
    io.Fonts->Build();
    m_contextReady = true;
  }


  void TraImGui::ensureFont() {
    if (m_fontView)
      return;
    ImGuiIO& io = ImGui::GetIO();
    unsigned char* pixels = nullptr;
    int width = 0, height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    if (!pixels || width <= 0 || height <= 0)
      return;

    DxvkImageCreateInfo imageInfo = { };
    imageInfo.type = VK_IMAGE_TYPE_2D;
    imageInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
    imageInfo.sampleCount = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.extent = { uint32_t(width), uint32_t(height), 1u };
    imageInfo.numLayers = 1u;
    imageInfo.mipLevels = 1u;
    imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    imageInfo.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    imageInfo.access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    imageInfo.debugName = "TRA ImGui font";
    m_fontImage = m_device->createImage(imageInfo, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

    DxvkImageViewKey viewInfo = { };
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
    viewInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    viewInfo.aspects = VK_IMAGE_ASPECT_COLOR_BIT;
    viewInfo.mipIndex = 0u;
    viewInfo.mipCount = 1u;
    viewInfo.layerIndex = 0u;
    viewInfo.layerCount = 1u;
    m_fontView = m_fontImage->createView(viewInfo);

    DxvkBufferCreateInfo uploadInfo = { };
    uploadInfo.size = size_t(width) * size_t(height) * 4u;
    uploadInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    uploadInfo.stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
    uploadInfo.access = VK_ACCESS_TRANSFER_READ_BIT;
    m_fontUpload = m_device->createBuffer(uploadInfo,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    std::memcpy(m_fontUpload->mapPtr(0), pixels, uploadInfo.size);
  }


  void TraImGui::uploadFont(const Rc<DxvkCommandList>& ctx) {
    auto uploadSlice = m_fontUpload->getSliceInfo();

    VkImageMemoryBarrier2 barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = m_fontImage->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = m_fontImage->handle();
    barrier.subresourceRange = m_fontImage->getAvailableSubresources();

    VkDependencyInfo depInfo = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    depInfo.imageMemoryBarrierCount = 1u;
    depInfo.pImageMemoryBarriers = &barrier;
    ctx->cmdPipelineBarrier(DxvkCmdBuffer::ExecBuffer, &depInfo);

    VkBufferImageCopy2 region = { VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2 };
    region.bufferOffset = uploadSlice.offset;
    region.imageExtent = m_fontImage->info().extent;
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1u;

    VkCopyBufferToImageInfo2 copy = { VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2 };
    copy.srcBuffer = uploadSlice.buffer;
    copy.dstImage = m_fontImage->handle();
    copy.dstImageLayout = m_fontImage->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    copy.regionCount = 1;
    copy.pRegions = &region;
    ctx->cmdCopyBufferToImage(DxvkCmdBuffer::ExecBuffer, &copy);

    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    barrier.dstAccessMask = m_fontImage->info().access;
    barrier.dstStageMask = m_fontImage->info().stages;
    barrier.oldLayout = m_fontImage->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    barrier.newLayout = m_fontImage->info().layout;
    ctx->cmdPipelineBarrier(DxvkCmdBuffer::ExecBuffer, &depInfo);

    m_fontImage->trackLayout(m_fontImage->getAvailableSubresources(), m_fontImage->info().layout);
    ctx->track(m_fontUpload, DxvkAccess::Read);
    ctx->track(m_fontImage, DxvkAccess::Write);
    m_fontUploaded = true;
    // Upload buffer no longer needed after this frame's commands retire;
    // tracking keeps it alive until then.
    m_fontUpload = nullptr;
  }


  void TraImGui::ensureBuffers(VkDeviceSize vertexBytes, VkDeviceSize indexBytes) {
    vertexBytes = std::max<VkDeviceSize>(vertexBytes, 65536u);
    indexBytes = std::max<VkDeviceSize>(indexBytes, 32768u);
    if (!m_vertexBuffer || vertexBytes > m_vertexBytes) {
      DxvkBufferCreateInfo info = { };
      info.size = vertexBytes;
      info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
      info.stages = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
      info.access = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
      info.debugName = "TRA ImGui vertices";
      m_vertexBuffer = m_device->createBuffer(info,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      m_vertexBytes = vertexBytes;
    }
    if (!m_indexBuffer || indexBytes > m_indexBytes) {
      DxvkBufferCreateInfo info = { };
      info.size = indexBytes;
      info.usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
      info.stages = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
      info.access = VK_ACCESS_INDEX_READ_BIT;
      info.debugName = "TRA ImGui indices";
      m_indexBuffer = m_device->createBuffer(info,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      m_indexBytes = indexBytes;
    }
  }


  void TraImGui::ensurePipeline(VkFormat format) {
    if (m_pipelines.find(format) != m_pipelines.end())
      return;
    if (!m_layout) {
      const std::array<DxvkDescriptorSetLayoutBinding, 1> bindings = { {
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT },
      } };
      m_layout = m_device->createBuiltInPipelineLayout(
        DxvkPipelineLayoutFlag::UsesSamplerHeap,
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        24u, bindings.size(), bindings.data());
    }

    static const VkVertexInputBindingDescription binding = {
      0u, sizeof(ImDrawVert), VK_VERTEX_INPUT_RATE_VERTEX };
    static const std::array<VkVertexInputAttributeDescription, 3> attributes = { {
      { 0u, 0u, VK_FORMAT_R32G32_SFLOAT, 0u },
      { 1u, 0u, VK_FORMAT_R32G32_SFLOAT, 8u },
      { 2u, 0u, VK_FORMAT_R32_UINT, 16u },
    } };
    static const VkPipelineVertexInputStateCreateInfo viState = {
      VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
      nullptr, 0u, 1u, &binding,
      uint32_t(attributes.size()), attributes.data() };
    static VkPipelineColorBlendAttachmentState blend = { };
    blend.blendEnable = VK_TRUE;
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask =
      VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
      VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    util::DxvkBuiltInGraphicsState state = { };
    state.vs = util::DxvkBuiltInShaderStage(dxvk_tra_imgui_vert, nullptr);
    state.fs = util::DxvkBuiltInShaderStage(dxvk_tra_imgui_frag, nullptr);
    state.colorFormats[0] = format;
    state.viState = &viState;
    state.cbAttachment = &blend;
    m_pipelines.emplace(format, m_device->createBuiltInGraphicsPipeline(m_layout, state));
  }


  void TraImGui::buildUi(double width, double height) {
    auto& stats = TraOverlayStats::instance();
    static const auto aoMode = env::getEnvVar("TRA_NATIVE_AO");
    static const auto view = env::getEnvVar("TRA_RT_VIEW");
    static const auto backend = env::getEnvVar("TRA_RT_BACKEND");
    static const auto rawPath = env::getEnvVar("TRA_RT_RAW_PATH");
    static const auto brixelizer = env::getEnvVar("TRA_RT_BRIXELIZER");
    static const auto tess = env::getEnvVar("TRA_WORLD_TESSELLATION");
    static const auto gridPercent = env::getEnvVar("TRA_RT_GRID_PERCENT");

    ImGui::SetNextWindowPos(ImVec2(12.0f, 12.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(430.0f, 0.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("TRA Debug Overlay  (Shift+F12 toggles)", nullptr,
      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse);

    ImGui::Text("Renderer : %s", stats.rendererName().c_str());
    ImGui::Text("Resolution : %.0fx%.0f", width, height);
    ImGui::Text("FPS : %.0f   frame : %.2f ms", m_fps, m_frameMs);
    ImGui::Separator();

    const bool pt = stats.pathActive.load();
    if (pt)
      ImGui::Text("AO type : path traced (GI composite)");
    else if (!aoMode.empty())
      ImGui::Text("AO type : %s", aoMode.c_str());
    else
      ImGui::Text("AO type : off");
    ImGui::Text("RT view : %s   backend : %s",
      view.empty() ? "game" : view.c_str(),
      backend.empty() ? "native" : backend.c_str());
    ImGui::Text("Pathtracing : %s   denoise : %s   Brixelizer : %s",
      pt ? "ON" : "off",
      rawPath == "1" ? "off" : "on",
      brixelizer == "1" ? "on" : "off");
    ImGui::Separator();

    const double mb = double(stats.bvhBytes.load()) / (1024.0 * 1024.0);
    ImGui::Text("BVH : %u draws  %u tris  %.2f MB",
      stats.bvhDraws.load(), stats.bvhTris.load(), mb);
    ImGui::Text("Rays : %ux%u grid%s  %u / frame",
      stats.gridW.load(), stats.gridH.load(),
      gridPercent.empty() ? "" : (" (" + gridPercent + "%)").c_str(),
      stats.raysPerFrame.load());
    ImGui::Text("GI worker : %s   GI frames : %u%s",
      stats.giWorker.load() ? "on" : "off", stats.giFrames.load(),
      stats.giMotion.load() ? " (reprojecting)" : "");
    ImGui::Text("Camera tracking : %s", stats.tracking.load() ? "locked" : "-");
    const uint32_t dynVerts = stats.dynamicVerts.load();
    if (dynVerts)
      ImGui::Text("Dynamic : %u verts  %u tris", dynVerts, stats.dynamicTris.load());
    else
      ImGui::Text("Dynamic : none captured");
    {
      const auto lights = TraCapturedLights::instance().load();
      if (lights.hasSun)
        ImGui::Text("Game sun : (%.2f, %.2f, %.2f) x (%.2f, %.2f, %.2f)",
          lights.sunDir[0], lights.sunDir[1], lights.sunDir[2],
          lights.sunColor[0], lights.sunColor[1], lights.sunColor[2]);
      else
        ImGui::Text("Game sun : none (baked fallback)");
      ImGui::Text("Game lights : %u point/spot  ambient (%.2f, %.2f, %.2f)%s",
        lights.pointCount, lights.ambient[0], lights.ambient[1], lights.ambient[2],
        lights.lightingOn ? "" : "  [D3D lighting off]");
      ImGui::Text("D3D light API : SetLight %llu  LightEnable %llu",
        (unsigned long long)TraCapturedLights::instance().setLightCalls.load(),
        (unsigned long long)TraCapturedLights::instance().lightEnableCalls.load());
    }
    if (!tess.empty())
      ImGui::Text("World tessellation : %s", tess.c_str());
    ImGui::End();
  }

}
