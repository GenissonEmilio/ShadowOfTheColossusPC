# v1.2.18 — Apresentação, gráficos e saves no desktop

## Português

- A apresentação reutiliza os resultados de filtros FXAA/FSR quando o jogo
  repete a mesma imagem. O indicador de FPS, o menu F1 e os shaders personalizados com animação
  continuam sendo atualizados. Trocas de imagem, resolução, orientação e opções
  invalidam o resultado anterior. No Windows, esse cache fica **experimental e
  desligado por padrão**; `SOTC_PRESENT_CACHE=1` permite testá-lo. No Linux fica
  ativo, com `SOTC_PRESENT_CACHE=0` para comparação.
- O fallback GS assíncrono deixa a janela continuar processando entrada e F1
  enquanto aguarda a primeira captura do worker, em vez de forçar uma espera
  síncrona na thread da janela.
- Efeitos OpenGL deixam de ler um histórico de imagem ainda não preenchido
  após criar ou redimensionar os buffers. Cópias e desfoques intermediários
  preservam a ordem das composições anteriores.
- O RecompLauncher ganha **USA campaign language**, separado de **F1 settings
  language**. A escolha de inglês ou português da campanha USA passa a ser
  compartilhada com o launcher. PAL continua com o seletor próprio de idiomas.
- O Windows preserva preferências de GPU já escolhidas pelo usuário e outras
  opções gráficas do executável. Na ausência de preferência de GPU, solicita
  alto desempenho. Builds por CMake usam os mesmos indicadores de GPU da CI.
- O jogo Windows carrega a base de mapeamentos de controles já incluída no
  launcher. Isso cobre controles ausentes da base embutida do GLFW, incluindo
  o DualSense Edge. Mapeamentos personalizados continuam tendo prioridade.
- O configurador reconhece controles mapeados e abre uma visualização ao vivo
  dos botões e analógicos, sem exigir as 20 etapas manuais. O assistente manual
  continua disponível para controles desconhecidos ou por escolha do usuário.
  As instruções seguem o idioma do launcher: inglês, português ou espanhol;
  a seleção japonesa usa inglês nessa ferramenta. Perfis existentes são preservados.
- O menu F1 mantém rótulos e valores em colunas separadas, inclusive em janelas
  estreitas. O contador de FPS não salta ao carregar um estado com F8.
- A montagem do arquivo de estado rápido sai da thread do jogo. Em três pares
  alternados com uma VM sintética de 50,55 MB, a pausa mediana de captura e
  validação do F5 caiu de 284,65 para 207,75 ms (27%). Esse resultado mede
  salvamento sintético, não ganho de FPS na campanha.

Esta atualização modifica o runtime e requer uma recompilação na primeira
preparação desktop. Mantenha a pasta de dados e os cartões de memória. Estados
rápidos dependem da identidade do executável que os criou; mantenha o pacote
anterior se precisar abrir um estado rápido antigo. O APK ARM64 0.2.1 acompanha
esta release sem alterações; esta atualização é do desktop.

Os relatos de baixo FPS na RX 560X e Intel HD 3000, congelamentos específicos de
driver e artefatos de algumas cenas ainda precisam de confirmação nas máquinas
e cenas dos jogadores. Não são considerados encerrados apenas por passar nos
testes sintéticos. Não foi adicionado um backend Vulkan.

A comparação Windows em janela oculta encontrou pausas na etapa final de
apresentação nas duas versões, com grande variação por ordem de execução. O
teste do cache não sustentou um ganho estável, por isso ele não será ativado
automaticamente no Windows. `SOTC_PRESENT_STALL_TRACE=1` registra chamadas
concluídas de apresentação que demoram pelo menos 100 ms para ajudar no diagnóstico.

## English

- Presentation reuses existing FXAA/FSR offscreen results when the same game
  image is repeated. The FPS overlay, F1 menu and animated custom shaders keep updating.
  New images, dimensions, orientation and filter settings invalidate the cache.
  On Windows this cache is **experimental and off by default**; set
  `SOTC_PRESENT_CACHE=1` to test it. Linux enables it, with
  `SOTC_PRESENT_CACHE=0` available for comparison.
- The asynchronous GS fallback no longer forces the window to wait for its
  first worker capture before processing input and F1.
- OpenGL effects wait for valid temporal history after target creation or
  resize. Intermediate copies and blurs preserve preceding composites.
- RecompLauncher gains **USA campaign language**, separate from **F1 settings
  language**, sharing the USA English/Brazilian Portuguese choice with the
  standalone launcher. PAL keeps its edition-specific language selector.
- Windows GPU selection preserves explicit user choices and unrelated graphics
  fields; it requests high performance when no GPU preference exists. CMake
  source builds use the same GPU driver hints as CI builds.
- The Windows game loads the controller database already shipped with the
  launcher, covering devices absent from GLFW's embedded mappings, including
  DualSense Edge. Custom mappings keep priority.
- Recognized controllers open a live automatic-mapping preview instead of the
  20-step manual wizard. Manual setup remains available for unknown devices or
  explicit remapping. Setup instructions follow the launcher language: English,
  Portuguese or Spanish, with an English fallback for Japanese. Existing profiles
  are preserved.
- F1 labels and values fit separate columns in narrow windows. Loading with F8
  no longer produces an artificial FPS spike.
- Quick-state archive assembly moves off the game thread. Three alternating
  pairs on a synthetic 50.55 MB VM reduced median F5 capture/validation pause
  from 284.65 to 207.75 ms (27%). This is a synthetic save measurement, not a
  campaign FPS improvement.

The runtime changed, so the first desktop preparation recompiles the game.
Keep existing player data and memory cards. Quick states require the executable
identity that created them; keep the previous package to reopen older quick
states. The signed ARM64 APK 0.2.1 is carried forward unchanged; this update
targets desktop.

The RX 560X/Intel HD 3000 slowdowns, driver-specific freezes and some campaign
visual artifacts still need confirmation on the reporters' hardware/scenes.
Synthetic checks alone do not close those reports. No Vulkan backend is added.

Hidden-window Windows A/B runs showed stalls in the final presentation stage
in both versions, with substantial run-order variation. The cache comparison
did not establish a stable gain, so it is not enabled automatically on Windows.
`SOTC_PRESENT_STALL_TRACE=1` records completed presentation calls taking at
least 100 ms to help investigate these stalls.
