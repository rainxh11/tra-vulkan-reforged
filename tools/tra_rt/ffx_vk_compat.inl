// FidelityFX 1.1.4 shadow shaders declare rg32f/rgba32f UAVs while the
// backend allocates RG16F and packed R11G11B10F history resources.
// Adjust only the named shadow UAV types at shader-module creation.
VkResult VKAPI_CALL createFfxShadowShader(VkDevice device, const VkShaderModuleCreateInfo* info,
  const VkAllocationCallbacks* allocator, VkShaderModule* output) {
  std::vector<uint32_t> code(info->pCode, info->pCode + info->codeSize / sizeof(uint32_t));
  std::vector<std::pair<uint32_t, uint32_t>> variables, pointers, images;
  for (size_t offset = 5; offset < code.size();) {
    const uint32_t count = code[offset] >> 16;
    const uint32_t op = code[offset] & 0xffff;
    if (!count || count > code.size() - offset)
      return vkCreateShaderModule(device, info, allocator, output);
    if (op == 5 && count >= 3) { // OpName
      const auto* first = reinterpret_cast<const char*>(code.data() + offset + 2);
      const auto* end = std::find(first, first + (count - 2) * 4, '\0');
      const std::string name(first, end);
      if (name == "rw_reprojection_results" || name == "rw_history")
        variables.emplace_back(code[offset + 1], 7u); // Rg16f
      if (name == "rw_current_moments")
        variables.emplace_back(code[offset + 1], 8u); // R11fG11fB10f
    }
    offset += count;
  }
  for (size_t offset = 5; offset < code.size(); offset += code[offset] >> 16) {
    if ((code[offset] & 0xffff) == 59 && (code[offset] >> 16) >= 4) { // OpVariable
      for (const auto& variable : variables)
        if (variable.first == code[offset + 2])
          pointers.emplace_back(code[offset + 1], variable.second);
    }
  }
  for (size_t offset = 5; offset < code.size(); offset += code[offset] >> 16) {
    if ((code[offset] & 0xffff) == 32 && (code[offset] >> 16) == 4) { // OpTypePointer
      for (const auto& pointer : pointers)
        if (pointer.first == code[offset + 1])
          images.emplace_back(code[offset + 3], pointer.second);
    }
  }
  bool changed = false;
  for (size_t offset = 5; offset < code.size(); offset += code[offset] >> 16) {
    if ((code[offset] & 0xffff) == 25 && (code[offset] >> 16) >= 9) { // OpTypeImage
      for (const auto& image : images) {
        const auto original = code[offset + 8];
        if (image.first == code[offset + 1] && code[offset + 7] == 2 &&
            ((original == 6 && image.second == 7) || (original == 1 && image.second == 8))) {
          code[offset + 8] = image.second;
          changed = true;
        }
      }
    }
  }
  auto patched = *info;
  if (changed)
    patched.pCode = code.data();
  return vkCreateShaderModule(device, &patched, allocator, output);
}

VkResult VKAPI_CALL createFfxDescriptorPool(VkDevice device, const VkDescriptorPoolCreateInfo* info,
  const VkAllocationCallbacks* allocator, VkDescriptorPool* output) {
  std::vector<VkDescriptorPoolSize> sizes(info->pPoolSizes, info->pPoolSizes + info->poolSizeCount);
  const bool hasStorage = std::any_of(sizes.begin(), sizes.end(),
    [](const auto& size) { return size.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; });
  auto patched = *info;
  if (!hasStorage && info->maxSets <= UINT32_MAX / 64) {
    sizes.push_back({VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, info->maxSets * 64});
    patched.poolSizeCount = uint32_t(sizes.size());
    patched.pPoolSizes = sizes.data();
  }
  return vkCreateDescriptorPool(device, &patched, allocator, output);
}

PFN_vkVoidFunction VKAPI_CALL ffxShadowProc(VkDevice device, const char* name) {
  if (!std::strcmp(name, "vkCreateShaderModule"))
    return reinterpret_cast<PFN_vkVoidFunction>(&createFfxShadowShader);
  if (!std::strcmp(name, "vkCreateDescriptorPool"))
    return reinterpret_cast<PFN_vkVoidFunction>(&createFfxDescriptorPool);
  return vkGetDeviceProcAddr(device, name);
}
