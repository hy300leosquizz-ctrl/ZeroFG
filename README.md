# ZeroFG

> Frame generation for mobile GPUs, built on Vulkan. **Version 1.3.**
> **On Android and iOS.**

ZeroFG multiplies a game's frame rate by the factor you choose (x2, x3 or x4)
by creating synthetic frames between the real ones. A game at 30 fps can show
60, 90 or 120.

This repository has:

- **the engine** (`include/`, `src/`, `shaders/`): records the GPU work for a
  generated frame into a command buffer you give it, so it fits any Vulkan host;
- **the presenter** (`host/presenter/`): captures the game's frames, paces the
  generated ones and presents them without slowing the game;
- **the integration notes** ([INTEGRATION.md](INTEGRATION.md)): how to bring
  ZeroFG into your own host.

## What's new in 1.3

Three new mechanisms in the engine, each with one job:
**HUD S.H.I.E.L.D.** decides what stays on the screen, **Motion R.A.N.G.E.**
improves what moves, and **Clean S.C.O.U.T.** decides where the cleanup runs.

### HUD S.H.I.E.L.D.
*Synthetic-trained Hold Inference with Explicit Learned Decisions*

Keeps the interface in place while the camera turns. Before the motion search,
the engine finds the elements that must stay fixed on the screen, so the search
never drags them along with the world. In DroidDeck, the button that used to
bend and travel during a pan now comes out whole.

It began as a neural network. To learn what a good HUD hold looks like, we
built **BacterIA**, a recurrent micro-CNN (6,901 parameters, working at a
quarter of the resolution), and trained it against real middle frames: for
every pixel it learned how far to trust the motion and how far the still
average of the two real frames. On PS2 games held out of its training it beat
our earlier HUD hold by up to 2.2 dB on the HUD. Then we used it as the
yardstick: what it had learned was distilled into a fixed rule over a few cheap
signals per cell, and the rule moved in front of the motion search instead of
after it. That rule is S.H.I.E.L.D. It cuts the network's cost by 100 %: about
394 million multiply-adds per 1280 x 720 frame, gone, while the rule itself
costs within measurement noise on the Adreno 840. And in our later lab rounds
it went past the network it learned from. No neural network runs in the game.

BacterIA itself is free to use, under the MIT license: see
[Open research, under MIT](#open-research-under-mit).

### Motion R.A.N.G.E.
*Radius-Augmented Neighbor-Guided Estimation*

Cuts the halo of scenery that seems to follow a character during a camera turn.
The estimator takes the motions found around a region as starting points and
tests whether they explain that region too. In Resident Evil 4 at x4, the
ground next to Leon's head now follows the rest of the street instead of
sticking to his outline. It replaces 1.2.1's Advanced VTF Filter, which treated
the same halo after the fact.

### Clean S.C.O.U.T.
*Skip Cleanup On Unqualified Tiles*

Finds where the cleanup can change the picture and skips the rest. From a count
of the doubt signals in each block, it drops the blocks where no pixel could
reach the filter's threshold: 5 % to 34 % fewer blocks than before on our
clips, with the output identical bit for bit. On the Adreno 840 with Turnip
(Steven's v27.0.0-R3), 2-4 % less GPU time per generated frame, in every
paired run, with the same slowest frames.

### Also in the core

- **Blend by phase (F0).** After motion compensation, each real frame weighs
  by how close the generated frame sits to it: at ¼, A weighs more; in the
  middle, both equally; at ¾, B more. A slightly softer picture, with less dirt
  and a higher score everywhere we measured.
- **One cut decision per pair.** "Was there a scene cut between A and B?" has
  the same answer for every generated frame of that pair, so it is computed once
  and reused, with identical output.

## How 1.3 compares

The same pairs and the same ruler as the 1.2 tables: we give the generators
every other frame and score them against the real one they skipped. PSNR in dB,
pooled over the pairs, higher is better, best of each row in bold. LSFG 3.1 runs
its own shaders from the user's Lossless.dll in the same harness.

### 30 -> 60, the real case

A 30 fps game shown at 60, from 60 fps gameplay videos.

| Clip (30 -> 60) | ZeroFG 1.3 | ZeroFG 1.2 | LSFG 3.1 | 1.3 vs LSFG |
| --- | --- | --- | --- | --- |
| Spider-Man 2 (web 4K60, 720p) | **21.30** | 21.14 | 20.97 | +0.33 |
| Uncharted 4 (web 4K60, 720p) | **20.87** | 20.66 | 20.39 | +0.47 |
| Forza Horizon 5 (web 4K60, 720p) | **22.03** | 21.94 | 21.65 | +0.38 |
| Arkham Knight (web 4K60, 1080p) | **28.30** | 28.18 | 27.94 | +0.36 |
| Arkham Knight (web 4K60, 720p) | **28.83** | 28.74 | 28.49 | +0.34 |
| Arkham Knight, One Man Army (web 1080p60, 720p) | **32.05** | 31.76 | 31.61 | +0.45 |

ZeroFG 1.3 is ahead of 1.2 and of LSFG 3.1 on all six clips. Pair by pair, LSFG
3.1 falls more than 0.5 dB behind 1.3 on 241 of 556 pairs; 1.3 falls that far
behind LSFG on 22.

### 15 -> 30, the stress test

The same on 30 fps sources: twice the motion.

| Clip (15 -> 30) | ZeroFG 1.3 | ZeroFG 1.2 | LSFG 3.1 | 1.3 vs LSFG |
| --- | --- | --- | --- | --- |
| Arkham City, fast pan | **25.66** | 25.18 | 24.69 | +0.97 |
| Arkham City | **24.96** | 24.83 | 24.87 | +0.09 |
| God of War II | **25.07** | 24.97 | 24.98 | +0.10 |
| Katamari Damacy 1 | **27.55** | 27.29 | 27.17 | +0.37 |
| Katamari Damacy 2 | **27.83** | 27.57 | 27.55 | +0.28 |
| Rayman (a wipe transition) | 19.83 | **20.05** | 19.36 | +0.47 |
| A reel of scene cuts | **22.54** | 22.17 | 22.12 | +0.42 |

ZeroFG 1.3 is ahead of LSFG 3.1 on all seven clips (1.2 was level with it on
two) and of 1.2 on six; the Rayman wipe gives back 0.22 dB. Pair by pair, LSFG
3.1 falls more than 0.5 dB behind 1.3 on 470 of 1,505 pairs; 1.3 on 87.

Against 1.2 on all thirteen clips, 1.3 also gains in structure (SSIM), leaves
fewer stray pixels, and loses no pair by more than 1 dB outside the Rayman wipe.
Both 1.3 columns come from the engine itself; the 1.2 column too, and it
reproduces the 1.2 release tables within 0.1 dB.

## ZeroFG on iOS 🍎

Courtesy of **[J1coding](https://github.com/J1coding)**, ZeroFG runs on the
iPhone, in ARMSX3's iOS port
([ARMSX2/ARMSX3#383](https://github.com/ARMSX2/ARMSX3/pull/383)). He ported our
presenter whole to MoltenVK: frames cross as Metal textures, every wait is a
Metal shared event, and he found and fixed two undocumented ways Core Animation
freezes the screen. On an iPhone 17 Pro Max at 120 Hz, Demon's Souls runs at 30
real frames plus 26 to 30 generated ones per second. The Apple path lives here,
credited to him: see [`host/portable`](host/portable/README.md#apple-ios).

## How it works

ZeroFG finds how every pixel moved between two real frames, then draws the
frames in between along that motion.

1. **Pyramid.** Both frames are reduced to a stack of smaller versions.
2. **HUD S.H.I.E.L.D.** The still interface is found first and kept out of the
   motion search.
3. **Camera.** On the smallest level, every shift of the whole picture is tried;
   the best is the first guess, so a fast pan does not outrun the search.
4. **Motion, coarse to fine, with R.A.N.G.E.** Each level refines the guess of
   the level above, also trying "standing still", the previous frame's answer
   and the motions of the neighbourhood.
5. **Scene cut.** A real cut shows the later frame whole; a wipe or a fade,
   where what is lit in both frames still matches, is interpolated. Decided
   once per pair.
6. **Picture and cleanup.** Both frames are blended along the motion, weighted
   by the phase; Clean S.C.O.U.T. sends only the blocks where they disagree to
   the cleanup.

## Earlier releases

- **1.2.2** (2026-11): less latency from the presenter alone: a game at half
  the refresh no longer stays one vsync late (a game locked at 30 fps: 91 ->
  78.5 ms), a game near the refresh stops dropping real frames (74 -> 57 ms),
  an erratic game's delay is capped, and one log line every 5 s says where the
  latency comes from.
- **1.2.1**: the Advanced VTF Filter (Vector Trail Fill) for the halo around a
  moving character; retired in 1.3 by Motion R.A.N.G.E.
- **1.2**: one engine, On or Off, where the old Zero's best ideas (the camera,
  the HUD, the wipe) live in the dense flow; x3 and x4 capped by the refresh;
  no latency wells (Gears of War 3 at x4: 74.7 ms). **1.2g** adds the HUD
  layer for hosts that see how the game draws its HUD.
- **1.1**: two engines, the layered Zero (RC7) and the dense-flow ReallyZero;
  any picture size; scene cuts; the `HudPlanes` path. The layered Zero was up
  to 213 dispatches per frame, three to five times ReallyZero's cost, and a
  work of art. It left the library after 1.3 and is kept in the tags up to
  `v1.3.0`.
- **1.0 to 1.0.4**: the first engine measured against ground truth, and the
  presenter: its own repository folder and a portable host kit, phase
  recovery for games on their own clock, pacing switches for hosts, lower
  latency below 30 fps, and a build guard.
- **V1** (August 2026): block motion, a confidence value and a blend; kept in
  the history.

Each release's full notes are in its
[GitHub release](https://github.com/ZeroFGLabs/ZeroFG/releases).

## Open research, under MIT

Two pieces of ZeroFG's research are released on their own under the **MIT
license**, free for any project, open or closed, with the ZeroFG name optional:

- **RC4** ([`legacy/rc4`](legacy/rc4/)): the block-search engine that came
  before the dense flow, as a standalone Vulkan library with readable GLSL
  shaders, usable whole or piece by piece. In its last lab round, at 1280 x 720
  on the Adreno 840, it took 2.02 ms per generated frame, 1.42 ms in its Eco
  profile.
- **BacterIA** ([`legacy/bacteria`](legacy/bacteria/)): the HUD micro-CNN that
  taught S.H.I.E.L.D. The PyTorch and ONNX models, the raw FP32 and FP16
  weights with their layout, a reference runner and conformance vectors, for
  anyone who wants to run it, port it or train past it.

The rest of ZeroFG keeps its dual Apache-2.0 / GPL-2.0-or-later license.

## The presenter

The ZeroFG Independent Presenter generates x2, x3 or x4
(`zerofg_multiplier`), capped by what the display refresh holds, and drains
the latency wells of one output per refresh (`zerofg_mfg_tick_retire`, on). It
carries the scene-cut mark (`content_break`) with the frame and generates
nothing across it. Measured in play on the Adreno 840:

| Measurement | Before | After |
| --- | --- | --- |
| Xendroid+, Gears of War 3 at x4: from the game's frame to the screen | wells of 120-200 ms | 74.7 ms average, no wells, the display at 120, 90 and 60 Hz (1.2) |
| PPSSPP, Naruto at 30 -> 60: refreshes per frame | uneven 1-3 | an even 2 · 2 (1.0.4) |
| XenDroid, Arkham City under a 30 fps cap: intervals at two refreshes | 38 % | 79-89 % (1.0.4) |
| XenDroid, Arkham City with the GPU 95-99 % busy: the frame copy | 40-170 ms | 1.3 ms, ZeroFG's device at high priority (1.0) |
| XenDroid, Modern Warfare 3 capped at 40: lag, ~80 fps on screen | 70 ms | 55 ms (1.0.2) |

The [presenter's README](host/presenter/README.md) has the details, and how to
tune it for a new host.

For hosts that generate inside the game's present, LSFG-style, and cannot run
the presenter, there is a smaller option: the
[inline pacer kit](host/inline/README.md). It is smooth, but it is the lesser
option: more latency than the presenter (~64 against 55-60 ms on the Adreno
840), and it falls back to the real frames when the GPU is the limit.

## Requirements

- A Vulkan 1.3 device with `synchronization2` and
  `shaderStorageImageExtendedFormats` enabled.
- `A2B10G10R10_UNORM_PACK32` storage images that can be blitted from, and an
  input format that can be sampled with linear filtering (`R8_UNORM` storage
  images too for the HUD path).
- A picture from 64 x 64 to 16384 x 16384.

Optional features the device has enabled make it faster (half-precision
colour, 64-wide subgroups, cubic filtering). Every backend gives the same
logical result.

## Building the engine

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

This builds the static library `zerofg` (alias `zerofg::zerofg`). The shaders
ship compiled (`shaders/prebuilt`), so a host needs no shader tools. With
Python 3, `glslangValidator` and `spirv-opt` from the Vulkan SDK (set
`VULKAN_SDK`, or put both on `PATH`) they are compiled from `shaders/`
instead; `-DZEROFG_PREBUILT_SHADERS=ON|OFF` forces one or the other. After
changing a shader, build `zerofg_update_prebuilt_shaders` and commit
`shaders/prebuilt` with it (`zerofg_check_prebuilt_shaders` fails while they
differ). The Vulkan headers come from
`find_package(Vulkan)`, or from `-DZEROFG_VULKAN_HEADERS_DIR=<dir>`; with the
Android NDK toolchain, the NDK's own headers are used. The library never links
a Vulkan loader: every entry point comes from the `vkGetInstanceProcAddr` you
pass in.

```cmake
add_subdirectory(third_party/ZeroFG)
target_link_libraries(my_host PRIVATE zerofg::zerofg)
```

Or let CMake fetch it:

```cmake
include(FetchContent)
FetchContent_Declare(zerofg
  GIT_REPOSITORY https://github.com/ZeroFGLabs/ZeroFG.git
  GIT_TAG v1.3.0)
FetchContent_MakeAvailable(zerofg)
target_link_libraries(my_host PRIVATE zerofg::zerofg)
```

Built and checked on Windows (clang, llvm-mingw) and Android (NDK r29,
arm64-v8a). The presenter builds in any Android host through
[`host/portable`](host/portable/), whose README lists what a host has to do.

ZeroFG 1.2 and 1.3 have been runtime-validated in games on the Adreno 840 (Xendroid+,
x2 to x4); its engine is also timed on the Adreno 650 and checked against
ground truth on a Radeon Vega in the laboratory.


## Support ZeroFG

If you enjoy ZeroFG and would like to support its continued open-source
development and testing, [buy us a coffee](https://buymeacoffee.com/Hy300leosquizz).
Every contribution is genuinely appreciated!

## Contact

Questions, integration help and collaboration: **fgzerofg@gmail.com**.

## Development and credits

ZeroFG is developed through human–AI collaboration.

- **hy300leosquizz** ([`hy300leosquizz-ctrl`](https://github.com/hy300leosquizz-ctrl)) — creator and maintainer. Lawyer by trade, Formula 1 podcast presenter by passion, and software architect by sheer determination and curiosity, developing latent talents after asking himself whether he could modify a few features in emulators and falling down the rabbit hole for months: he drew the architecture, set the direction, had an instinct trust rate of 98%, became an expert in Vulkan and in frame generation features and capabilities, made every final call, and ran every test on his own phones, usually a hot one.
- **Zeromeia** — the project name for an AI development collaborator powered by ChatGPT by OpenAI: architecture, runtime and log analysis, experiment design, code review, documentation and release preparation.
- **Zé Raio** — the project name for an AI development collaborator powered by Claude by Anthropic: implementation, the measurement laboratory, log analysis, documentation and release preparation.

### Contributors

- **J1coding** ([`J1coding`](https://github.com/J1coding)) — the iOS adaptation. He brought ZeroFG to the iPhone in ARMSX3's iOS port ([ARMSX2/ARMSX3#383](https://github.com/ARMSX2/ARMSX3/pull/383)) and wrote the host kit's Apple path (MoltenVK): frames handed over as Metal textures, timelines on Metal shared events in place of sync files, device B on a queue family of its own, present targets on Core Animation's clock and capped under its hidden ~35 ms lead limit, and the presenter holding its work while the app is in the background. See [`host/portable`](host/portable/README.md#apple-ios).

AI-generated analysis, designs, code and documentation are engineering inputs. Final decisions, device testing, validation and publication stay with the human maintainer. The names Zeromeia and Zé Raio describe the project's use of ChatGPT and Claude and do not imply sponsorship or endorsement by OpenAI or Anthropic.

## License

Dual-licensed: you may use ZeroFG under the **Apache License, Version 2.0**
([`LICENSE`](LICENSE)) or under the **GNU General Public License, version 2 or
(at your option) any later version** ([`LICENSE-GPL-2.0`](LICENSE-GPL-2.0)), at
your option (`SPDX-License-Identifier: Apache-2.0 OR GPL-2.0-or-later`).

The GPL option lets ZeroFG go into hosts that are GPL-2.0-only, such as RPCS3
and its ports, which cannot take Apache-2.0 code. Every other host can keep
using it under Apache-2.0 exactly as before.

Unless you state otherwise, a contribution you submit for inclusion in ZeroFG
is dual-licensed the same way, with no additional terms or conditions.

Bringing ZeroFG into your project? [`ATTRIBUTION.md`](ATTRIBUTION.md) has a
ready-to-paste notice and says what each license asks of you.

The standalone packages in [`legacy/rc4`](legacy/rc4/) and
[`legacy/bacteria`](legacy/bacteria/) are under the MIT license instead, each
with its own `LICENSE` and `THIRD_PARTY_NOTICES.md`.

Three files keep Xenia's BSD 3-Clause license, which goes with either option
([`LICENSE-Xenia`](host/xendroid/LICENSE-Xenia)): in `host/xendroid/`,
`vulkan_presenter_zerofg_device_context.inc` (adapted from Xenia's presenter)
and `xendroid_glue/vulkan_presenter_zerofg_glue.cc` (an excerpt of it); and
`host/portable/include/xenia/base/frame_stats.h`, from XenDroid's Xenia source
tree. A provenance check found no code shared with Xenia or XenDroid in any
other file.
