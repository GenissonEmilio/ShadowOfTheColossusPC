# Próxima rodada de validação no Android

A referência é o commit `6db9e9bad395ae5368ed3d6c6f98442fd57f327a` da PR #120, usado na versão 0.2.5.

## Referência no aparelho

- **Preparo pela ISO USA (SCUS-97472).** A frio, 6 min 42 s ante 6 min 28 s da referência. Com cache, 14,9 s ante 11,9 s, com 188 lotes reaproveitados e o mesmo SHA-256 do runner gerado a frio. As diferenças precisam de rodadas pareadas.
- **Renderização no santuário.** No aparelho com Adreno 810 e 8 GB, com preset Original, o Vulkan experimental registrou 34,4–36,6 quadros novos/s e p95 de 30,8–38,1 ms. O OpenGL ES registrou 31,5 quadros novos/s e p95 de 61,0 ms. O launcher iniciou o jogo em Vulkan a 2772 × 1280 e carregou um estado rápido criado em um APK anterior de teste. [Medições da PR #120](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/pull/120)

## Pendências

- [ ] **Preparo pela ISO e aparelho de 4 GB.** Importar somente a ISO em uma instalação limpa. Medir tempo e pico de memória a frio e com cache em rodadas pareadas. Testar cancelamento, retomada e reabertura offline, verificando a integridade do cartão de memória. [Issue #44](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/issues/44)
- [ ] **Estabilidade e desempenho em Vulkan.** Comparar Vulkan e OpenGL ES em mais trechos da campanha com as mesmas configurações. Registrar quadros novos, p95, p99 e memória. Testar suspensão, retomada e retorno ao OpenGL ES após falha de inicialização. A meta de 60 FPS segue em aberto. [PR #120](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/pull/120)
- [ ] **Estados rápidos de versões públicas.** Testar a atualização com estados da mesma edição criados em APKs públicos anteriores. Identificar formatos que precisam de conversão, validar a migração quando aplicável e preservar o arquivo original quando o carregamento for recusado. [Issue #119](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/issues/119)
- [ ] **Controle físico.** Retestar a alternância manual. Verificar a ocultação automática dos controles ao conectar um joystick e a restauração ao desconectar, incluindo o GameSir X5 quando disponível. [Issue #122](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/issues/122)
- [ ] **Integração com a main.** Conciliar a PR #120 com as mudanças recentes do desktop e repetir os testes dos caminhos compartilhados antes de trocar a base desta PR.
