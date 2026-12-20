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

- A câmera é a do anfitrião. Os dois jogadores veem a mesma imagem, e o
  analógico do segundo Wander segue essa câmera.
- Cada Wander tem vida, força de agarre e oxigênio próprios. Os dois podem
  escalar e ferir o mesmo colosso.
- O segundo Wander não morre: a vida para num mínimo e ele só cai. Se o
  primeiro Wander morrer, o jogo segue o fluxo normal de morte.
- O HUD é um só, o do jogo: a barra de vida é a do primeiro Wander, e o
  círculo de agarre também aparece quando o convidado segura R1.
- Só o anfitrião pausa, pula cenas e grava o progresso. O save é o do
  anfitrião.
- Se o convidado entrar com o jogo já em andamento, o segundo Wander aparece
  na próxima carga de área (por exemplo, ao carregar um save ou entrar numa
  luta). Se ficar muito longe, ele volta para perto do primeiro.
- Se a conexão cair, o segundo Wander fica parado até o convidado voltar.
- Depois de carregar um save state (estado salvo do launcher), o segundo
  Wander só volta quando o jogo carregar um save do cartão de memória.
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
- One shared camera (the host's). Each Wander has its own life, grip and
  oxygen, and both can damage the colossus. The second Wander cannot die.
  The HUD is the game's single one (the first Wander's life bar).
  Only the host pauses, skips scenes and saves.
- Network: TCP 45172 for the session and UDP 45173 for the lobby, on the same
  local network. "No game there (firewall?)" means nothing answered on port
  45172 at that address: check the address the host shows, that it is in
  Host Game, and its firewall.
