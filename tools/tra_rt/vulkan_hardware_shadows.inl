#include "tra_hardware_shadows_spv.h"

struct HardwareShadows {
  Vulkan& vk;
  uint32_t staticTriangles = UINT32_MAX;
  Buffer vertices, indices, blasStorage, tlasStorage, scratch, instance;
  VkAccelerationStructureKHR blas = VK_NULL_HANDLE, tlas = VK_NULL_HANDLE;
  VkDescriptorSetLayout descriptorLayout = VK_NULL_HANDLE;
  VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
  VkPipeline pipeline = VK_NULL_HANDLE;
  VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
  VkDescriptorSet descriptors = VK_NULL_HANDLE;

  explicit HardwareShadows(Vulkan& device)
  : vk(device), vertices(device), indices(device), blasStorage(device),
    tlasStorage(device), scratch(device), instance(device) {}

  ~HardwareShadows() {
    vkDeviceWaitIdle(vk.device);
    vkDestroyPipeline(vk.device, pipeline, nullptr);
    vkDestroyPipelineLayout(vk.device, pipelineLayout, nullptr);
    vkDestroyDescriptorPool(vk.device, descriptorPool, nullptr);
    vkDestroyDescriptorSetLayout(vk.device, descriptorLayout, nullptr);
    if (tlas)
      vk.proc<PFN_vkDestroyAccelerationStructureKHR>("vkDestroyAccelerationStructureKHR")(vk.device, tlas, nullptr);
    if (blas)
      vk.proc<PFN_vkDestroyAccelerationStructureKHR>("vkDestroyAccelerationStructureKHR")(vk.device, blas, nullptr);
  }

  VkDeviceAddress address(const Buffer& buffer) {
    VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer = buffer.buffer;
    return vkGetBufferDeviceAddress(vk.device, &info);
  }

  void barrier(VkCommandBuffer command, VkPipelineStageFlags sourceStage, VkAccessFlags source,
    VkPipelineStageFlags targetStage, VkAccessFlags target) {
    VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    memory.srcAccessMask = source;
    memory.dstAccessMask = target;
    vkCmdPipelineBarrier(command, sourceStage, targetStage, 0, 1, &memory, 0, nullptr, 0, nullptr);
  }

  void upload(Buffer& target, const void* data, size_t size) {
    target.initialize(false, nullptr, 0, 0, size,
      VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    void* mapped = nullptr;
    check(vkMapMemory(vk.device, target.memory, 0, size, 0, &mapped), "map hardware scene");
    std::memcpy(mapped, data, size);
    vkUnmapMemory(vk.device, target.memory);
  }

  void initialize(const std::vector<std::array<float, 3>>& points, const std::vector<uint32_t>& faces) {
    upload(vertices, points.data(), points.size() * sizeof(points[0]));
    upload(indices, faces.data(), faces.size() * sizeof(faces[0]));
    auto getSizes = vk.proc<PFN_vkGetAccelerationStructureBuildSizesKHR>("vkGetAccelerationStructureBuildSizesKHR");
    auto create = vk.proc<PFN_vkCreateAccelerationStructureKHR>("vkCreateAccelerationStructureKHR");
    auto build = vk.proc<PFN_vkCmdBuildAccelerationStructuresKHR>("vkCmdBuildAccelerationStructuresKHR");
    VkAccelerationStructureGeometryKHR triangle{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    triangle.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    triangle.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    auto& data = triangle.geometry.triangles;
    data.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    data.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    data.vertexData.deviceAddress = address(vertices);
    data.vertexStride = sizeof(points[0]);
    data.maxVertex = uint32_t(points.size() - 1);
    data.indexType = VK_INDEX_TYPE_UINT32;
    data.indexData.deviceAddress = address(indices);
    VkAccelerationStructureBuildGeometryInfoKHR bottom{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    bottom.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bottom.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    bottom.geometryCount = 1;
    bottom.pGeometries = &triangle;
    const uint32_t faceCount = uint32_t(faces.size() / 3);
    VkAccelerationStructureBuildSizesInfoKHR bottomSize{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    getSizes(vk.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bottom, &faceCount, &bottomSize);

    auto allocate = [&](Buffer& storage, VkAccelerationStructureTypeKHR type, VkDeviceSize size,
                        VkAccelerationStructureKHR& result) {
      storage.initialize(false, nullptr, 0, 0, size,
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, true);
      VkAccelerationStructureCreateInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
      info.buffer = storage.buffer;
      info.size = size;
      info.type = type;
      check(create(vk.device, &info, nullptr, &result), "create hardware hierarchy");
    };
    allocate(blasStorage, bottom.type, bottomSize.accelerationStructureSize, blas);
    VkAccelerationStructureDeviceAddressInfoKHR blasInfo{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
    blasInfo.accelerationStructure = blas;
    const auto blasAddress = vk.proc<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
      "vkGetAccelerationStructureDeviceAddressKHR")(vk.device, &blasInfo);
    VkAccelerationStructureInstanceKHR placement{};
    placement.transform.matrix[0][0] = placement.transform.matrix[1][1] = placement.transform.matrix[2][2] = 1;
    placement.mask = 255;
    placement.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
    placement.accelerationStructureReference = blasAddress;
    upload(instance, &placement, sizeof(placement));
    VkAccelerationStructureGeometryKHR instances{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    instances.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    instances.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    instances.geometry.instances.data.deviceAddress = address(instance);
    VkAccelerationStructureBuildGeometryInfoKHR top{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    top.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    top.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    top.geometryCount = 1;
    top.pGeometries = &instances;
    const uint32_t one = 1;
    VkAccelerationStructureBuildSizesInfoKHR topSize{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    getSizes(vk.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &top, &one, &topSize);
    allocate(tlasStorage, top.type, topSize.accelerationStructureSize, tlas);
    VkPhysicalDeviceAccelerationStructurePropertiesKHR limits{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &limits};
    vkGetPhysicalDeviceProperties2(vk.physical, &properties);
    const VkDeviceSize alignment = limits.minAccelerationStructureScratchOffsetAlignment;
    scratch.initialize(false, nullptr, 0, 0, std::max(bottomSize.buildScratchSize, topSize.buildScratchSize) + alignment,
      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, true);
    auto command = vk.begin();
    bottom.dstAccelerationStructure = blas;
    top.dstAccelerationStructure = tlas;
    bottom.scratchData.deviceAddress = top.scratchData.deviceAddress = (address(scratch) + alignment - 1) & ~(alignment - 1);
    VkAccelerationStructureBuildRangeInfoKHR bottomRange{faceCount, 0, 0, 0}, topRange{1, 0, 0, 0};
    const auto* range = &bottomRange;
    build(command, 1, &bottom, &range);
    barrier(command, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
      VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
      VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
    range = &topRange;
    build(command, 1, &top, &range);
    barrier(command, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR);
    Timeline completed(vk);
    completed.initialize();
    vk.submit(command, completed.value, 0, 1);
    vk.wait(completed.value, 1);

    const VkDescriptorSetLayoutBinding bindings[] = {
      {0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layout.bindingCount = 4;
    layout.pBindings = bindings;
    check(vkCreateDescriptorSetLayout(vk.device, &layout, nullptr, &descriptorLayout), "hardware descriptor layout");
    VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT, 0, 76};
    VkPipelineLayoutCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipelineInfo.setLayoutCount = 1;
    pipelineInfo.pSetLayouts = &descriptorLayout;
    pipelineInfo.pushConstantRangeCount = 1;
    pipelineInfo.pPushConstantRanges = &constants;
    check(vkCreatePipelineLayout(vk.device, &pipelineInfo, nullptr, &pipelineLayout), "hardware pipeline layout");
    VkShaderModuleCreateInfo shaderInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    shaderInfo.codeSize = sizeof(traHardwareShadowSpirv);
    shaderInfo.pCode = traHardwareShadowSpirv;
    VkShaderModule shader = VK_NULL_HANDLE;
    check(vkCreateShaderModule(vk.device, &shaderInfo, nullptr, &shader), "hardware shader");
    VkComputePipelineCreateInfo compute{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    compute.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    compute.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    compute.stage.module = shader;
    compute.stage.pName = "main";
    compute.layout = pipelineLayout;
    auto result = vkCreateComputePipelines(vk.device, VK_NULL_HANDLE, 1, &compute, nullptr, &pipeline);
    vkDestroyShaderModule(vk.device, shader, nullptr);
    check(result, "hardware pipeline");
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3}};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = 1;
    pool.poolSizeCount = 2;
    pool.pPoolSizes = sizes;
    check(vkCreateDescriptorPool(vk.device, &pool, nullptr, &descriptorPool), "hardware descriptor pool");
    VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocation.descriptorPool = descriptorPool;
    allocation.descriptorSetCount = 1;
    allocation.pSetLayouts = &descriptorLayout;
    check(vkAllocateDescriptorSets(vk.device, &allocation, &descriptors), "hardware descriptor set");
  }

  void trace(VkCommandBuffer command, Buffer& frame, const Matrix& camera, uint32_t width, uint32_t height) {
    VkWriteDescriptorSetAccelerationStructureKHR acceleration{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    acceleration.accelerationStructureCount = 1;
    acceleration.pAccelerationStructures = &tlas;
    VkDescriptorBufferInfo buffers[] = {
      {frame.buffer, 0, frame.createInfo.size},
      {vertices.buffer, 0, vertices.createInfo.size},
      {indices.buffer, 0, indices.createInfo.size}};
    VkWriteDescriptorSet writes[4]{};
    for (auto& write : writes) {
      write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      write.dstSet = descriptors;
      write.descriptorCount = 1;
    }
    writes[0].pNext = &acceleration;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    for (uint32_t i = 1; i < 4; i++) {
      writes[i].dstBinding = i;
      writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[i].pBufferInfo = &buffers[i - 1];
    }
    vkUpdateDescriptorSets(vk.device, 4, writes, 0, nullptr);
    vkCmdFillBuffer(command, frame.buffer, VkDeviceSize(width) * height * 24 - 4, 4, 0);
    barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    struct Constants { Matrix camera; uint32_t width, height, staticTriangles; } constants{camera, width, height, staticTriangles};
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &descriptors, 0, nullptr);
    vkCmdPushConstants(command, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
    vkCmdDispatch(command, (width + 7) / 8, (height + 3) / 4, 1);
    barrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
  }
};
