#include "dxvk_tra_radeon.h"
#include "dxvk_tra_imgui.h"
#include "dxvk_adapter.h"
#include "../util/util_env.h"

#include <dxvk_tra_raygen.h>
#include <dxvk_tra_path.h>
#include <dxvk_tra_denoise.h>
#include <dxvk_tra_gi_capture.h>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>

namespace dxvk {

  namespace {
    constexpr auto commands = DxvkCmdBuffer::ExecBuffer;
    constexpr auto compute = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    constexpr auto shaderRead = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
    constexpr auto shaderWrite = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    constexpr uint32_t pathBounces = 3;

    const std::string& pathDump() {
      static const auto output = env::getEnvVar("TRA_RT_PATH_DUMP");
      return output;
    }

    const std::string& giCapture() {
      static const auto output = env::getEnvVar("TRA_RT_GI_CAPTURE");
      return output;
    }

    struct alignas(16) DenoiseParameters {
      Matrix4 previousClipFromScene;
      int32_t width, height, gridWidth, gridHeight, step;
      uint32_t useHistory, enabled;
    };
    static_assert(offsetof(DenoiseParameters, step) == 80 && sizeof(DenoiseParameters) == 96);

    DxvkDescriptorWrite storage(const Rc<DxvkBuffer>& buffer) {
      DxvkDescriptorWrite result{};
      result.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      result.buffer = buffer->getSliceInfo();
      return result;
    }

    DxvkDescriptorWrite sampled(const Rc<DxvkImageView>& view) {
      DxvkDescriptorWrite result{};
      result.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
      result.descriptor = view->getDescriptor();
      return result;
    }

    struct Bridge {
      HMODULE module = nullptr;
      radeon::RadeonCreate create = nullptr;
      radeon::RadeonDestroy destroy = nullptr;
      radeon::RadeonQuery query = nullptr;
      radeon::RadeonBuild build = nullptr;
      radeon::RadeonTrace trace = nullptr;

      Bridge() {
        std::array<wchar_t, 32768> path{};
        const auto length = GetModuleFileNameW(nullptr, path.data(), path.size());
        if (!length || length >= path.size())
          return;
        auto* slash = wcsrchr(path.data(), L'\\');
        constexpr wchar_t dll[] = L"radeonrays.dll";
        if (!slash || size_t(slash - path.data()) + 1 + std::size(dll) > path.size())
          return;
        std::copy(std::begin(dll), std::end(dll), slash + 1);
        module = LoadLibraryExW(path.data(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module)
          return;
        create = reinterpret_cast<radeon::RadeonCreate>(GetProcAddress(module, "TraRadeonCreate"));
        destroy = reinterpret_cast<radeon::RadeonDestroy>(GetProcAddress(module, "TraRadeonDestroy"));
        query = reinterpret_cast<radeon::RadeonQuery>(GetProcAddress(module, "TraRadeonQuery"));
        build = reinterpret_cast<radeon::RadeonBuild>(GetProcAddress(module, "TraRadeonBuild"));
        trace = reinterpret_cast<radeon::RadeonTrace>(GetProcAddress(module, "TraRadeonTrace"));
      }

      bool ready() const { return create && destroy && query && build && trace; }
    };

    const Bridge& bridge() {
      static const Bridge instance;
      return instance;
    }

    radeon::RadeonBuffer slice(const Rc<DxvkBuffer>& buffer) {
      const auto info = buffer->getSliceInfo();
      if (info.offset > std::numeric_limits<size_t>::max())
        throw DxvkError("TRA RT: Vulkan buffer offset exceeds the Radeon Rays address range");
      return {info.buffer, size_t(info.offset)};
    }

    void barrier(const Rc<DxvkCommandList>& ctx, VkPipelineStageFlags2 src, VkAccessFlags2 srcAccess,
      VkPipelineStageFlags2 dst, VkAccessFlags2 dstAccess) {
      VkMemoryBarrier2 memory = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
      memory.srcStageMask = src;
      memory.srcAccessMask = srcAccess;
      memory.dstStageMask = dst;
      memory.dstAccessMask = dstAccess;
      VkDependencyInfo dependency = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
      dependency.memoryBarrierCount = 1;
      dependency.pMemoryBarriers = &memory;
      ctx->cmdPipelineBarrier(DxvkCmdBuffer::ExecBuffer, &dependency);
    }

    void copyForReadback(const Rc<DxvkCommandList>& ctx, const Rc<DxvkBuffer>& input,
      const Rc<DxvkBuffer>& readback) {
      auto source = input->getSliceInfo();
      auto dest = readback->getSliceInfo();
      VkBufferCopy2 range = {VK_STRUCTURE_TYPE_BUFFER_COPY_2};
      range.srcOffset = source.offset;
      range.dstOffset = dest.offset;
      range.size = input->info().size;
      VkCopyBufferInfo2 copy = {VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2};
      copy.srcBuffer = source.buffer;
      copy.dstBuffer = dest.buffer;
      copy.regionCount = 1;
      copy.pRegions = &range;
      barrier(ctx, compute, shaderWrite, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
      ctx->track(readback, DxvkAccess::Write);
      ctx->cmdCopyBuffer(commands, &copy);
      barrier(ctx, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    }
  }

  TraRadeon::TraRadeon(const Rc<DxvkDevice>& device, const Rc<TraRtMesh>& mesh, VkExtent2D grid, VkExtent2D extent,
    bool pathTrace, const Matrix4& sceneFromClip, Rc<TraGiWorker> prelaunched)
  : m_vk(device->vkd()), m_mesh(mesh), m_grid(grid),
    m_rayCount(grid.width * grid.height * (pathTrace ? 3u : 6u)), m_pathTrace(pathTrace) {
    auto& overlay = TraOverlayStats::instance();
    overlay.gridW = grid.width;
    overlay.gridH = grid.height;
    overlay.raysPerFrame = m_rayCount;
    overlay.denoiseOn = env::getEnvVar("TRA_RT_RAW_PATH") != "1";
    if (!device->features().vk12.vulkanMemoryModelDeviceScope)
      throw DxvkError("TRA RT: Radeon Rays requires Vulkan device-scope memory operations");
    if (!bridge().ready())
      throw DxvkError("TRA RT: Radeon Rays bridge is unavailable");
    const auto& queue = device->queues().graphics;
    const auto context = bridge().create(m_vk->device(), device->adapter()->handle(), queue.queueHandle, queue.queueFamily);
    if (!context)
      throw DxvkError("TRA RT: Could not initialize Radeon Rays on the game Vulkan device");

    try {
      radeon::RadeonSizes sizes{};
      const bool queried = bridge().query(context, mesh->vertexCount, mesh->indexCount / 3, m_rayCount, &sizes);
      Logger::info(str::format("TRA RT: Radeon Rays query verts ", mesh->vertexCount,
        ", tris ", mesh->indexCount / 3, ", rays ", m_rayCount,
        " -> hierarchy ", sizes.hierarchy, " buildScratch ", sizes.buildScratch,
        " traceScratch ", sizes.traceScratch, queried ? "" : " QUERY FAILED"));
      // NOTE: this is a 32-bit build, so the 4GiB budget must be computed
      // in 64 bits: size_t(4) * 1024^3 wraps to zero and rejects everything.
      const uint64_t traceBudget = uint64_t(4) * 1024u * 1024u * 1024u;
      if (!queried || uint64_t(sizes.traceScratch) > traceBudget)
        throw DxvkError("TRA RT: Radeon Rays scratch exceeds the trace budget");
      const auto allocate = [&] (size_t bytes, const char* name, bool readbackSource = false) {
        DxvkBufferCreateInfo info{};
        info.size = std::max(bytes, size_t(16));
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        info.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        info.access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        if (readbackSource) {
          info.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
          info.stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
          info.access |= VK_ACCESS_TRANSFER_READ_BIT;
        }
        info.debugName = name;
        return device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      };
      m_rays = allocate(size_t(m_rayCount) * 32, "TRA Radeon input rays");
      m_hits = allocate(size_t(m_rayCount) * 16, "TRA Radeon ray hits");
      m_hierarchy = allocate(sizes.hierarchy, "TRA Radeon hierarchy");
      m_buildScratch = allocate(sizes.buildScratch, "TRA Radeon build scratch");
      m_traceScratch = allocate(sizes.traceScratch, "TRA Radeon trace scratch");

      const DxvkDescriptorSetLayoutBinding image{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT};
      const DxvkDescriptorSetLayoutBinding buffer{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT};
      if (pathTrace) {
        const size_t cells = size_t(grid.width) * grid.height;
        m_paths = allocate(cells * 80, "TRA path radiance");
        for (auto& frame : m_history)
          frame = allocate(cells * 48, "TRA path lighting history", !pathDump().empty());
        if (!pathDump().empty()) {
          DxvkBufferCreateInfo info{};
          info.size = cells * 48;
          info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
          info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT;
          info.access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
          info.debugName = "TRA path history readback";
          try {
            m_pathReadback = device->createBuffer(info,
              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            if (!m_pathReadback->mapPtr(0))
              throw DxvkError("TRA RT: path history readback is unmapped");
          } catch (const DxvkError& error) {
            Logger::warn(error.message());
            m_pathReadback = nullptr;
          }
        }
        const std::array pathBindings{image, image, buffer, buffer, buffer, buffer, buffer, buffer};
        const std::array denoiseBindings{buffer, buffer, buffer};
        m_layout = device->createBuiltInPipelineLayout(0, VK_SHADER_STAGE_COMPUTE_BIT,
          sizeof(TraAoParameters), pathBindings.size(), pathBindings.data());
        m_denoiseLayout = device->createBuiltInPipelineLayout(0, VK_SHADER_STAGE_COMPUTE_BIT,
          sizeof(DenoiseParameters), denoiseBindings.size(), denoiseBindings.data());
        m_pipeline = device->createBuiltInComputePipeline(m_layout, util::DxvkBuiltInShaderStage(dxvk_tra_path, nullptr));
        m_denoisePipeline = device->createBuiltInComputePipeline(m_denoiseLayout,
          util::DxvkBuiltInShaderStage(dxvk_tra_denoise, nullptr));
        const bool liveGi = env::getEnvVar("TRA_RT_BRIXELIZER") == "1";
        if (!giCapture().empty() || liveGi) {
          try {
            if (!giCapture().empty()) {
              m_giCaptureData = allocate(size_t(extent.width) * extent.height * 16, "TRA GI capture pixels", true);
              DxvkBufferCreateInfo info{};
              info.size = m_giCaptureData->info().size;
              info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
              info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT;
              info.access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
              info.debugName = "TRA GI capture readback";
              m_giCaptureReadback = device->createBuffer(info,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
              if (!m_giCaptureReadback->mapPtr(0))
                throw DxvkError("TRA RT: GI capture readback is unmapped");
            }
            const std::array captureBindings{image, image, buffer, buffer, buffer};
            m_giCaptureLayout = device->createBuiltInPipelineLayout(0, VK_SHADER_STAGE_COMPUTE_BIT,
              sizeof(TraAoParameters), captureBindings.size(), captureBindings.data());
            m_giCapturePipeline = device->createBuiltInComputePipeline(m_giCaptureLayout,
              util::DxvkBuiltInShaderStage(dxvk_tra_gi_capture, nullptr));
            if (liveGi) {
              if (prelaunched && prelaunched->pixels() == uint64_t(extent.width) * extent.height) {
                try {
                  prelaunched->initializeScene(*mesh, sceneFromClip, extent);
                  m_giWorker = std::move(prelaunched);
                } catch (const DxvkError& error) {
                  Logger::warn(error.message());
                }
              }
              if (!m_giWorker) {
                try {
                  Rc<TraGiWorker> worker = new TraGiWorker(device.ptr());
                  worker->initialize(device.ptr(), *mesh, extent, sceneFromClip);
                  m_giWorker = std::move(worker);
                } catch (const DxvkError& error) {
                  Logger::warn(error.message());
                }
              }
            }
          } catch (const DxvkError& error) {
            Logger::warn(error.message());
            m_giCaptureData = nullptr;
            m_giCaptureReadback = nullptr;
          }
        }
      } else {
        const std::array bindings{image, buffer, buffer};
        m_layout = device->createBuiltInPipelineLayout(0, VK_SHADER_STAGE_COMPUTE_BIT,
          sizeof(TraAoParameters), bindings.size(), bindings.data());
        m_pipeline = device->createBuiltInComputePipeline(m_layout, util::DxvkBuiltInShaderStage(dxvk_tra_raygen, nullptr));
      }
      {
        // Game lights for the path tracer (sun replacement + points). Host
        // visible so the per-frame snapshot lands without a staging copy.
        DxvkBufferCreateInfo info{};
        info.size = 512;
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        info.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        info.access = VK_ACCESS_SHADER_READ_BIT;
        info.debugName = "TRA game lights";
        m_gameLights = device->createBuffer(info,
          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (!m_gameLights->mapPtr(0))
          throw DxvkError("TRA RT: game light buffer is unmapped");
        std::memset(m_gameLights->mapPtr(0), 0, info.size);
      }
      m_context = context;
    } catch (...) {
      m_vk->vkDestroyPipeline(m_vk->device(), m_pipeline, nullptr);
      bridge().destroy(context);
      throw;
    }
  }

  TraRadeon::~TraRadeon() {
    m_vk->vkDestroyPipeline(m_vk->device(), m_pipeline, nullptr);
    m_vk->vkDestroyPipeline(m_vk->device(), m_denoisePipeline, nullptr);
    m_vk->vkDestroyPipeline(m_vk->device(), m_giCapturePipeline, nullptr);
    if (m_context)
      bridge().destroy(m_context);
  }

  bool TraRadeon::dispatch(const Rc<DxvkCommandList>& ctx, const Rc<DxvkImageView>& depth,
    const Rc<DxvkImageView>& sceneColor, const TraAoParameters& params) {
    if (m_failed)
      return false;
    // Publish the latest captured game lights for the ray shaders. Plain
    // floats laid out exactly like the GLSL GameLights block (512 bytes).
    if (m_gameLights) {
      auto snapshot = TraCapturedLights::instance().load();
      float* data = static_cast<float*>(m_gameLights->mapPtr(0));
      if (data) {
        data[0] = 0.0f; data[1] = 0.0f; data[2] = 0.0f; data[3] = 0.0f;
        data[4] = 0.0f; data[5] = 0.0f; data[6] = 0.0f; data[7] = snapshot.hasSun ? 1.0f : 0.0f;
        data[8] = 0.0f; data[9] = 0.0f; data[10] = 0.0f; data[11] = snapshot.lightingOn ? 1.0f : 0.0f;
        data[12] = float(snapshot.pointCount); data[13] = 0.0f; data[14] = 0.0f; data[15] = 0.0f;
        if (snapshot.hasSun) {
          data[0] = snapshot.sunDir[0];
          data[1] = snapshot.sunDir[1];
          data[2] = snapshot.sunDir[2];
          data[4] = snapshot.sunColor[0];
          data[5] = snapshot.sunColor[1];
          data[6] = snapshot.sunColor[2];
        }
        if (snapshot.lightingOn) {
          data[8] = snapshot.ambient[0];
          data[9] = snapshot.ambient[1];
          data[10] = snapshot.ambient[2];
        }
        for (uint32_t i = 0; i < snapshot.pointCount && i < 7u; i++) {
          const auto& light = snapshot.points[i];
          float* point = data + 16 + 16 * i;
          point[0] = light.px; point[1] = light.py; point[2] = light.pz; point[3] = light.range;
          point[4] = light.dx; point[5] = light.dy; point[6] = light.dz; point[7] = light.cosOuter;
          point[8] = light.cr; point[9] = light.cg; point[10] = light.cb; point[11] = light.falloff;
          point[12] = light.a0; point[13] = light.a1; point[14] = light.a2; point[15] = light.spot;
        }
      }
      ctx->track(m_gameLights, DxvkAccess::Read);
    }
    const auto native = ctx->traRadeonCommandBuffer();
    ctx->track(Rc<TraRadeon>(this));
    ctx->track(depth->image(), DxvkAccess::Read);
    ctx->track(m_mesh->vertices, DxvkAccess::Read);
    ctx->track(m_mesh->indices, DxvkAccess::Read);
    ctx->track(m_hierarchy, DxvkAccess::Write);
    ctx->track(m_buildScratch, DxvkAccess::Write);
    ctx->track(m_rays, DxvkAccess::Write);
    ctx->track(m_hits, DxvkAccess::Write);
    ctx->track(m_traceScratch, DxvkAccess::Write);

    barrier(ctx, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT,
      compute, shaderRead | shaderWrite);
    if (!m_built) {
      if (!bridge().build(m_context, native, m_mesh->vertexCount, m_mesh->indexCount / 3,
          slice(m_mesh->vertices), slice(m_mesh->indices), slice(m_buildScratch), slice(m_hierarchy))) {
        m_failed = true;
        Logger::warn("TRA RT: Radeon Rays hierarchy recording failed");
        return false;
      }
      m_built = true;
    }

    if (m_pathTrace)
      return dispatchPath(ctx, depth, sceneColor, params);

    const std::array bindings{sampled(depth), storage(m_rays), storage(m_gameLights)};
    ctx->cmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
    ctx->bindResources(commands, m_layout, bindings.size(), bindings.data(), sizeof(params), &params);
    ctx->cmdDispatch(commands, (m_grid.width + 7) / 8, (m_grid.height + 7) / 8, 1);
    barrier(ctx, compute, shaderWrite, compute, shaderRead | shaderWrite);

    if (!trace(ctx))
      return false;
    barrier(ctx, compute, shaderWrite, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, shaderRead);
    return true;
  }

  bool TraRadeon::trace(const Rc<DxvkCommandList>& ctx) {
    if (!bridge().trace(m_context, ctx->traRadeonCommandBuffer(), m_rayCount, slice(m_hierarchy), slice(m_rays),
        slice(m_hits), slice(m_traceScratch))) {
      m_failed = true;
      Logger::warn("TRA RT: Radeon Rays intersection recording failed");
      return false;
    }
    return true;
  }

  bool TraRadeon::dispatchPath(const Rc<DxvkCommandList>& ctx, const Rc<DxvkImageView>& depth,
    const Rc<DxvkImageView>& sceneColor, TraAoParameters params) {
    ctx->track(sceneColor->image(), DxvkAccess::Read);
    ctx->track(m_paths, DxvkAccess::Write);
    const std::array bindings{sampled(sceneColor), sampled(depth), storage(m_rays),
      storage(m_hits), storage(m_mesh->vertices), storage(m_mesh->indices), storage(m_paths),
      storage(m_gameLights)};
    const auto groupsX = (m_grid.width + 7) / 8;
    const auto groupsY = (m_grid.height + 7) / 8;
    params.pathFrame = ++m_pathFrame;
    params.linearColor = sceneColor->formatInfo()->flags.test(DxvkFormatFlag::ColorSpaceSrgb);
    for (params.pathPass = 0; params.pathPass <= pathBounces; params.pathPass++) {
      ctx->cmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
      ctx->bindResources(commands, m_layout, bindings.size(), bindings.data(), sizeof(params), &params);
      ctx->cmdDispatch(commands, groupsX, groupsY, 1);
      barrier(ctx, compute, shaderRead | shaderWrite, compute, shaderRead | shaderWrite);
      if (params.pathPass < pathBounces) {
        if (!trace(ctx))
          return false;
        barrier(ctx, compute, shaderRead | shaderWrite, compute, shaderRead | shaderWrite);
      }
    }

    static const bool denoise = env::getEnvVar("TRA_RT_RAW_PATH") != "1";
    const auto& current = m_history[m_pathFrame % 2];
    const auto& previous = m_history[(m_pathFrame + 1) % 2];
    ctx->track(current, DxvkAccess::Write);
    ctx->track(previous, DxvkAccess::Read);
    const std::array denoiseBindings{storage(m_paths), storage(previous), storage(current)};
    const DenoiseParameters filter{m_previousClipFromScene.value_or(Matrix4{}),
      params.width, params.height, int32_t(m_grid.width), int32_t(m_grid.height), params.rayStep,
      m_previousClipFromScene.has_value(), denoise};
    ctx->cmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, m_denoisePipeline);
    ctx->bindResources(commands, m_denoiseLayout, denoiseBindings.size(), denoiseBindings.data(), sizeof(filter), &filter);
    ctx->cmdDispatch(commands, groupsX, groupsY, 1);
    barrier(ctx, compute, shaderWrite, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, shaderRead);
    capturePathHistory(ctx, current);
    captureGiFrame(ctx, depth, sceneColor, current, params);
    const auto clipFromScene = tryInverse(params.sceneFromClip);
    if (m_giWorker && clipFromScene) {
      try {
        if (m_giWorker->beginFrame(ctx, *clipFromScene)) {
          const auto& input = m_giWorker->input();
          barrier(ctx, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, compute, shaderWrite);
          barrier(ctx, compute, shaderWrite, compute, shaderRead);
          params.pathPass = 1;
          const std::array bindings{sampled(sceneColor), sampled(depth), storage(current), storage(input), storage(m_paths)};
          ctx->track(input, DxvkAccess::Write);
          ctx->cmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, m_giCapturePipeline);
          ctx->bindResources(commands, m_giCaptureLayout, bindings.size(), bindings.data(), sizeof(params), &params);
          ctx->cmdDispatch(commands, (params.width + 7) / 8, (params.height + 7) / 8, 1);
          m_giWorker->dispatch(ctx, params.sceneFromClip, *clipFromScene, m_dynamic.get());
        }
      } catch (const DxvkError& error) {
        Logger::warn(error.message());
        m_giWorker = nullptr;
      }
    }
    m_previousClipFromScene = clipFromScene;
    return true;
  }

  void TraRadeon::capturePathHistory(const Rc<DxvkCommandList>& ctx, const Rc<DxvkBuffer>& history) {
    if (!m_pathReadback || m_pathFrame < 16)
      return;
    if (m_pathCopyRecorded) {
      if (m_pathReadback->isInUse(DxvkAccess::Write))
        return;
      std::ofstream file(std::filesystem::u8path(pathDump()), std::ios::binary | std::ios::trunc);
      file.write("TRAPATH1", 8);
      const std::array header{m_grid.width, m_grid.height};
      file.write(reinterpret_cast<const char*>(header.data()), sizeof(header));
      file.write(static_cast<const char*>(m_pathReadback->mapPtr(0)), m_pathReadback->info().size);
      Logger::info(file ? "TRA RT: path history readback complete" : "TRA RT: path history write failed");
      m_pathReadback = nullptr;
    } else {
      copyForReadback(ctx, history, m_pathReadback);
      m_pathCopyRecorded = true;
    }
  }

  void TraRadeon::captureGiFrame(const Rc<DxvkCommandList>& ctx, const Rc<DxvkImageView>& depth,
    const Rc<DxvkImageView>& color, const Rc<DxvkBuffer>& history, const TraAoParameters& params) {
    if (!m_giCaptureReadback || m_pathFrame < 16)
      return;
    if (m_giCaptureRecorded) {
      if (m_giCaptureReadback->isInUse(DxvkAccess::Write))
        return;
      std::ofstream file(std::filesystem::u8path(giCapture()), std::ios::binary | std::ios::trunc);
      file.write("TRAGBUF1", 8);
      const std::array dimensions{m_giCaptureParams.width, m_giCaptureParams.height};
      file.write(reinterpret_cast<const char*>(dimensions.data()), sizeof(dimensions));
      file.write(reinterpret_cast<const char*>(&m_giCaptureParams.sceneFromClip), sizeof(Matrix4));
      file.write(static_cast<const char*>(m_giCaptureReadback->mapPtr(0)), m_giCaptureReadback->info().size);
      Logger::info(file ? "TRA RT: game GI frame readback complete" : "TRA RT: game GI frame capture failed");
      m_giCaptureReadback = nullptr;
      m_giCaptureData = nullptr;
      return;
    }
    if (m_giCaptureData->info().size != size_t(params.width) * params.height * 16) {
      m_giCaptureReadback = nullptr;
      m_giCaptureData = nullptr;
      return;
    }
    barrier(ctx, compute, shaderWrite, compute, shaderRead);
    const std::array bindings{sampled(color), sampled(depth), storage(history), storage(m_giCaptureData), storage(m_paths)};
    ctx->track(m_giCaptureData, DxvkAccess::Write);
    ctx->cmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, m_giCapturePipeline);
    ctx->bindResources(commands, m_giCaptureLayout, bindings.size(), bindings.data(), sizeof(params), &params);
    ctx->cmdDispatch(commands, (params.width + 7) / 8, (params.height + 7) / 8, 1);
    copyForReadback(ctx, m_giCaptureData, m_giCaptureReadback);
    m_giCaptureParams = params;
    m_giCaptureRecorded = true;
  }

}
