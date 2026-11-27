#pragma once

#include <vulkan/vulkan.h>
#include <cstddef>
#include <cstdint>

namespace dxvk::radeon {

  struct RadeonBuffer {
    VkBuffer handle;
    size_t offset;
  };

  struct RadeonSizes {
    size_t hierarchy, buildScratch, traceScratch;
  };

  using RadeonCreate = void* (*)(VkDevice, VkPhysicalDevice, VkQueue, uint32_t);
  using RadeonDestroy = void (*)(void*);
  using RadeonQuery = bool (*)(void*, uint32_t, uint32_t, uint32_t, RadeonSizes*);
  using RadeonBuild = bool (*)(void*, VkCommandBuffer, uint32_t, uint32_t, RadeonBuffer,
    RadeonBuffer, RadeonBuffer, RadeonBuffer);
  using RadeonTrace = bool (*)(void*, VkCommandBuffer, uint32_t, RadeonBuffer,
    RadeonBuffer, RadeonBuffer, RadeonBuffer);

}
