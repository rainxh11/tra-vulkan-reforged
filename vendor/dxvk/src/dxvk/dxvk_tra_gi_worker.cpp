#include "dxvk_tra_gi_worker.h"
#include "dxvk_device.h"
#include "dxvk_cmdlist.h"

#include <cstring>
#include <fstream>

namespace dxvk {
  namespace {
    constexpr auto cmds = DxvkCmdBuffer::ExecBuffer;
    constexpr auto memoryType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

    void checked(VkResult result, const char* operation) {
      if (result != VK_SUCCESS)
        throw DxvkError(str::format("TRA GI: ", operation, " failed (", result, ")"));
    }

    void transferBarrier(const Rc<DxvkCommandList>& ctx, VkPipelineStageFlags2 sourceStage,
      VkAccessFlags2 source, VkPipelineStageFlags2 destStage, VkAccessFlags2 dest) {
      VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
      barrier.srcStageMask = sourceStage;
      barrier.srcAccessMask = source;
      barrier.dstStageMask = destStage;
      barrier.dstAccessMask = dest;
      VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
      info.memoryBarrierCount = 1;
      info.pMemoryBarriers = &barrier;
      ctx->cmdPipelineBarrier(cmds, &info);
    }

    void copy(const Rc<DxvkCommandList>& ctx, VkBuffer src, VkDeviceSize srcOffset, VkBuffer dst,
      VkDeviceSize dstOffset, VkDeviceSize bytes) {
      VkBufferCopy2 range{VK_STRUCTURE_TYPE_BUFFER_COPY_2};
      range.srcOffset = srcOffset;
      range.dstOffset = dstOffset;
      range.size = bytes;
      VkCopyBufferInfo2 info{VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2};
      info.srcBuffer = src;
      info.dstBuffer = dst;
      info.regionCount = 1;
      info.pRegions = &range;
      ctx->cmdCopyBuffer(cmds, &info);
    }

    std::wstring luidString(const uint8_t* luid) {
      constexpr wchar_t digits[] = L"0123456789abcdef";
      std::wstring result;
      for (size_t i = 0; i < VK_LUID_SIZE; i++) {
        result.push_back(digits[luid[i] >> 4]);
        result.push_back(digits[luid[i] & 15]);
      }
      return result;
    }
  }

  TraGiWorker::TraGiWorker(DxvkDevice* device)
  : m_vk(device->vkd()) { }

  TraGiWorker::~TraGiWorker() {
    if (m_control) {
      InterlockedExchange(&m_control->stop, 1);
      UnmapViewOfFile(m_control);
    }
    for (auto handle : {m_process, m_mapping, m_memoryHandle, m_timelineHandle}) {
      if (handle && handle != INVALID_HANDLE_VALUE)
        CloseHandle(handle);
    }
    if (!m_sceneFile.empty())
      DeleteFileW(m_sceneFile.c_str());
    m_vk->vkDestroyBuffer(m_vk->device(), m_shared, nullptr);
    m_vk->vkFreeMemory(m_vk->device(), m_memory, nullptr);
  }

  Rc<TraGiWorker> TraGiWorker::prelaunch(DxvkDevice* device, VkExtent2D extent) {
    Rc<TraGiWorker> worker = new TraGiWorker(device);
    worker->setupExchange(device, extent);
    // Reserve the scene path but leave it absent: the worker waits for the
    // renamed scene file instead of failing on the empty placeholder.
    DeleteFileW(worker->m_sceneFile.c_str());
    worker->spawnWorker(device);
    Logger::info("TRA GI: worker process prelaunched");
    return worker;
  }

  void TraGiWorker::setupExchange(DxvkDevice* device, VkExtent2D extent) {
    if (!device->features().khrExternalMemoryWin32 || !device->features().khrExternalSemaphoreWin32 ||
        !device->properties().vk11.deviceLUIDValid)
      throw DxvkError("TRA GI: Win32 Vulkan resource sharing is unavailable");

    m_pixels = uint64_t(extent.width) * extent.height;
    m_family = device->queues().graphics.queueFamily;
    VkExternalMemoryBufferCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    external.handleTypes = memoryType;
    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &external};
    buffer.size = tra_gi::byteSize(m_pixels);
    buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    checked(m_vk->vkCreateBuffer(m_vk->device(), &buffer, nullptr, &m_shared), "create shared buffer");
    VkMemoryRequirements requirements{};
    m_vk->vkGetBufferMemoryRequirements(m_vk->device(), m_shared, &requirements);
    const auto properties = device->adapter()->memoryProperties();
    uint32_t memoryIndex = 0;
    for (; memoryIndex < properties.memoryTypeCount; memoryIndex++)
      if ((requirements.memoryTypeBits & (1u << memoryIndex)) &&
          (properties.memoryTypes[memoryIndex].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
        break;
    if (memoryIndex >= properties.memoryTypeCount)
      throw DxvkError("TRA GI: no device-local memory type for frame exchange");
    m_memoryIndex = memoryIndex;
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated.buffer = m_shared;
    VkExportMemoryAllocateInfo exportMemory{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &dedicated};
    exportMemory.handleTypes = memoryType;
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &exportMemory};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memoryIndex;
    checked(m_vk->vkAllocateMemory(m_vk->device(), &allocation, nullptr, &m_memory), "allocate shared frame");
    checked(m_vk->vkBindBufferMemory(m_vk->device(), m_shared, m_memory, 0), "bind shared frame");
    VkMemoryGetWin32HandleInfoKHR exportInfo{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
    exportInfo.memory = m_memory;
    exportInfo.handleType = memoryType;
    checked(m_vk->vkGetMemoryWin32HandleKHR(m_vk->device(), &exportInfo, &m_memoryHandle), "export shared frame");
    DxvkFenceCreateInfo fence{};
    fence.sharedType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    m_timeline = new DxvkFence(device, fence);
    m_timelineHandle = m_timeline->sharedHandle();
    if (!m_timelineHandle || m_timelineHandle == INVALID_HANDLE_VALUE)
      throw DxvkError("TRA GI: failed to export the frame timeline");

    auto local = [device, this](const char* name, bool input) {
      DxvkBufferCreateInfo info{};
      info.size = (input ? tra_gi::inputSize(m_pixels) : tra_gi::outputSize(m_pixels)) + tra_gi::matrixSize;
      info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
        (input ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT : 0u);
      info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT |
        (input ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
      info.access = input ? VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
          VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT :
        VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
      info.debugName = name;
      return device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    };
    m_input = local("TRA live GI visibility input", true);
    m_result = local("TRA live GI diffuse and specular output", false);
    m_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(tra_gi::Control), nullptr);
    if (!m_mapping)
      throw DxvkError("TRA GI: failed to create the worker control mapping");
    m_control = static_cast<tra_gi::Control*>(MapViewOfFile(m_mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(tra_gi::Control)));
    if (!m_control)
      throw DxvkError("TRA GI: failed to map worker control");
    m_control->width = extent.width;
    m_control->height = extent.height;

    std::array<wchar_t, MAX_PATH> temp{}, path{};
    const auto tempLength = GetTempPathW(temp.size(), temp.data());
    if (!tempLength || tempLength >= temp.size() || !GetTempFileNameW(temp.data(), L"tra", 0, path.data()))
      throw DxvkError("TRA GI: failed to create worker scene file");
    m_sceneFile = path.data();
    m_memoryIndex = memoryIndex;
    m_requirementsSize = requirements.size;
  }

  void TraGiWorker::writeScene(const TraRtMesh& mesh, const Matrix4& sceneFromClip,
    VkExtent2D extent) {
    // Atomic publish: the pre-spawned worker waits for this path to appear
    // and treats existence as a complete scene.
    const auto staged = m_sceneFile.wstring() + L".part";
    {
      std::ofstream out(std::filesystem::path(staged), std::ios::binary | std::ios::trunc);
      const auto clip = tryInverse(sceneFromClip);
      if (!clip || !mesh.vertices->mapPtr(0) || !mesh.indices->mapPtr(0))
        throw DxvkError("TRA GI: failed to prepare worker scene");
      const std::array header{mesh.vertexCount, mesh.indexCount, extent.width, extent.height};
      out.write("TRASCNE1", 8);
      out.write(reinterpret_cast<const char*>(header.data()), sizeof(header));
      out.write(reinterpret_cast<const char*>(&*clip), sizeof(*clip));
      out.write(static_cast<const char*>(mesh.vertices->mapPtr(0)), size_t(mesh.vertexCount) * 12);
      out.write(static_cast<const char*>(mesh.indices->mapPtr(0)), size_t(mesh.indexCount) * 4);
      out.close();
      if (!out)
        throw DxvkError("TRA GI: failed to write worker scene");
    }
    if (!MoveFileExW(staged.c_str(), m_sceneFile.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      DeleteFileW(staged.c_str());
      throw DxvkError("TRA GI: failed to publish worker scene");
    }
  }

  void TraGiWorker::spawnWorker(DxvkDevice* device) {
    std::wstring exe(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, exe.data(), exe.size());
    if (!length || length == exe.size())
      throw DxvkError("TRA GI: failed to locate game executable");
    exe.resize(length);
    const auto worker = std::filesystem::path(exe).parent_path() / L"tra-gi-worker.exe";
    const DWORD attributes = GetFileAttributesW(worker.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY))
      throw DxvkError("TRA GI: Vulkan FidelityFX worker is unavailable");

    std::wstring command = L"\"" + worker.wstring() + L"\" --live-v4 \"" + m_sceneFile.wstring() + L"\" " +
      luidString(device->properties().vk11.deviceLUID) + L" " + std::to_wstring(GetCurrentProcessId()) + L" " +
      std::to_wstring(uintptr_t(m_memoryHandle)) + L" " + std::to_wstring(uintptr_t(m_timelineHandle)) + L" " +
      std::to_wstring(uintptr_t(m_mapping)) + L" " + std::to_wstring(m_memoryIndex) + L" " +
      std::to_wstring(m_requirementsSize);
    STARTUPINFOW start{};
    start.cb = sizeof(start);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(worker.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
        &start, &process))
      throw DxvkError(str::format("TRA GI: failed to launch worker (", GetLastError(), ")"));
    CloseHandle(process.hThread);
    m_process = process.hProcess;
  }

  void TraGiWorker::initialize(DxvkDevice* device, const TraRtMesh& mesh, VkExtent2D extent,
    const Matrix4& sceneFromClip) {
    setupExchange(device, extent);
    writeScene(mesh, sceneFromClip, extent);
    spawnWorker(device);
    Logger::info("TRA GI: x64 Vulkan worker started");
  }

  void TraGiWorker::initializeScene(const TraRtMesh& mesh, const Matrix4& sceneFromClip,
    VkExtent2D extent) {
    writeScene(mesh, sceneFromClip, extent);
  }

  void TraGiWorker::ownership(const Rc<DxvkCommandList>& ctx, bool acquire) {
    VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    barrier.srcStageMask = acquire ? VK_PIPELINE_STAGE_2_NONE : VK_PIPELINE_STAGE_2_COPY_BIT;
    barrier.srcAccessMask = acquire ? 0 : VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = acquire ? VK_PIPELINE_STAGE_2_COPY_BIT : VK_PIPELINE_STAGE_2_NONE;
    barrier.dstAccessMask = acquire ? VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT : 0;
    barrier.srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_EXTERNAL : m_family;
    barrier.dstQueueFamilyIndex = acquire ? m_family : VK_QUEUE_FAMILY_EXTERNAL;
    barrier.buffer = m_shared;
    barrier.size = VK_WHOLE_SIZE;
    VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    info.bufferMemoryBarrierCount = 1;
    info.pBufferMemoryBarriers = &barrier;
    ctx->cmdPipelineBarrier(cmds, &info);
  }

  bool TraGiWorker::beginFrame(const Rc<DxvkCommandList>& ctx, const Matrix4& clipFromScene) {
    if (WaitForSingleObject(m_process, 0) != WAIT_TIMEOUT ||
        InterlockedCompareExchange(&m_control->status, 0, 0) < 0)
      throw DxvkError("TRA GI: FidelityFX worker stopped");
    if (!InterlockedCompareExchange(&m_control->status, 0, 0))
      return false;
    if (!m_sceneFile.empty() && DeleteFileW(m_sceneFile.c_str()))
      m_sceneFile.clear();
    if (m_pending) {
      const auto returnedValue = m_submitted + 1;
      if (m_timeline->getValue() < returnedValue)
        return false;
      ctx->waitExternalFence(m_timeline, returnedValue);
      ctx->track(Rc<TraGiWorker>(this));
      ctx->track(m_result, DxvkAccess::Write);
      ownership(ctx, true);
      const auto dst = m_result->getSliceInfo();
      transferBarrier(ctx, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
      const auto giSize = m_pixels * 20;
      copy(ctx, m_shared, tra_gi::diffuseOffset(m_pixels), dst.buffer, dst.offset, giSize);
      copy(ctx, m_shared, 0, dst.buffer, dst.offset + giSize, m_pixels * 8);
      ctx->cmdUpdateBuffer(cmds, dst.buffer, dst.offset + tra_gi::outputSize(m_pixels),
        tra_gi::matrixSize, &m_submittedClip);
      transferBarrier(ctx, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
      m_pending = false;
      m_resultCamera = m_submittedCamera;
      if (!m_returned)
        Logger::info("TRA GI: received diffuse and specular images from the x64 worker");
      m_returned = true;
    }
    const auto src = m_input->getSliceInfo();
    transferBarrier(ctx, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
      VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    ctx->cmdUpdateBuffer(cmds, src.buffer, src.offset + tra_gi::inputSize(m_pixels),
      tra_gi::matrixSize, m_submitted ? &m_submittedClip : &clipFromScene);
    transferBarrier(ctx, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    return true;
  }

  void TraGiWorker::dispatch(const Rc<DxvkCommandList>& ctx, const Matrix4& sceneFromClip, const Matrix4& clipFromScene, const TraRtDynamic* geometry) {
    ctx->track(Rc<TraGiWorker>(this));
    ctx->track(m_input, DxvkAccess::Read);
    transferBarrier(ctx, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
      VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
    const auto src = m_input->getSliceInfo();
    copy(ctx, src.buffer, src.offset, m_shared, 0, tra_gi::inputSize(m_pixels));
    ownership(ctx, false);
    std::memcpy(m_control->sceneFromClip, &sceneFromClip, sizeof(sceneFromClip));
    m_control->dynamicVertices = m_control->dynamicIndices = 0;
    if (geometry && geometry->vertices.size() <= tra_gi::maxDynamicVertices &&
        geometry->indices.size() <= tra_gi::maxDynamicIndices) {
      std::memcpy(m_control->vertices, geometry->vertices.data(), geometry->vertices.size() * sizeof(geometry->vertices[0]));
      std::memcpy(m_control->indices, geometry->indices.data(), geometry->indices.size() * sizeof(uint32_t));
      m_control->dynamicVertices = uint32_t(geometry->vertices.size());
      m_control->dynamicIndices = uint32_t(geometry->indices.size());
    }
    MemoryBarrier();
    m_submittedCamera = sceneFromClip;
    m_submittedClip = clipFromScene;
    m_submitted += m_submitted ? 2 : 1;
    m_pending = true;
    ctx->signalFence(m_timeline, m_submitted);
  }

}
