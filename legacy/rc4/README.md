# Standalone RC4

This engine derives from ZeroFG's historical RC4, a frame interpolation engine
built on block search that was discontinued in favour of another architecture.
It generates one synthetic frame in the middle of two real frames. The engine
and its shaders can be used together or as independent pieces, including in
combination with other frame generators. It is offered under the
[MIT](LICENSE) license, with the historical attribution given in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). The legal notice goes with
any reused code as the license asks. The ZeroFG name is optional in your
product. This distribution is independent of future ZeroFG versions.

## Building

You need CMake 3.22+, a C++20 compiler, Python 3, Vulkan headers and the
`glslangValidator` and `spirv-opt` tools. Use the Vulkan SDK, or put the tools
on `PATH` and point `RC4_VULKAN_INCLUDE` at the headers.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DRC4_BUILD_EXAMPLE=ON
cmake --build build --config Release
```

In a CMake project, use `add_subdirectory` and link `rc4::engine`. The example
target builds [examples/record_pair.cc](examples/record_pair.cc), a snippet for
a host that already has images and a Vulkan command buffer. The library
resolves Vulkan functions through the `vkGetInstanceProcAddr` the host passes
in. The build compiles the readable GLSL to SPIR-V and generates the headers in
the build directory.

## Profiles

| Profile | Parameters | Provenance |
| --- | --- | --- |
| Full, the default | `Grid::kFull`, `Refinement::kFull`, `SlimBlock::kB4`, `Fallback::kBlend` | 64 cells on the long axis, 4 fine passes, `fb=1+dirtgpu=2`. The base of the RC4 rounds. |
| Eco | As Full, with `Grid::kEco` | 32 cells on the long axis, `l0side=32`. |
| Frozen RC4 | As Full, with `Fallback::kContinuity` | The version of the time that kept RC3's `fb=4` fallback with Slim. |
| Reduced refinement | `Refinement::kReduced` | Two fine passes, `fine=2`. The historical Lite configuration with Slim was measured with B4 and B8 and protection on. |
| Slim B8 | `SlimBlock::kB8` | One label per 8×8 block; B4 uses 4×4. Both use a 5×5 box. `protect_static_and_border = true` turns on the historical `dirtprot=7` protection. |

With the `kBlend` fallback, pixels without a reliable warp get the 50/50 blend
at the same screen position. `kContinuity` uses the pair's correlation to lean
that blend towards B. The cut guard can keep B in both profiles. Treat other
combinations of grid, refinement, block, protection and fallback as
experimental. What each setting saves depends on the load, the resolution and
the driver.

In the historical round at 1280×720, on synthetic scenes on the Adreno 840 with
the stock driver, the GPU time per synthetic frame was **2.020 ms** for Full
RC4, **1.421 ms** for Eco and **1.659 ms** for the RC3 of that round. Those
numbers come from the historical test bench; the host's geometry, the driver,
the clocks and contention with the rest of the GPU all change them.

## Vulkan contract

- Use Vulkan 1.3 with `synchronization2` and `shaderStorageImageExtendedFormats`
  enabled. D0p needs a workgroup of 1024 invocations in X. Also check the
  128-byte push constant limit, 15 storage buffer bindings per stage and set
  (the D4 layout) and the shared memory the shaders need. The Compat path works
  with FP32, shared-memory reductions and Catmull–Rom in the shader. The Modern
  path can use float16 in D5, a fixed subgroup of 64 where supported, and cubic
  sampling if the host has already enabled it. Use `Backend::kCompat` to
  compare outputs.
- Inputs A (previous) and B (current) are 2D colour images of the same physical
  geometry and format, with single-layer, mip 0 views matching the image and
  `VK_IMAGE_USAGE_SAMPLED_BIT`. For crop or padding, use
  `VK_FORMAT_A2B10G10R10_UNORM_PACK32`. On the aligned path, formats with
  supported linear sampling are also accepted, subject to `Resize`. The host
  defines the colour interpretation of the views. Estimation uses Rec.709 luma,
  and the exposure model takes part in the decisions.
- Call `Resize` with the image's **active** size and the output format. An
  empty `ActiveRect` uses the whole image. A and B must use the same rectangle.
  The crop moves the origin to (0,0) and repeats the last column and row as
  padding up to an extent that holds the whole grid. Images that already fit
  pass straight through. The output region has the active extent and starts at
  (0,0).
- The output uses a separate image. For RGB10A2 with storage and an aligned
  geometry, the engine writes it directly. For another output format, without
  storage or with padding, the core writes an internal RGB10A2 image and blits
  it to the host's image, which needs `VK_IMAGE_USAGE_TRANSFER_DST_BIT` and
  format support. The host passes the current layout and gets the output back
  in that same layout. The only synthesis phase is 0.5.
- The host provides the device, the enabled features, valid layouts, a command
  buffer in the recording state and the external dependencies. The core puts
  barriers between its own passes. The host controls submission, the queue,
  image ownership, semaphores, fences and presentation. Keep inputs, output and
  the interpolator alive while their commands are in flight. Use one context
  per in-flight slot and wait for it to complete before reusing it, calling
  `Resize` or destroying the interpolator.
- Record and execute pairs in the same order, on an ordered queue. History is
  shared between slots. For rolling pairs, use an increasing number in
  `Image::sequence`, the same identifier for one pair's B and the next pair's
  A, with the same step between identifiers. Use 0 when the identity is unknown
  or to break continuity. Avoid recording a pair the host may abandon after the
  call. On failure, the host can present a real frame.

## Pipeline and reuse

`Crop → D0p → D0 → D1 → D2a/D2b → D0a/D0b → D4c (vote, cost, pick) → D4 × 4/2 → D3 → D5 → Slim (labels, mask, apply)`.

- **D0p** fits A's gain and bias for comparison with B and exports correlation
  and texture measures. It can be reused to check exposure and continuity
  without the rest of the estimator.
- **D0, D1, D2, D4c and D4** estimate the motion. D0 builds three R8 levels; D1
  searches for matches on the coarse level; D2 refines down to L0. D0a and D0b
  provide A's sample lattice and B's luma for the fine check. D4c provides two
  global translation candidates. D4 tests neighbours, zero, the globals and
  history, checks the local window and refines to subpixel. The fine cost is
  SAD on the 4×4 luma lattice, with support propagated from confident cells.
- **D3** prepares the field for reconstruction, computes confidence and fills
  the continuity counters and history. A record of the final field is one std430
  `vec4` per cell, in row order. `xy` is the **A → B** displacement in pixels of
  the working image, X to the right and Y down. `z` is confidence and `w` is
  coverage. In D5, the two warps at the midpoint read A at `p − v/2` and B at
  `p + v/2`. The field describes a whole pair's displacement, not a velocity
  per second.
- **D5** combines local hypotheses, evaluates photometric agreement and chooses
  the warp or the fallback. Exposure compensation affects the comparison; the
  final colour keeps the real frames' exposure. The result before cleanup is an
  RGB10A2 image.
- **Slim** can be used as a separate filter if the host provides A/B, the
  RGB10A2 image to filter and a field in D3's convention. In each B×B block it
  tests up to five hypotheses against the synthesized image. The R8 mask marks
  label changes; when applied, marked pixels blend the original colour with a
  nine-tap 5×5 box. The border and static structure are protected when
  `dirtprot=7`. It is a local two-frame heuristic.

Each module's contract is in [SHADER_INTERFACE.md](SHADER_INTERFACE.md). The
defaults and the chaining are in the dispatch in
[src/rc3/rc3_context.cc](src/rc3/rc3_context.cc).
