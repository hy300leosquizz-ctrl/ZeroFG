# RC4 independente

Este motor deriva do RC4 histÃ³rico do ZeroFG, uma geraÃ§Ã£o de interpolaÃ§Ã£o baseada em busca por blocos, descontinuada em favor de outra arquitetura. Ele gera um quadro sintÃ©tico no meio de dois quadros reais. O motor e os shaders podem ser utilizados em conjunto ou como peÃ§as independentes, inclusive em combinaÃ§Ã£o com o DD-FG. A contribuiÃ§Ã£o Ã© oferecida sob a licenÃ§a [MIT](LICENSE), com a atribuiÃ§Ã£o histÃ³rica indicada em [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). O aviso legal acompanha o cÃ³digo reaproveitado conforme a licenÃ§a. A marca ZeroFG Ã© opcional no produto. A distribuiÃ§Ã£o Ã© independente de futuras versÃµes.

## Compilar

Ã‰ preciso CMake 3.22+, compilador C++20, Python 3, cabeÃ§alhos Vulkan e as ferramentas `glslangValidator` e `spirv-opt`. Use o Vulkan SDK ou indique as ferramentas no PATH e os cabeÃ§alhos em `RC4_VULKAN_INCLUDE`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DRC4_BUILD_EXAMPLE=ON
cmake --build build --config Release
```

Em um projeto CMake, use `add_subdirectory` e vincule `rc4::engine`. O alvo de exemplo compila [examples/record_pair.cc](examples/record_pair.cc), um trecho para encaixar no host que jÃ¡ tem imagens e um command buffer Vulkan. A biblioteca resolve funÃ§Ãµes Vulkan pelo `vkGetInstanceProcAddr` informado pelo host. O build compila os GLSL legÃ­veis para SPIR-V e gera os cabeÃ§alhos no diretÃ³rio de build.

## Perfis

| Perfil | ParÃ¢metros | ProveniÃªncia |
| --- | --- | --- |
| Completo, padrÃ£o | `Grid::kFull`, `Refinement::kFull`, `SlimBlock::kB4`, `Fallback::kBlend` | 64 cÃ©lulas no eixo maior, 4 passadas finas, `fb=1+dirtgpu=2`. Base das rodadas de RC4. |
| Eco | Como Completo, com `Grid::kEco` | 32 cÃ©lulas no eixo maior, `l0side=32`. |
| RC4 congelado | Como Completo, com `Fallback::kContinuity` | A versÃ£o de Ã©poca que manteve o fallback `fb=4` do RC3 com o Slim. |
| Refinamento reduzido | `Refinement::kReduced` | Duas passadas finas, `fine=2`. A configuraÃ§Ã£o histÃ³rica Lite com Slim foi medida com B4 e B8 e proteÃ§Ã£o ligada. |
| Slim B8 | `SlimBlock::kB8` | Um rÃ³tulo por bloco de 8Ã—8. B4 usa 4Ã—4. O box dos dois Ã© de 5Ã—5. `protect_static_and_border = true` ativa a proteÃ§Ã£o histÃ³rica `dirtprot=7`. |

No fallback `kBlend`, os pixels sem warp confiÃ¡vel recebem a mistura 50/50 no mesmo ponto da tela. `kContinuity` usa a correlaÃ§Ã£o do par para modular essa mistura em direÃ§Ã£o a B. O guard de corte pode manter B nos dois perfis. Trate outras combinaÃ§Ãµes de grade, refinamento, bloco, proteÃ§Ã£o e fallback como experimentais. A economia de cada ajuste depende da carga, da resoluÃ§Ã£o e do driver.

Na rodada histÃ³rica a 1280Ã—720, em cenas sintÃ©ticas na Adreno 840 com o driver de estoque, os tempos GPU por quadro sintÃ©tico foram **2,020 ms** no RC4 Completo, **1,421 ms** no Eco e **1,659 ms** no RC3 daquela rodada. A mediÃ§Ã£o usava a bancada histÃ³rica. A geometria do host, o driver, os clocks e a disputa com o restante da GPU influenciam os tempos.

## Contrato Vulkan

- Use Vulkan 1.3 com `synchronization2` e `shaderStorageImageExtendedFormats` habilitados. O D0p precisa de um grupo com 1024 invocaÃ§Ãµes no eixo X. Confira tambÃ©m os limites de 128 bytes de push constants, 15 bindings de storage buffer por estÃ¡gio/conjunto (layout D4) e a capacidade de memÃ³ria compartilhada para os shaders. O caminho Compat funciona com FP32, reduÃ§Ã£o em memÃ³ria compartilhada e Catmullâ€“Rom por shader. O caminho Modern pode usar float16 em D5, subgroup fixo de 64 quando compatÃ­vel e amostragem cÃºbica se o host jÃ¡ habilitou a capacidade. Use `Backend::kCompat` para comparar saÃ­das.
- As entradas A (anterior) e B (atual) sÃ£o imagens 2D de cor da mesma geometria fÃ­sica e formato, com views de uma camada e mip 0 correspondendo Ã  imagem e `VK_IMAGE_USAGE_SAMPLED_BIT`. Para crop ou padding, use `VK_FORMAT_A2B10G10R10_UNORM_PACK32`. No caminho alinhado tambÃ©m se aceitam formatos com amostragem linear suportada, sujeitos a `Resize`. O host define a interpretaÃ§Ã£o de cor das views. A estimaÃ§Ã£o usa luma Rec.709 e o modelo de exposiÃ§Ã£o participa das decisÃµes.
- Chame `Resize` com o tamanho **ativo** da imagem e o formato de saÃ­da. Um `ActiveRect` vazio usa a imagem inteira. A e B devem usar o mesmo retÃ¢ngulo. O crop traduz a origem para (0,0) e repete a Ãºltima coluna e linha no padding atÃ© uma extensÃ£o que comporta a grade inteira. Imagens jÃ¡ adequadas passam direto. A regiÃ£o de saÃ­da tem a extensÃ£o ativa e comeÃ§a em (0,0).
- A saÃ­da usa uma imagem distinta. Em RGB10A2 com storage e geometria alinhada, a escrita Ã© direta. Para saÃ­da de outro formato, sem storage ou com padding, o core grava RGB10A2 interno e usa blit para a imagem do host, que precisa de `VK_IMAGE_USAGE_TRANSFER_DST_BIT` e suporte de formato. O host entrega o layout corrente e recebe a saÃ­da no mesmo layout informado. A Ãºnica fase de sÃ­ntese Ã© 0,5.
- O host fornece o device, as capacidades habilitadas, os layouts vÃ¡lidos, um command buffer em gravaÃ§Ã£o e as dependÃªncias externas. O core pÃµe barreiras entre seus prÃ³prios passes. O host controla submissÃ£o, fila, propriedade de imagens, semÃ¡foros, fences e apresentaÃ§Ã£o. Mantenha entradas, saÃ­da e o interpolador vivos enquanto seus comandos estiverem em voo. Use um contexto por slot em voo e espere sua conclusÃ£o antes de reutilizÃ¡-lo ou antes de chamar `Resize` ou destruir o interpolador.
- Grave e execute os pares na mesma ordem, em uma fila ordenada. O histÃ³rico Ã© compartilhado entre slots. Para pares rolantes, use um nÃºmero crescente em `Image::sequence`, com o mesmo identificador para B de um par e A do prÃ³ximo, e mantenha o mesmo intervalo entre identificadores. Use 0 quando a identidade for desconhecida ou para quebrar a continuidade. Evite gravar um par que o host possa abandonar apÃ³s a chamada. Em caso de falha, o host pode apresentar um quadro real.

## Pipeline e reuso

`Crop â†’ D0p â†’ D0 â†’ D1 â†’ D2a/D2b â†’ D0a/D0b â†’ D4c (voto, custo, escolha) â†’ D4 Ã— 4/2 â†’ D3 â†’ D5 â†’ Slim (rÃ³tulos, mÃ¡scara, aplicaÃ§Ã£o)`.

- **D0p** ajusta ganho e viÃ©s de A para comparaÃ§Ã£o com B e exporta correlaÃ§Ã£o e medidas de textura. Pode ser reaproveitado para verificar exposiÃ§Ã£o e continuidade sem o restante do estimador.
- **D0, D1, D2, D4c e D4** estimam o movimento. D0 constrÃ³i trÃªs nÃ­veis R8; D1 busca correspondÃªncias no grosso; D2 refina atÃ© L0. D0a e D0b fornecem a malha de amostras de A e a luma de B para a verificaÃ§Ã£o fina. D4c fornece duas candidatas globais por translaÃ§Ã£o. D4 testa vizinhos, zero, globais e histÃ³rico, verifica a janela local e refina em subpixel. O custo fino Ã© SAD na malha de luma 4Ã—4, com suporte propagado de cÃ©lulas confiantes.
- **D3** prepara o campo para reconstruÃ§Ã£o, calcula a confianÃ§a e preenche os contadores de continuidade e o histÃ³rico. Um registro do campo final Ã© um `vec4` std430 por cÃ©lula, em ordem linha a linha. `xy` Ã© deslocamento **A â†’ B** em pixels da imagem de trabalho, com X Ã  direita e Y abaixo. `z` Ã© confianÃ§a e `w` Ã© cobertura. Em D5, os dois warps no ponto intermediÃ¡rio consultam A em `p âˆ’ v/2` e B em `p + v/2`. O campo descreve deslocamento de par inteiro, nÃ£o velocidade por segundo.
- **D5** combina hipÃ³teses locais, avalia o acordo fotomÃ©trico e escolhe warp ou fallback. A compensaÃ§Ã£o de exposiÃ§Ã£o afeta a comparaÃ§Ã£o, e a cor final conserva a exposiÃ§Ã£o dos reais. O resultado anterior Ã  limpeza Ã© uma imagem RGB10A2.
- **Slim** pode ser usado como filtro separado se o host fornecer A/B, a imagem RGB10A2 a filtrar e um campo com a convenÃ§Ã£o de D3. Em cada BÃ—B, testa atÃ© cinco hipÃ³teses contra a imagem sintetizada. A mÃ¡scara R8 reflete mudanÃ§as de rÃ³tulo; na aplicaÃ§Ã£o, os pixels marcados misturam a cor original com o box 5Ã—5 de nove taps. A borda e a estrutura estÃ¡tica sÃ£o protegidas se `dirtprot=7`. Isso Ã© uma heurÃ­stica local de dois quadros.

O contrato de cada mÃ³dulo estÃ¡ em [SHADER_INTERFACE.md](SHADER_INTERFACE.md). Os defaults e o encadeamento estÃ£o no dispatch de [src/rc3/rc3_context.cc](src/rc3/rc3_context.cc).
