# Menu do título: item Multiplayer

Este documento junta a investigação do menu do título (seções 1 a 7, texto original de
`artifacts/multiplayer-title-menu/FINDINGS.md`, sem as imagens) e, ao final, como o item foi implementado
(seção 8). Os caminhos `textures/`, `composed/`, `captures/` e `tools/` citados na investigação ficam só em
`artifacts/multiplayer-title-menu/` da máquina de desenvolvimento: o repositório não leva pixels do jogo.


Investigação somente leitura, 2026-12-19/20. Nenhum arquivo do repositório foi alterado; tudo o que foi
produzido está nesta pasta.

- Jogo: USA SCUS-97472 importado pelo launcher (`~/.local/share/ShadowOfTheColossusPC/discs/2bec9eeabc878130dd7a`,
  GAMECORE.XFF md5 `4c297ea0…`, igual ao disco `07d9…`). Os endereços são do GAMECORE/MANAGER carregados
  (iguais em qualquer build). Símbolos/funções: `builds/110a1a550d792b46514675ca/gamecore/{symbols.txt,functions.csv,SOTC.elf}`.
- O checkout local está no branch `codex/controller-camera-v1.2.3` (d139ef2e), não no `main` 54a76b1;
  isso não afeta nada aqui (só usei `tools/*.py` e o código do runtime para ler as variáveis de ambiente).
- Observação em execução: binário do launcher (`builds/110a…/gamecore/game`), janela oculta
  (`PS2X_HIDDEN_WINDOW=1 PS2X_BACKGROUND_WINDOW=1`), sem áudio (`PS2X_NO_SPU2_AUDIO=1`), cartão de memória vazio
  em diretório temporário, entrada só por `PS2X_INPUT_SCRIPT` (`PS2X_INPUT_CLOCK=frames`), capturas internas
  (`PS2X_SNAPSHOT_*`) e dumps de RAM (`PS2X_DUMP_RAM_AT_SECONDS`). Nada de PipeWire, câmera, tela do usuário
  ou teclas/mouse no desktop. Os processos que iniciei terminaram por `timeout`.

## Resumo em uma linha

O menu do título **não usa fonte**: é um *SpriteMenu* genérico do motor, definido por dados
(`SPRMENU US_TITLE_LAYOUT`), cujos itens são **sprites de texto pré-renderizado** recortados do atlas
`tex_load_title_font2_us` (256×256, 4 bpp). A função de script `titlemenu` (0x01403558) só escolhe a camada,
o item padrão e chama o update/draw genéricos; o cursor, a navegação, o brilho pulsante e o despacho dos
callbacks (`title_newfile`/`title_loadfile`/`title_options`) são do SpriteMenu e dos dados da camada.
Dá para montar "Multiplayer", "Host Game", "Join Game", "LAN Lobby" e "Back" **só com glifos do próprio jogo,
na mesma fonte e tamanho** (ver `composed/`).

---

## 1. Quem roda o menu

### 1.1 Funções (SCUS, GAMECORE)

| Endereço | Símbolo | Papel |
|---|---|---|
| 0x01402fe0 | `demo_title` | script da cena do título: `demoManBootRequest/Chk`, espera `opflowChkTitleDemoStart`, `fadeIn(1.0)`, câmera de demo (`PlayDemoCameraOrient`, `_SCRStartLwsDemoOrient`, `demoManStart`), `_SCRStartSpriteMenuAnim` (0x013f6658); fica em `scrRun` até `opflowChkAbort` ou o fim da câmera com o timer `f21` (30.0 quando há bits 0x5040 em 0x0118d680+8) e encerra por `gamecore_sub_01402EA8`. |
| 0x01403558 | `titlemenu` | função de execução do objeto de script **`SPRITE_TITLE`** (em RAM 0x01bf6e60: `{SPRMENU 0x01bf63f0 hash 0x0ae4a5bf, …, exec = 0x01403558}`, nome EUC "スプライトメニュータイトル"). Sem chamadas estáticas: os dados chamam funções **pelo nome** via tabela de símbolos do XFF (entrada em 0x01472e20: `{name 0xa1e7, value 0x01403558, size 0x3ac, STT_FUNC}`). |
| 0x014033f0 | `gamecore_sub_014033F0` | "backdrop" do título: escurecimento em gradiente no topo da tela (atrás do logo), não tem relação com os itens. |
| 0x01403908 | `title_newfile` | callback do item New Game. |
| 0x01403940 | `title_newfile_hard` | callback de New Game (Hard Mode) na camada pós-zeramento. |
| 0x01403978 | `title_loadfile` | callback de Load Game. |
| 0x014039b8 | `title_options` | callback de Options. |
| 0x01403a60 | `gamecore_sub_01403A60` | retorno do cartão de memória (Load). |

Funções genéricas do SpriteMenu (MANAGER, 0x0110…–0x0111…): `GetSpriteMenuClass` 0x01111998,
`SpriteMenuGetLayerNoByHash` 0x01112008, `SpriteMenuSetLayer` 0x01111e20, `SpriteMenuSetDispFlag` 0x01111a38,
`SpriteMenuSetDispFlagAll` 0x01111c70, `SpriteMenuGetMenuIdByHash` 0x01112c88,
`SpriteMenuSetDefaultSelectMenu` 0x01113130, `SpriteMenuGetSelectMenuId` 0x01112ea0 / `Set…` 0x01112ef0,
`SpriteMenuIsFadeCheckAllLayer` 0x01113848, `SpriteMenuSetSpriteObjectParam` 0x0110fd90 (parte → sprite),
`spriteMenuCheckSelectPushPad` 0x01113b00, `setDefaultMenuControlButton` 0x01113ae8,
`CreateScriptSpriteMenuObj` 0x01113a10, `initScriptSpriteMenuObj` 0x01101390.
Classe do SpriteMenu em RAM (0x01807f50 no dump): **+0x28 = update/pad 0x0110f9d0**, **+0x2c = draw 0x01113c60**,
**+0x04 = vetor de camadas (stride 0x44)**, camada +0x0c = fade (float).

### 1.2 `titlemenu` (0x01403558) passo a passo

```
s2 = isysGetThisSubThread(); s3 = GetSpriteMenuClass(s2)
ScrSpriteParamSetup(sp, a0)                    ; sp+4 -> "ainda rodando" (o laço sai quando vira 0)
for slot in 0..1: mcGetInfo / mcGetMainDataInfo / mcGetLastSaveGameDataIndex -> s4 (último save ou -1)
if mcGetGameClearFlag(): layer = "TITLE_LAYOUT2" (0x0146be88)  else layer = "TITLE_LAYOUT" (0x0146be98)
*(0x01466db4)=1; *(0x01466dc0)=1; *(0x01466dbc)=0; *(0x01466db8)=0
SpriteMenuSetDispFlag(layer,1); SpriteMenuSetDispFlag("TITLE_LOGO" 0x0146bea8,1); SpriteMenuSetLayer(layer)
if s4 != -1:  SpriteMenuSetDefaultSelectMenu(layer, MenuIdByHash(layer, "TITLE_LOAD" 0x0146beb8 ou "TITLE_LOAD2" 0x0146bec8))
loop (0x014037b8) enquanto *(sp+4)->[0] != 0:
    mode = (*(0x01466dc0)==1 && titleDemoFinishFlag(0x01466db0)==0) ? 9 : 0     ; 9 = entrada ligada + START confirma
    if *(0x01466db8)==0 && getFadeValue()==0:  cls->update(s2, mode, 0, 0, f12 = *(0x01465650+0x170))
    if *(0x01466dbc)==0:  backdrop(layer.fade); cls->draw(s2)
    scrRun()
SpriteMenuSetDispFlagAll(0); enquanto houver fade: update(mode 0)+backdrop+draw; ScrSpriteParamEnd(sp,1)
```

Trecho (SCUS):
```
014037b4: lw   $v0, 0x6dc0($fp)        ; menu ativo?
014037b8: bne  $v0, $s6(1), 0x14037d0
014037c0: lw   $v0, 0x6db0($s5)        ; titleDemoFinishFlag
014037c4: beqz $v0, 0x14037d0
014037c8: addiu $s0, $zero, 9          ; (delay slot) modo 9
014037cc: move $s0, $zero
014037d4: lw   $v0, 0x6db8($v1)        ; submenu/cartão aberto -> sem entrada
014037e0: jal  getFadeValue
01403800: lw   $v0, 0x28($s3)          ; cls->update(thread, mode, 0, 0, f12)
01403804: jalr $v0
01403810: lw   $v0, 0x6dbc($v1)        ; título escondido?
01403824: jal  0x14033f0               ; backdrop(fade da camada)
0140382c: lw   $v0, 0x2c($s3)          ; cls->draw(thread)
01403830: jalr $v0
01403838: jal  scrRun
```

Flags (gamecore .bss): `0x01466db0` titleDemoFinishFlag (trava entrada; a demo de atração vai assumir),
`0x01466db4` título ativo, `0x01466db8` submenu ocupado (cartão aberto, sem entrada), `0x01466dbc` não desenhar
o título, `0x01466dc0` entrada do menu ligada, `0x01465bd4` (gravado por `title_loadfile`).

### 1.3 Cursor, quantidade de itens, cima/baixo/confirmar/cancelar

Não há índice/contagem em `titlemenu`: estão no estado do SpriteMenu. O estado (`s0`) fica no objeto em
`+0x90` (quando `obj+8 == 0x21`): `+0x04` vetor de camadas, `+0x0c` **camada selecionada** (-1 = nenhuma),
`+0x10` **eventos do quadro**, `+0x20/+0x24` args. A quantidade de itens = partes `type 2` da camada; o id de cada
item é o campo `menuId` (+0x14) da parte. Leitura: `SpriteMenuGetSelectMenuId(thread)`.

Update genérico `manager_sub_0110F9D0` (classe +0x28): lê a tabela de botões apontada por `*0x0118cd88`
(= 0x01535c25, bytes `[6,4,12,14,15,13,3,2,11,8,11,5]`, índices de bit do pad do jogo; bits 0–7 = L2 R2 L1 R1 △ ○ ✕ □,
8–15 = SELECT L3 R3 START ↑ → ↓ ←) contra o pad em `0x0118d680` (+8 = pressionado neste quadro,
+0x10 = repetição automática) e monta `+0x10`:

| evento | botão (tabela) | bit |
|---|---|---|
| confirmar | [0] ✕ | 0x001 |
| confirmar alternativo (só com mode&8; o título usa 9) | [10] START | 0x801 |
| cancelar | [1] △ | 0x002 |
| cima / baixo (lista vertical, mode&4 == 0) | [2] ↑ / [3] ↓ (com repetição) | 0x004 / 0x008 |
| esquerda / direita | [4] ← / [5] → | 0x010 / 0x020 |
| R1, L1, START, SELECT | [6..9] | 0x080, 0x100, 0x200, 0x400 |

Depois: `manager_sub_0110EF60` (aplica), `manager_sub_0110F1D0` (move o cursor da lista) ou `0110F688` (slider,
quando o item tem flags 0x600), `manager_sub_0110E938` (confirmar → chama o callback da parte) e
`manager_sub_0110E508` (animações). Testado em jogo: ↑/↓ **dão a volta** (↑ em New Game vai para Options,
`captures/wrap_up_from_newgame_to_options_f4772.png`); o cursor fica no item ao voltar de Options/Load.
No título não há ação de cancelar (△ não faz nada); dentro das telas de Options e do cartão, △ volta.

### 1.4 Despacho dos itens

O callback de cada item é o campo `+0x5c` da parte (resolvido por nome do símbolo ao carregar os dados):

- **New Game** `title_newfile` 0x01403908: `*(0x01466db4)=0; *(0x01466dc0)=0; setGameHardMode(0);
  scriptIntrSignal(*0x001b7b60)` → o script do título termina e o jogo começa. `title_newfile_hard` é igual com
  `setGameHardMode(1)`.
- **Load Game** `title_loadfile` 0x01403978: `*(0x01465bd4)=spriteMenuObjPadChangeHorse(); *(0x01466db8)=1;
  bootMemoryCardLoadScriptNoBlock(cb=0x01403a60, opflowCompareOptionData)`. O callback 0x01403a60:
  carregou → `*(0x01466dbc)=1, *(0x01466db4)=0, scriptIntrSignal(…)`; cancelou → `*(0x01466db8)=0` (o menu
  volta a receber entrada).
- **Options** `title_options` 0x014039b8: `PauseGame(1); OptionMenuStart(&done,&x)`; laço desenhando
  backdrop + menu (sem update) até `done`; `ReleaseGame(1)`.

### 1.5 Como chega e como volta

- Não existe tela "Press Start" no USA de varejo (o texto "Press START button" que existe em
  `tex_e3_logo_l_20050513` é sobra da demo da E3). Depois do vídeo de abertura, START corta a cena e a cena
  `demo_title` sobe; o menu aparece junto com o fade-in de branco do cenário (≈ VBlank 2560 + 100 quadros).
- `SPRITE_TITLE` é criado pelos dados da cena (layout/script) e executa `titlemenu`. Ficando parado, a demo
  de atração (`titleDemoFinishFlag`) toma o controle e o título é recriado depois.
- Options e Load voltam para o mesmo laço (o laço nunca saiu); só New Game e um Load bem-sucedido encerram o
  script (`scriptIntrSignal`).

## 2. Como o texto é desenhado

### 2.1 Dados: SPRMENU `US_TITLE_LAYOUT` (carregado em RAM, dump em 0x01bf63f0)

Camadas (lista em 0x01bf637c, `{ptr, hash, 0x6a}`):

| camada | header | hash | partes |
|---|---|---|---|
| `US_TITLE_LAYOUT_TITLE_LOGO` | 0x018a64b0 | 0x255bcd7b | 2 (logo) |
| `US_TITLE_LAYOUT_TITLE_LAYOUT2` (pós-zeramento) | 0x01bfa0a8 | 0x0ecb6cb7 | 9 |
| `US_TITLE_LAYOUT_TITLE_LAYOUT` | 0x01bf6ae0 | 0x3f5c687a | 7 |

Header da camada: `+0 nome, +4 hash, +8 classe, +0xc nº de partes, +0x10 primeira parte (partes contíguas, 0x80 bytes)`.
Tabela de recursos antes das partes (0x01bf671c, `{ptr, hash, tipo}`): [0] `tex_scei_C_l` 0x01bf9978,
[1] `ENV_DEC_ANIM` 0x015c2300, [2] `ENV_SEL_ANIM` 0x015c24c0, [3] `tex_load_title_font2_us` 0x0189aac0;
logo da parte em `(parte[0] & 0x3ffff)` bytes para trás. Callbacks em 0x01bf6754: `title_newfile, title_loadfile, title_options`.

**Parte (0x80 bytes)** — campos lidos por `SpriteMenuSetSpriteObjectParam` 0x0110fd90:
`+0x00` offset para o recurso de textura, `+0x04` hash do nome, `+0x10` tipo (0 estático, 2 item selecionável,
3 rótulo anexo ao item de mesmo id, 4 cursor), `+0x14` menuId, `+0x18` link, `+0x1c/+0x20` posição do **centro**
(pixels, origem no centro da tela 512×448), `+0x24/+0x28` escala, `+0x2c..+0x38` UV (u, v, largura, altura em
texels), `+0x3c..+0x48` RGBA (128 = 1.0), `+0x4c` rotação, `+0x50` modo de mistura (1), `+0x54/+0x58` params,
`+0x5c` callback, `+0x68/+0x6c` offsets das animações. Chama `spriteInitObject, spriteSetFade, spriteSetPosition,
spriteSetTextureCoordinateUV, spriteSetColor, spriteSetScale, spriteSetRotation, spriteSetPriority(1),
spriteSetBlendMode`; o desenho final é `spriteDrawSprite` 0x010a32b8.

`TITLE_LAYOUT` (sem save zerado):

| parte | tipo | menuId | centro (x,y) | UV (u,v w×h) | textura | callback |
|---|---|---|---|---|---|---|
| New Game | 2 | 0 | (-186.5, 119.5) | (0,105 79×23) | load_title_font2_us | title_newfile |
| Load Game | 2 | 1 | (-184.5, 140.5) | (80,105 83×23) | load_title_font2_us | title_loadfile |
| Options | 2 | 2 | (-196.5, 161.5) | (164,105 59×23) | load_title_font2_us | title_options |
| ▶ cursor | 4 | 5 | (349, 118.5) modelo | (224,105 16×23) | load_title_font2_us | — |
| © 2005 Sony Comp | 0 | -1 | (17, 201) | (0,1 128×14) | scei_C_l | — |
| uter Entertainment | 0 | -1 | (145, 201) | (0,17 128×14) | scei_C_l | — |
| Inc. | 0 | -1 | (223, 201) | (0,33 28×14) | scei_C_l | — |

`TITLE_LAYOUT2` (há save zerado) — **precedente de 4 itens**: New Game (-186.5, **98.5**) id 0 `title_newfile`;
New Game id 1 `title_newfile_hard` em (-186.5, 119.5) + rótulo tipo 3 "(Hard Mode)" (-111, 119.5) UV (0,129 88×23);
Load Game (-184.5, 140.5) id 2; Options (-196.5, 161.5) id 3; mesmo copyright e cursor.
`TITLE_LOGO`: (165.5,-178.5) UV (0,65 143×39) e (-34,-177.5) UV (0,0 256×43) de `tex_e3_logo_l_20050513`,
RGBA (26,18,15,128) (o logo é a textura branca tingida de marrom).

Geometria na tela (512×448, centro 256,224): todos os itens com **borda esquerda em x = -226 (tela 30)**,
espaçamento vertical **21 px**, sprite com 23 px de altura, linha de base 15 px abaixo do topo do sprite.
Para 4 itens o próprio jogo usa y = 98.5 / 119.5 / 140.5 / 161.5.

### 2.2 Cursor ▶, brilho e cores

- Cursor: a parte tipo 4 (▶, UV 224,105 16×23). O SpriteMenu a move para o item selecionado: **centro do sprite
  em (borda esquerda do item − 10, centro y do item)**; o ▶ visível fica em x 17..24 da tela para itens com borda
  em 30 (medido por diferença entre capturas). Definição do cursor em 0x01bf63a8: 3 entradas de 0x18 bytes `{off, hash, dx, 0, 2.0, 0}` com dx = −16, −16, +16 (inferência: deslocamento do cursor em relação ao item).
- Brilho: `ENV_SEL_ANIM` (chaves `(0,0.5) (0.5,1.5) (1.0,0.5)`, laço de 1 s) no item selecionado e
  `ENV_DEC_ANIM` `(0,0.5) (0.25,1.5) (0.5,0.5) (0.75,1.5) (1.0,0.5)` (pisca duas vezes ao confirmar).
  Medido nas capturas sobre o mesmo fundo (fator de mistura no miolo branco das letras): **não selecionado ≈ 0.25
  constante; selecionado oscila ≈ 0.30 ↔ 0.57 com período de 60 quadros**. A mistura do GS é (Cs−Cd)·As+Cd e
  alpha acima de 0x80 clareia, o que dá o efeito de "glow" sem textura extra.
- A borda escura das letras está **pintada na textura** (linha dos itens, v 105..128): halo preto, alpha ≈ 0.35 a
  1 px do traço, 0.20 a 2 px, 0.14 a 3 px, 0.07 a 4 px, 0.04 a 5 px.
- Copyright: 3 sprites estáticos de `scei_C_l`, sem halo, cor 128.
- Backdrop 0x014033f0: TEST 0x31001 (ra 0x01403470) e ALPHA 0x44 (FIX 0x80), PRIM triângulo em tira com
  Gouraud + alpha, RGB 0, alpha `fade × 64` no topo e 0 a 128 px abaixo, tela inteira em largura → escurece o
  topo atrás do logo. Camada de display list 0x19.

### 2.3 Fonte do sistema

`kPrintf` 0x01090a88 / `PutFont` / `getFontBoard` existem, mas o título, Options e o cartão não usam: tudo é
texto pré-renderizado por tela. Não há tabela de glifos utilizável; a "fonte" são os atlases abaixo.

## 3. Texturas exportadas (PNG RGBA, `textures/`)

Decodificadas do NTO2 em RAM (`tools/nto.py`, a partir de `tools/model_view.py`: CLUT CSM1, 4 bpp; alpha
multiplicado por 2 para que 0x80 = 255):

| arquivo | NTO2 em RAM | tamanho | conteúdo |
|---|---|---|---|
| `load_title_font2_us.png` | 0x003aa910 (módulo `nto/load_title_font2_us.nto`, 0x8228 bytes) | 256×256 | itens do título com halo (v 105–128), "(Hard Mode)" (v 129–150), ▶, e frases do cartão (sem halo) |
| `scei_C_l.png` | 0x00465440 | 128×64 | copyright |
| `e3_logo_l_20050513.png` | 0x00461200 | 256×128 | logo SHADOW OF THE COLOSSUS (+ sobras da E3) |
| `option_font2_e.png` | 0x002d1b20 | 256×256 | tela Options do título |
| `save_font2_us.png` | 0x002dca00 | 256×256 | telas do cartão (Load/Save) |
| `pause_font3_e.png` | 0x002c5430 | 256×256 | pausa (fonte 1 px maior; linha "Confirm Back … Move" com halo) |
| `save_point_font3_us.png` | 0x002e5f30 | 256×256 | santuário/save point |
| `time_attack_font_us.png` | 0x002dbfc0 | 64×64 | time attack |

Telas capturadas: `captures/title_options_screen_f3151.png` (Options do título, usa `option_font2_e`) e
`captures/load_game_screen_f3962.png` (cartão sobre o mapa, usa `save_font2_us`/`load_title_font2_us`).

## 4. Letras disponíveis na mesma fonte e tamanho

Mesma família e tamanho dos itens (altura-x 7 px, maiúsculas 10 px, ascendentes 10–11 px):
`load_title_font2_us` (todas as linhas), `scei_C_l`, `option_font2_e`, `save_font2_us`, `save_point_font3_us`.
`pause_font3_e` é 1 px maior (altura-x 8): evitar.

- **Com o halo original** (linha dos itens e "(Hard Mode)"): `N e w G a m L o d O p t i n s H r M ( )` e ▶.
- **Sem halo, mesmo tamanho** (frases): maiúsculas `A B C D E F G H I J L M N O P R S T U V W Y`
  (+ `K` em "DUALSHOCK", `J` em "Jump"); minúsculas `a b c d e f g h i k l m n o p r s t u v w y z`
  (`b` em "Vibration/Grab", `k` em "like/check/Back", `y` em "you/try/memory"); números `0 1 2 5`, `& ? ! . , ' / ( ) # ©`.
- Faltam no mesmo tamanho: `Q`, `X`, `Z` maiúsculo (só existe no atlas da pausa, maior), `j`, `q`, `x` (nenhum é necessário).

Conclusão: **todas as letras de "Multiplayer", "Host Game", "Join Game", "LAN Lobby" e "Back" existem**.
"Game" vem inteira da linha dos itens (com o halo original); "Back" existe inteira em `option_font2_e`
("(Back)", v 120–134). O halo das letras sem halo é recriado com o mesmo perfil e quantizado para a mesma CLUT
de 16 cores do atlas original.

Recortes usados (`tools/compose2.py`, colunas [x0,x1) em texels, linha de base alinhada):

| letra | origem | | letra | origem |
|---|---|---|---|---|
| M | load_title v129 "Mode" x45–55 (halo) | | u | scei_C_l v16 "uter" x4–11 |
| l | load_title v75 "please" x9–12 | | t i o n s p | load_title v105 "Options" (halo) |
| p | load_title v105 "Options" x181–188 | | a m e G | load_title v105 "Game" (halo) |
| y | load_title v75 "try" x58–65 | | r H | load_title v129 "(Hard" (halo) |
| J | option_font2_e v75 "Jump" x142–149 | | L N | load_title v105 "Load"/"New" (halo) |
| A | option_font2_e v0 "Aspect" x196–205 | | b | option_font2_e v90 "Grab" x167–175 |
| B a c k | option_font2_e v120 "(Back)" x6–36 | | | |

Resultado (`composed/`, PNG RGBA 23 px de altura no formato da linha dos itens, alpha 0x80 = 254):
`Multiplayer.png` (79 px), `Host_Game.png` (74), `Join_Game.png` (73), `LAN_Lobby.png` (81), `Back.png` (38),
`New_Game.png` (73, refeito pelo mesmo método para comparar com o original de 79 px).
`composed/_label_sheet_x5.png` compara com o "New Game" original. `mock_title_original_main_submenu.png` e
`mock_title_zoom_x3.png`: título original | menu com Multiplayer selecionado | submenu, montados fora do jogo
sobre uma captura (fundo da área do menu reconstruído por inpaint, por isso um pouco borrado). Não é captura
do jogo modificado.

## 5. Como encaixar (sugestão para a implementação)

1. Mesmo SPRMENU, nova camada ou edição de `TITLE_LAYOUT`/`TITLE_LAYOUT2`: o jogo já prova o layout de 4 itens
   (98.5/119.5/140.5/161.5). Ordem do mockup: New Game, Load Game, **Multiplayer**, Options. Com save zerado
   seriam 5 itens (New, New Hard, Load, Multiplayer, Options): subir mais 21 px (77.5) e conferir que não colide.
2. Item: parte tipo 2, menuId novo, centro x = −226 + largura/2, UV de uma textura nova (ou de um espaço livre no
   atlas — `load_title_font2_us` tem linhas livres em v 198–255), cor 128, blend 1, callback novo.
   Submenu: nova camada (`SpriteMenuSetLayer` + `SpriteMenuSetDefaultSelectMenu`) com Host Game, Join Game,
   LAN Lobby, Back no mesmo lugar; Back e △ voltam à camada principal com o cursor em Multiplayer.
   O PAL já faz isso no título (camadas `TITLE_LAYOUT3`, `TITLE_GALLERY`, extras): bom modelo.
3. Mais simples no port: interceptar `titlemenu` (é chamada pelo nome) ou o callback, e desenhar os sprites novos
   com o mesmo `spriteDrawSprite`, usando o estado do SpriteMenu para cursor e brilho. Com dados novos o brilho e
   o wrap saem de graça; desenhado à parte, replicar: não selecionado 0.25, selecionado 0.30↔0.57 em 60 quadros,
   ▶ a 10 px da borda esquerda, wrap em ↑/↓, ✕/START confirmam, △ volta só no submenu.
4. Os nomes no submenu devem refletir só o que existir de verdade (pedido do usuário).

## 6. PAL SCES-53326 (prioridade menor)

Disponível só em `artifacts/pal-release.lSDm2L/pal-baseline` (build `c40cb380…`). Mesma estrutura:
`demo_title` 0x01412930, backdrop `gamecore_sub_01412D58` (0x01412d58), `titlemenu` 0x01414808,
`title_newfile` 0x01414c80, `title_newfile_hard` 0x01414cb8, `title_loadfile` 0x01414cf0,
`title_options` 0x01414d30, mais `title_gallery` 0x014134f0, `title_bonus` 0x01413890, `title_making` 0x01414df0,
`title_traler` 0x01414ec8, `titleDemoFinishFlag` 0x01478814. Strings: `TITLE_LOGO` 0x0147dcc0,
`TITLE_LAYOUT2/LAYOUT/LOAD/LOAD2` 0x0147dde8/df8/e08/e18, `TITLE_LAYOUT3` 0x0147dd08, `TITLE_GALLERY` 0x0147dd18,
`TITLE_BONUS_ALERT`, `TITLE_Gallery_back/next/menu`. A classe do SpriteMenu PAL tem o update em **+0x24** e o draw
em **+0x28** (camadas em +0); há uma máquina de estados extra (`gamecore_sub_01414140`, estado em 0x0147882c) que
troca de camada para galeria/bônus e passa mode 5 ou 1 ao update. Não exportei as texturas PAL (os atlases são por
idioma) nem rodei o PAL.

## 7. Arquivos

- `textures/*.png` — atlases (seção 3).
- `composed/*.png` — rótulos novos montados com glifos do jogo.
- `mock_*.png` — composição fora do jogo, para avaliação visual.
- `captures/*.png` — capturas internas do runtime (512×448) usadas nas medições.
- `tools/` — scripts usados (precisam de `capstone`, `pillow`, `numpy`, `scipy`; o `venv` ficou no scratch):
  `nto.py` (NTO2 → PNG a partir de dump de RAM), `parts.py` (lista as partes de uma camada), `hx.py`,
  `split.py`/`compose*.py` (montagem dos rótulos).

Pendências: validação no jogo modificado (não fazia parte desta tarefa); PAL só estático; o comportamento exato
de `ENV_SEL_ANIM` (alpha × 0.5..1.5) é inferência compatível com as medições.

## 8. Implementação (branch `claude/lan-coop-runtime`)

Arquivos: `game/overrides/sotc_coop_title.h` (ganchos e páginas), `game/overrides/sotc_title_lettering.h`
(receitas e montagem dos rótulos), `PS2Recomp/ps2xRuntime/src/lib/coop/coop_menu.h` (páginas, sem desenho),
teste `tests/native/title_lettering.cpp` (`tools/linux/test_title_lettering.sh`).

- **Camada.** `titlemenu` pergunta `mcGetGameClearFlag` uma vez (retorno em 0x01403638). O gancho responde
  1 a essa chamada, então o título usa sempre `TITLE_LAYOUT2` (9 partes, 5 de texto), e antes disso reescreve
  as 5 partes de texto conforme o flag real: sem jogo zerado, New Game / Load Game / Multiplayer / Options
  (o rótulo "(Hard Mode)" sai da tela); com jogo zerado, New Game / New Game (Hard Mode) / Load Game /
  Multiplayer / Options (o rótulo vira o item Multiplayer e "New Game (Hard Mode)" vira um rótulo só). A
  última linha fica em y 161.5 e cada uma 21 acima; borda esquerda em −226. Cursor ▶, brilho, som de
  confirmação e o wrap continuam sendo do SpriteMenu. O hash `TITLE_LOAD2` continua na parte de Load Game,
  então o item padrão com save continua sendo Load Game. `SOTC_COOP_TITLE_CLEARED=1` simula o jogo zerado
  (teste); `SOTC_COOP_TITLE=0` desliga tudo.
- **Cursor.** Cada parte que vira item recebe link −1 (+0x18) e os ajustes de cursor dos itens (+0x74 = 5,
  +0x78 = 1): sem isso o ▶ não aparece na parte que era o rótulo "(Hard Mode)". O total de itens da camada
  (+0x38 da entrada da camada, bits 0–8) é regravado a cada montagem; é nele que o cursor faz o wrap.
- **Callback.** O item Multiplayer chama 0x01403904 (o `nop` de alinhamento depois de `titlemenu`, que nenhum
  código alcança), registrado no runtime como função nativa.
- **Páginas.** Com uma página aberta, o gancho no update do SpriteMenu (0x0110F9D0, só para o menu do título)
  desliga a entrada do título (0x01466DC0 = 0) e lê o pad (0x0118D680: +8 apertado, +0x10 repetição):
  ↑/↓ movem, ←/→ escolhem o número do endereço, ✕ ou START confirmam, ○ ou △ voltam. A seleção é escrita no
  estado da camada (+0x38, bits 11–20), então o ▶ e o brilho do jogo acompanham. Até 4 linhas de lista
  (com rolagem) e uma linha de estado, mais apagada (alpha 88). Back volta ao título com o cursor em
  Multiplayer; Start Game volta com a sessão aberta e o cursor em New Game; um convidado que entra sai do
  menu e passa a ver a imagem do anfitrião.
- **Letras.** Escolhi as letras do próprio jogo para todo texto, inclusive o dinâmico: a fonte de sistema
  (`kPrintf`) não é usada por nenhuma tela do título e tem outro desenho. Cada rótulo é montado em tempo de
  execução a partir das texturas carregadas: as letras dos itens (`load_title_font2_us`, linha dos itens e
  "(Hard Mode)"), depois as da tela Options (`option_font2_e`) e por último as frases do cartão; os dígitos
  vêm de `number_set_10x14` reduzidos a 80% para a altura das letras. As receitas (66 caracteres: textura,
  colunas, linhas, linha de base) foram achadas dividindo cada frase do atlas pelo seu texto conhecido. O
  rótulo recebe o halo dos itens (dilatação 3×3, gaussiana σ 2.5, até 0.56) e é gravado nas linhas vazias de
  `load_title_font2_us` (x 90–255 de v 129–151, v 198–220 e v 221–243), quantizado para as 16 cores do
  próprio atlas (textura swizzled: gravação pelo mesmo endereçamento PSMCT32/PSMT4 do decodificador). O
  renderizador nativo é avisado (`sotcNativeTexturesRewritten`) para refazer o hash na próxima vez.
  Faltam na fonte pequena `j q x Q X Z`: os textos das páginas foram escritos sem elas ("Second player
  connected") e nomes da rede usam substitutos (j→i, q→g, x→k, Q→O, X→K, Z→z).
- **PAL (SCES-53326).** Não implementado: os endereços acima são do USA; o PAL tem `TITLE_LAYOUT3`, galeria e
  outra máquina de estados no título (seção 6). Fica pendente.

### Validação (Linux, USA, janela oculta, entrada só por `PS2X_INPUT_SCRIPT`)

- `tools/linux/test_title_lettering.sh` e `tools/linux/test_coop.sh`: passam.
- Menu sem jogo zerado: New Game / Load Game / Multiplayer / Options, ▶ e brilho, wrap nos dois sentidos;
  submenu, Host Game (endereço + "Waiting for the second player" → "Second player connected"), Join Game
  (octeto editado entre parênteses, Connect), LAN Lobby ("Searching the network"), Back e △ voltando com o
  cursor em Multiplayer.
- Jogo zerado (`SOTC_COOP_TITLE_CLEARED=1`): 5 itens, cursor em todos, wrap Options ↔ New Game.
- Host pelo menu + convidado `SOTC_COOP=join:127.0.0.1` no mesmo PC: conecta, Start Game volta ao menu com a
  sessão aberta, o convidado mostra a imagem do anfitrião na orientação certa e recebe o som (o runtime registra
  a cada 30 s `[coop] host sound: N% …`; deu 99–100%).
- Regressão: `SOTC_COOP_TITLE=0` e o build estável (110a1a55) dão o menu original e o mesmo início de New Game.
