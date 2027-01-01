# Co-op LAN de Quadratus

A base de desenvolvimento é a `main` da v1.2.30 (`18e2867`). A primeira partida terá **dois jogadores na mesma arena original de Quadratus**, usando a edição USA SCUS-97472 no Windows e no Linux. Cada computador terá seu próprio controle e câmera. Os dois jogadores precisam conseguir subir em Quadratus, usar os sigilos e confirmar a mesma vitória.

## Base desta PR

O projeto CMake em `tests/lan-coop` compila uma sessão LAN reusável, testes nativos e um programa de prova com dados sintéticos. O programa troca entradas e amostras de estado de Quadratus em ambos os sentidos por UDP unicast. A seleção de porta e endereço é explícita. A sessão verifica versão de protocolo e identidade de conteúdo antes de aceitar os dados do outro lado. O anfitrião aceita um convidado por sessão.

A prova usa uma identidade sintética reservada para teste e um exemplo de vida e fase. O resultado mede a troca de dados, com a lógica do jogo fora da execução. O código fica sob `tests/` e o CMake da prova é independente do launcher, do runtime, do gerador PS2 e dos objetos compilados. A etapa de integração ao jogo exige uma nova revisão dessa separação.

## Como reproduzir a prova do transporte

Em cada máquina, use o mesmo commit. No Linux com GCC ou Clang e no Windows com CMake e Visual Studio 2022, execute na raiz do checkout:

```sh
cmake -S tests/lan-coop -B build/lan-coop -DCMAKE_BUILD_TYPE=Release
cmake --build build/lan-coop --config Release --parallel 2
ctest --test-dir build/lan-coop -C Release --output-on-failure
```

O executável fica em `build/lan-coop/sotc-lan-probe` em Linux com gerador de configuração única, ou em `build/lan-coop/Release/sotc-lan-probe.exe` com o gerador do Visual Studio. Em duas máquinas na mesma LAN, inicie `host` no primeiro computador e `join` no segundo. Use o IPv4 da interface do anfitrião no lugar de `192.168.1.10`.

```powershell
.\build\lan-coop\Release\sotc-lan-probe.exe host 192.168.1.10 45172
```

```sh
./build/lan-coop/sotc-lan-probe join 192.168.1.10 45172
```

As duas execuções devem imprimir `PASS: synthetic input and authoritative snapshot round trip`. Repita invertendo os papéis. Para uma execução na mesma máquina, use `127.0.0.1` nos dois comandos. O teste termina sozinho em até 25 segundos se o outro lado não estiver acessível. A porta UDP usada deve estar acessível entre as duas máquinas.

## Decisões para integrar ao jogo

- **Sessão e progresso.** O anfitrião é autoridade sobre Quadratus, a vida dos dois personagens, as transições e a vitória. Cada jogador importa a própria ISO. O launcher deverá verificar edição, versão do protocolo e identidade do conteúdo antes de entrar. A partida usa um perfil de co-op separado. O anfitrião grava o checkpoint e o convidado recebe o estado confirmado da sessão.
- **Segundo ator.** Primeiro provar que o carregador original consegue criar dois Wander vivos, com workspaces independentes, dentro de uma simulação. Confirmar entradas simultâneas, vida e resistência individuais, colisão e limpeza do ator na troca de área. A nota de retomada registra a rotina de criação e os globais que precisam ser verificados. [Segundo Wander](LAN-QUADRATUS-WANDER.md)
- **Câmera.** Cada máquina processa seu controle de câmera e renderiza a própria vista. No convidado, o Wander original é o candidato a representar P2 localmente e o novo ator pode representar P1 remoto. A câmera original já alimenta visibilidade, culling e transformações de pele. O teste decisivo usa P1 olhando para o norte e P2 para o leste, para conferir que avançar usa a orientação de cada jogador. [Câmera e renderização](LAN-QUADRATUS-CAMERA.md)
- **Movimento e combate.** A thread de simulação aplica entradas numeradas em pontos definidos do jogo. O transporte publica estado em cadência própria, começando em 20 a 30 Hz como parâmetro de teste. Para escalada, cada atualização precisa identificar a parte de Quadratus e a transformação relativa do Wander. O código da primeira prova de rede carrega dados de exemplo para essa integração. Na luta real, é preciso confirmar dano nos sigilos, uma única transição de derrota e a recarga normal.
- **Recuperação.** A sessão retransmite a entrada atual e o estado a cada 33 ms enquanto conectada. Dados recebidos expiram após 200 ms sem atualização. O par é descartado após 3 s sem contato. A integração deverá soltar as entradas do convidado e remover seu ator na queda. Reentrada no encontro exige uma época nova ou um estado do anfitrião confirmado antes de retomar os comandos. Julgar a fase do encontro pelo controle liberado após a introdução e por Quadratus vivo e ativo, pois a simples seleção do chefe pode preceder o combate.
- **Rastreamento.** Registrar entradas e amostras de estado por época e sequência. Usar o relay de teste do Co-op Anything para simular atraso, perdas e reordenação. Comparar os dois registros pelo primeiro estado divergente durante a travessia, escalada e derrota. [Co-op Anything — Chaos](https://github.com/cranebeaker/coop-anything/tree/main/tools/chaos) · [Co-op Anything — Flight](https://github.com/cranebeaker/coop-anything/tree/main/tools/flight)

## Critérios para validar a integração

1. Na arena original, verificar movimento independente nas quatro direções com ambos os jogadores ativos, câmera de cada lado, salto, agarrar, soltar e retomar numa parte em movimento. Confirmar que os dois conseguem causar dano no mesmo Quadratus.
2. Duas máquinas físicas Windows e Linux devem chegar à mesma vitória, com uma única transição de fase. Repetir invertendo o anfitrião e exercitar desconexão em movimento, timeout e recarga do checkpoint. Os logs da prova sintética e da partida entram como evidências separadas.
3. Usar o percurso validado da praia de Quadratus como controle. Repetir a mesma configuração de vídeo, resolução, renderer, FPS cap e frame generation na `main` e na candidata. Comparar FPS reais e intervalos de quadro p95 e p99 com LAN desativada. Medir a partida co-op em ambas as máquinas separadamente. [Rota de Quadratus](CAMPAIGN-ROUTES.md) · [Validação da arena original](CAMPAIGN-VALIDATION.md#quadratus-na-v094-linux)
4. Em perfis isolados, medir preparação a frio e atualização com cache da mesma edição do disco. Verificar chaves e hashes dos objetos reutilizados e o tempo de relink. Confirmar as mesmas entradas do gerador e do compilador.
