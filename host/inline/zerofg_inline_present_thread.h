#pragma once

// ZeroFG inline host kit: presents a real frame's outputs (its generated frames, then the real one) from a thread of its own.
//
// Why: on Turnip / KGSL (and on other drivers that implement it the same way), vkQueuePresentKHR waits on the CPU for the GPU
// work its semaphores wait on. Frame generation presenting its frames on the game's render thread held the emulator 12-17 ms a
// present: with a cold GPU the game slowed and almost no generated frame reached the screen (LSFG in ARMSX2 on the Adreno 840,
// Resident Evil 4: the game 30 -> 21 fps, ~0 generated; the same with ZeroFG inline). With this thread the render thread
// records, submits one submission for the pair, hands the presents over and goes on; the thread waits for the submission's
// fence first, so its presents find their work done, and that wait is also the measurement InlineReadiness needs.
//
// The queue: on Adreno the graphics and present queue are one VkQueue, which Vulkan wants used by one thread at a time. The host
// passes its queue lock; this thread takes it around every present, and the host must take it around every submit and every
// other present on that queue, and call Flush() before anything that idles the device or retires or destroys the swapchain.
//
// Vulkan entry points come from the host (no loader assumed). Pairs with include/zerofg/inline_pacer.h; see README.md here.

#include <vulkan/vulkan.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace zerofg {
namespace inline_host {

inline constexpr uint32_t kMaxPresents = 4;

struct PresentOutput {
  uint32_t image = 0;
  // Signalled by the pair's submission; the present waits on it (cheap once the fence signalled).
  VkSemaphore wait = VK_NULL_HANDLE;
  // InlinePacer::Output::present_ns: the desired present time with VK_GOOGLE_display_timing (0 = as soon as possible).
  uint64_t desired_ns = 0;
  // VkPresentTimeGOOGLE::presentID, for matching vkGetPastPresentationTimingGOOGLE's results (0 = none).
  uint32_t present_id = 0;
};

struct PresentJob {
  VkQueue queue = VK_NULL_HANDLE;
  VkSwapchainKHR swapchain = VK_NULL_HANDLE;
  // The pair's submission (the generation, the copies and the real frame's tail). Waited before presenting.
  VkFence fence = VK_NULL_HANDLE;
  // When the real frame reached the host's present (the clock of PresentThreadConfig::now_ns).
  uint64_t issue_ns = 0;
  uint32_t count = 0;
  // In display order; the last one is the real frame.
  PresentOutput outputs[kMaxPresents] = {};
};

struct PresentThreadConfig {
  VkDevice device = VK_NULL_HANDLE;
  PFN_vkWaitForFences wait_for_fences = nullptr;
  PFN_vkQueuePresentKHR queue_present = nullptr;
  // The host's lock for the queue the presents go to. Required.
  std::mutex* queue_mutex = nullptr;
  // Chain VkPresentTimesInfoGOOGLE (the device enabled VK_GOOGLE_display_timing). Without it the presents are plain FIFO and the
  // pacer's times only decide what is generated, not when it is shown.
  bool display_timing = false;
  // The clock the pacer runs on; CLOCK_MONOTONIC on Android (std::chrono::steady_clock is that clock there). Optional.
  uint64_t (*now_ns)() = nullptr;
  // On the thread, after the pair's fence signalled: feed InlineReadiness::ObserveCompleted (under the host's lock). Optional.
  std::function<void(uint64_t issue_ns, uint64_t done_ns)> on_completed;
  // On the thread, after each present, with its result: the host polls its past presentation timing after the real one, and
  // handles VK_ERROR_OUT_OF_DATE_KHR / VK_SUBOPTIMAL_KHR on its render thread. Optional.
  std::function<void(const PresentJob& job, uint32_t index, VkResult result)> on_presented;
};

class PresentThread {
 public:
  PresentThread() = default;
  PresentThread(const PresentThread&) = delete;
  PresentThread& operator=(const PresentThread&) = delete;
  ~PresentThread() { Stop(); }

  // Starts the thread (no-op if running). Render thread.
  bool Start(const PresentThreadConfig& config);
  // Presents every job handed over, then stops the thread. Render thread.
  void Stop();
  bool IsRunning() const { return thread_.joinable(); }

  // Hands one real frame's presents over. Render thread.
  void Push(const PresentJob& job);
  // Waits until at most [pending] jobs are still to be presented: before reusing a slot's semaphores and fence, wait for at
  // most (slots - 1). Returns at once with the thread stopped.
  void WaitPending(uint32_t pending);
  // Waits until every job has been presented: before the device idles, the swapchain is retired or destroyed, or the host
  // presents on its own.
  void Flush() { WaitPending(0); }

 private:
  void Loop();
  uint64_t Now() const;

  PresentThreadConfig config_;
  std::mutex mutex_;
  std::condition_variable work_cv_, done_cv_;
  std::deque<PresentJob> jobs_;
  uint32_t pending_ = 0;
  bool stop_ = false;
  std::thread thread_;
};

}  // namespace inline_host
}  // namespace zerofg
