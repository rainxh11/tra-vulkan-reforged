#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef TRA_FFX_PROBE
#include <FidelityFX/host/ffx_brixelizer.h>
#include <FidelityFX/host/ffx_brixelizergi.h>
#include <FidelityFX/host/ffx_denoiser.h>
#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <memory>
#include "tra_gi_exchange.h"
#endif

namespace {

constexpr auto memoryType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
constexpr auto semaphoreType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
constexpr VkDeviceSize payload = VkDeviceSize(2560) * 1440 * sizeof(uint32_t);
constexpr uint32_t sent = 0x1248abceu, returned = 0x987ef10bu;
constexpr uint64_t waitNs = 20000000000ull;

void check(VkResult result, const char* action) {
  if (result != VK_SUCCESS)
    throw std::runtime_error(std::string(action) + " returned " + std::to_string(result));
}

struct Handle {
  HANDLE value = nullptr;
  explicit Handle(HANDLE v = nullptr) : value(v) {}
  ~Handle() { if (value) CloseHandle(value); }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
};

std::string luid(const VkPhysicalDeviceIDProperties& id) {
  constexpr char digits[] = "0123456789abcdef";
  std::string encoded;
  for (uint8_t b : id.deviceLUID) {
    encoded.push_back(digits[b >> 4]);
    encoded.push_back(digits[b & 15]);
  }
  return encoded;
}

struct Vulkan {
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkPhysicalDeviceMemoryProperties properties{};
  uint32_t family = 0;
  std::string adapter;
  bool rayQuery = false;

  void initialize(const std::string& requested, bool effects = false) {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "TRA Vulkan worker transport test";
    app.apiVersion = effects ? VK_API_VERSION_1_3 : VK_API_VERSION_1_2;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    check(vkCreateInstance(&info, nullptr, &instance), "vkCreateInstance");
    uint32_t count = 0;
    check(vkEnumeratePhysicalDevices(instance, &count, nullptr), "vkEnumeratePhysicalDevices");
    std::vector<VkPhysicalDevice> devices(count);
    check(vkEnumeratePhysicalDevices(instance, &count, devices.data()), "vkEnumeratePhysicalDevices");
    for (auto candidate : devices) {
      VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
      VkPhysicalDeviceProperties2 details{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
      details.pNext = &id;
      vkGetPhysicalDeviceProperties2(candidate, &details);
      if (id.deviceLUIDValid && (requested.empty() || requested == luid(id))) {
        physical = candidate;
        adapter = luid(id);
        break;
      }
    }
    if (!physical)
      throw std::runtime_error("No matching Vulkan adapter LUID");

    VkPhysicalDeviceExternalBufferInfo bufferInfo{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
    bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bufferInfo.handleType = memoryType;
    VkExternalBufferProperties bufferProperties{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    vkGetPhysicalDeviceExternalBufferProperties(physical, &bufferInfo, &bufferProperties);
    constexpr auto requiredMemory = VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
    if ((bufferProperties.externalMemoryProperties.externalMemoryFeatures & requiredMemory) != requiredMemory)
      throw std::runtime_error("Opaque Win32 storage buffers cannot be shared on this adapter");

    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkPhysicalDeviceExternalSemaphoreInfo semaphoreInfo{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
    semaphoreInfo.pNext = &type;
    semaphoreInfo.handleType = semaphoreType;
    VkExternalSemaphoreProperties semaphoreProperties{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    vkGetPhysicalDeviceExternalSemaphoreProperties(physical, &semaphoreInfo, &semaphoreProperties);
    constexpr auto requiredSemaphore = VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
    if ((semaphoreProperties.externalSemaphoreFeatures & requiredSemaphore) != requiredSemaphore)
      throw std::runtime_error("Opaque Win32 timeline semaphores cannot be shared on this adapter");

    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> queues(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues.data());
    while (family < count && !(queues[family].queueFlags & VK_QUEUE_COMPUTE_BIT))
      family++;
    if (family == count)
      throw std::runtime_error("No compute queue");

    float priority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queueInfo.queueFamilyIndex = family;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &priority;
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    timeline.timelineSemaphore = VK_TRUE;
    VkPhysicalDeviceVulkan13Features core13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features core12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR acceleration{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR queries{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    core13.pNext = &acceleration;
    acceleration.pNext = &queries;
    core12.pNext = &core13;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features.pNext = &core12;
    if (effects)
      vkGetPhysicalDeviceFeatures2(physical, &features);
    rayQuery = effects && acceleration.accelerationStructure && queries.rayQuery && core12.bufferDeviceAddress;
    if (!rayQuery) {
      acceleration.accelerationStructure = VK_FALSE;
      queries.rayQuery = VK_FALSE;
      core13.pNext = nullptr;
    }
    std::vector<const char*> extensions{VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME};
    // SDK 1.1.4 resolves the extension spelling of this promoted entry point.
    if (effects)
      extensions.push_back(VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME);
    if (rayQuery) {
      extensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
      extensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
      extensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    }
    VkDeviceCreateInfo deviceInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    deviceInfo.pNext = effects ? static_cast<const void*>(&features) : &timeline;
    deviceInfo.queueCreateInfoCount = 1;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    deviceInfo.enabledExtensionCount = uint32_t(extensions.size());
    deviceInfo.ppEnabledExtensionNames = extensions.data();
    check(vkCreateDevice(physical, &deviceInfo, nullptr, &device), "vkCreateDevice");
    vkGetDeviceQueue(device, family, 0, &queue);
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.queueFamilyIndex = family;
    check(vkCreateCommandPool(device, &poolInfo, nullptr, &pool), "vkCreateCommandPool");
  }

  ~Vulkan() {
    if (device) {
      vkDeviceWaitIdle(device);
      vkDestroyCommandPool(device, pool, nullptr);
      vkDestroyDevice(device, nullptr);
    }
    if (instance)
      vkDestroyInstance(instance, nullptr);
  }

  template<typename Fn> Fn proc(const char* name) {
    auto result = reinterpret_cast<Fn>(vkGetDeviceProcAddr(device, name));
    if (!result)
      throw std::runtime_error(std::string("Missing Vulkan entry point ") + name);
    return result;
  }

  VkCommandBuffer begin() {
    VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocation.commandPool = pool;
    allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocation.commandBufferCount = 1;
    VkCommandBuffer command;
    check(vkAllocateCommandBuffers(device, &allocation, &command), "vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(command, &info), "vkBeginCommandBuffer");
    return command;
  }

  void wait(VkSemaphore timeline, uint64_t value) {
    VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    info.semaphoreCount = 1;
    info.pSemaphores = &timeline;
    info.pValues = &value;
    check(vkWaitSemaphores(device, &info, waitNs), "vkWaitSemaphores");
  }

  void submit(VkCommandBuffer command, VkSemaphore timeline, uint64_t waitValue, uint64_t signal) {
    check(vkEndCommandBuffer(command), "vkEndCommandBuffer");
    VkTimelineSemaphoreSubmitInfo values{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    values.waitSemaphoreValueCount = waitValue ? 1 : 0;
    values.pWaitSemaphoreValues = &waitValue;
    values.signalSemaphoreValueCount = 1;
    values.pSignalSemaphoreValues = &signal;
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.pNext = &values;
    info.waitSemaphoreCount = values.waitSemaphoreValueCount;
    info.pWaitSemaphores = &timeline;
    info.pWaitDstStageMask = &stage;
    info.commandBufferCount = 1;
    info.pCommandBuffers = &command;
    info.signalSemaphoreCount = 1;
    info.pSignalSemaphores = &timeline;
    check(vkQueueSubmit(queue, 1, &info, VK_NULL_HANDLE), "vkQueueSubmit");
  }
};

struct Buffer {
  Vulkan& vk;
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  uint32_t type = 0;
  VkDeviceSize allocationSize = 0;
  VkBufferCreateInfo createInfo{};

  explicit Buffer(Vulkan& context) : vk(context) {}
  ~Buffer() {
    vkDestroyBuffer(vk.device, buffer, nullptr);
    vkFreeMemory(vk.device, memory, nullptr);
  }

  void initialize(bool external, HANDLE import = nullptr, uint32_t importedType = 0, VkDeviceSize importedSize = 0,
      VkDeviceSize bytes = payload, VkBufferUsageFlags extraUsage = 0, bool deviceLocal = false) {
    VkExternalMemoryBufferCreateInfo handleType{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    handleType.handleTypes = memoryType;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.pNext = external ? &handleType : nullptr;
    info.size = bytes;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | extraUsage;
    if (external)
      info.usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    check(vkCreateBuffer(vk.device, &info, nullptr, &buffer), "vkCreateBuffer");
    createInfo = info;
    createInfo.pNext = nullptr;
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(vk.device, buffer, &requirements);
    allocationSize = requirements.size;
    const auto flags = external || deviceLocal ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT :
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (type = 0; type < vk.properties.memoryTypeCount; type++) {
      if ((requirements.memoryTypeBits & (1u << type)) &&
          (vk.properties.memoryTypes[type].propertyFlags & flags) == flags)
        break;
    }
    if (import) {
      type = importedType;
      if (type >= vk.properties.memoryTypeCount || allocationSize != importedSize ||
          !(requirements.memoryTypeBits & (1u << type)))
        throw std::runtime_error("Incompatible imported memory requirements");
    } else if (type >= vk.properties.memoryTypeCount) {
      throw std::runtime_error("No compatible Vulkan memory type");
    }
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated.buffer = buffer;
    VkExportMemoryAllocateInfo exportInfo{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
    exportInfo.pNext = &dedicated;
    exportInfo.handleTypes = memoryType;
    VkImportMemoryWin32HandleInfoKHR importInfo{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR};
    importInfo.pNext = &dedicated;
    importInfo.handleType = memoryType;
    importInfo.handle = import;
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkMemoryAllocateFlagsInfo flagsInfo{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flagsInfo.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    if (extraUsage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
      alloc.pNext = &flagsInfo;
    if (external)
      alloc.pNext = import ? static_cast<const void*>(&importInfo) : &exportInfo;
    alloc.allocationSize = allocationSize;
    alloc.memoryTypeIndex = type;
    check(vkAllocateMemory(vk.device, &alloc, nullptr, &memory), "vkAllocateMemory");
    check(vkBindBufferMemory(vk.device, buffer, memory, 0), "vkBindBufferMemory");
  }

  void ownership(VkCommandBuffer command, bool acquire, VkAccessFlags access) {
    VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    barrier.buffer = buffer;
    barrier.size = VK_WHOLE_SIZE;
    barrier.srcAccessMask = acquire ? 0 : access;
    barrier.dstAccessMask = acquire ? access : 0;
    barrier.srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_EXTERNAL : vk.family;
    barrier.dstQueueFamilyIndex = acquire ? vk.family : VK_QUEUE_FAMILY_EXTERNAL;
    vkCmdPipelineBarrier(command, acquire ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
      acquire ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
      0, nullptr, 1, &barrier, 0, nullptr);
  }

  void expect(uint32_t expected) {
    void* mapped = nullptr;
    check(vkMapMemory(vk.device, memory, 0, payload, 0, &mapped), "vkMapMemory");
    bool matches = true;
    const auto* words = static_cast<const uint32_t*>(mapped);
    for (uint32_t i = 0; i < payload / sizeof(uint32_t); i++)
      matches &= words[i] == expected;
    vkUnmapMemory(vk.device, memory);
    if (!matches)
      throw std::runtime_error("GPU payload verification failed");
  }

  void finishReadback(VkCommandBuffer command) {
    VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = buffer;
    barrier.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
      0, 0, nullptr, 1, &barrier, 0, nullptr);
  }
};

struct Timeline {
  Vulkan& vk;
  VkSemaphore value = VK_NULL_HANDLE;
  explicit Timeline(Vulkan& context) : vk(context) {}
  ~Timeline() { vkDestroySemaphore(vk.device, value, nullptr); }

  void initialize(HANDLE import = nullptr) {
    VkExportSemaphoreCreateInfo exportInfo{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
    exportInfo.handleTypes = semaphoreType;
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.pNext = import ? nullptr : &exportInfo;
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    info.pNext = &type;
    check(vkCreateSemaphore(vk.device, &info, nullptr, &value), "vkCreateSemaphore");
    if (import) {
      VkImportSemaphoreWin32HandleInfoKHR handle{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
      handle.semaphore = value;
      handle.handleType = semaphoreType;
      handle.handle = import;
      check(vk.proc<PFN_vkImportSemaphoreWin32HandleKHR>("vkImportSemaphoreWin32HandleKHR")(vk.device, &handle),
        "vkImportSemaphoreWin32HandleKHR");
    }
  }
};

HANDLE duplicate(HANDLE process, const char* text) {
  HANDLE result = nullptr;
  const auto value = reinterpret_cast<HANDLE>(uintptr_t(std::stoull(text)));
  if (!DuplicateHandle(process, value, GetCurrentProcess(), &result, 0, FALSE, DUPLICATE_SAME_ACCESS))
    throw std::runtime_error("DuplicateHandle failed");
  return result;
}

#ifdef TRA_FFX_PROBE
struct LiveRequest {
  const char* adapter;
  const char* parent;
  const char* memory;
  const char* timeline;
  const char* control;
  uint32_t memoryType;
  uint64_t allocationSize;
};
#include "ffx_brixelizer_probe.inl"
#include "ffx_shadow_probe.inl"

int probeHardwareShadows() {
  Vulkan vk;
  vk.initialize("", true);
  if (!vk.rayQuery)
    throw std::runtime_error("Vulkan hardware ray queries unavailable");
  constexpr uint32_t width = 2560, height = 1440;
  constexpr size_t pixels = size_t(width) * height;
  const Matrix identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  for (int occluded = 0; occluded < 4; occluded++) {
    const bool displaced = occluded >= 2;
    const bool blocked = (occluded & 1) != 0;
    const float z = displaced ? 3.0f : blocked ? 10.0f : -10.0f;
    std::vector<std::array<float, 3>> points{{-100, -100, z}, {100, -100, z}, {0, 100, z}};
    std::vector<uint32_t> indices{0, 1, 2};
    if (displaced && blocked) {
      points.insert(points.end(), {{-100, -100, 10}, {100, -100, 10}, {0, 100, 10}});
      indices.insert(indices.end(), {3, 4, 5});
    }
    HardwareShadows hardware(vk);
    hardware.initialize(points, indices);
    Matrix camera = identity;
    if (displaced) {
      camera[10] = -10;
      camera[14] = 4;
    }
    Buffer frame(vk);
    frame.initialize(false, nullptr, 0, 0, pixels * 24, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    void* mapped = nullptr;
    check(vkMapMemory(vk.device, frame.memory, 0, pixels * 24, 0, &mapped), "hardware control mapping");
    auto* words = static_cast<uint32_t*>(mapped);
    std::fill_n(words, pixels, 0x3f000000u);
    std::fill_n(words + pixels, pixels, 0xffff8080u);
    std::fill_n(words + 5 * pixels, pixels, 0x13579bdfu);
    auto command = vk.begin();
    hardware.trace(command, frame, camera, width, height);
    hardware.barrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
      VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    Timeline completed(vk);
    completed.initialize();
    vk.submit(command, completed.value, 0, 1);
    vk.wait(completed.value, 1);
    const size_t tiles = size_t((width + 7) / 8) * ((height + 3) / 4);
    const uint32_t expected = blocked ? 0xffffffffu : 0u;
    size_t matched = 0;
    for (size_t i = 0; i < tiles; i++)
      matched += words[5 * pixels + i] == expected;
    vkUnmapMemory(vk.device, frame.memory);
    if (matched != tiles)
      throw std::runtime_error("Hardware shadow rays disagree with the control geometry");
    std::cout << "Hardware shadow control " << occluded << ": " << matched <<
      " matching tiles / " << tiles << " at " << width << 'x' << height << '\n';
  }
  return 0;
}
#endif

}

int main(int argc, char** argv) try {
#ifdef TRA_FFX_PROBE
  if (argc == 2 && std::string(argv[1]) == "--hardware-shadow-check")
    return probeHardwareShadows();
  if (argc == 2 && std::string(argv[1]) == "--shadow-check")
    return probeShadowDenoiser();
  if (argc == 3 && std::string(argv[1]) == "--scene")
    return probeBrixelizer(argv[2], nullptr);
  if (argc == 5 && std::string(argv[1]) == "--scene" && std::string(argv[3]) == "--frame")
    return probeBrixelizer(argv[2], argv[4]);
  if (argc == 10 && std::string(argv[1]) == "--live-v4") {
    const LiveRequest live{argv[3], argv[4], argv[5], argv[6], argv[7],
      uint32_t(std::stoul(argv[8])), std::stoull(argv[9])};
    return probeBrixelizer(argv[2], nullptr, &live);
  }
#endif
  const bool worker = argc == 7;
  if (argc != 1 && !worker)
    throw std::runtime_error("Expected no arguments for the producer, or six worker arguments");
  Vulkan vk;
  vk.initialize(worker ? argv[1] : "");
  Handle producer(worker ? OpenProcess(PROCESS_DUP_HANDLE, FALSE, std::stoul(argv[2])) : nullptr);
  Handle importMemory(worker ? duplicate(producer.value, argv[3]) : nullptr);
  Handle importSemaphore(worker ? duplicate(producer.value, argv[4]) : nullptr);
  Buffer shared(vk);
  Timeline timeline(vk);
  shared.initialize(true, importMemory.value, worker ? uint32_t(std::stoul(argv[5])) : 0,
    worker ? std::stoull(argv[6]) : 0);
  timeline.initialize(importSemaphore.value);
  Buffer readback(vk);
  readback.initialize(false);

  const VkBufferCopy region{0, 0, payload};
  if (worker) {
    auto command = vk.begin();
    shared.ownership(command, true, VK_ACCESS_TRANSFER_READ_BIT);
    vkCmdCopyBuffer(command, shared.buffer, readback.buffer, 1, &region);
    readback.finishReadback(command);
    vk.submit(command, timeline.value, 1, 2);
    vk.wait(timeline.value, 2);
    readback.expect(sent);
    command = vk.begin();
    vkCmdFillBuffer(command, shared.buffer, 0, payload, returned);
    shared.ownership(command, false, VK_ACCESS_TRANSFER_WRITE_BIT);
    vk.submit(command, timeline.value, 2, 3);
    vk.wait(timeline.value, 3);
  } else {
    Handle memoryHandle, semaphoreHandle;
    VkMemoryGetWin32HandleInfoKHR memoryInfo{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
    memoryInfo.memory = shared.memory;
    memoryInfo.handleType = memoryType;
    check(vk.proc<PFN_vkGetMemoryWin32HandleKHR>("vkGetMemoryWin32HandleKHR")(vk.device, &memoryInfo, &memoryHandle.value),
      "vkGetMemoryWin32HandleKHR");
    VkSemaphoreGetWin32HandleInfoKHR semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
    semaphoreInfo.semaphore = timeline.value;
    semaphoreInfo.handleType = semaphoreType;
    check(vk.proc<PFN_vkGetSemaphoreWin32HandleKHR>("vkGetSemaphoreWin32HandleKHR")(vk.device, &semaphoreInfo, &semaphoreHandle.value),
      "vkGetSemaphoreWin32HandleKHR");
    auto command = vk.begin();
    vkCmdFillBuffer(command, shared.buffer, 0, payload, sent);
    shared.ownership(command, false, VK_ACCESS_TRANSFER_WRITE_BIT);
    vk.submit(command, timeline.value, 0, 1);
    std::cout << "ready " << vk.adapter << ' ' << GetCurrentProcessId() << ' ' << uintptr_t(memoryHandle.value)
      << ' ' << uintptr_t(semaphoreHandle.value) << ' ' << shared.type << ' ' << shared.allocationSize << std::endl;
    vk.wait(timeline.value, 3);
    command = vk.begin();
    shared.ownership(command, true, VK_ACCESS_TRANSFER_READ_BIT);
    vkCmdCopyBuffer(command, shared.buffer, readback.buffer, 1, &region);
    readback.finishReadback(command);
    vk.submit(command, timeline.value, 3, 4);
    vk.wait(timeline.value, 4);
    readback.expect(returned);
  }
  std::cout << (worker ? "worker" : "producer") << " Vulkan transfer verified (" << sizeof(void*) * 8 << "-bit)\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
