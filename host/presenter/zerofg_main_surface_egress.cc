/**
 ******************************************************************************
 * ZeroFG Independent Presenter: Main Surface Authority egress                *
 ******************************************************************************
 */

#include "xenia/ui/vulkan/zerofg_main_surface_egress.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <string>
#include <utility>

#include "xenia/base/frame_stats.h"
#include "xenia/base/logging.h"
#include "xenia/base/platform.h"

#if XE_PLATFORM_ANDROID || XE_PLATFORM_APPLE
#include <errno.h>
#include <poll.h>
#include <sys/resource.h>
#include <unistd.h>
#endif
#if XE_PLATFORM_APPLE
#include <pthread.h>
#include <time.h>
#endif

namespace xe {
namespace ui {
namespace vulkan {

namespace {

uint64_t EgressMonotonicTimeNs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

#if XE_PLATFORM_APPLE
// MoltenVK takes and reports present times on Core Animation's host clock
// (mach_absolute_time), which stops while the device sleeps; steady_clock is
// CLOCK_MONOTONIC_RAW and keeps counting. This is how far it has run ahead.
int64_t DisplayClockLagNs() {
  return int64_t(EgressMonotonicTimeNs()) -
         int64_t(clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
}

uint64_t ToDisplayClockNs(uint64_t steady_ns, int64_t lag_ns) {
  if (!steady_ns) {
    return 0;
  }
  const int64_t display_ns = int64_t(steady_ns) - lag_ns;
  return display_ns > 0 ? uint64_t(display_ns) : 0;
}

uint64_t FromDisplayClockNs(uint64_t display_ns, int64_t lag_ns) {
  if (!display_ns || display_ns == UINT64_MAX) {
    return display_ns;
  }
  return uint64_t(int64_t(display_ns) + lag_ns);
}

// Core Animation shows none of the frames while their targets stay about
// 35 ms or more ahead of the present call, and nothing reports it.
constexpr uint64_t kPresentLeadMaxNs = 30000000ull;
#endif

}  // namespace

ZeroFGMainSurfaceProducer::~ZeroFGMainSurfaceProducer() {
  if (state() == State::kB) {
    xe::SetZeroFGMainSurfaceActive(false);
  }
}

const char* ZeroFGMainSurfaceProducer::Name(State state) {
  switch (state) {
    case State::kA:
      return "A";
    case State::kHandoffGap:
      return "handoff_gap";
    case State::kB:
      return "B";
    case State::kHandbackGap:
      return "handback_gap";
  }
  return "unknown";
}

bool ZeroFGMainSurfaceProducer::Transition(State from, State to,
                                           const char* actor) {
  State expected = from;
  if (!state_.compare_exchange_strong(expected, to, std::memory_order_acq_rel,
                                      std::memory_order_acquire)) {
    violation_total_.fetch_add(1, std::memory_order_relaxed);
    XELOGE(
        "ZeroFGMainSurfaceProducerViolation actor={} from={} to={} actual={}",
        actor, Name(from), Name(to), Name(expected));
    return false;
  }
  if (from == State::kA && to == State::kHandoffGap) {
    handoff_begin_total_.fetch_add(1, std::memory_order_relaxed);
  } else if (from == State::kHandoffGap && to == State::kB) {
    handoff_done_total_.fetch_add(1, std::memory_order_relaxed);
  } else if (to == State::kHandbackGap) {
    handback_begin_total_.fetch_add(1, std::memory_order_relaxed);
  } else if (to == State::kA) {
    handback_done_total_.fetch_add(1, std::memory_order_relaxed);
  }
  xe::SetZeroFGMainSurfaceActive(to == State::kB);
  XELOGI("ZeroFGMainSurface producer {} -> {} by={}", Name(from), Name(to),
         actor);
  return true;
}

void ZeroFGMainSurfaceProducer::CountViolation(const char* what) {
  violation_total_.fetch_add(1, std::memory_order_relaxed);
  XELOGE("ZeroFGMainSurfaceProducerViolation what={} state={}", what,
         Name(state()));
}

const char* ZeroFGMainSurfaceEgress::FailureName(Failure failure) {
  switch (failure) {
    case Failure::kNone:
      return "none";
    case Failure::kNoSurfaceSupport:
      return "no_surface_support";
    case Failure::kNoTransferDst:
      return "no_transfer_dst";
    case Failure::kNoFormat:
      return "no_format";
    case Failure::kExtentMismatch:
      return "extent_mismatch";
    case Failure::kSwapchainCreate:
      return "swapchain_create";
    case Failure::kSwapchainImages:
      return "swapchain_images";
    case Failure::kResourceCreate:
      return "resource_create";
    case Failure::kProducerOrder:
      return "producer_order";
    case Failure::kAcquire:
      return "acquire";
    case Failure::kRecord:
      return "record";
    case Failure::kSubmit:
      return "submit";
    case Failure::kCopyFenceExport:
      return "copy_fence";
    case Failure::kPresent:
      return "present";
    case Failure::kSlotReuse:
      return "slot_reuse";
    case Failure::kCompletionOverflow:
      return "completion_overflow";
    case Failure::kDeviceLost:
      return "device_lost";
  }
  return "unknown";
}

template <size_t Capacity>
void ZeroFGMainSurfaceEgress::SampleWindow<Capacity>::Add(uint64_t value) {
  values_[next_] = value;
  next_ = (next_ + 1) % Capacity;
  count_ = std::min(count_ + 1, Capacity);
}

template <size_t Capacity>
uint64_t ZeroFGMainSurfaceEgress::SampleWindow<Capacity>::Quantile(
    uint32_t numerator, uint32_t denominator) const {
  if (!count_) {
    return 0;
  }
  std::array<uint64_t, Capacity> sorted = values_;
  std::sort(sorted.begin(), sorted.begin() + count_);
  const size_t index =
      std::min(count_ - 1,
               size_t((uint64_t(count_ - 1) * numerator + denominator - 1) /
                      denominator));
  return sorted[index];
}

uint64_t ZeroFGMainSurfaceEgress::BiasSigned(int64_t value_ns) {
  return uint64_t(std::clamp<int64_t>(value_ns, -kSignedSampleBiasNs,
                                      kSignedSampleBiasNs) +
                  kSignedSampleBiasNs);
}

int64_t ZeroFGMainSurfaceEgress::UnbiasSigned(uint64_t value_ns) {
  return int64_t(value_ns) - kSignedSampleBiasNs;
}

ZeroFGMainSurfaceEgress::ZeroFGMainSurfaceEgress(
    VulkanDevice* device, ZeroFGMainSurfaceProducer* producer,
    VkSurfaceKHR surface, VkExtent2D extent, VkFormat format,
    uint32_t slot_count, bool elevated_priority, bool apocalypse_guard,
    bool free_output, bool vsync_quantizer, bool vsync_tight_reach,
    bool vsync_retire, std::function<void()> wake_owner)
    : device_(device),
      producer_(producer),
      surface_(surface),
      extent_(extent),
      format_(format),
      slot_count_(std::min(slot_count, kMaxSlots)),
      elevated_priority_(elevated_priority),
      wake_owner_(std::move(wake_owner)),
      queue_family_(device->queue_family_graphics_compute()),
      queue_index_(device->queue_index_zerofg_main_surface_present()),
      timing_available_(device->vkGetPastPresentationTimingGOOGLE() !=
                        nullptr),
      apocalypse_guard_(apocalypse_guard && timing_available_),
      free_output_(free_output),
      vsync_quantizer_(vsync_quantizer && timing_available_),
      tight_reach_(vsync_tight_reach),
      vsync_retire_(vsync_retire && free_output && vsync_quantizer &&
                    timing_available_) {
  counters_.timing_available = timing_available_;
  counters_.vsync_retire = vsync_retire_;
  counters_.apocalypse_guard = apocalypse_guard_;
  counters_.free_output = free_output_;
  counters_.vsync_quantizer = vsync_quantizer_;
  counters_.vsync_tight_reach = vsync_tight_reach;
  counters_.queue_index = queue_index_;
}

ZeroFGMainSurfaceEgress::~ZeroFGMainSurfaceEgress() { Stop(); }

bool ZeroFGMainSurfaceEgress::Start() {
#if XE_PLATFORM_ANDROID || XE_PLATFORM_APPLE
  if (started_ || stopped_ || !slot_count_ || surface_ == VK_NULL_HANDLE ||
      !device_->vkCmdPipelineBarrier2() ||
#if XE_PLATFORM_APPLE
      !device_->vkGetSemaphoreCounterValue()) {
#else
      !device_->vkGetSemaphoreFdKHR()) {
#endif
    return started_;
  }
  const VulkanDevice::Functions& dfn = device_->functions();
  const VkDevice device = device_->device();
  for (uint32_t i = 0; i < slot_count_; ++i) {
    CopyContext& context = contexts_[i];
    VkCommandPoolCreateInfo pool_info = {
        VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pool_info.queueFamilyIndex = queue_family_;
    if (dfn.vkCreateCommandPool(device, &pool_info, nullptr,
                                &context.command_pool) != VK_SUCCESS) {
      XELOGE("ZeroFGMainSurface copy context {} command pool failed", i);
      return false;
    }
    VkCommandBufferAllocateInfo buffer_info = {
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    buffer_info.commandPool = context.command_pool;
    buffer_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    buffer_info.commandBufferCount = 1;
    if (dfn.vkAllocateCommandBuffers(device, &buffer_info,
                                     &context.command_buffer) != VK_SUCCESS) {
      XELOGE("ZeroFGMainSurface copy context {} command buffer failed", i);
      return false;
    }
    VkSemaphoreCreateInfo semaphore_info = {
        VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (dfn.vkCreateSemaphore(device, &semaphore_info, nullptr,
                              &context.acquire_semaphore) != VK_SUCCESS) {
      XELOGE("ZeroFGMainSurface copy context {} acquire semaphore failed", i);
      return false;
    }
    VkSemaphoreCreateInfo copy_done_info = {
        VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
#if XE_PLATFORM_APPLE
    // Apple: a timeline, observed with a counter query (no sync_file).
    VkSemaphoreTypeCreateInfo copy_done_type = {
        VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    copy_done_type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    copy_done_info.pNext = &copy_done_type;
#else
    VkExportSemaphoreCreateInfo export_info = {
        VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
    export_info.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    copy_done_info.pNext = &export_info;
#endif
    if (dfn.vkCreateSemaphore(device, &copy_done_info, nullptr,
                              &context.copy_done_semaphore) != VK_SUCCESS) {
      XELOGE("ZeroFGMainSurface copy context {} copy-done semaphore failed",
             i);
      return false;
    }
  }
  started_ = true;
  thread_ = std::thread(&ZeroFGMainSurfaceEgress::ThreadMain, this);
  XELOGI(
      "ZeroFGMainSurface egress armed queue=B:{} slots={} extent={}x{} "
      "format={} timing_available={} apocalypse_guard={} "
      "waiting_for=A_retirement",
      queue_index_, slot_count_, extent_.width, extent_.height, int(format_),
      timing_available_, apocalypse_guard_);
  return true;
#else
  return false;
#endif
}

void ZeroFGMainSurfaceEgress::Stop() {
#if XE_PLATFORM_ANDROID || XE_PLATFORM_APPLE
  if (stopped_) {
    return;
  }
  stopped_ = true;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_requested_ = true;
  }
  condition_.notify_all();
  if (thread_.joinable()) {
    thread_.join();
  }
  DestroySwapchainAfterIdle();
  const VulkanDevice::Functions& dfn = device_->functions();
  const VkDevice device = device_->device();
  for (CopyContext& context : contexts_) {
    if (context.copy_done_fd >= 0) {
      close(context.copy_done_fd);
      context.copy_done_fd = -1;
    }
    if (context.copy_done_semaphore != VK_NULL_HANDLE) {
      dfn.vkDestroySemaphore(device, context.copy_done_semaphore, nullptr);
    }
    if (context.acquire_semaphore != VK_NULL_HANDLE) {
      dfn.vkDestroySemaphore(device, context.acquire_semaphore, nullptr);
    }
    if (context.command_pool != VK_NULL_HANDLE) {
      dfn.vkDestroyCommandPool(device, context.command_pool, nullptr);
    }
    context = {};
  }
#endif
}

void ZeroFGMainSurfaceEgress::NotifyProducerChanged() {
  // The waiter checks the producer state under this mutex; taking it here
  // orders the state change before the wake-up.
  { std::lock_guard<std::mutex> lock(mutex_); }
  condition_.notify_all();
}

bool ZeroFGMainSurfaceEgress::HasCapacity() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return !stop_requested_ && ring_count_ < slot_count_;
}

uint64_t ZeroFGMainSurfaceEgress::RefreshCycleNs() const {
  std::lock_guard<std::mutex> lock(stats_mutex_);
  return counters_.refresh_cycle_now_ns;
}

ZeroFGMainSurfaceEgress::EnqueueResult ZeroFGMainSurfaceEgress::TryEnqueue(
    const Request& request) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stop_requested_ ||
        producer_->state() != ZeroFGMainSurfaceProducer::State::kB) {
      return EnqueueResult::kNotProducing;
    }
    if (ring_count_ >= slot_count_) {
      return EnqueueResult::kFull;
    }
    ring_[(ring_head_ + ring_count_) % slot_count_] = request;
    ++ring_count_;
  }
  condition_.notify_all();
  return EnqueueResult::kQueued;
}

bool ZeroFGMainSurfaceEgress::PopCompletion(Completion& completion_out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!completion_count_) {
    return false;
  }
  completion_out = completions_[completion_head_];
  completion_head_ = (completion_head_ + 1) % uint32_t(completions_.size());
  --completion_count_;
  return true;
}

ZeroFGMainSurfaceEgress::Stats ZeroFGMainSurfaceEgress::SnapshotStats() const {
  std::lock_guard<std::mutex> lock(stats_mutex_);
  Stats stats = counters_;
  stats.actual_interval_min_ns = actual_interval_ns_.Quantile(0, 100);
  stats.actual_interval_p10_ns = actual_interval_ns_.Quantile(10, 100);
  stats.actual_interval_p50_ns = actual_interval_ns_.Quantile(50, 100);
  stats.actual_interval_p90_ns = actual_interval_ns_.Quantile(90, 100);
  stats.actual_interval_p99_ns = actual_interval_ns_.Quantile(99, 100);
  stats.actual_interval_max_ns = actual_interval_ns_.Quantile(100, 100);
  stats.desired_to_actual_p50_ns = desired_to_actual_ns_.Quantile(50, 100);
  stats.desired_to_actual_p90_ns = desired_to_actual_ns_.Quantile(90, 100);
  stats.desired_to_actual_p99_ns = desired_to_actual_ns_.Quantile(99, 100);
  stats.desired_to_actual_max_ns = desired_to_actual_ns_.Quantile(100, 100);
  stats.acquire_block_p50_ns = acquire_block_ns_.Quantile(50, 100);
  stats.acquire_block_p90_ns = acquire_block_ns_.Quantile(90, 100);
  stats.acquire_block_max_ns = acquire_block_ns_.Quantile(100, 100);
  stats.copy_residence_p50_ns = copy_residence_ns_.Quantile(50, 100);
  stats.copy_residence_p90_ns = copy_residence_ns_.Quantile(90, 100);
  stats.copy_residence_max_ns = copy_residence_ns_.Quantile(100, 100);
  if (present_call_vs_desired_ns_.count()) {
    stats.present_call_vs_desired_p50_ns =
        UnbiasSigned(present_call_vs_desired_ns_.Quantile(50, 100));
    stats.present_call_vs_desired_p90_ns =
        UnbiasSigned(present_call_vs_desired_ns_.Quantile(90, 100));
    stats.present_call_vs_desired_max_ns =
        UnbiasSigned(present_call_vs_desired_ns_.Quantile(100, 100));
  }
  stats.present_call_p50_ns = present_call_ns_.Quantile(50, 100);
  stats.present_call_p90_ns = present_call_ns_.Quantile(90, 100);
  stats.present_call_max_ns = present_call_ns_.Quantile(100, 100);
  if (ready_vs_desired_ns_.count()) {
    stats.ready_vs_desired_p50_ns =
        UnbiasSigned(ready_vs_desired_ns_.Quantile(50, 100));
    stats.ready_vs_desired_p90_ns =
        UnbiasSigned(ready_vs_desired_ns_.Quantile(90, 100));
    stats.ready_vs_desired_max_ns =
        UnbiasSigned(ready_vs_desired_ns_.Quantile(100, 100));
  }
  stats.ready_to_actual_p50_ns = ready_to_actual_ns_.Quantile(50, 100);
  stats.ready_to_actual_p90_ns = ready_to_actual_ns_.Quantile(90, 100);
  stats.ready_to_actual_max_ns = ready_to_actual_ns_.Quantile(100, 100);
  if (present_margin_ns_.count()) {
    stats.present_margin_p50_ns =
        UnbiasSigned(present_margin_ns_.Quantile(50, 100));
    stats.present_margin_p90_ns =
        UnbiasSigned(present_margin_ns_.Quantile(90, 100));
  }
  if (ready_before_vsync_ns_.count()) {
    stats.ready_before_vsync_p10_ns =
        UnbiasSigned(ready_before_vsync_ns_.Quantile(10, 100));
    stats.ready_before_vsync_p50_ns =
        UnbiasSigned(ready_before_vsync_ns_.Quantile(50, 100));
    stats.ready_before_vsync_p90_ns =
        UnbiasSigned(ready_before_vsync_ns_.Quantile(90, 100));
  }
  if (hit_queue_before_vsync_ns_.count()) {
    stats.hit_queue_before_vsync_min_ns =
        UnbiasSigned(hit_queue_before_vsync_ns_.Quantile(0, 100));
  }
  if (hit_ready_before_vsync_ns_.count()) {
    stats.hit_ready_before_vsync_min_ns =
        UnbiasSigned(hit_ready_before_vsync_ns_.Quantile(0, 100));
  }
  if (late_queue_before_vsync_ns_.count()) {
    stats.late_queue_before_vsync_max_ns =
        UnbiasSigned(late_queue_before_vsync_ns_.Quantile(100, 100));
  }
  if (late_ready_before_vsync_ns_.count()) {
    stats.late_ready_before_vsync_max_ns =
        UnbiasSigned(late_ready_before_vsync_ns_.Quantile(100, 100));
  }
  stats.earliest_gap_p50_ns = earliest_gap_ns_.Quantile(50, 100);
  stats.earliest_gap_p90_ns = earliest_gap_ns_.Quantile(90, 100);
  stats.earliest_gap_max_ns = earliest_gap_ns_.Quantile(100, 100);
  stats.shaper_push_p50_ns = shaper_push_ns_.Quantile(50, 100);
  stats.shaper_push_p90_ns = shaper_push_ns_.Quantile(90, 100);
  stats.shaper_push_max_ns = shaper_push_ns_.Quantile(100, 100);
  return stats;
}

void ZeroFGMainSurfaceEgress::ThreadMain() {
#if XE_PLATFORM_ANDROID || XE_PLATFORM_APPLE
  ApplyThreadPriority();
  {
    std::unique_lock<std::mutex> lock(mutex_);
    condition_.wait(lock, [this] {
      return stop_requested_ || producer_->state() ==
                                    ZeroFGMainSurfaceProducer::State::kHandoffGap;
    });
    if (stop_requested_) {
      return;
    }
  }
  // A has destroyed its swapchain: only now may B create one.
  if (!CreateSwapchain()) {
    return;
  }
  if (!producer_->Transition(ZeroFGMainSurfaceProducer::State::kHandoffGap,
                             ZeroFGMainSurfaceProducer::State::kB,
                             "B_egress_swapchain")) {
    Fail(Failure::kProducerOrder, 0);
    return;
  }
  if (wake_owner_) {
    wake_owner_();
  }
  Serve();
  // Query only what the driver already knows; never wait for scanout. A final
  // partial batch is explicitly marked incomplete for the offline comparison.
  MaybePollTimings(true);
  MaybeLogLatencyBatch(EgressMonotonicTimeNs(), true);
#endif
}

bool ZeroFGMainSurfaceEgress::CreateSwapchain() {
#if XE_PLATFORM_ANDROID || XE_PLATFORM_APPLE
  const VulkanInstance::Functions& ifn =
      device_->vulkan_instance()->functions();
  const VkPhysicalDevice physical_device = device_->physical_device();
  const VulkanDevice::Functions& dfn = device_->functions();
  const VkDevice device = device_->device();
  if (producer_->state() != ZeroFGMainSurfaceProducer::State::kHandoffGap) {
    producer_->CountViolation("B_swapchain_before_A_retired");
    Fail(Failure::kProducerOrder, 0);
    return false;
  }
  VkBool32 supported = VK_FALSE;
  VkResult result = ifn.vkGetPhysicalDeviceSurfaceSupportKHR(
      physical_device, queue_family_, surface_, &supported);
  if (result != VK_SUCCESS || !supported) {
    Fail(Failure::kNoSurfaceSupport, int32_t(result));
    return false;
  }
  VkSurfaceCapabilitiesKHR capabilities;
  result = ifn.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
      physical_device, surface_, &capabilities);
  if (result != VK_SUCCESS) {
    Fail(Failure::kNoSurfaceSupport, int32_t(result));
    return false;
  }
  if (!(capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
    // No draw fallback in this round: without TRANSFER_DST, MSA is refused.
    Fail(Failure::kNoTransferDst, 0);
    return false;
  }
  // FinalOutput already carries A's clamped swapchain extent; a copy needs the
  // same one, never a stretch.
  if (extent_.width < capabilities.minImageExtent.width ||
      extent_.height < capabilities.minImageExtent.height ||
      extent_.width > capabilities.maxImageExtent.width ||
      extent_.height > capabilities.maxImageExtent.height) {
    Fail(Failure::kExtentMismatch, 0);
    return false;
  }
  if (!(capabilities.supportedTransforms &
        (VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR |
         VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR))) {
    Fail(Failure::kSwapchainCreate, 0);
    return false;
  }
  uint32_t format_count = 0;
  result = ifn.vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device, surface_,
                                                    &format_count, nullptr);
  std::vector<VkSurfaceFormatKHR> formats(format_count);
  if (result == VK_SUCCESS && format_count) {
    result = ifn.vkGetPhysicalDeviceSurfaceFormatsKHR(
        physical_device, surface_, &format_count, formats.data());
    formats.resize(format_count);
  }
  if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
    Fail(Failure::kNoFormat, int32_t(result));
    return false;
  }
  bool format_found = false;
  VkColorSpaceKHR color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  if (formats.size() == 1 && formats[0].format == VK_FORMAT_UNDEFINED) {
    format_found = true;
  } else {
    for (const VkSurfaceFormatKHR& surface_format : formats) {
      if (surface_format.format != format_) {
        continue;
      }
      if (!format_found ||
          surface_format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
        color_space = surface_format.colorSpace;
      }
      format_found = true;
    }
  }
  if (!format_found) {
    Fail(Failure::kNoFormat, int32_t(format_));
    return false;
  }
  uint32_t image_count = std::max(capabilities.minImageCount + 1, 3u);
  if (capabilities.maxImageCount) {
    image_count = std::min(image_count, capabilities.maxImageCount);
  }
  VkSwapchainCreateInfoKHR create_info = {
      VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
  create_info.surface = surface_;
  create_info.minImageCount = image_count;
  create_info.imageFormat = format_;
  create_info.imageColorSpace = color_space;
  create_info.imageExtent = extent_;
  create_info.imageArrayLayers = 1;
  // COLOR_ATTACHMENT is guaranteed; it keeps phase 2 (compose on B:1) open.
  create_info.imageUsage =
      VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  create_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  create_info.preTransform = (capabilities.supportedTransforms &
                              VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                                 ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                 : VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR;
  if (capabilities.supportedCompositeAlpha &
      VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) {
    create_info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  } else if (capabilities.supportedCompositeAlpha &
             VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) {
    create_info.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
  } else {
    create_info.compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
  }
  create_info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
  create_info.clipped = VK_TRUE;
  create_info.oldSwapchain = VK_NULL_HANDLE;
  result = dfn.vkCreateSwapchainKHR(device, &create_info, nullptr, &swapchain_);
  if (result != VK_SUCCESS) {
    swapchain_ = VK_NULL_HANDLE;
    Fail(Failure::kSwapchainCreate, int32_t(result));
    return false;
  }
  uint32_t swapchain_image_count = 0;
  result = dfn.vkGetSwapchainImagesKHR(device, swapchain_,
                                       &swapchain_image_count, nullptr);
  if (result == VK_SUCCESS && swapchain_image_count) {
    images_.resize(swapchain_image_count);
    result = dfn.vkGetSwapchainImagesKHR(device, swapchain_,
                                         &swapchain_image_count, images_.data());
    images_.resize(swapchain_image_count);
  }
  if (result != VK_SUCCESS || images_.empty()) {
    Fail(Failure::kSwapchainImages, int32_t(result));
    return false;
  }
  // One present-wait semaphore per image: a semaphore is signaled again only
  // once its image has come back from the presentation engine.
  render_done_.assign(images_.size(), VK_NULL_HANDLE);
  VkSemaphoreCreateInfo semaphore_info = {
      VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  for (VkSemaphore& semaphore : render_done_) {
    if (dfn.vkCreateSemaphore(device, &semaphore_info, nullptr, &semaphore) !=
        VK_SUCCESS) {
      semaphore = VK_NULL_HANDLE;
      Fail(Failure::kResourceCreate, 0);
      return false;
    }
  }
  uint64_t refresh_cycle_ns = 0;
  if (timing_available_ && device_->vkGetRefreshCycleDurationGOOGLE()) {
    VkRefreshCycleDurationGOOGLE refresh = {};
    if (device_->vkGetRefreshCycleDurationGOOGLE()(device, swapchain_,
                                                   &refresh) == VK_SUCCESS) {
      refresh_cycle_ns = refresh.refreshDuration;
    }
  }
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    counters_.swapchain_ready = true;
    counters_.image_count = uint32_t(images_.size());
    counters_.refresh_cycle_ns = refresh_cycle_ns;
    counters_.refresh_cycle_now_ns = refresh_cycle_ns;
  }
  XELOGI(
      "ZeroFGMainSurface swapchain created mode=FIFO images={} requested={} "
      "extent={}x{} format={} color_space={} usage=transfer_dst|color "
      "queue=B:{} timing_available={} refresh_cycle_us={}",
      images_.size(), image_count, extent_.width, extent_.height,
      int(format_), int(color_space), queue_index_, timing_available_,
      refresh_cycle_ns / 1000);
  return true;
#else
  return false;
#endif
}

void ZeroFGMainSurfaceEgress::DestroySwapchainAfterIdle() {
  const VulkanDevice::Functions& dfn = device_->functions();
  const VkDevice device = device_->device();
  if (swapchain_ != VK_NULL_HANDLE || AnyCopyInFlight()) {
    // Every copy, and the present waits behind them, retire before the
    // swapchain, its semaphores or the FinalOutputs the copies read go away.
    const VulkanDevice::Queue::Acquisition queue =
        device_->AcquireQueue(queue_family_, queue_index_);
    const VkResult idle_result = dfn.vkQueueWaitIdle(queue.queue());
    if (idle_result == VK_ERROR_DEVICE_LOST) {
      device_->SetLost();
    }
  }
  if (image_fence_ != VK_NULL_HANDLE) {
    // A held image's release fence may still be pending: bounded, then gone
    // with the swapchain.
    if (held_image_ != UINT32_MAX) {
      dfn.vkWaitForFences(device, 1, &image_fence_, VK_TRUE, 100000000ull);
    }
    dfn.vkDestroyFence(device, image_fence_, nullptr);
    image_fence_ = VK_NULL_HANDLE;
    held_image_ = UINT32_MAX;
  }
  if (swapchain_ != VK_NULL_HANDLE) {
    dfn.vkDestroySwapchainKHR(device, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
  }
  for (VkSemaphore semaphore : render_done_) {
    if (semaphore != VK_NULL_HANDLE) {
      dfn.vkDestroySemaphore(device, semaphore, nullptr);
    }
  }
  render_done_.clear();
  images_.clear();
  for (CopyContext& context : contexts_) {
    context.in_flight = false;
  }
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    counters_.swapchain_ready = false;
  }
  // Only now, with B's swapchain gone, does the Surface leave B.
  const ZeroFGMainSurfaceProducer::State state = producer_->state();
  if (state == ZeroFGMainSurfaceProducer::State::kB) {
    producer_->Transition(ZeroFGMainSurfaceProducer::State::kB,
                          ZeroFGMainSurfaceProducer::State::kHandbackGap,
                          "B_egress_stop");
  } else if (state == ZeroFGMainSurfaceProducer::State::kHandoffGap) {
    // A retired but B never produced: A must recreate its swapchain.
    producer_->Transition(ZeroFGMainSurfaceProducer::State::kHandoffGap,
                          ZeroFGMainSurfaceProducer::State::kHandbackGap,
                          "B_egress_stop_before_swapchain");
  }
}

void ZeroFGMainSurfaceEgress::Serve() {
  std::array<Request, kMaxSlots> superseded = {};
  uint32_t superseded_count = 0;
  for (;;) {
    PollCopyCompletions();
    MaybePollTimings(false);
    Request request;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      if (stop_requested_) {
        break;
      }
      if (!ring_count_) {
        // Sleep until a request or the stop arrives, but come back for the
        // next copy completion or presentation timing observation.
        const auto timeout = AnyCopyInFlight() ? std::chrono::milliseconds(1)
                                               : std::chrono::milliseconds(4);
        condition_.wait_for(lock, timeout, [this] {
          return stop_requested_ || ring_count_ != 0;
        });
        if (stop_requested_) {
          break;
        }
        if (!ring_count_) {
          continue;
        }
      }
      request = ring_[ring_head_];
      ring_head_ = (ring_head_ + 1) % slot_count_;
      --ring_count_;
      // Outputs that arrived while the last present blocked: only the newest
      // is served. With the vsync quantizer and presents that do not block,
      // each output has a vsync of its own and is served in order: a burst
      // (a late S right before its R) is absorbed by the quantizer's lead
      // instead of losing the S (~5 a second at Rayman 120, 2026-10-07).
      if (free_output_ && (!vsync_quantizer_ || limiter_period_ns_ ||
                           limiter_block_streak_)) {
        while (ring_count_) {
          superseded[superseded_count++] = request;
          request = ring_[ring_head_];
          ring_head_ = (ring_head_ + 1) % slot_count_;
          --ring_count_;
        }
      }
    }
    for (uint32_t i = 0; i < superseded_count; ++i) {
      DropUnpresented(superseded[i], true);
    }
    superseded_count = 0;
    if (vsync_retire_ && RetireBehindSynthetic(request)) {
      DropUnpresented(request, true);
      continue;
    }
    if (vsync_retire_ && YieldToReal(request)) {
      DropUnpresented(request, true);
      continue;
    }
    if (vsync_retire_ && DrainBacklog(request)) {
      DropUnpresented(request, true);
      continue;
    }
    bool probe = false;
    if (free_output_ && !PaceFreePresent(request, probe)) {
      Abandon(request);
      break;
    }
    if (!ServeRequest(request, probe)) {
      break;
    }
  }
  // Whatever is still queued never reaches the swapchain.
  for (;;) {
    Request request;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!ring_count_) {
        break;
      }
      request = ring_[ring_head_];
      ring_head_ = (ring_head_ + 1) % slot_count_;
      --ring_count_;
    }
    Abandon(request);
  }
  // Publish the copies already in flight, bounded: teardown idles the queue
  // afterwards in any case.
  const uint64_t deadline_ns = EgressMonotonicTimeNs() + 250000000ull;
  while (AnyCopyInFlight() && !device_->IsLost() &&
         EgressMonotonicTimeNs() < deadline_ns &&
         failure_.load(std::memory_order_acquire) == Failure::kNone) {
    PollCopyCompletions();
    if (AnyCopyInFlight()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
}

bool ZeroFGMainSurfaceEgress::ServeRequest(const Request& request,
                                           bool probe) {
#if XE_PLATFORM_ANDROID || XE_PLATFORM_APPLE
  if (request.slot >= slot_count_ || request.image == VK_NULL_HANDLE) {
    Fail(Failure::kSlotReuse, 0);
    Abandon(request);
    return false;
  }
  CopyContext& context = contexts_[request.slot];
  if (context.in_flight) {
    // The FinalOutput came back before its previous copy was observed done.
    Fail(Failure::kSlotReuse, 0);
    Abandon(request);
    return false;
  }
  const VulkanDevice::Functions& dfn = device_->functions();
  const VkDevice device = device_->device();
  if (context.acquire_dirty) {
    // An acquire whose wait was never consumed leaves the semaphore pending.
    dfn.vkDestroySemaphore(device, context.acquire_semaphore, nullptr);
    context.acquire_semaphore = VK_NULL_HANDLE;
    VkSemaphoreCreateInfo semaphore_info = {
        VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (dfn.vkCreateSemaphore(device, &semaphore_info, nullptr,
                              &context.acquire_semaphore) != VK_SUCCESS) {
      context.acquire_semaphore = VK_NULL_HANDLE;
      Fail(Failure::kResourceCreate, 0);
      Abandon(request);
      return false;
    }
    context.acquire_dirty = false;
  }

  // Bounded acquire: never UINT64_MAX (it could hold the join), never 0 (a
  // poll). Shutdown, teardown and completions are checked between attempts.
  const uint64_t acquire_begin_ns = EgressMonotonicTimeNs();
  uint32_t image_index = 0;
  bool wait_acquire = true;
  if (free_output_) {
    const FreeImage free_image = TryTakeFreeImage(image_index);
    if (free_image == FreeImage::kStop) {
      Abandon(request);
      return false;
    }
    if (free_image == FreeImage::kBusy) {
      // Every image we could copy into is still the compositor's: this output
      // is not presented, and its FinalOutput returns at once.
      DropUnpresented(request, false);
      return true;
    }
    // Its release fence has signaled: the copy needs no acquire wait.
    wait_acquire = false;
  }
  for (; !free_output_;) {
    if (StopRequested() || device_->IsLost() ||
        device_->zerofg_teardown_idle()) {
      Abandon(request);
      return false;
    }
    const VkResult acquire_result = dfn.vkAcquireNextImageKHR(
        device, swapchain_, kAcquireTimeoutNs, context.acquire_semaphore,
        VK_NULL_HANDLE, &image_index);
    if (acquire_result == VK_SUCCESS || acquire_result == VK_SUBOPTIMAL_KHR) {
      if (acquire_result == VK_SUBOPTIMAL_KHR) {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        ++counters_.suboptimal;
      }
      break;
    }
    if (acquire_result == VK_TIMEOUT || acquire_result == VK_NOT_READY) {
      {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        ++counters_.acquire_timeouts;
      }
      PollCopyCompletions();
      MaybePollTimings(false);
      continue;
    }
    if (acquire_result == VK_ERROR_OUT_OF_DATE_KHR ||
        acquire_result == VK_ERROR_SURFACE_LOST_KHR) {
      MarkSurfaceOutdated(int32_t(acquire_result));
      Abandon(request);
      return false;
    }
    if (acquire_result == VK_ERROR_DEVICE_LOST) {
      device_->SetLost();
      Fail(Failure::kDeviceLost, int32_t(acquire_result));
    } else {
      Fail(Failure::kAcquire, int32_t(acquire_result));
    }
    Abandon(request);
    return false;
  }
  const uint64_t acquire_block_ns =
      EgressMonotonicTimeNs() - acquire_begin_ns;
  if (image_index >= images_.size()) {
    context.acquire_dirty = true;
    Fail(Failure::kAcquire, 0);
    Abandon(request);
    return false;
  }

  // FinalOutput -> swapchain image. The FinalOutput is already in
  // TRANSFER_SRC_OPTIMAL (the Post's last barrier); the Post timeline wait
  // below makes its writes visible to this copy.
  const auto record_failed = [&]() {
    context.acquire_dirty = true;
    Fail(Failure::kRecord, 0);
    Abandon(request);
    return false;
  };
  if (dfn.vkResetCommandPool(device, context.command_pool, 0) != VK_SUCCESS) {
    return record_failed();
  }
  VkCommandBufferBeginInfo begin_info = {
      VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (dfn.vkBeginCommandBuffer(context.command_buffer, &begin_info) !=
      VK_SUCCESS) {
    return record_failed();
  }
  VkImageMemoryBarrier2 image_barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  image_barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
  image_barrier.srcAccessMask = VK_ACCESS_2_NONE;
  image_barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
  image_barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  // The whole image is overwritten, so its previous contents are discarded.
  image_barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  image_barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  image_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  image_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  image_barrier.image = images_[image_index];
  image_barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  image_barrier.subresourceRange.levelCount = 1;
  image_barrier.subresourceRange.layerCount = 1;
  VkDependencyInfo dependency = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  dependency.imageMemoryBarrierCount = 1;
  dependency.pImageMemoryBarriers = &image_barrier;
  device_->vkCmdPipelineBarrier2()(context.command_buffer, &dependency);
  VkImageCopy region = {};
  region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.srcSubresource.layerCount = 1;
  region.dstSubresource = region.srcSubresource;
  region.extent = {extent_.width, extent_.height, 1};
  dfn.vkCmdCopyImage(context.command_buffer, request.image,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     images_[image_index],
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  image_barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
  image_barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  image_barrier.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
  image_barrier.dstAccessMask = VK_ACCESS_2_NONE;
  image_barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  image_barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  device_->vkCmdPipelineBarrier2()(context.command_buffer, &dependency);
  if (dfn.vkEndCommandBuffer(context.command_buffer) != VK_SUCCESS) {
    return record_failed();
  }

  VkSemaphore wait_semaphores[2] = {};
  VkPipelineStageFlags wait_stages[2] = {};
  uint64_t wait_values[2] = {};
  uint32_t wait_count = 0;
  if (wait_acquire) {
    wait_semaphores[wait_count] = context.acquire_semaphore;
    wait_stages[wait_count] = VK_PIPELINE_STAGE_TRANSFER_BIT;
    wait_values[wait_count] = 0;
    ++wait_count;
  }
  if (request.post_semaphore != VK_NULL_HANDLE) {
    wait_semaphores[wait_count] = request.post_semaphore;
    wait_stages[wait_count] = VK_PIPELINE_STAGE_TRANSFER_BIT;
    wait_values[wait_count] = request.post_value;
    ++wait_count;
  }
  const VkSemaphore signal_semaphores[2] = {render_done_[image_index],
                                            context.copy_done_semaphore};
  VkTimelineSemaphoreSubmitInfo timeline_info = {
      VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
  timeline_info.waitSemaphoreValueCount = wait_count;
  timeline_info.pWaitSemaphoreValues = wait_values;
#if XE_PLATFORM_APPLE
  // render_done is binary (its value is ignored); copy_done is a timeline.
  const uint64_t signal_values[2] = {0, context.copy_done_value + 1};
  timeline_info.signalSemaphoreValueCount = 2;
  timeline_info.pSignalSemaphoreValues = signal_values;
#endif
  VkSubmitInfo submit_info = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit_info.pNext = &timeline_info;
  submit_info.waitSemaphoreCount = wait_count;
  submit_info.pWaitSemaphores = wait_semaphores;
  submit_info.pWaitDstStageMask = wait_stages;
  submit_info.commandBufferCount = 1;
  submit_info.pCommandBuffers = &context.command_buffer;
  submit_info.signalSemaphoreCount = 2;
  submit_info.pSignalSemaphores = signal_semaphores;

  bool presented = false;
  uint64_t present_call_ns = 0;
  uint64_t present_ns = 0;
  bool keep_serving = true;
#if !XE_PLATFORM_APPLE
  int copy_done_fd = -1;
#endif
  uint64_t submit_ns = 0;
  {
    const VulkanDevice::Queue::Acquisition queue =
        device_->AcquireQueue(queue_family_, queue_index_);
    if (device_->zerofg_teardown_idle()) {
      // Device B is already idle for teardown: no new work may enter it. The
      // acquired image stays with the swapchain until its destruction.
      context.acquire_dirty = true;
      Abandon(request);
      return false;
    }
    const VkResult submit_result =
        dfn.vkQueueSubmit(queue.queue(), 1, &submit_info, VK_NULL_HANDLE);
    if (submit_result != VK_SUCCESS) {
      context.acquire_dirty = true;
      if (submit_result == VK_ERROR_DEVICE_LOST) {
        device_->SetLost();
        Fail(Failure::kDeviceLost, int32_t(submit_result));
      } else {
        Fail(Failure::kSubmit, int32_t(submit_result));
      }
      Abandon(request);
      return false;
    }
    submit_ns = EgressMonotonicTimeNs();
#if XE_PLATFORM_APPLE
    ++context.copy_done_value;
    context.in_flight = true;
    context.sequence_id = request.sequence_id;
    context.submit_ns = submit_ns;
    context.copy_done_fd = -1;
#else
    VkSemaphoreGetFdInfoKHR fd_info = {
        VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR};
    fd_info.semaphore = context.copy_done_semaphore;
    fd_info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    const VkResult export_result =
        device_->vkGetSemaphoreFdKHR()(device, &fd_info, &copy_done_fd);
    context.in_flight = true;
    context.sequence_id = request.sequence_id;
    context.submit_ns = submit_ns;
    if (export_result != VK_SUCCESS) {
      // The copy runs, but nothing can prove its end: the FinalOutput stays
      // owned until teardown idles the queue.
      copy_done_fd = -1;
      context.copy_done_fd = -2;
      Fail(Failure::kCopyFenceExport, int32_t(export_result));
      keep_serving = false;
    } else {
      // -1 is a valid already-signaled sync_file.
      context.copy_done_fd = copy_done_fd;
    }
#endif
    VkPresentTimeGOOGLE present_time = {};
    present_time.presentID = uint32_t(request.sequence_id);
    // The Apocalypse Guard may raise it; request.desired_present_ns stays the
    // target-vs-actual telemetry reference.
    present_time.desiredPresentTime =
        apocalypse_guard_ ? ShapeDesiredPresent(request, EgressMonotonicTimeNs())
                          : request.desired_present_ns;
    context.assigned_vsync_ns = 0;
    last_quantize_tight_only_ = false;
    if (vsync_quantizer_) {
      const uint64_t shadow_previous_slot_ns = vsync_last_slot_ns_;
      const uint64_t shadow_offset_before = vsync_offset_periods_;
      const uint64_t shadow_target_ns = present_time.desiredPresentTime;
      present_time.desiredPresentTime =
          QuantizeToVsync(present_time.desiredPresentTime,
                          EgressMonotonicTimeNs(), context.assigned_vsync_ns);
      if (request.synthetic && context.assigned_vsync_ns) {
        Request judged = request;
        judged.desired_present_ns = shadow_target_ns;
        ShadowReserve(judged, shadow_previous_slot_ns, shadow_offset_before,
                      context.assigned_vsync_ns);
      }
    }
#if XE_PLATFORM_APPLE
    // Every target above is on steady_clock. Unconverted, a present after any
    // sleep is held by Core Animation for that long and its image never
    // returns to the swapchain.
    present_time.desiredPresentTime = ToDisplayClockNs(
        std::min<uint64_t>(present_time.desiredPresentTime,
                           EgressMonotonicTimeNs() + kPresentLeadMaxNs),
        DisplayClockLagNs());
#endif
    VkPresentTimesInfoGOOGLE present_times = {
        VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE};
    present_times.swapchainCount = 1;
    present_times.pTimes = &present_time;
    VkPresentInfoKHR present_info = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present_info.pNext = timing_available_ ? &present_times : nullptr;
    present_info.waitSemaphoreCount = 1;
    present_info.pWaitSemaphores = &render_done_[image_index];
    present_info.swapchainCount = 1;
    present_info.pSwapchains = &swapchain_;
    present_info.pImageIndices = &image_index;
    present_call_ns = EgressMonotonicTimeNs();
    const VkResult present_result =
        dfn.vkQueuePresentKHR(queue.queue(), &present_info);
    present_ns = EgressMonotonicTimeNs();
    if (present_result == VK_SUCCESS ||
        present_result == VK_SUBOPTIMAL_KHR) {
      presented = true;
      xe::RecordHostPresentSubmission();
      if (present_result == VK_SUBOPTIMAL_KHR) {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        ++counters_.suboptimal;
      }
    } else if (present_result == VK_ERROR_OUT_OF_DATE_KHR ||
               present_result == VK_ERROR_SURFACE_LOST_KHR) {
      MarkSurfaceOutdated(int32_t(present_result));
      keep_serving = false;
    } else if (present_result == VK_ERROR_DEVICE_LOST) {
      device_->SetLost();
      Fail(Failure::kDeviceLost, int32_t(present_result));
      keep_serving = false;
    } else {
      Fail(Failure::kPresent, int32_t(present_result));
      keep_serving = false;
    }
  }
  context.presented = presented;
  if (free_output_ && present_call_ns && present_ns >= present_call_ns) {
    ObservePresentCall(present_call_ns, present_ns, probe);
  }
  if (presented) {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    if (!latency_window_start_ns_) {
      latency_window_start_ns_ = EgressMonotonicTimeNs();
      latency_mode_ = request.latency_mode;
      latency_generation_ = request.latency_generation;
    }
    if (latency_mode_ != request.latency_mode ||
        latency_generation_ != request.latency_generation) {
      ++latency_batch_.invalid;
    }
    if (request.synthetic) {
      ++shadow_synthetics_presented_;
    } else {
      ++shadow_reals_presented_;
      shadow_need_p50_ns_ = request.d_need_p50_ns;
      shadow_need_p95_ns_ = request.d_need_p95_ns;
      shadow_need_samples_ = request.d_need_samples;
      shadow_margin_ns_ = request.d_margin_ns;
      shadow_snaps_ = request.vsync_snaps;
      shadow_snaps_skipped_ = request.vsync_snaps_skipped;
    }
    if (request.operated_depth_ns) {
      shadow_depth_ns_ = request.operated_depth_ns;
    }
    TimingRecord& record = timing_records_[timing_record_next_];
    if (timing_available_ && record.used && !record.resolved) {
      // Android keeps a short timing history; a record overwritten before
      // its timing came back is counted, never invented.
      ++counters_.timings_missing;
      if (!record.synthetic) {
        ++latency_batch_.real_missing;
      }
    }
    record.used = true;
    record.resolved = false;
    record.present_id = uint32_t(request.sequence_id);
    record.sequence_id = request.sequence_id;
    record.synthetic = request.synthetic;
    record.source_id = request.source_id;
    record.issue_time_ns = request.issue_time_ns;
    record.desired_ns = request.desired_present_ns;
    record.present_ns = present_ns;
    record.ready_ns = 0;
    record.assigned_vsync_ns = context.assigned_vsync_ns;
    record.tight_only = last_quantize_tight_only_;
    if (request.desired_present_ns) {
      present_call_vs_desired_ns_.Add(BiasSigned(
          int64_t(present_call_ns) - int64_t(request.desired_present_ns)));
    }
    present_call_ns_.Add(present_ns - present_call_ns);
    timing_record_next_ = (timing_record_next_ + 1) % timing_records_.size();
    ++counters_.presents;
    if (request.synthetic) {
      ++counters_.presents_synthetic;
    }
    acquire_block_ns_.Add(acquire_block_ns);
  }
  return keep_serving;
#else
  return false;
#endif
}

// GPU guard: never show two outputs less than one 60 Hz
// period apart on the panel, while the panel itself stays at its maximum.
//
// When. Eligible only while the pacing plans at most 60 outputs per second
// (its output quantum is at least one 60 Hz period) and the panel runs above
// 60 Hz: above that the cap would only cut planned outputs. Eligible is not
// enough. At a healthy 60 planned outputs per second the cap has no spare
// capacity (bundle 144226: a burst's lag drained 0.05 ms per output), so the
// shaper starts off and latches on only once the egress observes the
// pathology it exists for (ObserveLatchArrival). Once latched it stays on
// until this egress stops: the shaper removes the very bursts and gaps the
// detector reads, so the detector has no authority after it acts. The pacing
// only authorizes, through the quantum; nothing feeds back to it.
//
// How. desiredPresentTime is a not-before in the display domain: the
// compositor holds the buffer until the first vertical blank after it. An
// output handed over now reaches the panel only about one natural latency
// later (FIFO plus compositor), so the spacing runs from each output's
// expected display, not from its desired time:
//   latest(n)      = max(desired(n) + refresh, call(n) + natural latency)
//   desired(n + 1) >= latest(n) + (vblanks - 1) * refresh
// with vblanks the vertical blanks in one 60 Hz period (2 at 120 Hz). The
// natural latency is fixed at 2.25 refresh cycles, its measured p90 at
// 120 Hz (bundle 141237), and is never learned: the only presents that
// sample it while the shaper binds are the ones it let through, and those
// queue behind the outputs it holds, so a learned value grows with the
// backlog the shaper itself created and runs away. An output that arrives
// after its floor keeps its own desired time and is never held, and the next
// one plans from it: no debt carries over.
//
// No actuator bound. While latched the shaper trades latency for spacing: in
// saturation it added 30-45 ms (bundle 152553). Bounded to one 60 Hz period
// from the present call it lost nearly all the smoothing there (bundle
// 161507: overtaken ~87 per window, against ~2 unbounded and ~110 without the
// shaper), because a saturated output already takes 31-37 ms to reach the
// panel. It acts only once the latch is on.
uint64_t ZeroFGMainSurfaceEgress::ShapeDesiredPresent(const Request& request,
                                                      uint64_t now_ns) {
  const uint64_t original_ns = request.desired_present_ns;
  std::lock_guard<std::mutex> lock(stats_mutex_);
  const uint64_t refresh_ns = counters_.refresh_cycle_now_ns;
  // 5% under one 60 Hz period absorbs the panel's real refresh (8.31 ms is
  // still 2 vertical blanks) and a Source period measured a little short.
  const uint64_t spacing_floor_ns = kShaperSpacingNs - kShaperSpacingNs / 20;
  const uint64_t vblanks =
      refresh_ns ? (spacing_floor_ns + refresh_ns - 1) / refresh_ns : 0;
  if (vblanks < 2 || request.output_quantum_ns < spacing_floor_ns) {
    shaper_latest_display_ns_ = 0;
    ResetLatchWindow();
    return original_ns;
  }
  if (!counters_.apocalypse_latched) {
    ObserveLatchArrival(request.apply_time_ns, refresh_ns);
    if (!counters_.apocalypse_latched) {
      shaper_latest_display_ns_ = 0;
      return original_ns;
    }
  }
  const uint64_t latency_ns = 2 * refresh_ns + refresh_ns / 4;
  uint64_t desired_ns = original_ns;
  if (shaper_latest_display_ns_) {
    const uint64_t floor_ns =
        shaper_latest_display_ns_ + (vblanks - 1) * refresh_ns;
    const uint64_t unshaped_ns = std::max(original_ns, now_ns);
    if (floor_ns > unshaped_ns) {
      desired_ns = floor_ns;
      ++counters_.shaper_raised;
      shaper_push_ns_.Add(floor_ns - unshaped_ns);
    }
  }
  shaper_latest_display_ns_ =
      std::max(desired_ns + refresh_ns, now_ns + latency_ns);
  return desired_ns;
}

void ZeroFGMainSurfaceEgress::ResetLatchWindow() {
  latch_window_begin_ns_ = 0;
  latch_window_arrivals_ = 0;
  latch_degraded_streak_ = 0;
  latch_interval_count_ = 0;
}

// The shaper's degradation detector, fed while it is eligible and not yet
// latched, so every interval it reads is the output as shown without the
// shaper. Request arrivals (the presenter's apply times) open consecutive
// windows of at least 1 s; the actual intervals come from the presentation
// timings seen meanwhile. A window is degraded when all of these hold:
//   - at least 30 arrivals per second: still running (a loading pause is not
//     this pathology). No ceiling: in bundle 155221 the display collapsed
//     (overtaken about a third of presents, interval p90 42-91 ms) for ~40 s
//     while arrivals held 56-61/s; the frames arrived and showed as gaps and
//     bursts;
//   - at least one interval of at most 1.5 vblanks: a burst on the panel;
//   - an interval p90 of at least 3.5 vblanks: 4-vblank gaps (33 ms at 120 Hz);
//   - at least 20 intervals to judge;
//   - the GPU at least 97% busy (VulkanDevice::QueryGpuBusyPermille; KGSL's
//     last ~1 s on Adreno): the plant really hit its ceiling. The latch is one
//     way and costs 30-45 ms while on, so a transient in healthy play must
//     not trip it. The temporal pathology alone latched ~33 s into healthy
//     play at GPU 76-80% (bundle 161507); no healthy phase reached 97% (0 of
//     40 s in each of bundles 152553, 155221, 161507 and 164403), and every
//     saturation latch had 97-99%. A device without the reading never
//     confirms. GPU load decides nothing else.
// kLatchWindows consecutive confirmed windows latch the shaper on. A single
// window would not do: bundle 144226 had isolated 1 s output dips (53.8, 50.2
// and 48.8/s at 20, 41 and 53 s) during its healthy phase.
void ZeroFGMainSurfaceEgress::ObserveLatchArrival(uint64_t arrival_ns,
                                                  uint64_t refresh_ns) {
  if (!latch_window_begin_ns_ || arrival_ns < latch_window_begin_ns_) {
    latch_window_begin_ns_ = arrival_ns;
    latch_window_arrivals_ = 1;
    latch_interval_count_ = 0;
    return;
  }
  const uint64_t duration_ns = arrival_ns - latch_window_begin_ns_;
  if (duration_ns < kLatchWindowNs) {
    ++latch_window_arrivals_;
    return;
  }
  const uint64_t rate_mfps =
      uint64_t(latch_window_arrivals_) * 1000000000000ull / duration_ns;
  const uint32_t count = latch_interval_count_;
  std::array<uint64_t, kLatchIntervalCapacity> sorted = latch_intervals_ns_;
  std::sort(sorted.begin(), sorted.begin() + count);
  uint32_t bursts = 0;
  while (bursts < count && 2 * sorted[bursts] <= 3 * refresh_ns) {
    ++bursts;
  }
  const uint64_t gap_p90_ns =
      count ? sorted[std::min<size_t>(count - 1,
                                      (size_t(count - 1) * 90 + 99) / 100)]
            : 0;
  const bool pathology =
      count >= kLatchMinIntervals && rate_mfps >= kLatchRateFloorMfps &&
      bursts && 2 * gap_p90_ns >= 7 * refresh_ns;
  const std::optional<uint32_t> gpu_busy_permille =
      device_->QueryGpuBusyPermille();
  counters_.gpu_busy_permille =
      gpu_busy_permille ? int32_t(*gpu_busy_permille) : -1;
  if (!gpu_busy_permille && !gpu_busy_unavailable_logged_) {
    gpu_busy_unavailable_logged_ = true;
    XELOGW(
        "ZeroFGMainSurface apocalypse_guard gpu_busy unavailable: saturation "
        "cannot be confirmed, so the guard never latches");
  }
  const bool confirmed = pathology && gpu_busy_permille &&
                         *gpu_busy_permille >= kLatchGpuBusyPermille;
  ++counters_.latch_windows_evaluated;
  if (pathology) {
    ++counters_.latch_windows_pathology;
  }
  if (confirmed) {
    ++counters_.latch_windows_confirmed;
    ++latch_degraded_streak_;
  } else {
    latch_degraded_streak_ = 0;
  }
  if (latch_degraded_streak_ >= kLatchWindows) {
    counters_.apocalypse_latched = true;
    XELOGI(
        "ZeroFGMainSurface apocalypse_latched windows={} arrivals_mfps={} "
        "bursts={} interval_p90_us={} intervals={} gpu_busy_pm={} "
        "refresh_us={}",
        latch_degraded_streak_, rate_mfps, bursts, gap_p90_ns / 1000, count,
        counters_.gpu_busy_permille, refresh_ns / 1000);
    ResetLatchWindow();
    return;
  }
  latch_window_begin_ns_ = arrival_ns;
  latch_window_arrivals_ = 1;
  latch_interval_count_ = 0;
}

ZeroFGMainSurfaceEgress::FreeImage ZeroFGMainSurfaceEgress::TryTakeFreeImage(
    uint32_t& image_index) {
  const VulkanDevice::Functions& dfn = device_->functions();
  const VkDevice device = device_->device();
  if (image_fence_ == VK_NULL_HANDLE) {
    VkFenceCreateInfo fence_info = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (dfn.vkCreateFence(device, &fence_info, nullptr, &image_fence_) !=
        VK_SUCCESS) {
      image_fence_ = VK_NULL_HANDLE;
      Fail(Failure::kResourceCreate, 0);
      return FreeImage::kStop;
    }
  }
  if (held_image_ == UINT32_MAX) {
    // Android hands out the next buffer at once, with a release fence that
    // signals when the compositor lets it go; the fence, not this call, says
    // whether it is free.
    uint32_t index = 0;
    const VkResult acquire_result = dfn.vkAcquireNextImageKHR(
        device, swapchain_, kAcquireTimeoutNs, VK_NULL_HANDLE, image_fence_,
        &index);
    if (acquire_result == VK_SUCCESS || acquire_result == VK_SUBOPTIMAL_KHR) {
      if (acquire_result == VK_SUBOPTIMAL_KHR) {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        ++counters_.suboptimal;
      }
      if (index >= images_.size()) {
        Fail(Failure::kAcquire, 0);
        return FreeImage::kStop;
      }
      held_image_ = index;
    } else if (acquire_result == VK_TIMEOUT ||
               acquire_result == VK_NOT_READY) {
      std::lock_guard<std::mutex> lock(stats_mutex_);
      ++counters_.acquire_timeouts;
      return FreeImage::kBusy;
    } else if (acquire_result == VK_ERROR_OUT_OF_DATE_KHR ||
               acquire_result == VK_ERROR_SURFACE_LOST_KHR) {
      MarkSurfaceOutdated(int32_t(acquire_result));
      return FreeImage::kStop;
    } else if (acquire_result == VK_ERROR_DEVICE_LOST) {
      device_->SetLost();
      Fail(Failure::kDeviceLost, int32_t(acquire_result));
      return FreeImage::kStop;
    } else {
      Fail(Failure::kAcquire, int32_t(acquire_result));
      return FreeImage::kStop;
    }
  }
  const VkResult fence_status = dfn.vkGetFenceStatus(device, image_fence_);
  if (fence_status == VK_NOT_READY) {
    return FreeImage::kBusy;
  }
  if (fence_status != VK_SUCCESS) {
    if (fence_status == VK_ERROR_DEVICE_LOST) {
      device_->SetLost();
      Fail(Failure::kDeviceLost, int32_t(fence_status));
    } else {
      Fail(Failure::kAcquire, int32_t(fence_status));
    }
    return FreeImage::kStop;
  }
  dfn.vkResetFences(device, 1, &image_fence_);
  image_index = held_image_;
  held_image_ = UINT32_MAX;
  return FreeImage::kFree;
}

bool ZeroFGMainSurfaceEgress::PaceFreePresent(Request& request,
                                              bool& probe) {
  probe = false;
  if (!limiter_period_ns_) {
    return true;
  }
  const uint64_t start_ns = EgressMonotonicTimeNs();
  if (start_ns >= limiter_last_sleep_ns_ + kLimiterProbeNs &&
      start_ns >= limiter_last_probe_ns_ + kLimiterProbeNs &&
      start_ns < last_present_return_ns_ + limiter_period_ns_ / 2) {
    // No present has slept for a while: this one skips the grid, less than
    // half a period after the last present, where a limiter still in place
    // must hold it. If it does not sleep, the limiter is gone.
    probe = true;
    limiter_last_probe_ns_ = start_ns;
    return true;
  }
  if (start_ns > limiter_anchor_ns_) {
    // A grid point that just passed unused (in its first half period): now.
    const uint64_t passed_ns =
        limiter_anchor_ns_ + (start_ns - limiter_anchor_ns_) /
                                 limiter_period_ns_ * limiter_period_ns_;
    if (passed_ns > limiter_last_slot_ns_ &&
        start_ns - passed_ns < limiter_period_ns_ / 2) {
      limiter_last_slot_ns_ = passed_ns;
      return true;
    }
  }
  // The next grid point after the anchor that is not yet used.
  const uint64_t base_ns = std::max(start_ns, limiter_last_slot_ns_ + 1);
  uint64_t slot_ns = limiter_anchor_ns_;
  if (base_ns > limiter_anchor_ns_) {
    slot_ns += (base_ns - limiter_anchor_ns_ + limiter_period_ns_ - 1) /
               limiter_period_ns_ * limiter_period_ns_;
  }
  limiter_last_slot_ns_ = slot_ns;
  const uint64_t due_ns = slot_ns + kLimiterMarginNs;
  for (;;) {
    const uint64_t now_ns = EgressMonotonicTimeNs();
    if (now_ns >= due_ns) {
      return true;
    }
    PollCopyCompletions();
    MaybePollTimings(false);
    std::array<Request, kMaxSlots> superseded = {};
    uint32_t superseded_count = 0;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      if (stop_requested_) {
        return false;
      }
      condition_.wait_for(
          lock,
          std::chrono::nanoseconds(std::min<uint64_t>(due_ns - now_ns,
                                                      1000000ull)),
          [this] { return stop_requested_ || ring_count_ != 0; });
      if (stop_requested_) {
        return false;
      }
      while (ring_count_ && superseded_count < superseded.size()) {
        superseded[superseded_count++] = request;
        request = ring_[ring_head_];
        ring_head_ = (ring_head_ + 1) % slot_count_;
        --ring_count_;
      }
    }
    for (uint32_t i = 0; i < superseded_count; ++i) {
      DropUnpresented(superseded[i], true);
    }
  }
}

void ZeroFGMainSurfaceEgress::ObservePresentCall(uint64_t call_ns,
                                                 uint64_t return_ns,
                                                 bool probe) {
  const uint64_t slept_ns = return_ns - call_ns;
  const uint64_t since_ns = last_present_return_ns_ &&
                                    return_ns > last_present_return_ns_
                                ? return_ns - last_present_return_ns_
                                : 0;
  last_present_return_ns_ = return_ns;
  uint64_t refresh_ns = 0;
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    refresh_ns = counters_.refresh_cycle_now_ns;
  }
  if (!limiter_period_ns_) {
    if (slept_ns >= kLimiterBlockedNs && since_ns && since_ns < 100000000ull) {
      limiter_samples_ns_[limiter_block_streak_++] = since_ns;
      if (limiter_block_streak_ >= kLimiterEngageStreak) {
        limiter_block_streak_ = 0;
        // The shortest interval: the others are whole multiples of it.
        const uint64_t period_ns = *std::min_element(
            limiter_samples_ns_.begin(), limiter_samples_ns_.end());
        if (refresh_ns && period_ns * 10 < refresh_ns * 11) {
          return;  // The panel's own rate: no limiter.
        }
        // A limiter releases on its grid: every interval is a whole number of
        // periods. A present held by GPU back-pressure returns anywhere.
        bool on_grid = period_ns != 0;
        for (const uint64_t sample_ns : limiter_samples_ns_) {
          const uint64_t whole = (sample_ns + period_ns / 2) / period_ns;
          const uint64_t grid_ns = whole * period_ns;
          const uint64_t error_ns =
              sample_ns > grid_ns ? sample_ns - grid_ns : grid_ns - sample_ns;
          if (error_ns * kLimiterGridTolerance > period_ns) {
            on_grid = false;
          }
        }
        static_assert(kLimiterEngageStreak == 4, "the logs print four");
        if (!on_grid) {
          {
            std::lock_guard<std::mutex> lock(stats_mutex_);
            ++counters_.present_limiter_rejected;
          }
          XELOGI(
              "ZeroFGMainSurface present_limiter rejected (off grid) "
              "intervals_us={}/{}/{}/{} blocked_present_us={} refresh_us={}",
              limiter_samples_ns_[0] / 1000, limiter_samples_ns_[1] / 1000,
              limiter_samples_ns_[2] / 1000, limiter_samples_ns_[3] / 1000,
              slept_ns / 1000, refresh_ns / 1000);
          return;
        }
        limiter_period_ns_ = period_ns;
        limiter_anchor_ns_ = return_ns;
        limiter_last_slot_ns_ = return_ns;
        limiter_last_sleep_ns_ = return_ns;
        limiter_last_probe_ns_ = return_ns;
        limiter_sleep_streak_ = 0;
        {
          std::lock_guard<std::mutex> lock(stats_mutex_);
          counters_.present_limiter_ns = limiter_period_ns_;
          ++counters_.present_limiter_engaged;
        }
        XELOGI(
            "ZeroFGMainSurface present_limiter engaged period_us={} "
            "intervals_us={}/{}/{}/{} blocked_present_us={} refresh_us={}",
            limiter_period_ns_ / 1000, limiter_samples_ns_[0] / 1000,
            limiter_samples_ns_[1] / 1000, limiter_samples_ns_[2] / 1000,
            limiter_samples_ns_[3] / 1000, slept_ns / 1000,
            refresh_ns / 1000);
      }
    } else {
      limiter_block_streak_ = 0;
    }
    return;
  }
  bool cleared = false;
  if (slept_ns >= kLimiterEarlyNs) {
    // Released on a grid point: re-anchor there (never refine the period).
    limiter_anchor_ns_ = return_ns;
    limiter_last_slot_ns_ = return_ns;
    limiter_last_sleep_ns_ = return_ns;
    if (++limiter_sleep_streak_ >= kLimiterResleepStreak) {
      // Every paced present sleeps: the grid changed. Learn it again.
      cleared = true;
    }
  } else {
    limiter_sleep_streak_ = 0;
    if (probe) {
      // Off the grid and not held: the limiter is gone.
      cleared = true;
    }
  }
  if (refresh_ns && limiter_period_ns_ * 10 < refresh_ns * 11) {
    cleared = true;
  }
  if (cleared) {
    limiter_period_ns_ = 0;
    limiter_block_streak_ = 0;
    limiter_sleep_streak_ = 0;
  }
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    counters_.present_limiter_ns = limiter_period_ns_;
    if (cleared) {
      ++counters_.present_limiter_cleared;
    }
  }
  if (cleared) {
    XELOGI("ZeroFGMainSurface present_limiter cleared probe={} refresh_us={}",
           probe, refresh_ns / 1000);
  }
}

uint64_t ZeroFGMainSurfaceEgress::QuantizeToVsync(uint64_t target_ns,
                                                 uint64_t now_ns,
                                                 uint64_t& assigned_ns) {
  assigned_ns = 0;
  last_quantize_tight_only_ = false;
  uint64_t period_ns = 0;
  uint64_t copy_ns = 0;
  uint64_t copy_tail_ns = 0;
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    period_ns = counters_.refresh_cycle_now_ns;
    if (copy_residence_ns_.count()) {
      copy_ns = copy_residence_ns_.Quantile(50, 100);
      copy_tail_ns = copy_residence_ns_.Quantile(90, 100);
    }
  }
  if (!period_ns || !vsync_anchor_ns_) {
    return target_ns;
  }
  if (vsync_lattice_period_ns_ &&
      (period_ns > vsync_lattice_period_ns_
           ? period_ns - vsync_lattice_period_ns_
           : vsync_lattice_period_ns_ - period_ns) *
              8 >
          vsync_lattice_period_ns_) {
    // The display changed mode (the same 1/8 test as refresh_mode_changes):
    // an offset of k refreshes and a last slot on the old lattice are not
    // phases of the new one. Start over; an unreachable slot moves forward
    // again on the first present.
    vsync_offset_periods_ = 0;
    vsync_last_slot_ns_ = 0;
  }
  vsync_lattice_period_ns_ = period_ns;
  const uint64_t anchor_ns = vsync_anchor_ns_;
  // The first vsync of the lattice at or after t.
  const auto vsync_at_or_after = [anchor_ns, period_ns](uint64_t t) {
    if (t <= anchor_ns) {
      return anchor_ns - (anchor_ns - t) / period_ns * period_ns;
    }
    return anchor_ns + (t - anchor_ns + period_ns - 1) / period_ns * period_ns;
  };
  // The first vsync this output's copy can still make: the copy's median, one
  // refresh and a margin. zerofg_vsync_tight_reach (optional, off by default)
  // takes two deadlines instead of their sum: the present queued one refresh
  // plus 2 ms ahead (the compositor's lead: SF duration 10.33 ms at 120 Hz)
  // and the copy finished 1.5 ms ahead (an unsignaled latch,
  // debug.sf.auto_latch_unsignaled=1, holds while our layer updates alone).
  // It helps only a slow copy (one queue, the copy behind Generation): no
  // gain was measured on PPSSPP or ARMSX2 (late presents 0-3 %), and in
  // XenDroid 6-14 % of the presents only it placed came back late. Past
  // kTightReachLatePermille late among those, the sum comes back for the
  // session.
  const bool tight = tight_reach_.load(std::memory_order_relaxed);
  const uint64_t sum_reach_ns =
      vsync_at_or_after(now_ns + copy_ns + period_ns + kVsyncLatchMarginNs);
  const uint64_t reach_ns =
      tight ? vsync_at_or_after(now_ns +
                                std::max(period_ns + kCompositorLeadExtraNs,
                                         copy_tail_ns) +
                                kVsyncLatchMarginNs)
            : sum_reach_ns;
  // The grid for the presenter's vsync snap (VsyncGrid): the vsync lattice and
  // the lead an output needs from its present call to its first reachable vsync.
  grid_anchor_ns_.store(anchor_ns, std::memory_order_relaxed);
  grid_period_ns_.store(period_ns, std::memory_order_relaxed);
  grid_lead_ns_.store(
      (tight ? std::max(period_ns + kCompositorLeadExtraNs, copy_tail_ns)
             : copy_ns + period_ns) +
          kVsyncLatchMarginNs,
      std::memory_order_relaxed);
  uint64_t slot_ns =
      vsync_at_or_after(target_ns) + vsync_offset_periods_ * period_ns;
  bool reanchored = false;
  bool refused = false;
  bool absorbed = false;
  if (vsync_last_slot_ns_ && slot_ns < vsync_last_slot_ns_ + period_ns / 2) {
    // The previous present has this vsync: the next one, in order.
    slot_ns = vsync_last_slot_ns_ + period_ns;
    refused = true;
  }
  if (slot_ns + period_ns / 2 < reach_ns) {
    // Not reachable: the phase moves forward (future-only) to the first
    // vsync the copy can make, and stays there.
    const uint64_t periods =
        (reach_ns - slot_ns + period_ns / 2) / period_ns;
    vsync_offset_periods_ += periods;
    slot_ns += periods * period_ns;
    reanchored = true;
  } else if (vsync_offset_periods_ && !refused &&
             slot_ns >= period_ns + reach_ns &&
             (!vsync_last_slot_ns_ ||
              slot_ns - period_ns >= vsync_last_slot_ns_ + period_ns)) {
    // The vsync before is free and reachable (the slow beat of the two clocks
    // left a gap): shed one refresh of phase into it.
    --vsync_offset_periods_;
    slot_ns -= period_ns;
    absorbed = true;
  }
  if (slot_ns > now_ns + 8 * period_ns) {
    // A lattice far ahead of now is not a phase any more: start over.
    vsync_offset_periods_ = 0;
    vsync_last_slot_ns_ = 0;
    return target_ns;
  }
  vsync_last_slot_ns_ = slot_ns;
  last_quantize_tight_only_ = tight && slot_ns + period_ns / 2 < sum_reach_ns;
  assigned_ns = slot_ns;
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    ++counters_.vsync_quantized;
    if (reanchored) {
      ++counters_.vsync_phase_reanchor;
    }
    if (refused) {
      ++counters_.vsync_duplicate_refused;
    }
    if (absorbed) {
      ++counters_.vsync_gap_absorbed;
    }
  }
  // Half a refresh before the vsync: the compositor targets exactly this one.
  return slot_ns - period_ns / 2;
}

bool ZeroFGMainSurfaceEgress::RetireBehindSynthetic(const Request& request) {
  // The quantizer's own state, on this thread: the same lattice QuantizeToVsync
  // will place this output on. Not while a limiter paces the presents (the
  // quantizer then is not what decides) or before the lattice is known.
  if (limiter_period_ns_ || limiter_block_streak_ || !vsync_anchor_ns_ ||
      !vsync_last_slot_ns_) {
    vsync_behind_streak_ = 0;
    return false;
  }
  uint64_t period_ns = 0;
  uint64_t copy_ns = 0;
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    period_ns = counters_.refresh_cycle_now_ns;
    if (copy_residence_ns_.count()) {
      copy_ns = copy_residence_ns_.Quantile(50, 100);
    }
  }
  if (!period_ns) {
    vsync_behind_streak_ = 0;
    return false;
  }
  const uint64_t anchor_ns = vsync_anchor_ns_;
  const uint64_t target_ns = request.desired_present_ns;
  const uint64_t at_or_after_ns =
      target_ns <= anchor_ns
          ? anchor_ns - (anchor_ns - target_ns) / period_ns * period_ns
          : anchor_ns +
                (target_ns - anchor_ns + period_ns - 1) / period_ns * period_ns;
  const uint64_t slot_ns = at_or_after_ns + vsync_offset_periods_ * period_ns;
  // Pushed-phase shed (2026-11-27, ARMSX2 at a 30 lock on 60 Hz): a phase the
  // reach pushed stays pushed when every vsync has an output (one output per
  // refresh), since QuantizeToVsync only sheds into a free vsync. The outputs
  // there were ready ~36 ms before their vsync, holding 1-2 vsyncs of
  // latency for nothing. When the output after this Synthetic (its target one
  // quantum later, presented around its target) would reach this Synthetic's
  // vsync under the tight reach, for kVsyncShedStreak outputs in a row, the
  // Synthetic is dropped and the phase sheds one refresh into its vsync.
  if (request.synthetic && vsync_offset_periods_ &&
      tight_reach_.load(std::memory_order_relaxed) && request.output_quantum_ns &&
      slot_ns >= vsync_last_slot_ns_ + period_ns / 2) {
    uint64_t copy_tail_ns = 0;
    {
      std::lock_guard<std::mutex> lock(stats_mutex_);
      if (copy_residence_ns_.count()) {
        copy_tail_ns = copy_residence_ns_.Quantile(90, 100);
      }
    }
    const uint64_t next_present_ns = target_ns + request.output_quantum_ns;
    const uint64_t next_reach_target_ns =
        next_present_ns +
        std::max(period_ns + kCompositorLeadExtraNs, copy_tail_ns) +
        kVsyncLatchMarginNs;
    const uint64_t next_reach_ns =
        next_reach_target_ns <= anchor_ns
            ? anchor_ns - (anchor_ns - next_reach_target_ns) / period_ns * period_ns
            : anchor_ns + (next_reach_target_ns - anchor_ns + period_ns - 1) /
                              period_ns * period_ns;
    if (slot_ns + period_ns / 2 >= next_reach_ns) {
      if (++vsync_shed_streak_ >= kVsyncShedStreak) {
        vsync_shed_streak_ = 0;
        --vsync_offset_periods_;
        std::lock_guard<std::mutex> lock(stats_mutex_);
        ++counters_.vsync_retired;
        return true;
      }
    } else {
      vsync_shed_streak_ = 0;
    }
  } else if (!vsync_offset_periods_) {
    vsync_shed_streak_ = 0;
  }
  // Behind: the vsync this output's tick maps to is the previous present's,
  // or an earlier one; QuantizeToVsync would push it to the next.
  if (slot_ns >= vsync_last_slot_ns_ + period_ns / 2) {
    vsync_behind_streak_ = 0;
    return false;
  }
  ++vsync_behind_streak_;
  const bool pushed = vsync_offset_periods_ != 0;
  if (!request.synthetic || (!pushed && vsync_behind_streak_ < 2)) {
    return false;
  }
  // Only a schedule that is late, not a copy that is: the vsync this output
  // leaves free must be within the next output's reach with a refresh to
  // spare (QuantizeToVsync's sum reach), else the next one would push the
  // phase forward again and the dropped frame would buy nothing.
  const uint64_t now_ns = EgressMonotonicTimeNs();
  const uint64_t reach_target_ns =
      now_ns + copy_ns + period_ns + kVsyncLatchMarginNs;
  const uint64_t reach_ns =
      reach_target_ns <= anchor_ns
          ? anchor_ns - (anchor_ns - reach_target_ns) / period_ns * period_ns
          : anchor_ns + (reach_target_ns - anchor_ns + period_ns - 1) /
                            period_ns * period_ns;
  if (vsync_last_slot_ns_ + period_ns < reach_ns + period_ns) {
    return false;
  }
  if (pushed) {
    --vsync_offset_periods_;
  }
  vsync_behind_streak_ = 0;
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    ++counters_.vsync_retired;
    if (!pushed) {
      ++counters_.vsync_retired_unpushed;
    }
  }
  return true;
}

void ZeroFGMainSurfaceEgress::DropUnpresented(const Request& request,
                                              bool superseded) {
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    if (superseded) {
      ++counters_.free_superseded;
      if (request.synthetic) {
        ++counters_.free_superseded_synthetic;
      }
    } else {
      ++counters_.free_dropped;
      if (request.synthetic) {
        ++counters_.free_dropped_synthetic;
      }
    }
  }
  Completion completion;
  completion.slot = request.slot;
  completion.sequence_id = request.sequence_id;
  completion.copy_done_ns = EgressMonotonicTimeNs();
  completion.presented = false;
  PushCompletion(completion);
}

void ZeroFGMainSurfaceEgress::Abandon(const Request& request) {
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    ++counters_.abandoned;
  }
  Completion completion;
  completion.slot = request.slot;
  completion.sequence_id = request.sequence_id;
  completion.copy_done_ns = 0;
  completion.presented = false;
  // An abandoned request never had a copy submitted, unless the copy context
  // is still in flight, in which case its completion reports it.
  if (request.slot < slot_count_ && contexts_[request.slot].in_flight &&
      contexts_[request.slot].sequence_id == request.sequence_id) {
    return;
  }
  PushCompletion(completion);
}

void ZeroFGMainSurfaceEgress::PollCopyCompletions() {
#if XE_PLATFORM_ANDROID || XE_PLATFORM_APPLE
  for (uint32_t i = 0; i < slot_count_; ++i) {
    CopyContext& context = contexts_[i];
    if (!context.in_flight || context.copy_done_fd == -2) {
      continue;
    }
#if XE_PLATFORM_APPLE
    {
      uint64_t completed = 0;
      if (device_->vkGetSemaphoreCounterValue()(
              device_->device(), context.copy_done_semaphore, &completed) !=
          VK_SUCCESS) {
        // No proof that the copy stopped reading the FinalOutput: keep it
        // owned and fail open rather than recycle it under a live read.
        {
          std::lock_guard<std::mutex> lock(stats_mutex_);
          ++counters_.copy_fence_errors;
        }
        context.copy_done_fd = -2;
        Fail(Failure::kCopyFenceExport, -1);
        continue;
      }
      if (completed < context.copy_done_value) {
        continue;
      }
    }
#else
    if (context.copy_done_fd >= 0) {
      pollfd descriptor = {context.copy_done_fd, POLLIN, 0};
      const int result = poll(&descriptor, 1, 0);
      if (result == 0 || (result < 0 && errno == EINTR)) {
        continue;
      }
      const bool signaled = result > 0 && (descriptor.revents & POLLIN) &&
                            !(descriptor.revents & (POLLERR | POLLNVAL));
      if (!signaled) {
        // No proof that the copy stopped reading the FinalOutput: keep it
        // owned and fail open rather than recycle it under a live read.
        {
          std::lock_guard<std::mutex> lock(stats_mutex_);
          ++counters_.copy_fence_errors;
        }
        context.copy_done_fd = -2;
        Fail(Failure::kCopyFenceExport, result);
        continue;
      }
      close(context.copy_done_fd);
      context.copy_done_fd = -1;
    }
#endif
    context.in_flight = false;
    const uint64_t now_ns = EgressMonotonicTimeNs();
    {
      std::lock_guard<std::mutex> lock(stats_mutex_);
      ++counters_.copies_completed;
      if (context.submit_ns && now_ns >= context.submit_ns) {
        copy_residence_ns_.Add(now_ns - context.submit_ns);
      }
      if (context.assigned_vsync_ns) {
        ready_before_vsync_ns_.Add(BiasSigned(
            int64_t(context.assigned_vsync_ns) - int64_t(now_ns)));
      }
      if (context.presented) {
        // The image is ready for the compositor from here on.
        for (TimingRecord& record : timing_records_) {
          if (record.used && !record.resolved && !record.ready_ns &&
              record.sequence_id == context.sequence_id) {
            record.ready_ns = now_ns;
            if (record.desired_ns) {
              ready_vs_desired_ns_.Add(BiasSigned(
                  int64_t(now_ns) - int64_t(record.desired_ns)));
            }
            break;
          }
        }
      }
    }
    Completion completion;
    completion.slot = i;
    completion.sequence_id = context.sequence_id;
    completion.copy_done_ns = now_ns;
    completion.presented = context.presented;
    PushCompletion(completion);
  }
#endif
}

void ZeroFGMainSurfaceEgress::MaybePollTimings(bool force) {
  const uint64_t now_ns = EgressMonotonicTimeNs();
  // The window partitions observations, not the overlapping SampleWindows in
  // Stats. Raw batches can therefore be pooled without averaging percentiles.
  MaybeLogLatencyBatch(now_ns);
  if (!timing_available_ || swapchain_ == VK_NULL_HANDLE) {
    return;
  }
  if (!force && now_ns < next_timing_poll_ns_) {
    return;
  }
  next_timing_poll_ns_ = now_ns + 4000000ull;
  if (now_ns >= next_refresh_poll_ns_ &&
      device_->vkGetRefreshCycleDurationGOOGLE()) {
    // The display mode can change under us (60 <-> 120): sample it twice a
    // second so the intervals can be read against the live refresh.
    next_refresh_poll_ns_ = now_ns + 500000000ull;
    VkRefreshCycleDurationGOOGLE refresh = {};
    if (device_->vkGetRefreshCycleDurationGOOGLE()(
            device_->device(), swapchain_, &refresh) == VK_SUCCESS &&
        refresh.refreshDuration) {
      std::lock_guard<std::mutex> lock(stats_mutex_);
      const uint64_t previous_ns = counters_.refresh_cycle_now_ns;
      const uint64_t current_ns = refresh.refreshDuration;
      const uint64_t change_ns = current_ns > previous_ns
                                     ? current_ns - previous_ns
                                     : previous_ns - current_ns;
      if (previous_ns && change_ns * 8 > previous_ns) {
        ++counters_.refresh_mode_changes;
      }
      counters_.refresh_cycle_now_ns = current_ns;
    }
  }
  std::array<VkPastPresentationTimingGOOGLE, 16> timings = {};
  uint32_t count = uint32_t(timings.size());
  const VkResult result = device_->vkGetPastPresentationTimingGOOGLE()(
      device_->device(), swapchain_, &count, timings.data());
  const uint64_t timing_observation_ns = EgressMonotonicTimeNs();
  std::lock_guard<std::mutex> lock(stats_mutex_);
  if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
    ++counters_.timing_query_errors;
    if (result == VK_ERROR_DEVICE_LOST) {
      device_->SetLost();
    }
    return;
  }
  count = std::min(count, uint32_t(timings.size()));
#if XE_PLATFORM_APPLE
  // Back onto steady_clock, which every time compared below is on.
  const int64_t display_lag_ns = DisplayClockLagNs();
  for (uint32_t i = 0; i < count; ++i) {
    VkPastPresentationTimingGOOGLE& timing = timings[i];
    timing.desiredPresentTime =
        FromDisplayClockNs(timing.desiredPresentTime, display_lag_ns);
    timing.actualPresentTime =
        FromDisplayClockNs(timing.actualPresentTime, display_lag_ns);
    timing.earliestPresentTime =
        FromDisplayClockNs(timing.earliestPresentTime, display_lag_ns);
  }
#endif
  for (uint32_t i = 0; i < count; ++i) {
    const VkPastPresentationTimingGOOGLE& timing = timings[i];
    TimingRecord* record = nullptr;
    for (size_t offset = 1; offset <= timing_records_.size(); ++offset) {
      TimingRecord& candidate =
          timing_records_[(timing_record_next_ + timing_records_.size() -
                           offset) %
                          timing_records_.size()];
      if (candidate.used && !candidate.resolved &&
          candidate.present_id == timing.presentID) {
        record = &candidate;
        break;
      }
    }
    if (!record) {
      ++counters_.timings_unmatched;
      continue;
    }
    record->resolved = true;
    ++counters_.timings_returned;
    // What reached the display (xe::RecordHostPresentDisplayed): a real scanout
    // time, and a refresh of its own.
    if (timing.actualPresentTime && timing.actualPresentTime != UINT64_MAX &&
        timing.actualPresentTime != last_displayed_actual_ns_) {
      last_displayed_actual_ns_ = timing.actualPresentTime;
      xe::RecordHostPresentDisplayed();
    }
    // Android reports timings in present order and discards older entries
    // that are still pending once a later one is ready: those will never be
    // reported, most likely dropped by the compositor.
    for (TimingRecord& older : timing_records_) {
      if (older.used && !older.resolved &&
          int32_t(older.present_id - timing.presentID) < 0) {
        older.resolved = true;
        ++counters_.overtaken;
        if (!older.synthetic) {
          ++latency_batch_.real_overtaken;
        }
      }
    }
    // Observation only: the actual time never moves a target, a floor or
    // the next desired time.
    const uint64_t actual_ns = timing.actualPresentTime;
    if (record->synthetic) {
      ++latency_batch_.synthetic_timed;
    } else {
      ObserveRealLatency(*record, actual_ns, timing_observation_ns);
    }
    present_margin_ns_.Add(BiasSigned(int64_t(timing.presentMargin)));
    if (timing.earliestPresentTime && actual_ns >= timing.earliestPresentTime) {
      const uint64_t earliest_gap_ns = actual_ns - timing.earliestPresentTime;
      earliest_gap_ns_.Add(earliest_gap_ns);
      if (counters_.refresh_cycle_now_ns &&
          earliest_gap_ns * 2 >= counters_.refresh_cycle_now_ns) {
        ++counters_.missed_earliest;
      }
    }
    if (record->ready_ns && actual_ns >= record->ready_ns) {
      ready_to_actual_ns_.Add(actual_ns - record->ready_ns);
    }
    if (record->assigned_vsync_ns && counters_.refresh_cycle_now_ns) {
      const int64_t assigned_ns = int64_t(record->assigned_vsync_ns);
      const bool late = int64_t(actual_ns) >=
                        assigned_ns + int64_t(counters_.refresh_cycle_now_ns / 2);
      const uint64_t queue_before_ns =
          BiasSigned(assigned_ns - int64_t(record->present_ns));
      if (late) {
        ++counters_.vsync_late;
        late_queue_before_vsync_ns_.Add(queue_before_ns);
      } else {
        ++counters_.vsync_hit;
        hit_queue_before_vsync_ns_.Add(queue_before_ns);
      }
      // zerofg_vsync_tight_reach answers only for the presents it placed
      // earlier than the sum would have: counting every late present switched
      // it off in the first 30-40 s of a session, at loads (2026-10-17).
      if (record->tight_only && tight_reach_.load(std::memory_order_relaxed)) {
        ++counters_.vsync_tight_only;
        if (late) {
          ++counters_.vsync_tight_only_late;
          ++tight_reach_window_late_;
        }
        if (++tight_reach_window_presents_ >= kTightReachWindow) {
          if (tight_reach_window_late_ * 1000 >
              kTightReachLatePermille * tight_reach_window_presents_) {
            tight_reach_.store(false, std::memory_order_relaxed);
            counters_.vsync_tight_reach = false;
            XELOGI(
                "ZeroFGMainSurface tight_reach off late={}/{} refresh_us={}",
                tight_reach_window_late_, tight_reach_window_presents_,
                counters_.refresh_cycle_now_ns / 1000);
          }
          tight_reach_window_presents_ = 0;
          tight_reach_window_late_ = 0;
        }
      }
      if (record->ready_ns) {
        const uint64_t ready_before_ns =
            BiasSigned(assigned_ns - int64_t(record->ready_ns));
        (late ? late_ready_before_vsync_ns_ : hit_ready_before_vsync_ns_)
            .Add(ready_before_ns);
      }
    }
    if (actual_ns > last_actual_ns_) {
      if (last_actual_ns_) {
        actual_interval_ns_.Add(actual_ns - last_actual_ns_);
        // The shaper's degradation detector reads the output only while its
        // window is open, i.e. eligible and not latched.
        if (latch_window_begin_ns_ &&
            latch_interval_count_ < kLatchIntervalCapacity) {
          latch_intervals_ns_[latch_interval_count_++] =
              actual_ns - last_actual_ns_;
        }
      }
      last_actual_ns_ = actual_ns;
      vsync_anchor_ns_ = actual_ns;
    }
    if (record->desired_ns) {
      if (actual_ns >= record->desired_ns) {
        desired_to_actual_ns_.Add(actual_ns - record->desired_ns);
      } else {
        ++counters_.actual_early;
      }
    }
  }
}

void ZeroFGMainSurfaceEgress::ObserveRealLatency(const TimingRecord& record,
                                               uint64_t actual_ns,
                                               uint64_t now_ns) {
  ++latency_batch_.real_timed;
  // No publication fallback: Source issue and actual display are the same
  // event boundaries as the native path. A future actual stamp would also
  // indicate an unqualified clock domain or driver timestamp.
  if (!record.source_id || !record.issue_time_ns ||
      actual_ns <= record.issue_time_ns || actual_ns > now_ns) {
    ++latency_batch_.invalid;
    return;
  }
  if (latency_last_source_id_ &&
      (record.source_id <= latency_last_source_id_ ||
       record.issue_time_ns <= latency_last_issue_ns_ ||
       actual_ns <= latency_last_shown_ns_)) {
    ++latency_batch_.order_errors;
    return;
  }
  latency_last_source_id_ = record.source_id;
  latency_last_issue_ns_ = record.issue_time_ns;
  latency_last_shown_ns_ = actual_ns;
  // Shadow: B's predicted vsync against the one it got, and the tripwire.
  bool predicted = false;
  for (ShadowPrediction& prediction : shadow_predictions_) {
    if (prediction.source_id && prediction.source_id == record.source_id) {
      if (shadow_errors_ns_.size() < 4096) {
        shadow_errors_ns_.push_back(int64_t(actual_ns) -
                                    int64_t(prediction.predicted_ns));
      }
      prediction = {};
      predicted = true;
      break;
    }
  }
  if (!predicted && shadow_synthetics_judged_) {
    ++shadow_error_unmatched_;
  }
  if (shadow_depth_ns_ &&
      actual_ns - record.issue_time_ns > shadow_depth_ns_ + kShadowTripNs) {
    ++shadow_would_trip_;
  }
  // The tripwire (active): the Real's egress lag, target to actualPresentTime.
  if (vsync_retire_ && record.desired_ns && actual_ns > record.desired_ns) {
    const uint64_t period_ns = grid_period_ns_.load(std::memory_order_relaxed);
    if (period_ns && actual_ns - record.desired_ns > kTripPeriods * period_ns) {
      if (now_ns >= trip_hold_until_ns_) {
        ++trips_;
      }
      trip_hold_until_ns_ = now_ns + kTripHoldPeriods * period_ns;
    }
  }
  if (record.desired_ns && record.assigned_vsync_ns &&
      shadow_lattice_ns_.size() < 4096) {
    shadow_lattice_ns_.push_back(int64_t(record.desired_ns) -
                                 int64_t(record.issue_time_ns));
    shadow_quantizer_ns_.push_back(int64_t(record.assigned_vsync_ns) -
                                   int64_t(record.desired_ns));
    shadow_display_ns_.push_back(int64_t(actual_ns) -
                                 int64_t(record.assigned_vsync_ns));
  }
  if (latency_batch_.samples == LatencyBatch::kCapacity) {
    ++latency_batch_.overflow;
    return;
  }
  if (!latency_batch_.samples) {
    latency_batch_.source_first = record.source_id;
    latency_batch_.issue_first_ns = record.issue_time_ns;
    latency_batch_.shown_first_ns = actual_ns;
  }
  latency_batch_.source_last = record.source_id;
  latency_batch_.issue_last_ns = record.issue_time_ns;
  latency_batch_.shown_last_ns = actual_ns;
  latency_batch_.samples_ns[latency_batch_.samples++] =
      actual_ns - record.issue_time_ns;
}

bool ZeroFGMainSurfaceEgress::YieldToReal(const Request& request) {
  if (!request.synthetic) {
    return false;
  }
  if (trip_hold_until_ns_ && EgressMonotonicTimeNs() < trip_hold_until_ns_) {
    ++trip_held_synthetic_;
    return true;
  }
  if (!request.next_real_offset_ns || !request.output_quantum_ns ||
      !request.desired_present_ns || limiter_period_ns_ ||
      limiter_block_streak_ || !vsync_anchor_ns_) {
    return false;
  }
  uint64_t period_ns = 0;
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    period_ns = counters_.refresh_cycle_now_ns;
  }
  if (!period_ns) {
    return false;
  }
  // Over capacity: outputs spaced closer than a refresh (ARMSX2 at 60 fps
  // x2 on 60 Hz, 2026-11-27: the S that got through re-formed a chain of Reals
  // the backlog drain then cut 2-6 Reals a second out of). Below it, only the
  // last Synthetic before B is judged, by the reserve.
  const bool over_capacity =
      request.output_quantum_ns * 20 < period_ns * 19;
  if (!over_capacity &&
      request.next_real_offset_ns != request.output_quantum_ns) {
    return false;
  }
  const uint64_t anchor_ns = vsync_anchor_ns_;
  const auto vsync_at_or_after = [anchor_ns, period_ns](uint64_t t) {
    if (t <= anchor_ns) {
      return anchor_ns - (anchor_ns - t) / period_ns * period_ns;
    }
    return anchor_ns + (t - anchor_ns + period_ns - 1) / period_ns * period_ns;
  };
  const uint64_t offset_ns = vsync_offset_periods_ * period_ns;
  const auto after = [&](uint64_t own_ns, uint64_t last_ns) {
    return last_ns && own_ns < last_ns + period_ns / 2 ? last_ns + period_ns
                                                       : own_ns;
  };
  const uint64_t s_slot_ns =
      after(vsync_at_or_after(request.desired_present_ns) + offset_ns,
            vsync_last_slot_ns_);
  const uint64_t b_own_ns =
      vsync_at_or_after(request.desired_present_ns +
                        request.next_real_offset_ns) + offset_ns;
  const uint64_t b_with_ns = after(b_own_ns, s_slot_ns);
  const uint64_t b_without_ns = after(b_own_ns, vsync_last_slot_ns_);
  const bool delays_b = b_with_ns > b_without_ns + period_ns / 2;
  if (over_capacity) {
    if (!delays_b) {
      return false;
    }
    ++yielded_synthetic_;
    return true;
  }
  if (!delays_b || !request.issue_time_ns || !request.operated_depth_ns ||
      b_with_ns <= request.issue_time_ns ||
      b_with_ns - request.issue_time_ns <=
          request.operated_depth_ns + kShadowReserveNs) {
    reserve_streak_ = 0;
    return false;
  }
  if (++reserve_streak_ < kReserveStreak) {
    return false;
  }
  reserve_streak_ = 0;
  ++reserved_synthetic_;
  return true;
}

bool ZeroFGMainSurfaceEgress::DrainBacklog(const Request& request) {
  if (limiter_period_ns_ || limiter_block_streak_ || !vsync_anchor_ns_ ||
      !vsync_last_slot_ns_ || !request.desired_present_ns) {
    backlog_streak_ = 0;
    return false;
  }
  uint64_t period_ns = 0;
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    period_ns = counters_.refresh_cycle_now_ns;
  }
  if (!period_ns) {
    backlog_streak_ = 0;
    return false;
  }
  const uint64_t anchor_ns = vsync_anchor_ns_;
  const uint64_t target_ns = request.desired_present_ns;
  const uint64_t at_or_after_ns =
      target_ns <= anchor_ns
          ? anchor_ns - (anchor_ns - target_ns) / period_ns * period_ns
          : anchor_ns +
                (target_ns - anchor_ns + period_ns - 1) / period_ns * period_ns;
  // The output's own vsync (its tick and the quantizer's phase), and how far
  // the previous present's vsync chains it past that.
  const uint64_t own_ns = at_or_after_ns + vsync_offset_periods_ * period_ns;
  const uint64_t chained_ns = vsync_last_slot_ns_ + period_ns;
  if (chained_ns < own_ns + kBacklogDrainPeriods * period_ns) {
    backlog_streak_ = 0;
    return false;
  }
  if (++backlog_streak_ < kBacklogDrainStreak) {
    return false;
  }
  backlog_streak_ = 0;
  if (request.synthetic) {
    ++backlog_drained_synthetic_;
  } else {
    ++backlog_drained_real_;
  }
  return true;
}

void ZeroFGMainSurfaceEgress::ShadowReserve(const Request& request,
                                            uint64_t previous_slot_ns,
                                            uint64_t offset_before,
                                            uint64_t synthetic_slot_ns) {
  if (!request.next_real_offset_ns || !request.issue_time_ns ||
      !request.desired_present_ns) {
    return;
  }
  uint64_t period_ns = 0;
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    period_ns = counters_.refresh_cycle_now_ns;
  }
  const uint64_t anchor_ns = vsync_anchor_ns_;
  if (!period_ns || !anchor_ns) {
    return;
  }
  const auto vsync_at_or_after = [anchor_ns, period_ns](uint64_t t) {
    if (t <= anchor_ns) {
      return anchor_ns - (anchor_ns - t) / period_ns * period_ns;
    }
    return anchor_ns + (t - anchor_ns + period_ns - 1) / period_ns * period_ns;
  };
  // B's vsync as QuantizeToVsync would place it after a given previous
  // present (its copy's reach left out: B's copy has not started yet).
  const uint64_t b_target_ns =
      request.desired_present_ns + request.next_real_offset_ns;
  const auto place_b = [&](uint64_t last_slot_ns, uint64_t offset) {
    uint64_t slot_ns = vsync_at_or_after(b_target_ns) + offset * period_ns;
    if (last_slot_ns && slot_ns < last_slot_ns + period_ns / 2) {
      slot_ns = last_slot_ns + period_ns;
    }
    return slot_ns;
  };
  const uint64_t with_ns = place_b(synthetic_slot_ns, vsync_offset_periods_);
  const uint64_t without_ns = place_b(previous_slot_ns, offset_before);
  ++shadow_synthetics_judged_;
  if (with_ns > without_ns + period_ns / 2) {
    ++shadow_would_delay_;
    if (shadow_depth_ns_ && with_ns > request.issue_time_ns &&
        with_ns - request.issue_time_ns > shadow_depth_ns_ + kShadowReserveNs) {
      ++shadow_would_cut_;
    }
  }
  // The last Synthetic before B owns the prediction (x3 / x4: k = n - 1).
  for (ShadowPrediction& prediction : shadow_predictions_) {
    if (prediction.source_id == request.source_id) {
      prediction.predicted_ns = with_ns;
      return;
    }
  }
  shadow_predictions_[shadow_prediction_next_] = {request.source_id, with_ns};
  shadow_prediction_next_ =
      (shadow_prediction_next_ + 1) % shadow_predictions_.size();
}

void ZeroFGMainSurfaceEgress::LogSummary(
    uint64_t window_ns, uint64_t refresh_ns,
    const std::array<uint64_t, LatencyBatch::kCapacity>& sorted) {
  const double seconds = double(window_ns) / 1e9;
  if (seconds <= 0.5) {
    return;
  }
  const auto ms = [](double ns) { return ns / 1e6; };
  const size_t samples = latency_batch_.samples;
  const auto age_ms = [&](size_t percent) -> double {
    if (!samples) return 0.0;
    const size_t rank = (samples * percent + 99) / 100;
    return ms(double(sorted[std::min(samples - 1, rank ? rank - 1 : size_t(0))]));
  };
  std::vector<int64_t> errors = shadow_errors_ns_;
  std::sort(errors.begin(), errors.end());
  const auto error_ms = [&](size_t percent) -> double {
    if (errors.empty()) return 0.0;
    const size_t rank = (errors.size() * percent + 99) / 100;
    return ms(double(errors[std::min(errors.size() - 1, rank ? rank - 1 : size_t(0))]));
  };
  std::string age = samples ? fmt::format("Real age p50/p99 {:.1f}/{:.1f} ms ({} timed)",
                                          age_ms(50), age_ms(99), samples)
                            : std::string("Real age not measured (no display timing)");
  std::string prediction =
      errors.empty() ? std::string("prediction not measured")
                     : fmt::format("B prediction error p1/p50/p99 {:+.1f}/{:+.1f}/{:+.1f} ms ({} matched, {} not)",
                                   error_ms(1), error_ms(50), error_ms(99), errors.size(),
                                   shadow_error_unmatched_);
  std::string need =
      shadow_need_samples_
          ? fmt::format("D_need p50/p95 {:.1f}/{:.1f} ms ({} samples), F {:.1f} ms", ms(double(shadow_need_p50_ns_)),
                        ms(double(shadow_need_p95_ns_)), shadow_need_samples_, ms(double(shadow_margin_ns_)))
          : fmt::format("D_need not learned yet, F {:.1f} ms", ms(double(shadow_margin_ns_)));
  const auto median_ms = [&](std::vector<int64_t>& values) -> double {
    if (values.empty()) return 0.0;
    std::nth_element(values.begin(), values.begin() + values.size() / 2, values.end());
    return ms(double(values[values.size() / 2]));
  };
  uint64_t retired = 0, reanchor = 0, absorbed = 0, refused = 0;
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    retired = counters_.vsync_retired - shadow_last_retired_;
    reanchor = counters_.vsync_phase_reanchor - shadow_last_reanchor_;
    absorbed = counters_.vsync_gap_absorbed - shadow_last_absorbed_;
    refused = counters_.vsync_duplicate_refused - shadow_last_refused_;
    shadow_last_retired_ = counters_.vsync_retired;
    shadow_last_reanchor_ = counters_.vsync_phase_reanchor;
    shadow_last_absorbed_ = counters_.vsync_gap_absorbed;
    shadow_last_refused_ = counters_.vsync_duplicate_refused;
  }
  std::string split =
      shadow_lattice_ns_.empty()
          ? std::string("age split not measured")
          : fmt::format("age split p50: issue->target {:.1f}, target->vsync {:.1f}, vsync->shown {:.1f} ms; "
                        "quantizer offset {} vsync(s), {} pushed, {} absorbed, {} refused, {} S retired{}; "
                        "backlog drained {} Real(s) + {} S; {} S yielded to their Real; "
                        "{} S cut by the reserve; tripwire {} trip(s), {} S held; "
                        "vsync snap {} of {} reanchors",
                        median_ms(shadow_lattice_ns_), median_ms(shadow_quantizer_ns_),
                        median_ms(shadow_display_ns_), vsync_offset_periods_, reanchor, absorbed, refused,
                        retired, vsync_retire_ ? "" : " (retire off)",
                        backlog_drained_real_ - shadow_last_drained_real_,
                        backlog_drained_synthetic_ - shadow_last_drained_synthetic_,
                        yielded_synthetic_ - shadow_last_yielded_,
                        reserved_synthetic_ - shadow_last_reserved_,
                        trips_ - shadow_last_trips_,
                        trip_held_synthetic_ - shadow_last_trip_held_,
                        shadow_snaps_ - shadow_last_snaps_,
                        (shadow_snaps_ - shadow_last_snaps_) +
                            (shadow_snaps_skipped_ - shadow_last_snaps_skipped_));
  shadow_last_yielded_ = yielded_synthetic_;
  shadow_last_reserved_ = reserved_synthetic_;
  shadow_last_trips_ = trips_;
  shadow_last_trip_held_ = trip_held_synthetic_;
  shadow_last_snaps_ = shadow_snaps_;
  shadow_last_snaps_skipped_ = shadow_snaps_skipped_;
  shadow_last_drained_real_ = backlog_drained_real_;
  shadow_last_drained_synthetic_ = backlog_drained_synthetic_;
  shadow_lattice_ns_.clear();
  shadow_quantizer_ns_.clear();
  shadow_display_ns_.clear();
  XELOGW("ZeroFG summary (quantizer): {}", split);
  // Warning level on purpose: hosts route the presenter's info lines to their
  // development logs, and this one line every 5 s is what a user's log must carry.
  XELOGW(
      "ZeroFG summary: refresh {:.2f} ms ({:.1f} Hz), D {:.1f} ms ({}), shown {:.1f} Real/s + {:.1f} S/s; {}; {}; "
      "shadow reserve (D+25 ms): {} of {} S would delay B, {} would be cut; tripwire (D+35 ms): {} Reals past it",
      ms(double(refresh_ns)), refresh_ns ? 1e9 / double(refresh_ns) : 0.0, ms(double(shadow_depth_ns_)), need,
      double(shadow_reals_presented_) / seconds, double(shadow_synthetics_presented_) / seconds, age,
      prediction, shadow_would_delay_, shadow_synthetics_judged_, shadow_would_cut_, shadow_would_trip_);
  shadow_reals_presented_ = 0;
  shadow_synthetics_presented_ = 0;
  shadow_synthetics_judged_ = 0;
  shadow_would_delay_ = 0;
  shadow_would_cut_ = 0;
  shadow_would_trip_ = 0;
  shadow_error_unmatched_ = 0;
  shadow_errors_ns_.clear();
}

void ZeroFGMainSurfaceEgress::MaybeLogLatencyBatch(uint64_t now_ns, bool force) {
  static constexpr uint64_t kWindowNs = 5000000000ull;
  if (!latency_window_start_ns_ || now_ns < latency_window_start_ns_ ||
      (!force && now_ns - latency_window_start_ns_ < kWindowNs)) {
    return;
  }
  const bool complete = now_ns - latency_window_start_ns_ >= kWindowNs;
  const uint64_t unmatched = counters_.timings_unmatched - latency_last_unmatched_;
  const uint64_t query_errors =
      counters_.timing_query_errors - latency_last_query_errors_;
  const bool reliable = timing_available_ && latency_mode_ &&
      latency_batch_.samples && !latency_batch_.overflow &&
      !latency_batch_.invalid && !latency_batch_.order_errors &&
      !latency_batch_.real_missing && !latency_batch_.real_overtaken &&
      !unmatched && !query_errors;
  std::array<uint64_t, LatencyBatch::kCapacity> sorted = latency_batch_.samples_ns;
  std::sort(sorted.begin(), sorted.begin() + latency_batch_.samples);
  const auto quantile_us = [&](size_t percent) -> uint64_t {
    if (!latency_batch_.samples) return 0;
    // Nearest rank, identical to the pooled raw-sample analyzer.
    const size_t rank = (latency_batch_.samples * percent + 99) / 100;
    return sorted[std::min(latency_batch_.samples - 1,
                           rank ? rank - 1 : size_t(0))] / 1000;
  };
  std::string samples_us;
  samples_us.reserve(latency_batch_.samples * 8);
  for (size_t i = 0; i < latency_batch_.samples; ++i) {
    if (i) samples_us += ',';
    samples_us += std::to_string(latency_batch_.samples_ns[i] / 1000);
  }
  if (samples_us.empty()) samples_us = "none";
  const char* mode = latency_mode_ == 1 ? "REALLYZERO"
                     : latency_mode_ == 2 ? "ZERO" : "UNKNOWN";
  XELOGI(
      "ZeroFGLatencyBatch path=zerofg mode={} kind=real generation={} "
      "window_start_ns={} window_end_ns={} complete={} "
      "source_first/last={}/{} issue_first/last_ns={}/{} "
      "shown_first/last_ns={}/{} issue_to_shown_us p50/p90/p99/max={}/{}/{}/{} "
      "samples={} overflow={} invalid={} order_errors={} missing={} "
      "overtaken={} real_timed={} synthetic_excluded={} "
      "timing_available={} unmatched={} query_errors={} reliable={} samples_us={}",
      mode, latency_generation_, latency_window_start_ns_, now_ns, complete,
      latency_batch_.source_first, latency_batch_.source_last,
      latency_batch_.issue_first_ns, latency_batch_.issue_last_ns,
      latency_batch_.shown_first_ns, latency_batch_.shown_last_ns,
      quantile_us(50), quantile_us(90), quantile_us(99), quantile_us(100),
      latency_batch_.samples, latency_batch_.overflow, latency_batch_.invalid,
      latency_batch_.order_errors, latency_batch_.real_missing,
      latency_batch_.real_overtaken, latency_batch_.real_timed,
      latency_batch_.synthetic_timed, timing_available_, unmatched, query_errors,
      reliable, samples_us);
  LogSummary(now_ns - latency_window_start_ns_, counters_.refresh_cycle_now_ns,
             sorted);
  latency_window_start_ns_ = now_ns;
  latency_last_unmatched_ = counters_.timings_unmatched;
  latency_last_query_errors_ = counters_.timing_query_errors;
  latency_batch_ = {};
}

void ZeroFGMainSurfaceEgress::PushCompletion(const Completion& completion) {
  bool overflow = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (completion_count_ >= completions_.size()) {
      overflow = true;
    } else {
      completions_[(completion_head_ + completion_count_) %
                   completions_.size()] = completion;
      ++completion_count_;
    }
  }
  if (overflow) {
    Fail(Failure::kCompletionOverflow, 0);
    return;
  }
  if (wake_owner_) {
    wake_owner_();
  }
}

void ZeroFGMainSurfaceEgress::Fail(Failure failure, int32_t vk_result) {
  Failure expected = Failure::kNone;
  if (failure_.compare_exchange_strong(expected, failure,
                                       std::memory_order_acq_rel)) {
    XELOGE("ZeroFGMainSurface egress_failure reason={} vk_result={}",
           FailureName(failure), vk_result);
  }
  if (wake_owner_) {
    wake_owner_();
  }
}

void ZeroFGMainSurfaceEgress::MarkSurfaceOutdated(int32_t vk_result) {
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    ++counters_.outdated;
  }
  if (!surface_outdated_.exchange(true, std::memory_order_acq_rel)) {
    XELOGW("ZeroFGMainSurface surface_outdated vk_result={}", vk_result);
  }
  if (wake_owner_) {
    wake_owner_();
  }
}

bool ZeroFGMainSurfaceEgress::StopRequested() {
  std::lock_guard<std::mutex> lock(mutex_);
  return stop_requested_;
}

bool ZeroFGMainSurfaceEgress::AnyCopyInFlight() const {
  for (uint32_t i = 0; i < slot_count_; ++i) {
    if (contexts_[i].in_flight) {
      return true;
    }
  }
  return false;
}

void ZeroFGMainSurfaceEgress::ApplyThreadPriority() {
#if XE_PLATFORM_APPLE
  // Darwin has no per-thread nice: ask for the user-interactive QoS class.
  const bool set_ok =
      !elevated_priority_ ||
      pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0) == 0;
  XELOGI(
      "ZeroFGMainSurface egress thread priority qos=user_interactive "
      "requested={} set_ok={}",
      elevated_priority_, set_ok);
#elif XE_PLATFORM_ANDROID
  // Same ladder as the presenter thread: FIFO acquire and present must not
  // lose a vertical blank to the Source's threads.
  static constexpr int kElevatedNiceLadder[] = {-20, -19, -16, -12,
                                                -8,  -4,  -2};
  int requested_nice = 0;
  bool set_ok = !elevated_priority_;
  if (elevated_priority_) {
    for (const int nice_value : kElevatedNiceLadder) {
      requested_nice = nice_value;
      if (setpriority(PRIO_PROCESS, gettid(), nice_value) == 0) {
        set_ok = true;
        break;
      }
    }
  }
  errno = 0;
  const int effective_nice = getpriority(PRIO_PROCESS, gettid());
  XELOGI(
      "ZeroFGMainSurface egress thread priority requested_nice={} "
      "effective_nice={} set_ok={}",
      requested_nice, effective_nice, set_ok);
#endif
}

}  // namespace vulkan
}  // namespace ui
}  // namespace xe
