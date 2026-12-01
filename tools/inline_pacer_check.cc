// Standalone checks for include/zerofg/inline_pacer.h (no Vulkan). Build and run:
//   clang++ -std=c++17 -O1 -I include tools/inline_pacer_check.cc -o inline_pacer_check && ./inline_pacer_check
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

#include "zerofg/inline_pacer.h"

namespace {

int failures = 0;

void Expect(bool ok, const char* what, double a = 0, double b = 0) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s (%.3f, %.3f)\n", what, a, b);
  }
}

constexpr uint64_t kMs = 1000000ull;

// Runs a source through the pacer with an ideal panel and checks the plans; returns the generated frames planned.
struct Result {
  uint64_t pairs = 0, generated = 0, skipped = 0;
  double max_latency_ms = 0;
};

Result Run(const std::vector<double>& issues_ms, uint32_t n, double hz, uint32_t images, double ready_ms) {
  zerofg::InlinePacer pacer;
  pacer.SetMultiplier(n);
  const uint64_t period = uint64_t(std::llround(1e9 / hz));
  pacer.ObserveVsync(period, period * 100);
  Result r;
  uint64_t last_present = 0;
  for (double issue_ms : issues_ms) {
    const uint64_t issue = uint64_t(issue_ms * kMs);
    const auto plan = pacer.PlanPair(issue, issue + uint64_t(ready_ms * kMs), images);
    Expect(plan.count >= 1 && plan.count <= n, "output count in range", plan.count, n);
    Expect(plan.outputs[plan.count - 1].real, "B is the last output");
    for (uint32_t i = 0; i < plan.count; ++i) {
      const auto& o = plan.outputs[i];
      Expect(o.present_ns > last_present, "presents strictly increase", double(o.present_ns), double(last_present));
      Expect(o.present_ns % period == 0, "presents on the vsync grid", double(o.present_ns % period), 0);
      Expect(o.phase >= 0.0f && o.phase <= 1.0f, "phase in [0, 1]", o.phase, 0);
      Expect(o.real || o.present_ns >= issue + uint64_t(ready_ms * kMs), "generated frame ready in time");
      last_present = o.present_ns;
      if (!o.real) ++r.generated;
    }
    const auto& b = plan.outputs[plan.count - 1];
    r.max_latency_ms = std::max(r.max_latency_ms, double(b.present_ns - issue) / 1e6);
    r.skipped += plan.skipped;
    ++r.pairs;
  }
  return r;
}

std::vector<double> Steady(double fps, double seconds) {
  std::vector<double> v;
  for (double t = 1000; t < seconds * 1000; t += 1000.0 / fps) v.push_back(t);
  return v;
}

std::vector<double> Alternating(double a, double b, double seconds, unsigned seed) {
  std::mt19937 rng(seed);
  std::uniform_real_distribution<double> jitter(-1.5, 1.5), coin(0, 1);
  std::vector<double> v;
  bool long_frame = false;
  for (double t = 1000; t < seconds * 1000;) {
    long_frame = coin(rng) < 0.3 ? long_frame : !long_frame;
    t += (long_frame ? b : a) + jitter(rng);
    v.push_back(t);
  }
  return v;
}

}  // namespace

int main() {
  {
    // 30 fps x2 on 60 Hz: one generated frame per pair, at the middle.
    zerofg::InlinePacer p;
    p.SetMultiplier(2);
    const uint64_t period = 16666667;
    p.ObserveVsync(period, period * 100);
    zerofg::InlinePacer::Plan plan;
    for (int i = 0; i < 40; ++i) {
      const uint64_t issue = 2000 * kMs + uint64_t(i) * 33333333ull;
      plan = p.PlanPair(issue, issue + 3 * kMs, 4);
    }
    Expect(plan.count == 2, "30x2@60: one generated + B", plan.count, 2);
    Expect(std::fabs(plan.outputs[0].phase - 0.5f) < 0.06f, "30x2@60: phase near 0.5", plan.outputs[0].phase, 0.5);
    Expect(plan.outputs[1].present_ns - plan.outputs[0].present_ns == period, "30x2@60: S and B one vsync apart");
  }
  {
    // x4 on 120 Hz from 30 fps with six images: three generated frames at 0.25 / 0.5 / 0.75.
    zerofg::InlinePacer p;
    p.SetMultiplier(4);
    const uint64_t period = 8333333;
    p.ObserveVsync(period, period * 100);
    zerofg::InlinePacer::Plan plan;
    for (int i = 0; i < 40; ++i) {
      const uint64_t issue = 2000 * kMs + uint64_t(i) * 33333333ull;
      plan = p.PlanPair(issue, issue + 5 * kMs, 6);
    }
    Expect(plan.count == 4, "30x4@120: three generated + B", plan.count, 4);
    for (uint32_t k = 0; k < 3 && k < plan.count; ++k) {
      Expect(std::fabs(plan.outputs[k].phase - 0.25f * float(k + 1)) < 0.08f, "30x4@120: phases k / 4",
             plan.outputs[k].phase, 0.25 * (k + 1));
    }
  }
  {
    // A 60 fps game at x2 on 60 Hz: no room, no generated frame, B every vsync.
    const auto r = Run(Steady(60, 30), 2, 60, 4, 3);
    Expect(r.generated * 50 < r.pairs, "60x2@60: (almost) no generated frames", double(r.generated), double(r.pairs));
  }
  {
    // Few images: the generated frames give way, B always presents (free_images counts B's own).
    const auto r1 = Run(Steady(30, 30), 4, 120, 1, 5);
    Expect(r1.generated == 0, "x4 with 1 image: no generated frame", double(r1.generated), 0);
    const auto r2 = Run(Steady(30, 30), 4, 120, 2, 5);
    Expect(r2.generated <= r2.pairs, "x4 with 2 images: at most one generated frame a pair", double(r2.generated),
           double(r2.pairs));
  }
  for (unsigned seed = 1; seed <= 3; ++seed) {
    const auto r = Run(Alternating(20, 30, 60, seed), 2, 60, 4, 3);
    Expect(r.max_latency_ms <= 60.0 + 2 * 16.7 + 1, "alt20_30 x2@60: latency bounded", r.max_latency_ms, 60);
    const auto r120 = Run(Alternating(20, 30, 60, seed), 3, 120, 5, 4);
    Expect(r120.generated > r120.pairs, "alt20_30 x3@120: generated frames shown", double(r120.generated),
           double(r120.pairs));
  }
  if (failures) {
    std::printf("%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("inline pacer: all checks passed\n");
  return 0;
}
