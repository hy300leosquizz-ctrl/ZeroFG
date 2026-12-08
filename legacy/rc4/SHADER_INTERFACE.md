# Interface dos shaders

Cada passe usa o conjunto de descritores 0. A tabela indica o binding, o nome da declaraÃ§Ã£o no GLSL e o tipo. Os campos de cada bloco de push constants estÃ£o nos links para os shaders. O layout no host usa a mesma ordem e tamanhos. As imagens `r8` e `rgb10_a2` sÃ£o `VK_FORMAT_R8_UNORM` e `VK_FORMAT_A2B10G10R10_UNORM_PACK32`.

| Passe e GLSL | Push constants | Bindings |
| --- | ---: | --- |
| [Crop](shaders/rc3/crop.comp) | 24 B | `0` physical_input (sampler + view) Â· `1` working_input (storage rgb10_a2) |
| [D0p](shaders/rc3/d0p_photo.comp) | 20 B | `0` source_a (sampler + view) Â· `1` source_b (sampler + view) Â· `2` Photo (SSBO) Â· `3` Counters (SSBO) |
| [D0](shaders/rc3/d0_frontend.comp) | 32 B | `0` source_image (sampler + view) Â· `1` pyramid_l0 (storage r8) Â· `2` pyramid_l1 (storage r8) Â· `3` pyramid_l2 (storage r8) |
| [D1](shaders/rc3/d1_evidence.comp) | 24 B | `0` pyramid_a (sampler + view) Â· `1` pyramid_b (sampler + view) Â· `2` CoarseField (SSBO) Â· `3` CoarseAlt (SSBO) Â· `4` Counters (SSBO) Â· `5` Photo (SSBO) |
| [D2a / D2b](shaders/rc3/d2_refine.comp) | 32 B | `0` pyramid_a (sampler + view) Â· `1` pyramid_b (sampler + view) Â· `2` CoarseField (SSBO) Â· `3` FineField (SSBO) Â· `4` CoarseAlt (SSBO) Â· `5` FineAlt (SSBO) Â· `6` Counters (SSBO) Â· `7` Photo (SSBO) |
| [D0a](shaders/rc3/d0a_lattice.comp) | 52 B | `0` source_image (sampler + view) Â· `1` block_out (storage r8) Â· `2` block_out_l1 (storage r8) Â· `3` camera_out (storage r8) Â· `4` Photo (SSBO) |
| [D0b](shaders/rc3/d0b_luma_full.comp) | 8 B | `0` source_image (sampler + view) · `1` luma_out (storage r8) |
| [D4c voto](shaders/rc3/d4c_camera.comp) | 16 B | `0` luma_a (sampler + view) Â· `1` FieldIn (SSBO) Â· `3` Counters (SSBO) |
| [D4c custo](shaders/rc3/d4c_cost.comp) | 8 B | `0` luma_b (sampler + view) |
| [D4c escolha](shaders/rc3/d4c_pick.comp) | 0 B |  |
| [D4](shaders/rc3/d4_fine.comp) | 68 B | `0` luma_a (sampler + view) Â· `1` luma_b (sampler + view) Â· `2` FieldIn (SSBO) Â· `3` FieldOut (SSBO) Â· `4` AltIn (SSBO) Â· `5` Counters (SSBO) Â· `6` Camera (SSBO) Â· `7` AltOut (SSBO) Â· `8` AuxIn (SSBO) Â· `9` AuxOut (SSBO) Â· `10` ChangedOut (SSBO) Â· `11` ActiveList (SSBO) Â· `12` L1In (SSBO) Â· `13` History (SSBO) Â· `14` Observ (SSBO) |
| [D3](shaders/rc3/d3_cells.comp) | 84 B | `0` RawField (SSBO) Â· `1` CellField (SSBO) Â· `2` RawAlt (SSBO) Â· `3` CellAlt (SSBO) Â· `4` Counters (SSBO) Â· `5` Support (SSBO) Â· `6` History (SSBO) Â· `7` Observ (SSBO) Â· `8` Photo (SSBO) Â· `9` a_cells (sampler + view) |
| [D5](shaders/rc4/d5a_resolve.comp) | 128 B | `0` source_a (sampler + view) Â· `1` source_b (sampler + view) Â· `2` CellField (SSBO) Â· `3` output_image (storage rgb10_a2) Â· `4` CellAlt (SSBO) Â· `5` Counters (SSBO) Â· `6` cubic_a (sampler + view) Â· `7` cubic_b (sampler + view) Â· `8` Photo (SSBO) |
| [Slim](shaders/rc4/dirt_slim.comp) | 48 B | `0` source_a (sampler + view) Â· `1` source_b (sampler + view) Â· `2` Field (SSBO) Â· `3` scratch (sampler + view) Â· `4` out_image (storage rgb10_a2) Â· `5` Label (SSBO) Â· `6` mask_image (storage r8) Â· `7` mask_tex (sampler + view) |

## Encadeamento e integraÃ§Ã£o parcial

- Em D0, cada dispatch recebe uma fonte e grava os seus nÃ­veis L0, L1 e L2. D2a grava L1, D2b grava L0. A forma histÃ³rica H0 de D2 compila com `ZFG_H1_ENABLED=0`.
- D4c usa um SSBO compartilhado pelos trÃªs despachos. Seus dois candidatos sÃ£o medidos em pixels Aâ†’B. D4 lÃª o campo anterior e escreve em outro buffer a cada passada. As passadas alternam os buffers depois de uma barreira.
- Em D4, a amostra luma A vem da malha R8 compactada e B Ã© um plano R8 inteiro. Bindings auxiliares e buffers ainda presentes no layout devem seguir o dispatch. D3 gera o campo consumido por D5 e Slim. Seus 16 bytes por cÃ©lula sÃ£o dois floats de deslocamento, confianÃ§a e cobertura.
- Em D5, os bindings 6 e 7 sÃ£o as mesmas imagens que 0 e 1 com sampler cÃºbico quando esse caminho estÃ¡ habilitado. A saÃ­da fica em scratch RGB10A2. O sampler linear usa clamp-to-edge. O crop usa acesso por texel inteiro.
- No Slim, a mesma imagem R8 da mÃ¡scara aparece como storage no binding 6 e amostrada no 7, em `GENERAL`. Os rÃ³tulos ocupam 8 bytes por bloco, com o vetor empacotado em duas meias precisÃµes e uma flag de 32 bits. Despache os passos 0 e 1 sobre a grade de blocos (arredondada para cima) e o passo 2 sobre a imagem de trabalho. Use grupos de 8Ã—8 e barreiras entre passos. No passo 2, a flag `bypass` copia a imagem antes do Slim. A proteÃ§Ã£o de borda usa bit 1 e a de estrutura estÃ¡tica usa bits 2 (rÃ³tulo) e 4 (aplicaÃ§Ã£o).
- As especializaÃ§Ãµes estÃ£o declaradas por ID no GLSL. `CreatePasses` e `RecordFrame` no dispatch sÃ£o a referÃªncia para valores, estruturas de push, recursos provisÃ³rios e transiÃ§Ãµes. Ramos histÃ³ricos sem seleÃ§Ã£o na API tÃªm finalidade de referÃªncia de cÃ³digo. O core fixa o shader de blur 5Ã—5 e o detector Compat.
- Preserve `VK_ACCESS_2_SHADER_WRITE_BIT` como acesso de origem entre os passes compute dependentes, com destinos apropriados. Para imagens escritas e depois amostradas em passes separados, respeite tambÃ©m as transiÃ§Ãµes de layout.
