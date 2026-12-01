# The inline pacer kit

For hosts that generate inside the game's own present and put the generated
frames on the game's swapchain, the way LSFG is integrated in emulators. It
is the second-best option: the [Independent Presenter](../presenter/) paces
from a device of its own and is what ZeroFG is built around. Use this kit
where the presenter cannot be integrated: a host you cannot restructure, a
first step, a comparison.

## Read this first: it is the lesser option

Measured in ARMSX2 on the Adreno 840 (Resident Evil 4, 30 fps game, x2, a
120 Hz panel, one session, 2026-12-01). *Real age* is the time from the real
frame reaching the host's present to the panel showing it
(`VK_GOOGLE_display_timing`'s `actualPresentTime`).

| Scheme | Real age p50 | On screen | Feel |
| --- | --- | --- | --- |
| No frame generation | ~31 ms | 30 real | |
| FIFO back to back (LSFG-style), presents on the render thread | game 30 -> 21 fps | ~0 generated | slow, stutters |
| FIFO back to back, presents on a thread of their own (this kit's thread) | ~50 ms | 30 + 30 | judder: outputs 8.3 / 25 ms apart |
| **Inline pacer (this kit)** | **~64 ms** | **30 + 30** | **smooth** |
| Independent Presenter (1.2.2 with its adjustment) | 55-60 ms | 30 + 30 | smooth |

- **It pays more latency than the presenter** (~64 against 55-60 ms): it can
  only plan from the game's present, one pair at a time, and needs its
  readiness margin (below) on top of the pair's span.
- **It cannot keep up when the GPU is the limit.** The generated frames are
  made on the game's queue behind the game's own work. When the game
  saturates the GPU, the pair's work finishes late, the readiness margin
  grows past the span between two real frames, and the pacer skips the
  generated frames (`Plan::skipped`) or the latency climbs to its cap
  (`InlinePacer::kLatencyCapNs`, 60 ms). `tools/inline_pacer_check.cc` has
  this case: at 40 ms of GPU completion, 30 fps x2 on 120 Hz, most generated
  frames are skipped. The presenter, on its own device at a higher GPU
  priority, keeps going there. We saw the same in the earlier inline tests:
  a heavy scene, and the pacer falls back to the real frames.
- **FIFO back to back is not pacing.** It shows a generated frame and the
  real one a refresh apart, and then waits a whole game frame: 8.3 / 25 ms at
  120 Hz, judder you see in any pan. It looks fast only because it never
  waits.

Smooth pacing has a price, ~10 ms or less over the FIFO schedule. That margin
is what absorbs the game's natural jitter: a real frame never arrives exactly
every 33.3 ms, and without margin every late one is a missed vsync.

## The files

| File | What it does |
| --- | --- |
| [`../../include/zerofg/inline_pacer.h`](../../include/zerofg/inline_pacer.h) | Header-only, no Vulkan. `InlinePacer` plans each pair: which generated frames, at which phase, for which vsync, and the real frame's vsync. `InlineReadiness`: when a pair's outputs can make a vsync. `RefreshMeter`: the refresh the panel really runs at |
| `zerofg_inline_present_thread.h/.cc` | Presents each pair from a thread of its own, after the pair's fence, under the host's queue lock; reports each pair's GPU completion to `InlineReadiness` |
| [`../../tools/inline_pacer_check.cc`](../../tools/inline_pacer_check.cc) | Checks without a GPU: steady and irregular sources, few images, GPU-limited, the two helpers |

```sh
clang++ -std=c++17 -O1 -I include tools/inline_pacer_check.cc -o inline_pacer_check && ./inline_pacer_check
```

## One frame, step by step

On the render thread, where the host would present the game's frame:

```cpp
// Once: pacer.SetMultiplier(n); thread.Start({device, vkWaitForFences, vkQueuePresentKHR, &queue_mutex,
//        /*display_timing=*/true, now_ns, on_completed /* -> readiness.ObserveCompleted under a lock */,
//        on_presented /* -> poll vkGetPastPresentationTimingGOOGLE after the real one */});
// Each scanout the host reads back: meter.ObserveScanout(actual); pacer.ObserveRealShown(desired, actual) for real frames.

const uint64_t now = NowNs();                                   // the real frame B reached the present
if (!frame_has_new_content) { /* a repeat: hold it back, see below */ }
pacer.ObserveVsync(meter.EffectiveNs(driver_refresh_ns), meter.LastScanoutNs());
const uint64_t ready = now + readiness.MarginNs(pacer.period_ns());  // under the lock on_completed takes
const auto plan = pacer.PlanPair(now, ready, extra_acquirable_images + 1);

thread.WaitPending(kSlots - 1);                                 // this slot's semaphores are free again
wait slot.fence; reset it; begin slot.cmd;
for each generated output o in plan (all but the last):
  vkAcquireNextImageKHR(..., timeout 4 ms, slot.acquire_sem[i], VK_NULL_HANDLE, &image)  // fail = skip it, never stall
  record zerofg::Interpolate(prev, cur, o.phase) and the copy into that image
end slot.cmd;
one vkQueueSubmit (under queue_mutex): waits the game's render-finished semaphore and every acquire semaphore,
                                       signals one semaphore per present, slot.fence
thread.Push({queue, swapchain, slot.fence, now, count, {generated..., real}})  // desired_ns = o.present_ns
```

## What we learned integrating it (ARMSX2, 2026-11-30 to 2026-12-01)

1. **Present from a thread.** On Turnip / KGSL `vkQueuePresentKHR` waits on
   the CPU for the GPU work its semaphores wait on: 12-17 ms a present on the
   render thread, and the game slowed from 30 to 21 fps on a cold GPU with
   almost nothing generated. This was the bug behind "LSFG is slow on a game
   with headroom": the same fix took LSFG in ARMSX2 from 21 real + ~0
   generated to 30 + 30. The thread waits for the pair's fence first.
2. **One queue, one lock.** On Adreno the graphics and present queue are one
   `VkQueue`. Every submit and every present on it takes the host's lock, the
   thread's presents included. Call `Flush()` before idling the device,
   retiring or destroying the swapchain (a resolution change crashed without
   it), or presenting from the render thread.
3. **Reuse a slot only when its job was presented.** `WaitPending(slots - 1)`
   before touching a slot's semaphores. Without it, five swapchain images
   still hit two-second acquire timeouts.
4. **Readiness from the measured fence, not from lateness.** Margin = p90 of
   issue -> fence over the last 64 pairs, plus one refresh (the compositor
   latches a buffer for the next vsync, so a buffer queued at the vsync
   misses it), plus 2 ms (`InlineReadiness`). A margin learned from late
   presents climbed to its 25 ms cap and dropped generated frames there was
   time for.
5. **Plan on the refresh the panel runs.** The driver can report 120 Hz while
   the system shows the app at 60 (Android's game frame-rate override,
   power modes). `RefreshMeter` takes the shortest of the last 32 scanout
   gaps and wins when clearly longer than the driver's.
6. **Images.** `free_images` is the extra images the host can acquire without
   waiting (imageCount - minImageCount) plus one for the real frame. Ask for
   more images when frame generation is on. The acquire waits on the GPU (a
   semaphore the submission waits on), never on the CPU, with a short timeout
   (4 ms): an image that is not there is a generated frame skipped, not a
   game stalled.
7. **Repeats are not new frames.** An emulator presents the same frame again
   when the game draws every other vblank. Hold it back (submit a no-op that
   consumes its semaphore, do not present, do not feed it to the history);
   a gap longer than 100 ms (pause, menu, loading) is a break: `Reset()` and
   generate nothing across it.
8. **Capture the game's image, fall back to the finished screen.** When the
   present is more than one blit of the game image (an upscaler, a TV shader,
   the display's rotation), generate on the finished screen at half size, as
   LSFG does; the overlay then shows up in every frame.
9. **The engine's needs.** `shaderStorageImageExtendedFormats` on the device;
   at most 8 frame contexts (slots x generated frames: 2 x 3 here).
10. **Pace the guest to the panel.** Run the emulator's frame rate on the
    host's refresh (ARMSX2's "Sync to host refresh", which we turn on while
    frame generation is on): a 59.94 Hz guest drifts against a ~60.1 Hz
    panel, and at 60 Hz the drift is latency. With the presenter, Resident
    Evil 4 x2 on 60 Hz went from 79-101 / 90-114 ms (real age p50 / p95)
    to 74-85 / 82-92 ms. A guest phase servo on top fought the pacing
    (90-103 ms) and was taken out.
11. **Hand each pair over as soon as it can make its vsync.** The presenter's
    1.2.2 adjustment did this (it handed outputs one or two vsyncs late: 71 ->
    ~59 ms in the same game at 120 Hz); here it is `InlineReadiness`: the
    measured completion plus one refresh, not a fixed or a learned margin.
12. **Measure what the panel shows.** Count presents by
    `actualPresentTime`, not by accepted presents: LSFG in ARMSX2 had 60
    presents/s accepted and 39 shown. Log real age, the interval between
    shown frames and the motion error per window (ARMSX2's "Display probe").

## License

As the rest of ZeroFG (see the repository's README).
