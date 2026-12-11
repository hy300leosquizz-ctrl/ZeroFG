# Shader interface

Every pass uses descriptor set 0. The table gives the binding, the declaration's
name in the GLSL and its type. The fields of each push constant block are in the
linked shaders; the host layout uses the same order and sizes. `r8` and
`rgb10_a2` images are `VK_FORMAT_R8_UNORM` and
`VK_FORMAT_A2B10G10R10_UNORM_PACK32`.

| Pass and GLSL | Push constants | Bindings |
| --- | ---: | --- |
| [Crop](shaders/rc3/crop.comp) | 24 B | `0` physical_input (sampler + view) · `1` working_input (storage rgb10_a2) |
| [D0p](shaders/rc3/d0p_photo.comp) | 20 B | `0` source_a (sampler + view) · `1` source_b (sampler + view) · `2` Photo (SSBO) · `3` Counters (SSBO) |
| [D0](shaders/rc3/d0_frontend.comp) | 32 B | `0` source_image (sampler + view) · `1` pyramid_l0 (storage r8) · `2` pyramid_l1 (storage r8) · `3` pyramid_l2 (storage r8) |
| [D1](shaders/rc3/d1_evidence.comp) | 24 B | `0` pyramid_a (sampler + view) · `1` pyramid_b (sampler + view) · `2` CoarseField (SSBO) · `3` CoarseAlt (SSBO) · `4` Counters (SSBO) · `5` Photo (SSBO) |
| [D2a / D2b](shaders/rc3/d2_refine.comp) | 32 B | `0` pyramid_a (sampler + view) · `1` pyramid_b (sampler + view) · `2` CoarseField (SSBO) · `3` FineField (SSBO) · `4` CoarseAlt (SSBO) · `5` FineAlt (SSBO) · `6` Counters (SSBO) · `7` Photo (SSBO) |
| [D0a](shaders/rc3/d0a_lattice.comp) | 52 B | `0` source_image (sampler + view) · `1` block_out (storage r8) · `2` block_out_l1 (storage r8) · `3` camera_out (storage r8) · `4` Photo (SSBO) |
| [D0b](shaders/rc3/d0b_luma_full.comp) | 8 B | `0` source_image (sampler + view) · `1` luma_out (storage r8) |
| [D4c vote](shaders/rc3/d4c_camera.comp) | 16 B | `0` luma_a (sampler + view) · `1` FieldIn (SSBO) · `3` Counters (SSBO) |
| [D4c cost](shaders/rc3/d4c_cost.comp) | 8 B | `0` luma_b (sampler + view) |
| [D4c pick](shaders/rc3/d4c_pick.comp) | 0 B |  |
| [D4](shaders/rc3/d4_fine.comp) | 68 B | `0` luma_a (sampler + view) · `1` luma_b (sampler + view) · `2` FieldIn (SSBO) · `3` FieldOut (SSBO) · `4` AltIn (SSBO) · `5` Counters (SSBO) · `6` Camera (SSBO) · `7` AltOut (SSBO) · `8` AuxIn (SSBO) · `9` AuxOut (SSBO) · `10` ChangedOut (SSBO) · `11` ActiveList (SSBO) · `12` L1In (SSBO) · `13` History (SSBO) · `14` Observ (SSBO) |
| [D3](shaders/rc3/d3_cells.comp) | 84 B | `0` RawField (SSBO) · `1` CellField (SSBO) · `2` RawAlt (SSBO) · `3` CellAlt (SSBO) · `4` Counters (SSBO) · `5` Support (SSBO) · `6` History (SSBO) · `7` Observ (SSBO) · `8` Photo (SSBO) · `9` a_cells (sampler + view) |
| [D5](shaders/rc4/d5a_resolve.comp) | 128 B | `0` source_a (sampler + view) · `1` source_b (sampler + view) · `2` CellField (SSBO) · `3` output_image (storage rgb10_a2) · `4` CellAlt (SSBO) · `5` Counters (SSBO) · `6` cubic_a (sampler + view) · `7` cubic_b (sampler + view) · `8` Photo (SSBO) |
| [Slim](shaders/rc4/dirt_slim.comp) | 48 B | `0` source_a (sampler + view) · `1` source_b (sampler + view) · `2` Field (SSBO) · `3` scratch (sampler + view) · `4` out_image (storage rgb10_a2) · `5` Label (SSBO) · `6` mask_image (storage r8) · `7` mask_tex (sampler + view) |

## Chaining and partial integration

- In D0, each dispatch takes one source and writes its L0, L1 and L2 levels. D2a
  writes L1, D2b writes L0. D2's historical H0 form compiles with
  `ZFG_H1_ENABLED=0`.
- D4c uses one SSBO shared by its three dispatches. Its two candidates are
  measured in A→B pixels. D4 reads the previous field and writes another buffer
  on every pass; the passes swap buffers after a barrier.
- In D4, the A luma sample comes from the packed R8 lattice and B is a whole R8
  plane. Auxiliary bindings and buffers still present in the layout must follow
  the dispatch. D3 produces the field D5 and Slim consume: 16 bytes per cell,
  two floats of displacement, confidence and coverage.
- In D5, bindings 6 and 7 are the same images as 0 and 1 with a cubic sampler
  when that path is enabled. The output goes to an RGB10A2 scratch image. The
  linear sampler uses clamp-to-edge. The crop uses whole-texel access.
- In Slim, the same R8 mask image appears as storage at binding 6 and sampled at
  7, in `GENERAL`. Labels take 8 bytes per block: the vector packed in two half
  floats and a 32-bit flag. Dispatch steps 0 and 1 over the block grid (rounded
  up) and step 2 over the working image, in 8×8 groups with barriers between
  steps. In step 2, the `bypass` flag copies the image before Slim. Border
  protection uses bit 1; static-structure protection uses bits 2 (labels) and 4
  (apply).
- Specialisations are declared by ID in the GLSL. `CreatePasses` and
  `RecordFrame` in the dispatch are the reference for values, push structures,
  transient resources and transitions. Historical branches with no selection in
  the API are kept as code reference. The core fixes the 5×5 blur shader and the
  Compat detector.
- Keep `VK_ACCESS_2_SHADER_WRITE_BIT` as the source access between dependent
  compute passes, with suitable destinations. For images written and then
  sampled in separate passes, also respect the layout transitions.
