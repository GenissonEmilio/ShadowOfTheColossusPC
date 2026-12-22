# Multiplayer LAN (experimental)

Dois jogadores na mesma rede local lutam juntos contra os colossos. O
anfitrião roda o jogo com dois Wander. O controle do convidado comanda o
segundo Wander, e o convidado recebe a imagem e o som do anfitrião. Funciona
entre Linux, Windows e Android, em qualquer combinação, desde que os dois
lados tenham a edição USA (SCUS-97472) preparada.

## Como jogar

1. No anfitrião, abra **Multiplayer → Host Game** no menu do título. A tela
   mostra o endereço deste aparelho (por exemplo `192.168.0.12`) e espera o
   segundo jogador.
2. No convidado, abra **Multiplayer → LAN Lobby** e escolha o anfitrião da
   lista. Se ele não aparecer, use **Join Game**: a página já preenche o
   endereço do primeiro anfitrião que o lobby encontrar. Senão, ajuste o
   endereço número a número (cima e baixo mudam o número, esquerda e direita
   trocam de campo) e escolha **Connect**. Endereços terminados em `.0` ou
   `.255` são da rede, não de um aparelho, e a página os recusa.

No disco em português, o menu se chama **Multijogador** e as páginas aparecem
em português (**Hospedar Partida**, **Entrar em Partida**, **Procurar na
Rede**).
3. Quando o convidado entrar, o anfitrião escolhe **Start Game**, volta ao
   menu do título e começa um **New Game** ou um **Load Game**. O segundo
   Wander aparece ao lado do primeiro quando a área carrega.

Para sair, use **Configurações → Sistema → Multiplayer** no desktop
(confirme duas vezes) ou **Multijogador** no menu do jogo no Android. O
anfitrião também pode escolher **Stop Hosting** no menu do título.

## O que esperar desta versão

- Câmera do convidado (PC como anfitrião): o convidado vê uma câmera
  própria atrás do segundo Wander, olhando na mesma direção da câmera do
  anfitrião; o anfitrião continua vendo o primeiro Wander. Para isso o jogo
  desenha um quadro para cada jogador, alternando, e cada um vê cerca de
  metade dos quadros: o FPS cai enquanto houver convidado. O analógico
  direito do convidado gira essa câmera em volta do segundo Wander, e o
  segundo Wander anda relativo a ela. Longe do primeiro Wander, o cabelo do
  segundo Wander pode aparecer com a luz do lugar do primeiro. Com o Android como
  anfitrião, o convidado vê a imagem do anfitrião. `SOTC_COOP_GUEST_CAMERA=0`
  volta a mandar a imagem do anfitrião.
- Cada Wander tem vida, força de agarre e oxigênio próprios. Os dois podem
  escalar e ferir o mesmo colosso.
- O segundo Wander não morre: a vida para num mínimo e ele só cai. Se o
  primeiro Wander morrer, o jogo segue o fluxo normal de morte.
- O HUD do jogo é o do primeiro Wander. A tela do convidado mostra também
  a vida, o agarre e a carga da espada do segundo Wander, marcados com P2.
- O segundo Wander tem a cabeça e o cabelo do primeiro.
- Só o anfitrião pausa, pula cenas e grava o progresso. O save é o do
  anfitrião.
- Se o convidado entrar com o jogo já em andamento, o segundo Wander aparece
  na próxima carga de área (por exemplo, ao carregar um save ou entrar numa
  luta). Até ganhar o próprio cavalo, se ficar muito longe, ele volta para
  perto do primeiro.
- Se a conexão cair, o segundo Wander fica parado até o convidado voltar.
- Save states (estados salvos do launcher) guardam e trazem de volta o
  segundo Wander.
- Segundo cavalo: alguns segundos depois de o segundo Wander aparecer, um
  segundo Agro surge ao lado dele. Com o controle do convidado, o segundo
  Wander assobia (X) para chamá-lo, monta pulando nele (triângulo), cavalga
  com o analógico, acelera com X e desmonta com triângulo, como no jogo
  normal. A câmera do convidado acompanha a cavalgada. O primeiro Wander e o
  Agro dele seguem iguais. Com cavalo próprio, o segundo Wander pode ir para
  longe sem voltar para perto do primeiro. Save states guardam o segundo
  cavalo e se o segundo Wander está montado. `SOTC_COOP_HORSE=0` desliga o
  segundo cavalo.
- Ainda não testado na prática: o golpe do segundo Wander tirando vida de um
  colosso. A carga da espada já é separada por Wander; se a vida do colosso
  não cair, mande o log `[coop-wander]` do anfitrião.
- O convidado vê a imagem em 640 pixels de largura a 30 quadros por segundo,
  com um atraso pequeno numa rede local.

## Rede

- Sessão: TCP na porta **45172**. Lobby: UDP na porta **45173** (difusão na
  rede local). Libere as duas no firewall do anfitrião. No Windows, permita o
  jogo em redes privadas quando o sistema perguntar.
- "No game there (firewall?)" / "Nenhuma partida (firewall?)" quer dizer que
  o convidado chegou ao endereço, mas nada atendeu na porta 45172: confira o
  endereço mostrado pelo anfitrião, se ele está em **Host Game** e o firewall.
- Os dois aparelhos precisam estar na mesma rede. Redes de convidados e
  alguns roteadores isolam os aparelhos entre si; nesse caso o lobby fica vazio
  e a conexão por endereço também falha.
- Versões diferentes do jogo conversam entre si enquanto o protocolo do
  multiplayer for o mesmo. O lobby marca anfitriões incompatíveis com
  "(other version)".

## Testes sem menu

Para testes, a sessão também pode começar por variáveis de ambiente:
`SOTC_COOP=host` ou `SOTC_COOP=join:<endereço>`, com `SOTC_COOP_PORT` e
`SOTC_COOP_NAME` opcionais. `SOTC_COOP_WANDER=1` cria o segundo Wander mesmo
sem convidado, e `SOTC_COOP_WANDER=0` desliga o segundo Wander.

Os testes nativos da sessão e das páginas do menu rodam com
`tools/linux/test_coop.sh`.

---

# LAN multiplayer (experimental)

Two players on the same local network fight the colossi together. The host
runs the game with two Wanders; the guest's controller drives the second one
and the guest receives the host's picture and sound. Linux, Windows and
Android play together in any combination, as long as both prepared the USA
edition (SCUS-97472).

- Host: **Multiplayer → Host Game** on the title menu, wait for the second
  player, then **Start Game** and begin a New Game or Load Game.
- Guest: **Multiplayer → LAN Lobby** and pick the host, or **Join Game** with
  the host's address. Join Game fills in the first host the lobby finds, and
  refuses network addresses ending in `.0` or `.255`.
- On the Portuguese disc the menu is **Multijogador** and its pages are in
  Portuguese.
- Leave from **Settings → System → Multiplayer** on desktop or **Multiplayer**
  in the Android game menu.
- Guest camera (PC host): the guest sees its own camera behind the second
  Wander, looking the same way as the host's camera; the host keeps seeing
  the first Wander. The game draws one frame for each player in turn, so
  each sees about half the frames and the frame rate drops while a guest
  plays. The guest's right stick turns that camera around the second
  Wander, which walks relative to it. Far from the first Wander, the second
  one's hair can show the light of the first one's place. With an
  Android host the guest sees the host's picture.
  `SOTC_COOP_GUEST_CAMERA=0` sends the host's picture instead.
- Each Wander has its own life, grip and oxygen, and both can damage the
  colossus. The second Wander cannot die and has the first one's head and
  hair. The game's HUD is the first Wander's; the guest's screen also shows
  the second Wander's life, grip and sword charge, marked P2.
- Save states keep and restore the second Wander.
- Second horse: a few seconds after the second Wander appears, a second
  Agro appears beside it. With the guest's controller the second Wander
  whistles (X) to call it, mounts it by jumping on it (triangle), rides with
  the stick, speeds up with X and gets off with triangle, as in the normal
  game. The guest's camera follows the ride. The first Wander and its Agro
  stay as they were. With its own horse, the second Wander can go far away
  without being brought back to the first one. Save states keep the second
  horse and whether the second Wander is riding it. `SOTC_COOP_HORSE=0`
  turns the second horse off.
- Only the host pauses, skips scenes and saves.
- Network: TCP 45172 for the session and UDP 45173 for the lobby, on the same
  local network. "No game there (firewall?)" means nothing answered on port
  45172 at that address: check the address the host shows, that it is in
  Host Game, and its firewall.
