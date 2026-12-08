// Adapted for the standalone namespace.
#pragma once

#include <cstdint>
#include <vulkan/vulkan.h>

namespace rc4 {

// Effective device properties and features already enabled by the host.
struct Capabilities {
  uint32_t effective_api_version = VK_API_VERSION_1_0;
  bool synchronization2_enabled = false;
  bool shader_storage_image_extended_formats_enabled = false;
  bool shader_float16_enabled = false;
  uint32_t subgroup_size = 0;
  uint32_t subgroup_min_size = 0;
  uint32_t subgroup_max_size = 0;
  VkShaderStageFlags subgroup_supported_stages = 0;
  VkSubgroupFeatureFlags subgroup_supported_operations = 0;
  bool filter_cubic_enabled = false;
};

}  // namespace rc4
