# Prova nativa de Quadratus no Windows

O executável experimental simula um segundo Wander por comandos do controle original. O primeiro Wander usa o caminho normal de entrada. A prova usa o GAMECORE da edição USA SCUS-97472 e mantém cada processo de teste em um perfil descartável.

## Preparação

Use uma instalação preparada do port USA que tenha o `link.rsp` do GAMECORE. O script também precisa do arquivo `compile_commands.json` da build Windows correspondente e do `llvm-ar`. Use Python 3.11 ou mais recente.

Em PowerShell, defina os caminhos de `$program` para a pasta do launcher Windows, `$response` para o `link.rsp` de GAMECORE, `$compileDatabase` para o `compile_commands.json`, `$archiveTool` para o `llvm-ar.exe` e `$qaBuild` para uma pasta nova. Execute na raiz da branch.

```powershell
python tests/lan-coop/build_windows_guest.py --program $program --link-response $response --compile-commands $compileDatabase --ar $archiveTool --out $qaBuild --module wander --module quadratus --module route --module camera
```

A preparação copia os fontes do experimento e um arquivo-base do runtime, compila o host de QA e religa os **284 objetos GAMECORE existentes**. O relatório registra os hashes do manifesto, da resposta original, da biblioteca-base, dos objetos e das chaves. A preparação confere os hashes de novo após o link.

Inclua `--module attack` para registrar o equipamento, a saída de flechas e as tentativas de contato com o chefe durante o diagnóstico. Esse módulo observa os argumentos e resultados das rotinas originais.

## Executar na área de trabalho separada

Defina `$python` com o caminho absoluto do interpretador, `$boot` com o `SCUS_974.72` importado e `$runP1` com uma pasta nova para o perfil da prova. O perfil recebe seus próprios cartão de memória, save states, log e capturas. O jogo é lançado fora da área de trabalho ativa.

```powershell
$opening = (Get-Content tools/benchmarks/usa-vulkan-corridor.json -Raw | ConvertFrom-Json).input
$replay = ($opening + @('6490v:START:19v', '7500v:LS_DOWN:500v')) -join ';'
& $python tests/lan-coop/isolated_windows.py $python -B tests/lan-coop/run_windows_guest.py --game "$qaBuild/quadratus-qa.exe" --boot $boot --toolchain "$program/compiler/toolchain/bin" --out $runP1 --input $replay --route --camera p1 --vblanks 11500
```

Repita com `--camera p2` e outro diretório de perfil. As duas câmeras são processadas na simulação, e o parâmetro seleciona a vista apresentada durante aquela execução. Defina `--snapshot-seconds 0` para medir sem capturas.

## Critérios de prova

- `[lan-wander] spawn` e `wake` registram os dois atores, seus estados e matrizes independentes. Depois da entrada na praia, o movimento precisa aparecer nas coordenadas de cada ator.
- `[quadratus-route] original encounter active` e `[lan:quadratus] ... event=engaged` registram a presença do Quadratus nativo e a liberação do controle.
- `[lan-camera] sample` registra o alvo de cada câmera e a vista usada na renderização. Compare as capturas de cada ponto de vista na mesma fase. Quando o solver original não fornece uma pose válida, o caminho experimental segue o segundo ator com uma pose local e usa o contexto de desenho nativo. O log identifica esse caso como `solver=fallback`.
- `event=weak_point_hit player=1` e `player=2` só contam quando a rotina original confirma a perda de vida e um atacante é identificado. Para provar o combate compartilhado, os dois eventos devem pertencer ao mesmo chefe e à mesma geração de encontro.

Os arquivos da prova ficam em `tests/lan-coop` e o relink é privado. Para avaliar a build com a prova inativa, use o [benchmark de renderização](../tools/desktop_render_benchmark.py) com o mesmo disco, renderer, rota e configuração. Compare FPS real e p95/p99 em saídas separadas. A prova de transporte LAN continua em [LAN-QUADRATUS.md](LAN-QUADRATUS.md).

## Estado da prova em 10 de dezembro de 2026

O relink privado e a execução em outra área de trabalho confirmaram a criação de dois atores nativos, com pilhas, áreas de trabalho e matrizes diferentes. A rodada na praia confirmou os dois sobre o mesmo chão original. Durante a transição da abertura, a vida e a resistência de P1 ficaram zeradas e o jogo entrou em Game Over antes do combate. As duas vistas da arena e os golpes dos dois Wander ainda aguardam validação.

A próxima execução começa em um perfil descartável com `--wander trace` e o mesmo roteiro da praia. Compare a vida e a liberação de controle com o replay de dois atores para localizar em qual transição o segundo contexto altera o primeiro. Só conte o combate depois de observar a inicialização nativa de Quadratus e dano identificado de cada ator na mesma geração.
