# Câmera local e renderização LAN de Quadratus

Auditoria estática da edição SCUS-97472 sobre `18e2867`. Os endereços foram conferidos no ELF de GameCore e nos caminhos de chamada recompilados. O primeiro teste com duas instâncias e dois atores ainda está pendente.

## Câmera de cada jogador

Use o Wander original de cada processo como o ator seguido pela câmera local. No anfitrião ele representa P1. No convidado ele representa P2 e recebe as correções da simulação autoritativa. O outro Wander deve existir como ator do jogo em cada processo e passar pelos caminhos de geometria e desenho originais. Isso permite manter a câmera, o controle de colisão da câmera, a transição e a renderização do jogo em cada máquina. A posição da câmera local e seus estados internos pertencem ao processo que apresenta a cena. O anfitrião decide a IA compartilhada. A edição USA tem pelo menos uma consulta de câmera na IA, `AI_CheckViewInCameraClipVolume` (`0x013D5600`), chamada por `AI_OptFloatFrameSample` em `0x013D38F4`. Preserve a câmera principal do anfitrião ao calcular a entrada de P2.

| Ponto da edição USA | Papel conferido |
| --- | --- |
| `0x01345248` → `doit_cameraman_manager` (`0x0141D280`) | A thread de câmera atualiza o gerenciador de animação e regiões, executa os cameramen ativos e atualiza o contexto principal. |
| `doit_cameraman` (`0x0141CC90`), chamado em `0x0141D2EC` | O argumento `a0` é o cameraman. `+0x00` é o objeto câmera, `+0x08` é o grupo de alvos, `+0x18` recebe o alvo anterior e `+0x1C` é o alvo atual. |
| `gamecore_sub_0141D0E0` | Valida que o alvo consta do grupo em `cameraman+0x08`. Se faltar, `doit_cameraman` procura o jogador via `DebugFindPlayer` e depois tenta o primeiro objeto do grupo. |
| `change_camera_target` (`0x0141CEA0`) | Grava o alvo não nulo em `cameraman+0x1C`. Serve para uma eventual troca para um ator já registrado e com ciclo de vida confirmado. |
| `SetSeamlessStageControlObject` (`0x0135DF98`), chamado em `0x0141CD18` | Grava o alvo da câmera em `0x01465EA4`. Esse global ancora o carregamento do cenário e muda se o alvo mudar. A sessão precisa de identificadores separados para os dois jogadores. |
| `GAMEUTIL_get_1p_right_analog_input` (`0x01343010`), chamado em `0x0141EAD0` | A câmera original usa o analógico direito local. |
| `update_camera_obj` (`0x01162E30`) → `update_camera_context` (`0x01160570`) | O primeiro monta vista, clip e transformações do objeto. O segundo compõe o contexto usado no quadro. O gancho de widescreen existente envolve `update_camera_obj` em `game/overrides/sotc_widescreen.cpp`. |

Se o convidado precisar seguir o Wander adicional em vez do original, o ponto de extensão é a entrada de `doit_cameraman`, antes da validação do alvo. A chamada recompilada usa `runtime->callGuest` e retorna a `0x0141D2F4`. Identifique apenas o cameraman principal, preserve o caminho original e confirme a presença do ator no grupo. A tabela de `get_main_cameraman` (`0x0141D370`) está em `0x011FB600`, com índice em `+0` e ponteiros em `+8+4*índice`. Valide o índice contra os cinco slots percorridos pelo gerenciador, o objeto câmera do tipo `0x11` e a geração da arena antes de usar qualquer ponteiro. Um alvo especial pode pertencer à introdução, à derrota ou a outra transição dirigida pelo jogo. Uma troca de modo precisa respeitar essas passagens e a inicialização da próxima fase.

## Movimento de P2 no anfitrião

`st_controltarget` usa o alvo da câmera para selecionar o ator local que recebe o controle normal. Em `0x013679FC` ele obtém o objeto câmera principal. As chamadas de `DebugControl` em `0x01367AA4` e de `CharaCtrlPlayableControlExt` em `0x01367AF4` recebem esse objeto em `a1`. Ambas alcançam `manager_sub_010CABA0` no caminho de controle jogável.

Em `0x010CACC4`, `GetLayoutClass(a1)` obtém o layout do objeto câmera em `camera+0x20`. A rotina lê o ponteiro da matriz em `layout+0x158` em `0x010CB020` e `0x010CB050`. A correção combina a base da câmera com o quaternion de orientação do próprio ator e grava o resultado em `CtrlStatus+0x10` em `0x010CB15C`. O caminho lê uma matriz de câmera explícita por chamada. Os eixos do controle transmitidos pela rede precisam da base de P2 ou de uma adaptação equivalente verificada no mesmo ponto. O teste precisa preservar a correção de orientação do ator quando os pés ou as mãos se apoiam em partes móveis de Quadratus.

## Visibilidade e pose

`simpleExecCharaGeometry` (`0x013D0018`) consulta o objeto câmera principal em `0x013D0044`, chama `ViewIntervalClip` em `0x013D0058` e verifica a área carregada antes de avançar a geometria. Mais tarde `modelDispHook` (`game/overrides/sotc_native.cpp:4602`) usa o contexto corrente para transformar e recortar os modelos. Para skinning, a geometria já chega com matrizes em espaço de câmera, lidas da instância antes de aplicar a projeção em `contexto+0x40`. As malhas de cenário passam por `contexto+0x5A0`. Trocar só a matriz no renderizador deixaria sem correção a seleção anterior de objetos, os ossos, a iluminação e as malhas de tecido.

O contexto corrente de `get_cur_camera_context` (`0x01160F68`) vem do índice em `0x0118FE4C` e da tabela em `0x0122A8F0`. A troca de renderizador, o sync de tela e o cache de poses do renderizador continuam locais. Para a prova inicial basta instrumentar os atores, suas geometrias e o contexto já produzido pelo código original.

## Verificação no Linux

1. Com dois processos USA em perfis descartáveis, comprovar o mesmo encontro e a mesma geração de arena. Registrar por quadro, no lado EE, os IDs lógicos P1 e P2, o alvo e a posição da câmera local, o índice do contexto e a posição dos dois atores. Endereços de objeto são evidência local e podem diferir entre processos.
2. Fazer P1 olhar para o norte e P2 para o leste. Confirmar mudanças independentes no contexto e na imagem. Com ambos no enquadramento, registrar as chamadas de geometria e as instâncias de desenho ligadas aos dois atores e confirmar na imagem que ambos têm os movimentos corretos. Girar cada câmera para que um dos personagens saia e retorne ao quadro, verificando recorte e continuidade.
3. Mover P2 com o analógico para frente sob os dois ângulos de câmera e comparar o deslocamento resolvido no anfitrião. Repetir com P2 preso a uma parte de Quadratus em movimento, além de mover P1 sem alterar a vista de P2.
4. Repetir a verificação após a introdução, pausa, derrota e retorno, e após desconexão e recarga. Confirmar que o estado autoritativo é descartado para a geração encerrada e que nenhum ator ou contexto de câmera antigo volta a ser usado.
5. Comparar com uma corrida solo. `SOTC_TRACE_CALLS=0x0141cc90,0x01162e30,0x01160570,0x013d0018` dá contagens e argumentos de diagnóstico. `SOTC_MODEL_DUMP` despeja instâncias de um quadro a partir de `game/overrides/sotc_overrides.cpp:213`. No fast path nativo, `modelDispHook` pode ler o contexto diretamente, deixando o valor anterior no cache usado pelo dump. Confirme o contexto pela leitura direta na mesma fase e associe as instâncias a cada ator antes de concluir que ambos aparecem com as poses corretas.
