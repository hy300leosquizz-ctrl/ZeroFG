#include "rc4/engine.h"

// The host keeps the returned engine alive until every recorded frame finishes.
std::unique_ptr<rc4::Interpolator> CreateRc4(const rc4::VulkanContext& vulkan,
                                            const rc4::Capabilities& enabled,
                                            VkExtent2D picture,
                                            VkFormat input_format,
                                            VkFormat output_format,
                                            uint32_t slots,
                                            rc4::Status& status) {
  rc4::CreateInfo create;
  create.vulkan = vulkan;
  create.capabilities = enabled;
  create.backend = rc4::Backend::kCompat;
  create.frame_context_count = slots;
  auto engine = rc4::Interpolator::Create(create, &status);
  if (!engine) return nullptr;
  status = engine->Resize(picture.width, picture.height, input_format, output_format);
  if (status != rc4::Status::kSuccess) return nullptr;
  return engine;
}

// Example for rolling pairs. Before recording, the host makes the inputs
// visible and waits for any previous submission using this slot.
rc4::Status RecordRc4Pair(rc4::Interpolator& engine, VkCommandBuffer command_buffer,
                          uint32_t slot, rc4::Image a, rc4::Image b,
                          const rc4::Image& output, uint64_t a_sequence,
                          uint64_t b_sequence) {
  a.sequence = a_sequence;
  b.sequence = b_sequence;
  return engine.Interpolate(command_buffer, slot, a, b, 0.5f, output);
}
