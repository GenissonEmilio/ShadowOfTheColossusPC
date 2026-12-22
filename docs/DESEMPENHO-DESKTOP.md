# Desempenho no desktop

A análise parte da v1.2.9 (`1746b71`). A branch candidata traz para essa base
os quatro commits do [PR #42][pr] e otimiza o avanço de ciclos no interpretador
da VU1. As duas edições percorrem caminhos diferentes de renderização.

## Etapa 4 da preparação

O GAMECORE compila com `-O1` no kit Clang. O `last-prepare.log` separa captura, geração,
compilação e link. Na linha `compile stage=gamecore`, `built` e `cached`
indicam quantos objetos foram compilados e reaproveitados. Compare também
`workers`, `optimization` e o fingerprint em `compile-inputs`.

Objetos novos de um kit Clang verificado podem ser reaproveitados quando o
mesmo kit muda de diretório ou o AppImage recebe outro ponto de montagem. O
novo executável é ligado com o runtime da versão atual. Objetos antigos ainda
funcionam com a chave original no mesmo caminho. A primeira preparação após
mover um kit com objetos antigos pode precisar recompilar. Mudanças reais no
compilador, nas bibliotecas usadas na compilação, nos headers ou no código
gerado invalidam o cache correspondente.

## Evidência dos relatos

| Edição e máquina | Observação nos logs | O que vale medir primeiro |
| --- | --- | --- |
| USA, Windows, Ryzen 7 2700U e Radeon RX 560X | Os quatro logs identificam a RX 560X no OpenGL. No quarto log, entre as amostras de 25 e 50 s, a janela apresenta perto de 100 vezes/s, com 19,2 a 28,3 quadros novos/s e zero interpolados. A contagem de instruções VU1 é zero nesses intervalos. | CPU da thread do jogo e da thread de renderização, espera entre elas, custo de apresentação, versão do driver e resolução interna. |
| PAL, Linux, Core i3-2330M e Intel HD 3000 | No log da v1.2.6, a janela fica perto de 60 apresentações/s enquanto a cena cai para 1–2 quadros novos/s. Na amostra de 60 s há 24,7 milhões de instruções VU1 em cerca de 5 s. O custo médio informado para o worker GS é 150,3 ms por quadro, incluindo 106,9 ms em desenho. | VU1/VIF1 e preparação/envio dos draws do GS, com perfil da mesma cena. |

Os números vêm da [issue #23][issue], do [quarto log da RX 560X][rx-log] e do
[log PAL da v1.2.6][pal-log]. As sessões usaram cenas e configurações variadas.
Os contadores de carga dos logs antigos do Windows inferiam ocupação por tempo
de espera. Na v1.2.9, a linha `[load] source=thread-cpu` registra tempo de CPU
por thread, incluindo o renderizador nativo e a janela.

## Colossos e cenas travadas (depois da v1.2.42)

Medições no Linux, Core i5-13420H, RTX 3050, edição USA, 1× (512 × 448),
janela oculta, sem geração de quadros. As duas versões rodam ao mesmo tempo,
em núcleos iguais e trocados a cada repetição. São medianas de três
repetições por cena, em savestates, com 9 s (CPU limitada) ou 12 s medidos.
"CPU limitada" é um processo concorrente em cada núcleo usado. O tempo é de
CPU da thread do jogo por quadro. A coluna "antes" usa a colisão da v1.2.42
e já inclui a correção dos VBlanks, que não mudou o FPS.

| Cena | Antes | Depois |
| --- | --- | --- |
| Pé de Quadratus, CPU limitada | 42,6 FPS, 10,6 ms | 51,1 FPS, 8,9 ms |
| Pé de Quadratus | 58,3 FPS, 12,1 ms | 57,7 FPS, 10,1 ms |
| Ombro de Gaius, CPU limitada | 57,1 FPS, 6,8 ms | 57,1 FPS, 6,5 ms |
| Ombro de Gaius | 59,2 FPS, 9,3 ms | 59,1 FPS, 9,0 ms |
| Campo aberto | 58,6 FPS, 8,7 ms | 58,4 FPS, 8,4 ms |

O p95 quase não muda: 34,5 e 34,0 ms ao pé de Quadratus com a CPU limitada.
Diferenças de até 1 FPS sem a limitação estão dentro do ruído. Na Intel UHD,
a CPU por quadro ao pé de Quadratus caiu de 8,7 para 8,0 ms. O FPS dela não
vale como medida, porque a GPU estava ocupada por outro programa.

- **Perto dos colossos** o peso extra está na CPU: a colisão testa a pele
  inteira do colosso, triângulo por triângulo. Por isso uma placa dedicada não
  evita a queda. Dois desses testes agora descartam quatro por vez, com o mesmo resultado
  ([decomp.md](decomp.md)). O campo aberto não muda além do ruído.
- **Pausas na abertura:** quando um quadro passava de um VBlank, o runtime
  entregava dois VBlanks juntos e o jogo perdia um. O contador que marca os
  cortes de câmera ficava para trás do áudio. Com meio núcleo de eficiência, a
  câmera ficava parada de 1,2 a 3,3 s no corte do desfiladeiro (quatro
  execuções, nas duas placas). Na candidata, em quatro execuções, ela não para.
- **`-O2` no GAMECORE** foi descartado. Rende cerca de 2% de CPU ao pé do
  colosso e nada no campo, e a compilação do zero gasta 13% mais CPU e 14%
  mais tempo (24 de 284 lotes, seis processos, quatro repetições).
- **Tempo de preparação:** nenhum lote do GAMECORE inclui os arquivos
  alterados, e a chave dos objetos continua a da v1.2.42. Quem já preparou o
  jogo só refaz a ligação. No build do projeto, os três arquivos alterados
  somam 0,4 s a mais de CPU (de 9,7 para 10,1 s).
- Não foram medidos nesta etapa: Windows, edição PAL, tempo de GPU, outros
  colossos e resoluções internas acima de 1×.

## Caminho do frame e alterações

| Trecho | Comportamento na v1.2.9 e na candidata |
| --- | --- |
| Launcher e recompilador | O launcher seleciona renderização nativa para USA e compatibilidade OpenGL para PAL. O executável recompilado usa GCC, `-O2` e SSE4.1 nos dois desktops. O PCH altera o tempo de preparação do jogo. |
| EE, IOP, VIF e VU1 | No USA, os overrides evitam rasterização pelo GS quando o nativo assume a cena e o VIF1 pode percorrer os pacotes sem executar a geometria da VU1. No PAL, parte importante da cena passa pelo interpretador. Agora o interpretador avança trechos de espera até a próxima escrita pendente ou até o limite de ciclos. O commit da LSU continua precedendo o avanço de PATH1 no ciclo correspondente. |
| Renderização nativa OpenGL | A transferência normal usa texturas compartilhadas com fences, evitando readback síncrono, cópias na RAM e reenvio da imagem pela thread da janela. O readback continua disponível para diagnóstico e como fallback. Uma textura RGBA de 512 × 448 tem 0,875 MiB. A 1024 × 896, tem 3,5 MiB. |
| Composição da cena | A candidata busca apenas as camadas do passe atual, lê diretamente a imagem em efeitos que usam uma cópia reduzida e agrupa desenhos alpha compatíveis quando a cobertura é disjunta. Ordem, testes de profundidade e efeitos continuam cobertos pelos testes de imagem. |
| Janela, VSync e geração de quadros | O limitador da janela, o VSync e a interpolação afetam a apresentação. `realFps` conta imagens novas apresentadas, `generatedFps` conta interpoladas e `repeatedFps` conta repetições. `gameFps` é uma aproximação pela contagem de cadeias VIF1. |
| Áudio e leitura do disco | O jogo USA usa o caminho nativo de IOP do launcher. Leitura e áudio podem contribuir para picos de carregamento. Os logs disponíveis não isolam custo de armazenamento ou de áudio nas quedas sustentadas. |

O [PR #42][pr] observou, em um trecho Linux com Core i5-13420H e Intel UHD,
aproximadamente 59,6 quadros novos/s nas duas versões a 1×. A 2×, com dois
núcleos de eficiência disponíveis, os dois testes da v1.2.7 marcaram 30,8 e
37,4 quadros novos/s e os dois testes da candidata marcaram 59,3. O p95
mediano por janela passou de 37,1–39,5 ms para 17,3–17,4 ms. Esse resultado
foi publicado pelo PR original e compara com a v1.2.7 nessa rota.

## Verificação da candidata

- Runtime Release compilado no Linux e compilado e linkado para Windows x64
  com MinGW. O ambiente de compilação cruzada não executou WGL nem o jogo.
- Testes OpenGL com Mesa por software: 144 quadros alpha/depth idênticos
  byte a byte ao caminho ordenado, com 360 chamadas de desenho a menos no
  conjunto. Passaram os testes de ordem de cópia, DoF, texturas compartilhadas,
  redimensionamento e estado temporal dos dois caminhos de bloom.
- 42 testes de VU1 e timing PAL em modo exato passaram antes e depois da
  otimização. O teste acrescentado verifica commits de Q e P separados e
  retomada no limite de ciclos. O teste MSCAL passou a ler a VRAM pela API
  que aguarda a fila do GS.
- Microbenchmark Linux, AMD EPYC 9V74, GCC 14 Release, 30 milhões de ciclos
  convidados em um loop de EFU/WAITP. Sete pares alternados deram medianas de
  90,3 ms e 70,9 ms, cerca de 22% menos tempo nesse loop, com ciclos, PC e P
  iguais nas duas versões. O loop foi feito para concentrar esperas.
- Passaram os 78 testes Python do launcher Linux, dois testes Python de
  manifesto Windows e o teste desktop de contagem e cadência de quadros.

## Comparação em Windows de entrada

Em um A/B em janela oculta, a 1× no santuário USA, o i7-9750H com RTX 2060
registrou 52,2 quadros novos/s na v1.2.9, 54,4 na candidata com espera e 56,7
na candidata sem espera. O p99 mediano por janela foi de 33,7, 41,8 e 33,4 ms,
respectivamente. O teste usou uma execução por configuração. O padrão no
Windows usa texturas compartilhadas sem esperar uma publicação nova. No
Linux, o renderer solicita uma espera de 2 ms.

Use primeiro o Ryzen 7 2700U/RX 560X do relato e um PC com GPU integrada
compatível com OpenGL 3.3. Compare a v1.2.9 com a candidata, com a mesma
edição de disco, save, driver, resolução da janela e configuração de energia.
Aqueça cada build uma vez e meça três repetições por trecho no santuário,
no mundo aberto e em uma luta com efeitos. Registre também uma rota PAL
para o caso do interpretador.

1. Comece no perfil Baixo (256 × 224), sem shader externo, FSR ou geração de
   quadros. Use o mesmo VSync nas duas versões. Repita no Original
   (512 × 448) e nas configurações em que o problema apareceu.
2. Arquive o `last-game.log` de cada execução e anote os segundos de início
   e fim da cena. O launcher grava o arquivo em
   `%LOCALAPPDATA%\ShadowOfTheColossusPC` por padrão. As linhas
   `[stats]`, `[display]` e `[load]` mostram quadros novos, p95/p99 de
   intervalo, caminho de transferência e carga por thread.
3. Para isolar a contribuição da apresentação, compare as duas execuções
   da **mesma candidata**, com o comportamento padrão e com
   `SOTC_NATIVE_SHARED_TEXTURE=0` definido antes de abrir o launcher.
   `nativeShared` indica quadros entregues como textura compartilhada e
   `nativeSamples` indica o caminho de cópia pela CPU. Em uma terceira
   execução, use `SOTC_NATIVE_SHARED_WAIT=1` para medir o efeito de habilitar
   a espera de 2 ms por um quadro compartilhado. O valor `0` a desativa.
   `sharedWaits`, `sharedWaitHits` e `sharedWaitTimeouts` registram tentativas,
   quadros recebidos e expirações.
   `sharedWaitMs` e `sharedWaitMaxMs` medem o tempo decorrido na thread da janela.
   Faça um perfil separado com `SOTC_FRAME_LOG=1` no USA.
4. Use 30 quadros novos/s sustentados e p95 de intervalo até 40 ms nas
   cenas jogáveis como alvo inicial de comparação. Registre também p99 e
   o maior intervalo, além de verificar velocidade do jogo, áudio, água,
   neblina, desfoque, transições de área e F5/F8 no USA. Compare cada cena
   separadamente, com a mesma cadência de tela.

Se o USA continuar limitado no perfil Baixo e a thread EE estiver saturada,
o próximo perfil deve localizar quais rotinas de jogo, skinning e preparação
de comandos consomem a CPU. Se a queda continuar concentrada no PAL, priorize
perfil de VU1, conversão VIF e lotes GS antes de promover o renderer PAL
experimental ou os lotes VU1 na GPU. A [documentação PAL][pal] e o
[plano de VU1][vu1] descrevem os caminhos atuais.

## Perfil do caminho PAL no Linux

1. Prepare a edição PAL e use uma cópia do perfil e do cartão de memória.
   Compare a última versão estável e a candidata na mesma máquina, com a
   mesma resolução interna, VSync e taxa de atualização, em janela oculta
   (`PS2X_HIDDEN_WINDOW=1`). Meça pelo menos um trecho leve e um com mais
   geometria ou efeitos. Para repetir cada trecho, use o mesmo save e a
   mesma sequência de entrada indexada por quadros do jogo ou VBlanks.
2. Faça primeiro a comparação de FPS com a coleta detalhada desativada.
   Em seguida, execute a candidata no mesmo trecho com `PS2X_PAL_PROFILE=1`
   e `PS2X_STATS=1`. No launcher Linux, defina as variáveis antes de iniciar
   `ShadowOfTheColossusPC --play --data-dir <perfil-de-teste>`.
3. No `last-game.log`, combine as linhas `[palprof]`, `[stats]` e `[display]`
   com o mesmo `t` e a linha `[load]` que precede esse grupo. `frames` identifica
   o fim da janela na contagem de cadeias VIF1 e `windowSec` informa a duração da amostra.
   Compare apenas janelas inteiras da cena escolhida. Registre também
   `realFps`, `generatedFps`, `repeatedFps` e os percentis dos intervalos
   de quadros novos.

Cada campo `*Ms` do perfil é a soma do tempo decorrido no host durante a
janela. `*Calls` indica quantas operações terminaram nesse intervalo.
`vifMs` inclui a execução síncrona de programas VU1 e os envios ao GIF.
`unpackMs` mede a conversão UNPACK, `mpgMs` o processamento de microcódigo e
`directMs` o envio de DIRECT/DIRECTHL. `vu1Pairs` conta pares interpretados.
`vifWalkMs` aparece quando o caminho que percorre os comandos sem executar a
geometria é usado.

`gsDrawMs` e `gsVuMs` medem a preparação e o envio de comandos de desenho
no worker GS. `gsGlDrawMs` mede a emissão de lotes no OpenGL, com
`gsGlDrawPasses` contando as chamadas de geometria desses lotes.
`gsTransferMs` cobre a preparação das transferências, `gsUploadMs` a
entrega dos dados e `gsUploadBytes` o volume entregue. Uma transferência ou
uma apresentação pode esvaziar a fila de lotes. Por isso, os tempos de
desenho e de transferência podem se sobrepor, assim como os de VIF1 e VU1.
No Linux, `[load]` estima a ocupação de cada thread descontando as esperas
instrumentadas. Para medir CPU diretamente, registre a atividade das threads
com uma ferramenta de perfil do sistema.

Para identificar rotinas pelo hash do microcódigo e pelo endereço de entrada,
faça uma execução separada com `PS2X_VU1_PROFILE=1`. As linhas cumulativas
`[vu1prof]` registram pares interpretados em `instr`, ciclos de VU em
`cycles` e detalhes dos pacotes XGKICK. A inspeção desses pacotes acrescenta
trabalho ao caminho medido.

[issue]: https://github.com/GenissonEmilio/ShadowOfTheColossusPC/issues/23
[rx-log]: https://github.com/user-attachments/files/35373706/last-game.log
[pal-log]: https://github.com/user-attachments/files/35451752/last-game.SCES-53326.E.PAL.log
[pr]: https://github.com/GenissonEmilio/ShadowOfTheColossusPC/pull/42
[pal]: PAL-SUPPORT.md
[vu1]: vu1_fast_recompiler.md
