# Integrating ZeroFG

This page is for anyone putting ZeroFG into a Vulkan host. The whole public API
is [`include/zerofg/zerofg.h`](include/zerofg/zerofg.h) and
[`include/zerofg/backend_capabilities.h`](include/zerofg/backend_capabilities.h).
Everything below runs for real in the ZeroFG Independent Presenter
([`host/presenter/`](host/presenter/)) and in XenDroid-ZeroFG.
When a step here says what to do, that code shows how we did it.

## The contract in one paragraph

You own the device, the queue, the images, the command buffers, the
synchronization and the presentation. ZeroFG owns its pipelines, its working
memory and the commands it records into the command buffer you pass it. It
never submits, never waits and never presents.

## 0. Add it to your build

```cmake
include(FetchContent)
FetchContent_Declare(zerofg
  GIT_REPOSITORY https://github.com/hy300leosquizz-ctrl/ZeroFG.git
  GIT_TAG v1.3.0)
FetchContent_MakeAvailable(zerofg)
target_link_libraries(my_host PRIVATE zerofg::zerofg)
```

(or `add_subdirectory` on a copy). The shaders ship compiled, so the build
needs only the Vulkan headers; see the README.

## 1. Create

```cpp
#include "zerofg/zerofg.h"

zerofg::CreateInfo info;
info.vulkan.instance = instance;
info.vulkan.physical_device = physical_device;
info.vulkan.device = device;
info.vulkan.get_instance_proc_addr = vkGetInstanceProcAddr;  // your loader's
info.mode = zerofg::Mode::kReallyZero;    // the engine (kZero: 1.1's layered engine)
info.backend = zerofg::Backend::kAuto;    // the fast paths the device has
info.frame_context_count = 3;             // 1..8, see section 4
info.capabilities = capabilities;         // see section 2

zerofg::Status status;
std::unique_ptr<zerofg::Interpolator> zerofg =
    zerofg::Interpolator::Create(info, &status);
if (!zerofg) {
  // kUnsupported: this device cannot run ZeroFG. Keep your normal path.
}
```

If creation or `Resize` fails with `Backend::kAuto`, create it once more with
`Backend::kCompat`: the portable form uses no optional feature. Both produce the
same logical result.

## 2. Describe what you enabled

`Capabilities` tells ZeroFG what is **enabled on your logical device**, not
what the hardware could do. Fill in what you actually enabled:

| Field | Required | Source |
| --- | --- | --- |
| `effective_api_version` | ≥ `VK_API_VERSION_1_3` | the device's API version (bounded by your instance's) |
| `synchronization2_enabled` | yes | `VkPhysicalDeviceVulkan13Features::synchronization2` you enabled |
| `shader_storage_image_extended_formats_enabled` | yes | `VkPhysicalDeviceFeatures` you enabled |
| `shader_float16_enabled` | optional: half-precision resolve | `VkPhysicalDeviceVulkan12Features::shaderFloat16` you enabled |
| `subgroup_size`, `subgroup_min_size`, `subgroup_max_size`, `subgroup_supported_operations`, `subgroup_supported_stages` | optional: the subgroup fine pass (64-wide subgroups with arithmetic, ballot and shuffle in compute) | `VkPhysicalDeviceSubgroupProperties`, `VkPhysicalDeviceSubgroupSizeControlProperties` |
| `filter_cubic_enabled` | optional: hardware cubic colour | `VK_EXT_filter_cubic` / `VK_IMG_filter_cubic` you enabled |

Leave everything else at its default.

## 3. Size it

```cpp
status = zerofg->Resize(width, height, input_format, output_format);
```

Call it outside the hot path, and again whenever the picture size or a format
changes. It allocates the working resources and builds the pipelines, so call
it before the frames that need it, never in the middle of one.

- **Size.** Any picture from 64 x 64 to 16384 x 16384 runs as it is. The cost
  grows with the picture (README), so generate at the size you show, not at
  the game's internal resolution when that is larger.
- **Input format.** Any format your device can sample with linear filtering.
  If your real frames sit inside a larger image (padding, letterbox), pass an
  `active_rect`. Off-origin or larger-than-picture inputs need
  `A2B10G10R10_UNORM_PACK32`.
- **Output format.** `A2B10G10R10_UNORM_PACK32` with `STORAGE` usage is written
  directly. With `-DZEROFG_DF_DIRECT_RGBA8=ON` (off by default), ReallyZero
  can also write `R8G8B8A8_UNORM` directly when the format supports storage
  images and that output has `STORAGE` usage. This skips the 10-bit intermediate
  and its blit, so rounding can differ. The extra pipelines are created on
  first use. Both shipped and source-compiled shaders support this option.
  Keep `BLIT_DST` support for RGBA8 at resize. Outputs that take the blit
  path still need `TRANSFER_DST` usage, including pictures without `STORAGE`.

## 4. Generate a frame

```cpp
zerofg::Image previous = Wrap(real_frame_a);   // the earlier real frame
zerofg::Image current  = Wrap(real_frame_b);   // the later real frame
zerofg::Image output   = Wrap(generated_slot);

previous.sequence = id_of_a;   // see "Sequence" below
current.sequence  = id_of_b;

status = zerofg->Interpolate(command_buffer, frame_context_index,
                             previous, current, 0.5f, output);
```

Each `Image` carries the handle, the view, the **layout it is in when the
recorded work runs**, the format, the size and the usage flags. ZeroFG reads the
inputs in the layout you declare (`SHADER_READ_ONLY_OPTIMAL` or `GENERAL`).
It moves the output to its own working layout and back, so the output ends in
the layout you declared.

- **Phase.** Any phase strictly between 0 and 1: `0.5` for x2, `1/3` and
  `2/3` for x3, `0.25`, `0.5` and `0.75` for x4. Record the phases of one pair
  one after another, before the next pair, each with its own frame context
  (`frame_context_count` at least N + 1 for xN), and keep both real frames
  alive until the last one completes. The calls after the first only record
  what depends on the phase.
- **Frame contexts.** `frame_context_index` picks one of the
  `frame_context_count` independent sets of working resources. Do not reuse an
  index until the submission that last used it has completed on the GPU. With
  three contexts you can have three generations in flight.
- **One queue, in order.** The contexts share the temporal history (the
  previous pair's motion). Submit every ZeroFG command buffer to the same
  queue, in the order you recorded them.
- **Sequence.** `Image::sequence` identifies the real frame: any strictly
  increasing number, `0` for unknown. ZeroFG reuses what it kept from the
  previous pair (the frame it prepared, the motion it starts from) only when
  the new pair starts on the frame the previous pair ended on. After a gap, a
  seek, a pause or a resolution change, it simply starts fresh. Feeding
  consecutive pairs (A→B, B→C, C→D) gives the best result and the lowest cost.
- **Scene cuts.** ZeroFG notices a cut (the two frames have little in
  common where they sit) and shows the later frame whole instead of a blend of
  two scenes; a wipe or a fade, where what is lit in both still matches, is
  interpolated.

## 4b. The HUD (optional)

A host that sees how the game draws its HUD can hand it over, and the HUD then
stays crisp and in place over a moving world. Draw every HUD draw a second
time, with the game's own blend, into two planes the size of the frame: one
cleared to black (`p`) and one cleared to white (`w`). Every blend is
`out = P + under * Q`, so `p` is what the HUD adds and `w - p` how much of the
picture under it still shows, per channel.

```cpp
zerofg::Interpolator::HudPlanes hud_a{plane_p_of_a, plane_w_of_a};
zerofg::Interpolator::HudPlanes hud_b{plane_p_of_b, plane_w_of_b};
status = zerofg->Interpolate(command_buffer, frame_context_index,
                             previous, current, 0.5f, output, hud_a, hud_b);
```

The HUD that is the same in both frames and that both pairs of planes explain
is lifted off them, the frame is generated without it, and the later frame's
HUD is put back on exactly those pixels. A HUD that moves or changes stays in
the frames, and the engine's own HUD hold keeps it in place where it can. Since
1.2g (`GIT_TAG v1.2g`) the planes work at every phase: give the same planes to
every phase of a pair (x3, x4) and only the first one takes the HUD out; the
others reuse it. Planes may sit anywhere in
their images (their own `active_rect`), in any sampled colour format; the frames
must be `A2B10G10R10_UNORM_PACK32`. A missing plane, or one that does not fit,
makes the call exactly the one without planes: the HUD path never fails a
frame. Our PS2 test host drew the planes from the GS's own draw calls.

## 5. Synchronize

Your job, around the command buffer ZeroFG recorded into:

- the inputs must be written and visible before the recorded work runs (a
  semaphore wait from the queue that rendered them, or a barrier on the same
  queue);
- the output must not be in use (by your compositor, by a previous
  presentation) while ZeroFG writes it;
- before you sample or present the output, wait for the generation's
  completion (a semaphore or a fence on your submission).

ZeroFG records its internal barriers with synchronization2, and an opening
barrier so that earlier ZeroFG submissions on the same queue are visible to the
new one.

## 6. Pace

ZeroFG makes frames; the host decides when they appear. What worked in
XenDroid-ZeroFG:

- **Show R, S, R, S**: each generated frame S between the two real frames it
  came from, at the midpoint of their times. A 60 fps game becomes one output
  every 8.3 ms.
- **Expect one frame of latency, and keep it there.** S needs the next real
  frame, so every real frame is shown about one game frame later than it
  would be without frame generation. Don't add more: keep two game frames in
  flight rather than three (the third only queues), and let the presentation
  run a refresh or two ahead of its target when late frames have pushed the
  whole sequence back, instead of carrying that delay until the game stalls.
- **Only the presenter's own refusals are backpressure.** When the game waits
  for its own GPU (its previous frame still copying), that is the game's
  speed, not frame generation slowing it. Counting it as backpressure hides
  the game's real frame time, and pacing locks at the wrong rate.
- **Never drop or reorder a real frame for a generated one.** On a shared
  queue, if S is late, skip it and show the real frame on time. On its own
  device with GPU priority (below), S is never that late: XenDroid-ZeroFG
  shows every admitted S and the real frame after it waits for it.
- **Follow the game's real rate, not a rate it settled on once.** Measure the
  period from every frame interval minus the time the game waited on you (a
  trimmed mean of the last eight works), and run the output slightly faster
  while frames sit deeper than you need, until that delay is gone. A game on a
  60 Hz vsync that alternates 33 and 50 ms frames never settles on one rate,
  and a clock that waits for it to settle stays wrong.
- **When the output rhythm changes, start where the next real frame can
  actually go.** Its generated frame and predecessor were already placed on the
  old rhythm; a new rhythm that starts earlier leaves a slot nothing fills.
- **In an emulator, let a late game frame have its vblank.** A game that waits
  for the console's vblank and misses one waits for the next; releasing it at
  once (and skipping the vblank it replaces, so the game keeps its speed) keeps
  its frames continuous. Offer a frame rate cap too: a game that keeps the GPU
  at 100 % leaves frame generation no room, and capping it a little below its
  usual rate gives the same output with less lag
  ([host/xendroid/xendroid_glue/guest-pacing.patch](host/xendroid/xendroid_glue/guest-pacing.patch)).
- **In an emulator, run the guest on the panel's refresh.** A guest at the
  console's 59.94 Hz on a panel that runs at ~60.1-60.2 Hz drifts in phase
  against it, and at 60 Hz (one output per refresh, x2 from 30) every drift
  turns into latency. Our PS2 test host turned "Sync to host refresh" on by itself
  while ZeroFG is on (the guest's speed follows the host refresh within 5 %).
  Resident Evil 4 x2 on a 60 Hz panel, real age p50 / p95: 79-101 / 90-114 ms
  without it, 74-85 / 82-92 ms with it. Don't add a phase servo on top: one
  that steered the guest's phase fought the presenter and pushed the age to
  90-103 ms.
- **Don't let the display slow the game.** If presentation blocks (a busy
  compositor, a system frame cap), show fewer generated frames rather than
  making the game wait.
- **Tell the presenter about the cuts you know.** A host that knows a frame
  starts a new scene (our PS2 test host read it from the GS: the frame shares few
  textures with the one before) sets `content_break` on that frame's
  publication, and the presenter shows it with no generated frame across the
  cut.
- **One output per display refresh.** Assign each output its own refresh, in
  order. Otherwise two outputs can land on the same refresh and one is lost.
- **Give ZeroFG's work GPU priority.** When the game saturates the GPU, frame
  generation that waits behind the game's frames completes in clumps, and no
  pacing can make clumps smooth. Run ZeroFG on its own queue or device at a
  higher priority than the game's (`VK_KHR_global_priority` where the driver
  honours it). On Adreno with Turnip's KGSL backend the driver ignores it, but
  the kernel does not: [host/xendroid/adrenotools](host/xendroid/adrenotools/)
  sets the priority of the contexts the driver creates. In XenDroid-ZeroFG
  this took a saturated Arkham City from frames in bursts (a copy of 8 ms
  waiting 40 to 170 ms) to every generated frame on screen, evenly. Under GPU
  saturation, this may trade some game throughput for much lower
  frame-generation latency. Treat it as part of the integration, not as a
  tuning option: without it, two devices or contexts are not isolated in time
  under saturation, and ZeroFG's own device cannot do its job.

A host that has to generate inside the game's own present (the LSFG-style
scheme) and cannot run the presenter can use the inline pacer kit,
[host/inline](host/inline/README.md). It is smooth but it costs more latency
than the presenter, and it cannot keep up when the GPU is the limit; its
README says why, with the numbers.

## 7. Threading and teardown

An `Interpolator` is not thread-safe: record from one thread at a time. Before
destroying it, make sure no submission that used it is still running (for
example `vkQueueWaitIdle` on the ZeroFG queue). Destroying it frees every
resource it created.

## Status codes

| Status | Meaning |
| --- | --- |
| `kSuccess` | recorded |
| `kInvalidArgument` | a handle, size, format, layout or usage does not match what `Resize` was called with |
| `kUnsupported` | this device, size, format or phase cannot run ZeroFG: keep the normal path |
| `kOutOfMemory`, `kVulkanError` | a Vulkan call failed; with `kAuto`, retrying on `kCompat` is worth one try |
