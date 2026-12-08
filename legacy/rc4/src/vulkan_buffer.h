// Adapted for the standalone namespace.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "rc4/engine.h"
#include "vulkan_dispatch.h"

namespace rc4 {

class OwnedBuffer {
 public:
  OwnedBuffer() = default;
  ~OwnedBuffer() = default;

  OwnedBuffer(const OwnedBuffer&) = delete;
  OwnedBuffer& operator=(const OwnedBuffer&) = delete;

  Status Create(const VulkanContext& vulkan, const VulkanDispatch& dispatch,
                VkDeviceSize size, VkBufferUsageFlags usage) {
    if (vulkan.physical_device == VK_NULL_HANDLE ||
        vulkan.device == VK_NULL_HANDLE || size == 0) {
      return Status::kInvalidArgument;
    }
    Destroy(vulkan, dispatch);

    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = size;
    buffer_info.usage = usage;
    buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (dispatch.create_buffer(vulkan.device, &buffer_info, vulkan.allocator,
                               &buffer_) != VK_SUCCESS) {
      return Status::kVulkanError;
    }

    VkMemoryRequirements requirements{};
    dispatch.get_buffer_memory_requirements(vulkan.device, buffer_,
                                            &requirements);
    VkPhysicalDeviceMemoryProperties memory_properties{};
    dispatch.get_physical_device_memory_properties(
        vulkan.physical_device, &memory_properties);

    uint32_t memory_type_index = UINT32_MAX;
    for (uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i) {
      if ((requirements.memoryTypeBits & (1u << i)) != 0 &&
          (memory_properties.memoryTypes[i].propertyFlags &
           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
        memory_type_index = i;
        break;
      }
    }
    if (memory_type_index == UINT32_MAX) {
      for (uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i) {
        if ((requirements.memoryTypeBits & (1u << i)) != 0) {
          memory_type_index = i;
          break;
        }
      }
    }
    if (memory_type_index == UINT32_MAX) {
      Destroy(vulkan, dispatch);
      return Status::kUnsupported;
    }

    VkMemoryAllocateInfo allocate_info{
        VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate_info.allocationSize = requirements.size;
    allocate_info.memoryTypeIndex = memory_type_index;
    if (dispatch.allocate_memory(vulkan.device, &allocate_info,
                                 vulkan.allocator,
                                 &memory_) != VK_SUCCESS) {
      Destroy(vulkan, dispatch);
      return Status::kOutOfMemory;
    }
    if (dispatch.bind_buffer_memory(vulkan.device, buffer_, memory_, 0) !=
        VK_SUCCESS) {
      Destroy(vulkan, dispatch);
      return Status::kVulkanError;
    }
    size_ = size;
    return Status::kSuccess;
  }

  void Destroy(const VulkanContext& vulkan,
               const VulkanDispatch& dispatch) {
    if (vulkan.device == VK_NULL_HANDLE) {
      return;
    }
    if (buffer_ != VK_NULL_HANDLE) {
      dispatch.destroy_buffer(vulkan.device, buffer_, vulkan.allocator);
      buffer_ = VK_NULL_HANDLE;
    }
    if (memory_ != VK_NULL_HANDLE) {
      dispatch.free_memory(vulkan.device, memory_, vulkan.allocator);
      memory_ = VK_NULL_HANDLE;
    }
    size_ = 0;
  }

  VkBuffer buffer() const { return buffer_; }
  VkDeviceSize size() const { return size_; }

 private:
  VkBuffer buffer_ = VK_NULL_HANDLE;
  VkDeviceMemory memory_ = VK_NULL_HANDLE;
  VkDeviceSize size_ = 0;
};

}  // namespace rc4
