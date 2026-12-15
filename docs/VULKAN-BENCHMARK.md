# Comparação OpenGL e Vulkan no PC

O benchmark alterna a API gráfica no mesmo executável recompilado para Windows ou Linux. Cada rodada usa uma cópia do mesmo cartão de memória, um diretório de estados novo e a mesma configuração gráfica. A rota USA começa em Novo Jogo e usa o relógio vertical do convidado para reproduzir as entradas da abertura, do corredor e do Santuário. O movimento no Santuário usa o analógico esquerdo com duração de 360 VBlanks, após um marcador de estado do jogo.

No checkout, use Python 3.11 ou posterior, um executável GAMECORE relinkado com o runtime deste checkout e um disco USA já importado. Execute em um diretório de saída novo, fora do repositório.

```powershell
python tools/desktop_render_benchmark.py `
  --game D:/qa/usa/game.exe `
  --boot D:/qa/usa/disc/SCUS_974.72 `
  --memcard D:/qa/blank/Mcd001.ps2 `
  --toolchain-bin D:/qa/package/compiler/toolchain/bin `
  --route tools/benchmarks/usa-vulkan.json `
  --scene shrine-idle --scene shrine-walking `
  --gpu 'RTX 2060' --sequence ABBA --warmup `
  --out D:/qa/results/usa-vulkan-1x
```

`A` seleciona OpenGL e `B` seleciona Vulkan direto. `--gpu` deve identificar o mesmo adaptador nos dois logs. A saída guarda o hash do executável, do boot importado e do cartão, a configuração solicitada e os eventos da rota. Use `--sequence AA` para observar a variação inicial do OpenGL. Remova `--scene` para medir todas as cenas definidas na rota.

| Campo | O que mede |
| --- | --- |
| `game_submissions_fps` | Cadeias VIF1 submetidas pelo jogo por segundo. |
| `presented_fps` | Trocas contabilizadas pelo OpenGL ou apresentações aceitas pela swapchain Vulkan. |
| `real_fps` | Novas imagens do jogo apresentadas por segundo. |
| `generated_fps`, `repeated_fps` | Imagens interpoladas e trocas que mantiveram a mesma imagem. A configuração desliga interpolação. |
| `real_gap_p95_ms`, `real_gap_p99_ms` | Percentis por execução dos intervalos completos entre imagens novas na cena. `summary.json` registra a mediana dos percentis de cada API. |

A coleta usa janela oculta. O OpenGL segue a cadência do host com VSync desligado. O Vulkan registra a aceitação da apresentação na fila, antes da leitura física da tela. O modo inicial era FIFO. Com a seleção de VSync, o runtime tenta `immediate`, `mailbox` e `fifo`, nessa ordem, quando o VSync está desligado. O log registra o modo aceito pelo driver. Um compositor pode deixar de aceitar a swapchain oculta. O script exige apresentações na cena e valida a API ativa, a GPU e o término normal. Ele rejeita uma sessão que voltou ao GS após falha do Vulkan. O relatório calcula a diferença entre APIs apenas quando ambas entregam cenas nativas e o intervalo de VBlanks corresponde. Os logs e `presentation.csv` ficam junto do resultado de cada execução.

Use `--profile` em uma passagem separada para registrar os tempos de trabalho por quadro. `--cpu-skinning` mantém o cálculo das poses na CPU para ajudar a identificar o custo dessa etapa. O relatório guarda as opções usadas.

Em um build desktop compilado com `PS2X_ENABLE_VULKAN=ON`, `--launcher-selection` usa a seleção que o launcher envia ao jogo. A inicialização pelo launcher volta ao OpenGL quando o driver ou o loader está indisponível, ou quando a edição ou as opções de apresentação ainda precisam de validação no Vulkan. A opção Automático usa OpenGL.

`--render-worker` ativa a thread experimental do Vulkan. `--require-vulkan-gain` exige duas passagens por API, como em `--sequence ABBA`, e gera um erro depois de registrar o relatório se algum trecho comparável perder FPS ou apresentar p95/p99 maiores. O modo de perfil fica em uma rodada separada.

Confira a equivalência visual em uma execução separada, com as mesmas cenas e configurações. Os diagnósticos do Vulkan identificam efeitos ainda incompletos. O caminho direto do protótipo se limita à cena nativa USA. A rota PAL em compatibilidade GS permite coletar a referência OpenGL separadamente com `--sequence A`, usando um arquivo de rota PAL e o boot `SCES_533.26`.

## Medições de 7 de dezembro de 2026

### Windows

RTX 2060, USA SCUS-97472, [corredor e escadarias](../tools/benchmarks/usa-vulkan-corridor.json), VBlanks 4540 a 5799, resolução interna 1× e predefinição Original. Desligamos FXAA, FSR, geração de quadros e limite de 30 FPS. Cada par usa o mesmo executável, o mesmo trecho e um cartão de memória idêntico. Foi uma passagem por renderizador em cada par, sem aquecimento.

| Build e ordem do par | Renderizador | Quadros novos/s | Intervalo p95 | Intervalo p99 |
| --- | --- | ---: | ---: | ---: |
| Inicial, OpenGL → Vulkan | OpenGL | 55,35 | 33,33 ms | 37,58 ms |
| Inicial, OpenGL → Vulkan | Vulkan direto | 42,44 | 37,09 ms | 48,40 ms |
| Com espera da GPU adiada, Vulkan → OpenGL | Vulkan direto | 55,54 | 26,64 ms | 32,81 ms |
| Com espera da GPU adiada, Vulkan → OpenGL | OpenGL | 59,65 | 16,69 ms | 17,55 ms |

O Vulkan ficou **6,9% abaixo** do OpenGL em quadros novos no par mais recente. A melhora observada de 42,44 para 55,54 FPS entre builds inclui mudança de código, ordem das passagens e variação da referência OpenGL. O p95 do Vulkan ainda ficou 9,95 ms acima da referência mais recente. A swapchain Vulkan usou FIFO e registrou apresentações aceitas pela fila. A leitura física da tela e a equivalência visual da campanha ainda estão pendentes. O log do último build indicou volumes de sombra ignorados.

Para repetir o trecho medido, use `--route tools/benchmarks/usa-vulkan-corridor.json --sequence BA --timeout 330` no comando acima, sem os argumentos `--scene`. A rota completa permanece disponível para as outras cenas.

### Android

No Adreno 810, o diagnóstico inicial com OpenGL ES registrou **59,2 quadros novos/s** em uma janela de cinco segundos da abertura. Na região anterior ao corredor, quatro janelas completas de cinco segundos deram mediana de **41,55 quadros novos/s**, p95 de **39,95 ms** e p99 de **61,72 ms**. Os percentis são medianas dos percentis de cada janela.

A passagem inicial com Vulkan direto registrou aproximadamente **6 a 7 apresentações aceitas/s** e foi interrompida antes de alcançar a região medida com GLES. O contador Vulkan mede aceitação na fila. Falta uma comparação móvel na mesma cena e uma nova execução com a versão que adia a espera da GPU e apresenta os quadros de vídeo pela swapchain.

### Cobertura

- Windows, RTX 2060 e Intel UHD 630. Seis casos do laboratório Vulkan por GPU, cobrindo classificação de alfa e profundidade, geometria, bloom legado, histórico, efeitos de tela e swapchain com redimensionamento.
- Android ARM64. Compilação do runtime com Vulkan e vinculação com os objetos de jogo usados na QA local. Uma versão anterior do laboratório passou no Adreno 810 em geometria, efeitos de tela e histórico. A execução em aparelho dos últimos ajustes de apresentação e dos testes instrumentados do pacote final continua pendente.
- Conquistas Android. Catálogo de 17 emblemas, persistência e notificação localizada em português, inglês, espanhol e japonês. A instrumentação do catálogo e da notificação usa eventos de teste, e a validação com uma conquista obtida na campanha continua pendente.
- Ativação pública do Vulkan depende de desempenho, fidelidade visual, fluxos de vídeo e testes mais amplos de campanha em USA e PAL.

## Medição intermediária de 8 de dezembro de 2026

O primeiro build do dia tinha a correção de textura ausente, agrupamento dos passes de alfa em malhas compatíveis e o modo de apresentação configurável. As sombras por volume e o skinning Vulkan ainda estavam em implementação. Repetimos a mesma rota USA e configurações 1× no Windows com RTX 2060, na ordem Vulkan e depois OpenGL. Reutilizamos 284 objetos do GAMECORE compilados anteriormente para vincular o runtime de teste.

| Renderizador | Quadros novos/s | Intervalo p95 | Intervalo p99 |
| --- | ---: | ---: | ---: |
| Vulkan direto, `immediate` | 46,51 | 39,70 ms | 58,20 ms |
| OpenGL | 58,47 | 17,21 ms | 33,34 ms |

O Vulkan ficou 20,5% abaixo do OpenGL nesta passagem. Em outra execução do mesmo binário, com perfil por quadro, o Vulkan marcou 54,96 quadros novos/s e p95 de 27,15 ms. A variação entre passagens exige mais repetições para isolar o custo de cada mudança. Os logs registraram picos de 95% de um núcleo na thread do jogo. Na abertura, alguns quadros gastaram 25 a 34 ms em renderização e menos de 1 ms na chamada de apresentação. A compilação a frio e a campanha PAL continuam fora da cobertura deste teste.

### Windows com sombras, skinning e seleção pelo launcher

No mesmo corredor USA, fizemos dois pares BA adicionais com janela oculta e configuração Original a 1×. O Vulkan confirmou `immediate` e registrou apresentações aceitas pela swapchain. Os builds incluem os volumes de sombra e skinning em GPU para Vulkan no desktop. A thread de renderização ficou desligada na primeira dupla e ligada na segunda.

| Par | API | Quadros novos/s | Intervalo p95 | Intervalo p99 |
| --- | --- | ---: | ---: | ---: |
| Renderização Vulkan na thread do jogo | Vulkan | 31,62 | 59,35 ms | 73,92 ms |
| Renderização Vulkan na thread do jogo | OpenGL | 46,65 | 41,78 ms | 71,49 ms |
| Thread experimental Vulkan | Vulkan | 42,28 | 47,33 ms | 69,24 ms |
| Thread experimental Vulkan | OpenGL | 56,01 | 33,32 ms | 35,14 ms |

O par mais recente ficou 24,5% abaixo do OpenGL em novos quadros por segundo. O OpenGL variou entre as passagens e cada número vem de uma execução, o que impede atribuir a diferença entre pares exclusivamente à thread. As taxas de submissão e apresentação do Vulkan ficaram praticamente iguais dentro do trecho. A investigação do gargalo se concentra na produção de quadros. O caminho Vulkan continua experimental e fora dos builds públicos. Estão pendentes a validação visual em campanha, o PAL, as sobreposições no jogo e a medição de preparação a frio.

Em passagens de diagnóstico separadas do mesmo binário, com a thread experimental e `--profile`, o skinning por CPU registrou 53,58 FPS, p95 de 29,65 ms e p99 de 52,60 ms. Com a GPU, foram 53,84 FPS, p95 de 31,05 ms e p99 de 46,96 ms. A GPU reduziu o volume mediano de malhas no corredor de 682 para 97 KB por quadro. A cadência variou entre as passagens, e a diferença de FPS de 0,49% não justifica trocar a configuração padrão por placa.

O perfil `--alpha-profile` contou aproximadamente 8.849 comandos de desenho `FB_ONLY` por quadro apresentado no corredor. A etapa que grava os comandos teve mediana de 9,09 ms e p95 de 18,63 ms. A espera pela submissão de geometria anterior ficou em 0,27 ms no p95. Classificar as faixas de alfa por triângulo eliminaria cerca de 2% daqueles comandos nessa rota. O agrupamento das fases de cor e profundidade usado pelo OpenGL é o caminho avaliado para reduzir os comandos restantes.

### Agrupamento de alfa e profundidade

O modo experimental `--alpha-pair` intercala os passes de triângulos consecutivos. Um desenho misto com N triângulos passa de 2N para N + 1 comandos, preservando a ordem de profundidade e mistura. Os testes de imagem com malhas rígidas e animadas verificaram igualdade de pixels com os desenhos individuais, inclusive em sobreposição, profundidade igual e corte no plano próximo.

| Ordem | API | Quadros novos/s | Intervalo p95 | Intervalo p99 |
| --- | --- | ---: | ---: | ---: |
| Vulkan → OpenGL | Vulkan com agrupamento | 57,71 | 25,11 ms | 30,34 ms |
| Vulkan → OpenGL | OpenGL | 57,58 | 18,30 ms | 33,79 ms |
| OpenGL → Vulkan | OpenGL | 59,76 | 16,69 ms | 17,47 ms |
| OpenGL → Vulkan | Vulkan com agrupamento | 59,59 | 21,14 ms | 24,26 ms |
| Mediana das duas passagens | OpenGL | 58,67 | 17,50 ms | 25,63 ms |
| Mediana das duas passagens | Vulkan com agrupamento | 58,65 | 23,12 ms | 27,30 ms |

Os dois pares usaram o mesmo executável, disco, cartão e configuração, sem perfil. A thread experimental e o agrupamento ficaram ativos nas rodadas Vulkan. A mediana de FPS ficou praticamente empatada. No Vulkan, o p95 ficou 5,63 ms acima do OpenGL e o p99 ficou 1,68 ms acima. A verificação de ganho rejeitou a matriz. Para repetir, use `--launcher-selection --render-worker --alpha-pair --sequence BAAB --require-vulkan-gain` com a rota do corredor.

### Investigação da cadência no Windows USA

Cruzamos os intervalos pelo VBlank de chegada e mantivemos as amostras em que os contadores de apresentação, submissão e VBlank avançaram exatamente uma unidade nas duas APIs. Nos pares AB e BA, o p95 do Vulkan foi de 20,78 e 22,38 ms, frente a 16,69 e 16,91 ms no OpenGL. A diferença apareceu nos 21 blocos de 60 VBlanks de cada par. Como o OpenGL registra após a troca do host e o Vulkan registra o retorno de `vkQueuePresentKHR`, esses números medem a cadência do aplicativo.

O worker passou a confirmar uploads persistentes antes de desenhar o quadro quando o cache não precisa expulsar recursos. A geometria Vulkan passou a compartilhar os uniformes entre os passes de cor e profundidade, com seleção do passe por constante de especialização. A fixture de geometria cobre duas instâncias da mesma malha com transformações e limites de alfa diferentes.

Em um ensaio descartado, o worker esperava até 7 ms antes de chamar `vkQueuePresentKHR`. A próxima entrega do jogo depende da conclusão do worker. A espera reduziu as submissões do jogo e as apresentações para 38,45/s, com p95 de 52,41 ms e p99 de 67,83 ms. Um controle separado com o mesmo binário e a espera desligada marcou 59,95/s, p95 de 21,12 ms e p99 de 23,95 ms. As duas passagens isolam a opção dentro do mesmo build, mas continuam sujeitas à variação entre execuções.

No build com uniformes compartilhados e confirmação antecipada dos uploads, repetimos a matriz BAAB em janela oculta, com as mesmas configurações e o mesmo trecho USA.

| Passagem | API | Quadros novos/s | Intervalo p95 | Intervalo p99 |
| --- | --- | ---: | ---: | ---: |
| 1 | Vulkan | 53,18 | 31,35 ms | 43,00 ms |
| 2 | OpenGL | 59,92 | 16,69 ms | 16,94 ms |
| 3 | OpenGL | 59,82 | 16,69 ms | 16,89 ms |
| 4 | Vulkan | 57,68 | 24,91 ms | 32,95 ms |
| Mediana | OpenGL | 59,87 | 16,69 ms | 16,91 ms |
| Mediana | Vulkan | 55,43 | 28,13 ms | 37,97 ms |

A matriz falhou na verificação de FPS e cadência. O laboratório Vulkan do Windows passou nos dez testes, incluindo comparação de pixels nos casos de alfa e profundidade, composição de sombras e redimensionamento da swapchain. O executável de campanha foi vinculado com 284 objetos já compilados. A medição a frio continua pendente.

Em seguida, o agrupamento de alfa passou a reunir triângulos rígidos com cobertura comprovadamente disjunta. O caminho pareado preserva o tratamento de triângulos sobrepostos e próximos do corte. A espera de até 7 ms passou a ocorrer numa thread de apresentação. O worker entrega a imagem já adquirida, e o contador avança após o retorno bem-sucedido de `vkQueuePresentKHR`. Se a fila ainda contém uma imagem quando chega a próxima, o worker envia a anterior imediatamente. A troca de VSync, a troca de swapchain e as operações de estado drenam a apresentação pendente.

| Ensaio Vulkan no mesmo executável | Quadros novos/s | Intervalo p95 | Intervalo p99 |
| --- | ---: | ---: | ---: |
| Agrupamento disjunto, apresentação imediata | 59,57 | 21,31 ms | 25,51 ms |
| Agrupamento disjunto, espera em thread separada | 59,90 | 17,54 ms | 21,58 ms |

Cada opção teve uma passagem preliminar. O laboratório Windows passou nos 13 testes, incluindo comparação exata de pixels para grupos de alfa, a cadência do temporizador e a conclusão de apresentações pendentes no teste de swapchain. Para repetir o caminho experimental, acrescente `--alpha-groups --paced-vulkan` ao comando da matriz BAAB acima. Ambas as opções são opt-in. A espera exige modo `immediate` no benchmark. A verificação exige ganho de FPS e ausência de aumento nos dois percentis.

Na matriz BAAB com agrupamento disjunto e apresentação em thread separada, o ganho do ensaio preliminar ficou abaixo da referência OpenGL.

| Passagem | API | Quadros novos/s | Intervalo p95 | Intervalo p99 |
| --- | --- | ---: | ---: | ---: |
| 1 | Vulkan | 54,96 | 27,11 ms | 41,28 ms |
| 2 | OpenGL | 58,46 | 16,79 ms | 33,73 ms |
| 3 | OpenGL | 59,52 | 16,69 ms | 18,28 ms |
| 4 | Vulkan | 55,54 | 26,75 ms | 45,49 ms |
| Mediana | OpenGL | 58,99 | 16,74 ms | 26,00 ms |
| Mediana | Vulkan | 55,25 | 26,93 ms | 43,39 ms |

O Vulkan ficou 6,35% abaixo do OpenGL em quadros novos, com p95 10,19 ms maior e p99 17,39 ms maior. O resultado repetido mantém a PR em rascunho. A diferença entre o ensaio preliminar e as duas repetições mostra que a redução do atraso na apresentação não resolveu os picos de produção do quadro.

O ensaio seguinte, com `--texture-set-cache`, reaproveita descritores entre quadros por textura e modo de endereçamento. O pool persistente tem 4.096 slots. Efeitos e excedentes continuam no pool transitório. O worker Vulkan também passou a registrar seu uso de CPU no mesmo campo `render` do OpenGL. O laboratório Windows passou nos 14 testes, incluindo substituição de textura e criação de descritor transitório no primeiro quadro.

| Último par BA no mesmo executável | Quadros novos/s | Intervalo p95 | Intervalo p99 | Maior intervalo |
| --- | ---: | ---: | ---: | ---: |
| OpenGL | 59,67 | 16,69 ms | 17,38 ms | 37,25 ms |
| Vulkan com cache e cadência em thread separada | 59,45 | 18,55 ms | 24,35 ms | 77,08 ms |

O Vulkan ficou 0,22 quadro/s abaixo do OpenGL e os dois percentis ficaram acima da referência. Este par observa a variante com cache. A comparação isolada do custo dos descritores exige passagens adicionais no mesmo executável com o cache desligado. A cadência na tela, a campanha completa e o preparo a frio continuam pendentes.

Em uma passagem de perfil separada com as mesmas opções, 1.260 quadros registraram 247 escritas de descritores persistentes, 982 escritas transitórias e mediana de 186 comandos de desenho economizados pelo agrupamento de alfa. O p95 do preparo dos desenhos foi de 5,96 ms e o da gravação dos comandos foi de 4,28 ms. A espera pela submissão anterior teve p95 de 0,03 ms. Os percentis dessas etapas foram calculados separadamente. O perfil da passagem ainda concentra o custo na preparação e na gravação dos desenhos.

### Produção de quadros após a v1.2.27

Windows, RTX 2060, USA SCUS-97472, Original a 1×, corredor e escadarias nos VBlanks 4540 a 5799. Os dois executáveis foram vinculados com os mesmos 284 objetos do jogo já compilados. Tanto o OpenGL quanto o Vulkan foram medidos em janela oculta. O Vulkan usou `immediate`.

| Execução | Quadros novos/s | Intervalo p95 | Intervalo p99 |
| --- | ---: | ---: | ---: |
| v1.2.27, seleção Vulkan sem ajustes | 54,22 | 28,27 ms | 38,99 ms |
| Referência ajustada 1 | 60,00 | 17,66 ms | 20,04 ms |
| Candidato com três opções novas 1 | 58,16 | 21,03 ms | 32,30 ms |
| Referência ajustada 2 | 60,00 | 17,11 ms | 18,15 ms |
| Candidato com três opções novas 2 | 60,00 | 17,33 ms | 20,41 ms |
| Mediana das referências ajustadas | 60,00 | 17,39 ms | 19,09 ms |
| Mediana dos candidatos | 59,08 | 19,18 ms | 26,35 ms |

A referência ajustada usa `--launcher-selection --render-worker --alpha-pair --alpha-groups --texture-set-cache --paced-vulkan`. O candidato inclui o upload direto das malhas indexadas no worker e recebe `--vulkan-bind-cache --vulkan-upload-batch --vulkan-reuse-pages`. A primeira passagem candidata perdeu 38 imagens em relação à segunda, concentradas entre os VBlanks 5020 e 5499. O efeito combinado das novas opções ficou abaixo da referência ajustada. As três opções seguem experimentais.

Em outra passagem, `--vulkan-pacing-trace --alpha-profile` registrou 1.248 apresentações na cena. A demora entre as entregas de quadros prontos foi a maior parcela positiva em todos os 51 intervalos de pelo menos 20 ms. O p95 foi de 0,77 ms dentro de `vkQueuePresentKHR`, 0,61 ms do prazo até o despacho e 0,003 ms do despacho até a chamada ao driver. O p95 do preparo dos desenhos chegou a 7,39 ms e o da gravação a 4,21 ms. O reaproveitamento de bindings evitou, por quadro, medianas de 855 vínculos de pipeline, 31 de vértices, 76 de índices e 589 reenvios de descritores de textura. As medições do driver são tempo de CPU e as de apresentação terminam na aceitação pela fila. A inspeção da exibição física continua pendente.

Ao escolher Vulkan no launcher, o desktop usa por padrão o worker, o agrupamento disjunto e os descritores persistentes para USA. No Windows, essa seleção também usa a nova ordenação estável por camada. As preferências explícitas de ambiente têm prioridade. O modo Automático continua com OpenGL. A cadência em thread separada, o cache de bindings, o agrupamento de barreiras e o reaproveitamento de páginas continuam disponíveis para teste explícito.

No par com a configuração de lançamento anterior à nova ordenação, o Vulkan registrou 59,99 quadros novos/s, p95 de 20,90 ms e p99 de 23,72 ms. O OpenGL no mesmo executável registrou 59,98 quadros novos/s, p95 de 16,68 ms e p99 de 16,85 ms. Esse par usa as opções de lançamento do Vulkan sem cadência adicional. Uma verificação separada iniciou Vulkan em janela com a variável de shader vazia e confirmou OpenGL quando havia um shader selecionado.

Em um controle no executável candidato com a cadência experimental e com as três novas opções desligadas, o Vulkan registrou 60,01 quadros novos/s, p95 de 17,24 ms e p99 de 18,55 ms. Essa passagem adicional estabelece um controle para a próxima comparação de opções individuais.

#### Ordenação de desenhos por camada

A opção `--vulkan-draw-order` distribui referências aos desenhos pelas camadas 0 a 63 e ordena estavelmente apenas as referências acima dessa faixa. Dessa forma, evita mover o estado completo dos desenhos. A fixture de pixels verifica a ordem de chegada dentro da camada 63 e a ordem numérica e estável acima dela.

Duas passagens com `--alpha-profile` no mesmo executável mantiveram as opções da referência ajustada. A única opção adicional da segunda passagem foi `--vulkan-draw-order`.

| Ordenação | Mediana da ordenação | p95 da ordenação | Mediana do preparo dos desenhos | p95 do preparo dos desenhos |
| --- | ---: | ---: | ---: | ---: |
| Ordenação estável original | 0,224 ms | 1,197 ms | 1,649 ms | 6,754 ms |
| Agrupamento estável por camada | 0,020 ms | 0,112 ms | 2,485 ms | 5,535 ms |

O p95 da etapa de ordenação caiu 90,6%. O p95 do preparo de desenhos caiu de 6,75 para 5,54 ms nessa passagem. As duas passagens com perfil registraram 59,66 e 59,34 quadros novos/s, respectivamente. A redução medida no custo de ordenar, por si só, não estabelece ganho de FPS.

No par sem perfil, com a ordem das passagens invertida, o agrupamento registrou 59,95 quadros novos/s, p95 de 17,73 ms e p99 de 21,90 ms. A ordenação original registrou 58,53 quadros novos/s, p95 de 19,61 ms e p99 de 28,46 ms. Foram três intervalos acima de 50 ms com a ordenação original e zero com o agrupamento. Ambas as passagens usaram a mesma cadência experimental.

No par seguinte, também sem perfil e com as opções do launcher Windows, desligamos a cadência adicional e voltamos a executar a ordenação original primeiro. A taxa foi de 54,69 para 58,03 quadros novos/s, o p95 de 27,73 para 24,83 ms e o p99 de 36,84 para 31,92 ms. Os resultados de FPS variaram entre as passagens. A redução de custo da ordenação e as melhorias nos dois pares sustentam a ativação no launcher Windows quando o usuário escolhe Vulkan. No Linux, a opção continua experimental.

#### Picos no preparo dos quadros

O Vulkan reaproveita a projeção de vértices de tiras já expandidas quando as posições XYZ coincidem bit a bit. A preparação mantém as regras de recorte, profundidade e transparência. O backend também reaproveita a capacidade do plano de cópias da tela, omite o passe de reflexão quando o quadro não tem um desenho que o usa e evita buscas repetidas da mesma textura ao preparar desenhos consecutivos. A filtragem e os modos de endereçamento continuam resolvidos por desenho.

O diagnóstico `--vulkan-production-profile` mede preparo, gravação, submissão e upload de texturas sem a varredura de primitivas de `--alpha-profile`. Use `--paced-vulkan --vulkan-pacing-trace` em uma passagem de diagnóstico separada para cruzar os estágios com a entrega de quadros prontos pelo mesmo relógio monotônico. Os VBlanks podem avançar entre o preparo e a apresentação.

A opção `--vulkan-worker-queue` permite que até um quadro adicional aguarde o worker. Uploads persistentes, expulsões do cache e operações de estado mantêm suas barreiras. A opção fica desligada por padrão porque pode acrescentar até um quadro de latência de entrada.

A matriz BAAB do commit `96cd18f` manteve RTX 2060, Windows, SCUS-97472, janela oculta, corredor e escadarias nos VBlanks 4540 a 5799 e preset Original a 1×. VSync, geração de quadros, FXAA, FSR e limite de 30 FPS estavam desligados nas duas APIs. As quatro passagens usaram o mesmo executável, sem fila adicional, cadência experimental ou perfis de diagnóstico.

| Passagem | API | Quadros novos/s | Intervalo p95 | Intervalo p99 | Intervalos acima de 50 ms |
| --- | --- | ---: | ---: | ---: | ---: |
| 1 | Vulkan | 54,89 | 27,33 ms | 40,38 ms | 3 |
| 2 | OpenGL | 59,53 | 16,69 ms | 20,37 ms | 0 |
| 3 | OpenGL | 59,88 | 16,68 ms | 16,97 ms | 0 |
| 4 | Vulkan | 60,01 | 21,22 ms | 24,42 ms | 0 |
| Mediana | OpenGL | 59,71 | 16,69 ms | 18,67 ms | |
| Mediana | Vulkan | 57,45 | 24,27 ms | 32,40 ms | |

A verificação automática rejeitou a matriz. O Vulkan ficou 3,78% abaixo do OpenGL em quadros novos, com p95 7,58 ms maior e p99 13,73 ms maior. Na quarta passagem, o Vulkan entregou os 1.260 quadros da faixa, mas os dois percentis ainda ficaram acima de ambas as passagens OpenGL.

Um controle BA anterior, com o binário de `bbdc5d4`, marcou 40,50 quadros novos/s com p95 de 56,00 ms e p99 de 106,24 ms no Vulkan. O OpenGL marcou 56,31 quadros novos/s, p95 de 30,21 ms e p99 de 37,94 ms. A variação também atingiu o OpenGL, então o controle isolado não sustenta uma atribuição do ganho entre builds. Os intervalos refletem a entrega observada pelo aplicativo. A janela oculta não mede a exibição no monitor.

Uma passagem separada combinou a fila experimental, a cadência em thread separada e o perfil de produção. Registrou 59,95 quadros novos/s, p95 de 17,28 ms, p99 de 19,88 ms e nenhum intervalo acima de 50 ms. O cruzamento pelo relógio monotônico associou 1.259 apresentações da faixa aos estágios de produção. O p95 do preparo de desenhos foi 7,49 ms, o da gravação foi 3,82 ms, o da espera pela geometria anterior foi 0,34 ms e o da submissão foi 0,44 ms. Houve uploads em 212 quadros, inclusive em 5 dos 12 intervalos de pelo menos 20 ms. Entre os quadros com upload, o p95 da criação de imagens foi 0,60 ms e o da cópia para staging foi 0,05 ms.

O perfil não estabelece o ganho isolado da fila. Ela foi ligada junto com a cadência e a coleta de métricas, e o p95 e o p99 continuaram acima das medianas OpenGL. O diagnóstico pode ser repetido com as opções da matriz acrescidas de `--sequence B --vulkan-worker-queue --paced-vulkan --vulkan-pacing-trace --vulkan-production-profile` no lugar de `--sequence BAAB --require-vulkan-gain`.

| Passagem experimental | Quadros novos/s | Intervalo p95 | Intervalo p99 |
| --- | ---: | ---: | ---: |
| Fila e cadência, sem perfil | 58,35 | 21,95 ms | 29,08 ms |
| Fila, cadência e cache de bindings, sem perfil | 57,93 | 22,06 ms | 27,32 ms |

As duas passagens experimentais ficaram abaixo do OpenGL em quadros novos e nos dois percentis. O p95 entre entregas de quadros prontos no perfil foi de 21,21 ms. A cadência isoladamente não remove o atraso na produção. A PR segue em rascunho.

O build Windows passou nos 17 testes do laboratório Vulkan e nos quatro testes Python do benchmark. As fixtures incluem comparação de pixels nas fases de transparência e verificações de reflexos, sombras e história temporal. As quatro passagens da campanha usaram as mesmas opções de qualidade. O CI da PR aprovou os diagnósticos Vulkan e os builds Windows, Linux e Android para o commit medido.

Em uma execução visual à parte, `SOTC_VULKAN_DIAGNOSTIC=compare` renderizou a mesma entrada nos dois backends. Dos 14 pares de 512 × 448 na parte final da rota do corredor, o maior erro médio por canal RGB de um quadro foi 0,29 em 255. No par mais diferente, 0,129% dos pixels divergiram em mais de oito níveis em algum canal. A inspeção do par mais diferente e da passagem pelo portão mostrou geometria, iluminação e texturas correspondentes, com pequenas diferenças localizadas. O modo de diagnóstico lê os alvos de renderização e a comparação não cobre a swapchain direta, a fila experimental ou a campanha inteira. O preparo a frio continua pendente porque o executável foi vinculado com 284 objetos do jogo já compilados.

#### Memória e uniformes no preparo de desenhos

O preparo lê posições e índices mapeados na CPU para agrupar triângulos com cobertura disjunta. A opção `--vulkan-cached-mesh-memory` procura um tipo de memória com cache de CPU na mesma heap Vulkan. Ela preserva as propriedades exigidas pelo tipo original e volta a ele quando a alternativa está indisponível ou a alocação falha por falta de memória. A preferência vale para malhas persistentes e transitórias. O staging de texturas continua com a seleção anterior.

O backend também evita o flush de páginas de geometria já limpas. Para desenhos sem iluminação nem Fresnel, escreve 192 dos 320 bytes do uniforme. A disposição dos campos permanece igual. Os shaders só leem os 128 bytes omitidos quando precisam da iluminação.

Use `--vulkan-draw-prep-profile` em uma execução separada para amostrar um quadro renderizado de cada quatro. O perfil registra alocações e paletas, agrupamento, uniformes e quantos agrupamentos realmente leram vértices e índices cacheados. A verificação de ganho rejeita execuções com esse perfil.

A preferência por memória cacheada fica experimental. Ela pode ser ativada com `SOTC_VULKAN_CACHED_MESH_MEMORY=1` ou pela opção do benchmark.

Em duas passagens do mesmo executável instrumentado, com cadência experimental e apenas a preferência de memória alternada, ocorreram 35.334 agrupamentos amostrados em páginas sem cache e 37.289 em páginas cacheadas. Os dois conjuntos tiveram medianas de 60 agrupamentos e 2.386 triângulos por quadro amostrado.

| Memória das malhas na RTX 2060 | Preparo p95 | Preparo p99 | Agrupamento p95 | Agrupamento p99 | Quadros novos/s |
| --- | ---: | ---: | ---: | ---: | ---: |
| Seleção original | 12,71 ms | 19,52 ms | 10,54 ms | 14,56 ms | 56,13 |
| Preferência pelo cache de CPU | 2,22 ms | 3,32 ms | 0,64 ms | 0,95 ms | 59,56 |

O p95 e o p99 do preparo caíram cerca de 83% nessas passagens. O agrupamento domina essa diferença. A cadência na apresentação passou de 25,22 para 19,06 ms no p95 e de 43,42 para 24,48 ms no p99. São observações sob instrumentação e as execuções ainda variam em carga e número de quadros entregues.

Em 64 pares de amostras com as mesmas contagens de desenhos, agrupamentos, triângulos e chamadas de alfa economizadas, pareados até 20 VBlanks de distância, o p95 do preparo foi de 8,95 para 2,16 ms e o do agrupamento de 7,57 para 0,55 ms. O p95 da gravação de comandos foi de 4,94 para 5,39 ms nesse recorte.

A matriz BAAB mediu o candidato final em janela oculta, no corredor USA SCUS-97472, Original a 1×, VSync, FXAA, FSR, geração de quadros e limite de 30 FPS desligados. As duas passagens Vulkan usaram a preferência pelo cache de CPU, seleção normal do renderizador e nenhuma instrumentação.

| Passagem | API | Quadros novos/s | Intervalo p95 | Intervalo p99 | Intervalos acima de 50 ms |
| --- | --- | ---: | ---: | ---: | ---: |
| 1 | Vulkan | 57,22 | 25,44 ms | 37,30 ms | 7 |
| 2 | OpenGL | 55,22 | 33,34 ms | 42,40 ms | 7 |
| 3 | OpenGL | 59,77 | 16,69 ms | 17,48 ms | 0 |
| 4 | Vulkan | 47,51 | 40,11 ms | 62,74 ms | 21 |
| Mediana | OpenGL | 57,49 | 25,02 ms | 29,94 ms | |
| Mediana | Vulkan | 52,36 | 32,78 ms | 50,02 ms | |

A verificação automática rejeitou o candidato. A taxa mediana do Vulkan ficou 5,13 quadros novos/s abaixo do OpenGL, e os dois percentis ficaram acima. A variação entre passagens foi de 9,71 quadros novos/s no Vulkan e 4,55 no OpenGL. A redução no custo do preparo é separada desse resultado da execução completa. A PR segue em rascunho.

No teste visual em modo `compare`, foram comparados 16 pares de quadros do corredor e da passagem externa, na resolução nativa de 512 × 448. O maior erro médio por canal foi 0,29 em 255. No quadro com maior diferença, 0,111% dos pixels divergiram em mais de oito níveis em algum canal. A inspeção da passagem externa e do quadro mais diferente mostrou geometria, iluminação e texturas correspondentes. O teste mede os alvos de renderização antes da apresentação direta e cobre somente a rota exercitada.

Passaram 18 testes do laboratório Vulkan no Windows, incluindo amostragem de preparo com a preferência por cache, reuso de ID com clamp, mip e opacidade distintos e precedência da malha transitória. Também passaram os quatro testes Python do benchmark. O executável de campanha reutilizou 284 objetos do jogo. A compilação a frio não foi medida nesta rodada.

#### Gravação, submissão e apresentação

O perfil de produção agora separa fechamento do command buffer e reset do fence, espera pelo mutex e duração da chamada `vkQueueSubmit` no host. Com `--vulkan-geometry-timestamps`, duas consultas Vulkan medem a execução dos comandos na GPU, incluindo uploads e efeitos, até a transição do alvo de geometria. Os resultados são lidos após o fence que já protege os recursos, sem solicitar espera pelas consultas.

`--vulkan-present-stages` grava os tempos de fence, aquisição de imagem, gravação e submissão da cópia e chamada ao driver, identificados pelo número do quadro de geometria. Junto com `--vulkan-pacing-trace`, os horários monotônicos permitem relacionar essas etapas às apresentações aceitas no CSV do benchmark. A duração na GPU usa o relógio do dispositivo e não pode ser subtraída diretamente de um timestamp de CPU.

Duas opções de teste permanecem opt-in. `--vulkan-vertex-pages` deixa malhas da mesma página compartilharem o vínculo dos vértices. O deslocamento é aplicado em `firstVertex` ou `vertexOffset`. A ordem dos desenhos e as fases de transparência continuam iguais. `--vulkan-pacing-recover` só intervém depois que dois quadros prontos chegam separados por pelo menos 33,334 ms. Despacha esse quadro assim que chega, sem reiniciar a espera de até 7 ms. A configuração inicial do temporizador e a sincronização da swapchain continuam iguais.

Os perfis usam `--paced-vulkan --vulkan-cached-mesh-memory --vulkan-production-profile --vulkan-geometry-timestamps --vulkan-present-stages --vulkan-pacing-trace`. A passagem experimental acrescenta `--vulkan-vertex-pages --vulkan-pacing-recover`. Use perfis separados das passagens que decidem o ganho de FPS.

| Etapa, no corredor e nas escadarias USA | Controle p95 | Controle p99 | Opções novas p95 | Opções novas p99 |
| --- | ---: | ---: | ---: | ---: |
| Gravação da geometria | 6,40 ms | 8,40 ms | 3,47 ms | 5,72 ms |
| Execução da geometria na GPU | 4,00 ms | 5,30 ms | 3,15 ms | 4,32 ms |
| Chamada de submissão da geometria no driver | 1,08 ms | 2,50 ms | 0,41 ms | 0,79 ms |
| Espera do mutex na submissão da geometria | 0,002 ms | 0,004 ms | 0,001 ms | 0,002 ms |
| Aquisição da imagem | 0,033 ms | 0,052 ms | 0,023 ms | 0,037 ms |
| Submissão da cópia no driver | 0,092 ms | 0,192 ms | 0,051 ms | 0,097 ms |
| Chamada de apresentação no driver | 0,45 ms | 1,24 ms | 0,20 ms | 0,39 ms |

O cruzamento identificou 1.225 apresentações na faixa no controle e 1.259 na variante, com zero adiamentos no CSV. No maior intervalo do controle, de 64,45 ms, a gravação levou 21,13 ms, a chamada de submissão da geometria 9,13 ms, a execução na GPU 3,27 ms e a aquisição 0,031 ms. Esses números medem a duração das chamadas no host e não distinguem preempção do trabalho interno do driver. O intervalo de quadros prontos já chegou a 54,52 ms antes da apresentação.

A variante evitou a mediana de 939 vínculos de vértices por quadro e 2.436 no p95. A única chegada tardia observada na faixa com a recuperação ativa teve 34,76 ms entre quadros prontos e recebeu espera programada zero. O controle rearmou 11 vezes com 7 ms de espera. Como ambos os ajustes foram ligados no mesmo ensaio e outras etapas também variaram, a diferença de p95 e p99 entre as duas passagens não isola o ganho de cada opção. No benchmark instrumentado, a taxa foi de 58,33 para 59,95 quadros novos/s, p95 de 20,71 para 17,17 ms e p99 de 32,10 para 19,05 ms.

A matriz sem perfil usou Windows, RTX 2060, SCUS-97472, Original a 1× e a rota oculta dos VBlanks 4540 a 5799. VSync, FXAA, FSR, geração de quadros e limite de 30 FPS estavam desligados nas duas APIs. O Vulkan usou memória de malha cacheada, os vínculos por página, cadência em thread separada e recuperação de atrasos. O OpenGL e o Vulkan usaram o mesmo executável.

| Passagem | API | Quadros novos/s | Intervalo p95 | Intervalo p99 | Intervalos acima de 50 ms |
| --- | --- | ---: | ---: | ---: | ---: |
| 1 | Vulkan | 59,62 | 18,11 ms | 23,89 ms | 0 |
| 2 | OpenGL | 59,79 | 16,69 ms | 17,21 ms | 0 |
| 3 | OpenGL | 59,97 | 16,68 ms | 16,93 ms | 0 |
| 4 | Vulkan | 57,27 | 23,33 ms | 36,61 ms | 6 |
| Mediana | OpenGL | 59,88 | 16,69 ms | 17,07 ms | |
| Mediana | Vulkan | 58,45 | 20,72 ms | 30,25 ms | |

A verificação automática rejeitou a matriz. O Vulkan entregou 1,43 quadro novo/s a menos, com p95 4,04 ms maior e p99 13,18 ms maior. Um par BA de referência da rodada, usando a revisão anterior `e8bce36` e as opções normais do launcher, registrou 55,32 quadros novos/s com p95 de 25,64 ms e p99 de 34,32 ms no Vulkan. O OpenGL da mesma referência registrou 56,70 quadros novos/s, p95 de 20,14 ms e p99 de 36,28 ms. A variação do OpenGL entre a referência e a matriz impede usar o par isolado para atribuir toda a diferença entre builds.

Em uma passagem adicional, com `--vulkan-bind-cache` somado às opções da matriz e com o perfil desligado, o Vulkan registrou 41,69 quadros novos/s, p95 de 56,79 ms e p99 de 133,95 ms. A observação não sustenta a ativação combinada e, como o ensaio teve uma passagem, não estabelece o efeito isolado do cache.

O laboratório Windows passou nos 20 testes Vulkan, incluindo alinhamento de malhas rígidas e animadas, igualdade de pixels com vínculos por página, ordem das fases de transparência e retomada da cadência. Também passaram os quatro testes Python do benchmark. O modo visual `compare` analisou 11 pares de quadros do corredor, incluindo a aproximação do portão e Wander montado em Agro. O maior erro médio foi de 0,29 nível em 255 por canal RGB. No quadro com maior diferença, 0,118% dos pixels divergiram em mais de oito níveis em algum canal. O teste visual compara alvos offscreen e não mede a imagem fisicamente exibida pelo monitor. O executável de jogo foi vinculado com 284 objetos previamente compilados. A compilação a frio não foi medida.

#### Trabalho da thread antes do quadro ficar pronto

A thread de renderização reutiliza as reservas de vértices e índices do quadro e escreve os registros de desenho diretamente no vetor. `--vulkan-draw-transfer` entrega o vetor já preenchido ao backend sem repetir uma chamada e uma cópia por desenho. A ordem por camada, o remapeamento das paletas, as esperas por upload e o tratamento de falhas do worker continuam cobertos pelas fixtures. `--vulkan-alpha-strips` evita projetar triângulos de tiras expandidas em fronteiras em que o próprio vértice compartilhado já impede o agrupamento. Malhas indexadas seguem o agrupador original. O comparador de CPU reproduziu o plano anterior em 64.000 casos.

`--vulkan-cpu-cycles` coleta os ciclos usados pela thread Windows na gravação e na chamada `vkQueueSubmit` em paralelo com os tempos de parede. Os ciclos não são convertidos em milissegundos. Uma chamada longa com ciclos típicos indica que o tempo de parede cresceu sem aumento proporcional do trabalho executado pela thread. A medida não separa espera pelo driver de atraso de escalonamento. O perfil também decompõe a aposentadoria da submissão anterior, a expulsão de recursos, o flush de staging e a preparação do command buffer. `--vulkan-worker-priority` testa prioridade acima do normal somente para o worker Vulkan no Windows.

Os perfis mantêm `--vulkan-cached-mesh-memory --vulkan-vertex-pages --paced-vulkan --vulkan-pacing-recover`, além de `--vulkan-production-profile --vulkan-geometry-timestamps --vulkan-present-stages --vulkan-pacing-trace --vulkan-cpu-cycles`. A variante usa `--vulkan-alpha-strips --vulkan-draw-transfer --vulkan-worker-priority`. Use os perfis em passagens separadas da matriz sem instrumentação.

O controle sem os novos ajustes marcou 60,00 quadros novos/s, p95 de 17,80 ms e p99 de 20,53 ms. A primeira variante, com prioridade acima do normal, marcou 58,86 quadros novos/s, p95 de 21,65 ms e p99 de 27,53 ms. Sua chamada `vkQueueSubmit` mais longa levou 6,42 ms e consumiu 14,22 milhões de ciclos, diante das medianas de 0,27 ms e 0,69 milhão nessa passagem. Há aumento de trabalho executado pela thread nesse caso. A elevação de prioridade continua experimental e ficou fora da matriz escolhida.

O perfil também confirmou, em duas passagens, um pico no mesmo quadro de geometria, 4608, no descarte periódico do cache. O controle gastou 14,35 ms nessa operação. A primeira variante gastou 19,65 ms. `--vulkan-defer-texture-release` remove as entradas e devolve seus descritores na etapa de descarte, depois do último fence que protege seu uso. O backend libera até duas imagens Vulkan por quadro, depois da entrega para apresentação. A fila admite até 64 texturas e 32 MiB de alocações. Texturas que excedem esse limite seguem o descarte imediato.

A passagem com descarte parcelado, transferência de desenhos, otimização das tiras e prioridade normal registrou **0,121 ms** no descarte do quadro 4608, ao remover 914 malhas e 40 texturas. O intervalo de quadros prontos naquele ponto caiu de 29,81 ms no controle para 11,86 ms. A primeira liberação parcelada levou 0,773 ms após a entrega e deixou 950.272 bytes pendentes. Na faixa analisada, a maior liberação parcelada ocupou 1,39 ms. O maior intervalo remanescente, 33,88 ms, coincide com 21,27 ms na chamada que finaliza a submissão anterior, em um quadro sem descarte periódico.

| Perfil do jogo | Quadros novos/s | Intervalo p95 | Intervalo p99 | Gravação p95 / p99 | Chamada de submissão p95 / p99 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Controle atual | 60,00 | 17,80 ms | 20,53 ms | 4,76 / 6,11 ms | 0,44 / 0,65 ms |
| Variante com prioridade acima do normal | 58,86 | 21,65 ms | 27,53 ms | 6,00 / 7,71 ms | 1,07 / 1,92 ms |
| Descarte parcelado, prioridade normal | 59,99 | 17,28 ms | 17,88 ms | 3,37 / 4,86 ms | 0,40 / 0,95 ms |

São passagens instrumentadas. A variante com descarte parcelado também inclui os ajustes na entrega dos desenhos e no agrupamento. O p99 da chamada isolada ao driver ficou acima do controle apesar da redução no pico de descarte. Esses tempos não demonstram ganho sobre o OpenGL.

A matriz sem perfil usou o mesmo executável, RTX 2060, Windows USA SCUS-97472, preset Original a 1× e a rota oculta de corredor e escadarias, VBlanks 4540 a 5799. VSync, FXAA, FSR, geração de quadros e limite de 30 FPS estavam desligados nas duas APIs. No Vulkan, mantivemos os ajustes experimentais da matriz anterior e acrescentamos `--vulkan-alpha-strips --vulkan-draw-transfer --vulkan-defer-texture-release`. Não usamos a elevação de prioridade nessa matriz.

| Passagem | API | Quadros novos/s | Intervalo p95 | Intervalo p99 | Intervalos acima de 50 ms |
| --- | --- | ---: | ---: | ---: | ---: |
| 1 | Vulkan | 60,00 | 17,19 ms | 18,00 ms | 0 |
| 2 | OpenGL | 59,98 | 16,68 ms | 16,82 ms | 0 |
| 3 | OpenGL | 59,90 | 16,68 ms | 16,87 ms | 0 |
| 4 | Vulkan | 60,00 | 17,45 ms | 20,07 ms | 0 |
| Mediana | OpenGL | 59,94 | 16,68 ms | 16,84 ms | |
| Mediana | Vulkan | 60,00 | 17,32 ms | 19,03 ms | |

As duas passagens Vulkan entregaram os 1.260 quadros da faixa. Em relação à matriz anterior, a mediana Vulkan passou de 58,45 para 60,00 quadros novos/s, o p95 caiu de 20,72 para 17,32 ms e o p99 de 30,25 para 19,03 ms. Foram zero intervalos acima de 50 ms nas duas passagens, ante seis na última matriz. O OpenGL marcou 59,94 quadros novos/s, p95 de 16,68 ms e p99 de 16,84 ms. A diferença de 0,06 quadro/s favoreceu o Vulkan, enquanto os dois percentis ficaram 0,64 ms e 2,19 ms acima. A verificação automática manteve a PR em rascunho.

Os 21 testes Vulkan no Windows e os quatro testes Python do benchmark passaram. A comparação gráfica offscreen cobriu 19 pares de quadros de 512 × 448 do mesmo trecho. O erro médio por canal em qualquer quadro da amostra foi de no máximo 0,29 nível RGB em 255. No par com maior diferença, 0,111% dos pixels divergiram mais de oito níveis em algum canal. A inspeção da escadaria iluminada e de Wander montado em Agro mostrou geometria, iluminação e texturas correspondentes. A medição não cobre a exibição física no monitor nem a campanha inteira. O executável foi vinculado com 284 objetos de jogo já compilados, portanto a compilação a frio ficou fora da medição.

#### Caminho Android

O Vulkan no Android ainda prepara e apresenta o quadro no caminho do produtor, com aquisição da swapchain e apresentação FIFO. O log anterior de Vulkan terminou antes do intervalo de VBlanks medido no OpenGL ES, então as contagens existentes não formam um par. O trabalho desta rodada preserva o caminho oficial em OpenGL ES. A comparação móvel continua dependendo de passagens com a mesma cena e de contadores separados para produção, apresentação e frames adiados.

### Descarte parcelado com as opções do launcher no Windows

Na revisão da v1.2.35, o teste isolou `--vulkan-defer-texture-release` em quatro
passagens Vulkan, na ordem desligado, ligado, ligado, desligado. Duas passagens
OpenGL cercaram a sequência. Usamos a RTX 2060, SCUS-97472, Original a 1× e o
corredor entre os VBlanks 4540 e 5799 em janela oculta. O Vulkan usou a
seleção do launcher com worker, cache de descritores, grupos de alfa e
ordenação por camada. A cadência extra e os perfis ficaram desligados.

| Configuração | Quadros novos/s | Intervalo p95 | Intervalo p99 |
| --- | ---: | ---: | ---: |
| OpenGL | 60,00 | 16,67 ms | 16,70 ms |
| Vulkan, descarte parcelado desligado | 59,97 | 18,57 ms | 19,99 ms |
| Vulkan, descarte parcelado ligado | 58,98 | 20,20 ms | 25,38 ms |

Os resultados são medianas de duas passagens por configuração. A opção
parcelada continua experimental. Nas passagens diagnósticas do runner
instrumentado, a varredura do quadro 4352 removeu 927 malhas e 40 texturas nas
duas configurações. O descarte levou 11,39 ms com a opção desligada e 0,40 ms
com ela ligada. Na passagem parcelada, a liberação depois da entrega do
quadro levou 1,75 ms e deixou 950.272 bytes pendentes.

`--vulkan-production-profile` acrescenta tempos por recurso na limpeza da
geometria anterior e tempos separados para `vkEndCommandBuffer`,
`vkResetFences`, mutex e `vkQueueSubmit`. Os registros
`[vulkan-worker-handoff]` e `[vulkan-worker]` usam o mesmo ID de quadro do
`[vulkan-alpha]`. Eles registram a espera da thread do jogo, o início do
worker, os uploads e o replay dos desenhos. Use o ID para juntar os registros
e reserve essas passagens para diagnóstico.

O maior intervalo na passagem diagnóstica com descarte ligado foi de
53,08 ms. No quadro correspondente, o preparo dos desenhos levou 27,58 ms,
a gravação 6,11 ms, `vkQueueSubmit` 0,92 ms e a geometria na GPU 5,12 ms.
Esse quadro ficou fora da varredura periódica do cache.

O runner instrumentado reaproveitou os 284 objetos de GAMECORE e foi vinculado
em 2,09 s. Com o perfil desligado, as duas passagens registraram 60,00 e
57,45 quadros novos/s, com p99 de 21,22 e 35,13 ms. A contraprova posterior com
o binário original registrou 58,62 quadros novos/s e p99 de 25,11 ms. A
variação entre passagens mantém a comparação do novo runner inconclusiva.
Passaram os 21 testes do laboratório Vulkan e os quatro testes Python do
benchmark.
