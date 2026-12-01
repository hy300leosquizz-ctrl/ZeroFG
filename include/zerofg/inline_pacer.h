#pragma once

// ZeroFG inline pacer: pacing for hosts that generate inside the game's own present and put the generated frames on the game's
// swapchain (the LSFG-style scheme), instead of running the Independent Presenter.
//
// Presenting the generated frames and the real one back to back in FIFO, with no time, breaks wherever N x the game's rate meets
// the refresh: the queue fills, the present blocks the game, and motion jumps (a 60 fps game at x2 on 60 Hz is halved). This
// class only plans; the host records, acquires and presents. For every real frame B it returns the outputs to present for the
// pair (A, B), in order: each generated frame with the phase to generate at and a desired present time on the vsync grid
// (VK_GOOGLE_display_timing's desiredPresentTime, or VK_EXT_present_timing's target time), and then B on a vsync of its own.
//
// What it keeps from the Independent Presenter:
//   - B is shown at the first vsync at or after issue + L, L being the latency the pairs need (the p95 of the last 64 pairs'
//     need, capped at kLatencyCapNs): Better D's idea;
//   - the generated frames spread over the vsyncs between A's and B's display, each with the phase its own vsync asks for (the
//     display-to-content offset sliding from A's to B's), so an irregular game does not judder (any phase);
//   - B's vsync is reserved, and the generated frames never take more images than the host can acquire without waiting, so the
//     game never waits for a generated frame; N x the game's rate never exceeds the refresh (capacity).
// Validated in the lab's inline_sim.py (testbed/tools/pacing_sim) against FIFO back to back, 2026-11-30.
//
// Times are in ns on the clock the presentation engine reports (CLOCK_MONOTONIC on Android). Header-only, no Vulkan.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace zerofg {

class InlinePacer {
 public:
  static constexpr uint32_t kMaxOutputs = 4;
  static constexpr uint64_t kLatencyCapNs = 60000000ull;
  static constexpr uint64_t kNeedMarginNs = 1000000ull;
  static constexpr size_t kNeedWindow = 64;

  struct Output {
    // 0: present as soon as possible (no vsync grid known yet).
    uint64_t present_ns = 0;
    // Where to generate between A (0) and B (1); 1 for B itself.
    float phase = 1.0f;
    bool real = true;
  };

  struct Plan {
    uint32_t count = 0;
    std::array<Output, kMaxOutputs> outputs = {};
    // The latency the plan aimed at (issue to B's vsync), for the host's overlay or log.
    uint64_t latency_ns = 0;
    // Generated frames the pair wanted and did not get (capacity, images, readiness).
    uint32_t skipped = 0;
  };

  void SetMultiplier(uint32_t n) {
    n = std::clamp<uint32_t>(n, 1, kMaxOutputs);
    if (n != multiplier_) {
      multiplier_ = n;
      Reset();
    }
  }

  // The refresh and any instant that is a vsync (an actualPresentTime). Call whenever either is known or changes.
  void ObserveVsync(uint64_t period_ns, uint64_t vsync_ns) {
    if (period_ns) period_ns_ = period_ns;
    if (vsync_ns) anchor_ns_ = vsync_ns;
  }

  // A break in the game's frames (pause, menu, a blank frame): the next real frame starts a new history.
  void Reset() {
    have_previous_ = false;
    need_count_ = 0;
    need_next_ = 0;
  }

  // B was planned for planned_ns and the panel showed it at actual_ns: a later actual moves the next pair's start after it.
  void ObserveRealShown(uint64_t planned_ns, uint64_t actual_ns) {
    ObserveVsync(0, actual_ns);
    if (have_previous_ && planned_ns == previous_display_ns_ && actual_ns > previous_display_ns_) {
      previous_display_ns_ = actual_ns;
    }
  }

  // The real frame B reached the host's present at issue_ns. Its pair's outputs can be on screen no earlier than ready_ns (the
  // generation and copy finished); free_images is how many swapchain images the host can acquire right now without waiting,
  // B's own included.
  Plan PlanPair(uint64_t issue_ns, uint64_t ready_ns, uint32_t free_images) {
    Plan plan;
    ready_ns = std::max(ready_ns, issue_ns);
    const bool first = !have_previous_ || issue_ns <= previous_issue_ns_;
    if (first || multiplier_ < 2) {
      plan.outputs[0] = {period_ns_ ? VsyncAtOrAfter(ready_ns) : 0, 1.0f, true};
      plan.count = 1;
      Remember(issue_ns, plan.outputs[0].present_ns ? plan.outputs[0].present_ns : ready_ns);
      return plan;
    }
    const uint64_t interval = issue_ns - previous_issue_ns_;
    if (!period_ns_ || !anchor_ns_) {
      // No vsync grid yet: FIFO with phases k / N, the scheme this class replaces, until the host reports one.
      for (uint32_t k = 1; k < multiplier_ && plan.count + 1 < free_images; ++k) {
        plan.outputs[plan.count++] = {0, float(k) / float(multiplier_), false};
      }
      plan.skipped = (multiplier_ - 1) - plan.count;
      plan.outputs[plan.count++] = {0, 1.0f, true};
      Remember(issue_ns, ready_ns);
      return plan;
    }

    // The latency this pair needs: its first generated frame one quantum after A's display, ready in time.
    const double need = double(interval) * (1.0 - 1.0 / double(multiplier_)) + double(ready_ns - issue_ns) +
                        double(kNeedMarginNs);
    needs_[need_next_] = uint64_t(need);
    need_next_ = (need_next_ + 1) % kNeedWindow;
    need_count_ = std::min(need_count_ + 1, kNeedWindow);
    const uint64_t latency = std::min(kLatencyCapNs, NeedP95());
    plan.latency_ns = latency;

    uint64_t b_vsync = VsyncAtOrAfter(std::max(issue_ns + latency, ready_ns));
    if (b_vsync <= previous_display_ns_) {
      b_vsync = previous_display_ns_ + period_ns_;
      b_vsync = VsyncAtOrAfter(b_vsync - period_ns_ / 2);
    }
    const uint64_t span = b_vsync - previous_display_ns_;
    const int64_t free_vsyncs = int64_t(std::llround(double(span) / double(period_ns_))) - 1;
    uint32_t wanted = multiplier_ - 1;
    uint32_t n_s = wanted;
    n_s = uint32_t(std::min<int64_t>(n_s, std::max<int64_t>(free_vsyncs, 0)));
    n_s = std::min<uint32_t>(n_s, free_images > 0 ? free_images - 1 : 0);

    const double off_a = double(previous_display_ns_) - double(previous_issue_ns_);
    const double off_b = double(b_vsync) - double(issue_ns);
    for (uint32_t k = 1; k <= n_s; ++k) {
      const double step = double(k) * double(span) / double(n_s + 1);
      const uint64_t v = previous_display_ns_ + uint64_t(std::llround(step / double(period_ns_))) * period_ns_;
      if (v < ready_ns || v >= b_vsync || (plan.count && v <= plan.outputs[plan.count - 1].present_ns)) {
        continue;
      }
      // The display-to-content offset slides from A's to B's, so motion keeps one latency across the pair.
      const double off = off_a + double(v - previous_display_ns_) / double(span) * (off_b - off_a);
      double phase = (double(v) - off - double(previous_issue_ns_)) / double(interval);
      phase = std::clamp(phase, 0.0, 1.0);
      plan.outputs[plan.count++] = {v, float(phase), false};
    }
    plan.skipped = wanted - plan.count;
    plan.outputs[plan.count++] = {b_vsync, 1.0f, true};
    Remember(issue_ns, b_vsync);
    return plan;
  }

  uint32_t multiplier() const { return multiplier_; }
  uint64_t period_ns() const { return period_ns_; }

 private:
  uint64_t VsyncAtOrAfter(uint64_t t) const {
    if (!period_ns_ || !anchor_ns_) return t;
    if (t <= anchor_ns_) {
      return anchor_ns_ - (anchor_ns_ - t) / period_ns_ * period_ns_;
    }
    return anchor_ns_ + (t - anchor_ns_ + period_ns_ - 1) / period_ns_ * period_ns_;
  }

  uint64_t NeedP95() const {
    std::array<uint64_t, kNeedWindow> sorted = {};
    std::copy(needs_.begin(), needs_.begin() + need_count_, sorted.begin());
    std::sort(sorted.begin(), sorted.begin() + need_count_);
    const size_t rank = (need_count_ * 95 + 99) / 100;
    return sorted[std::min(need_count_ - 1, rank ? rank - 1 : 0)];
  }

  void Remember(uint64_t issue_ns, uint64_t display_ns) {
    previous_issue_ns_ = issue_ns;
    previous_display_ns_ = display_ns;
    have_previous_ = true;
  }

  uint32_t multiplier_ = 2;
  uint64_t period_ns_ = 0;
  uint64_t anchor_ns_ = 0;
  bool have_previous_ = false;
  uint64_t previous_issue_ns_ = 0;
  uint64_t previous_display_ns_ = 0;
  std::array<uint64_t, kNeedWindow> needs_ = {};
  size_t need_count_ = 0;
  size_t need_next_ = 0;
};

}  // namespace zerofg
