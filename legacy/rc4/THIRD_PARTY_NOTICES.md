# Notices and provenance

Copyright (c) 2026 hy300leosquizz-ctrl (ZeroFG).

The code in this distribution derives from the RC3/RC4 line of the ZeroFG
project. The historical shaders were selected for the paths that make up RC4.
The crop, the build, the integration interface and the choice of settings were
adapted for the standalone distribution. The MIT license of this selection is
in [LICENSE](LICENSE). The legal attribution to the original code holds however
the resulting product is named.

## External dependencies

- **Vulkan and the Vulkan headers (Khronos Group).** The library uses the Vulkan
  API and the headers supplied by the build environment. The Vulkan SDK's
  headers and the host's loader are external; their notices and licenses come
  with their own distributions.
- **Build tools.** CMake, a C++20 compiler, Python, glslang and SPIRV-Tools are
  run or supplied by the build environment. This package contains the script
  that invokes them.
