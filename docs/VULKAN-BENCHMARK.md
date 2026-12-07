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

A coleta usa janela oculta. O OpenGL segue a cadência do host com VSync desligado. O Vulkan direto usa FIFO e registra a aceitação da apresentação na fila, antes do scanout. Um compositor pode deixar de aceitar a swapchain oculta. O script exige apresentações na cena e valida a API ativa, a GPU e o término normal. O relatório calcula a diferença entre APIs apenas quando ambas entregam cenas nativas e o intervalo de VBlanks corresponde. Os logs e `presentation.csv` ficam junto do resultado de cada execução.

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
