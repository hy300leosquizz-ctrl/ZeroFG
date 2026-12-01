#include "zerofg_inline_present_thread.h"

#include <chrono>

namespace zerofg {
namespace inline_host {

namespace {
// Long enough for any real pair, short enough that a lost fence does not hang the game for good.
constexpr uint64_t kFenceTimeoutNs = 250ull * 1000 * 1000;
}  // namespace

bool PresentThread::Start(const PresentThreadConfig& config) {
  if (thread_.joinable()) return true;
  if (!config.device || !config.wait_for_fences || !config.queue_present || !config.queue_mutex) return false;
  config_ = config;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_ = false;
    pending_ = 0;
    jobs_.clear();
  }
  thread_ = std::thread(&PresentThread::Loop, this);
  return true;
}

void PresentThread::Stop() {
  if (!thread_.joinable()) return;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_ = true;
  }
  work_cv_.notify_all();
  thread_.join();
}

void PresentThread::Push(const PresentJob& job) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    jobs_.push_back(job);
    ++pending_;
  }
  work_cv_.notify_one();
}

void PresentThread::WaitPending(uint32_t pending) {
  if (!thread_.joinable()) return;
  std::unique_lock<std::mutex> lock(mutex_);
  done_cv_.wait(lock, [this, pending] { return pending_ <= pending; });
}

uint64_t PresentThread::Now() const {
  if (config_.now_ns) return config_.now_ns();
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

void PresentThread::Loop() {
  for (;;) {
    PresentJob job;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      // Stop() still drains what was handed over: every acquired image is presented, none is left acquired.
      work_cv_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
      if (jobs_.empty()) return;
      job = jobs_.front();
      jobs_.pop_front();
    }
    // The pair's work first, so the presents below find nothing to wait for on the CPU; the moment it finished is the
    // readiness measurement.
    if (job.fence) {
      config_.wait_for_fences(config_.device, 1, &job.fence, VK_TRUE, kFenceTimeoutNs);
      if (config_.on_completed) config_.on_completed(job.issue_ns, Now());
    }
    for (uint32_t i = 0; i < job.count && i < kMaxPresents; ++i) {
      const PresentOutput& o = job.outputs[i];
      VkPresentTimeGOOGLE time = {o.present_id, o.desired_ns};
      VkPresentTimesInfoGOOGLE times = {VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE, nullptr, 1, &time};
      VkPresentInfoKHR present = {};
      present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
      present.pNext = config_.display_timing ? &times : nullptr;
      present.waitSemaphoreCount = o.wait ? 1u : 0u;
      present.pWaitSemaphores = o.wait ? &o.wait : nullptr;
      present.swapchainCount = 1;
      present.pSwapchains = &job.swapchain;
      present.pImageIndices = &o.image;
      VkResult result;
      {
        std::lock_guard<std::mutex> queue_lock(*config_.queue_mutex);
        result = config_.queue_present(job.queue, &present);
      }
      if (config_.on_presented) config_.on_presented(job, i, result);
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      --pending_;
    }
    done_cv_.notify_all();
  }
}

}  // namespace inline_host
}  // namespace zerofg
