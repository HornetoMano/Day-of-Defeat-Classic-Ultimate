# Day of Defeat Classic Ultimate

Pacote completo de mods para **Day of Defeat 1.3** (GoldSrc, app 30 do
Steam) que transforma um servidor listen em uma experiência completa:

- **Bots** jogando com você (sem precisar de servidor dedicado)
- **Ranks e níveis persistentes** salvos entre partidas
- **Modos de jogo Team Deathmatch e Free For All** com placar próprio

## Recursos

- **Bots (new_bot v0.3.0)** — IA completa com waypoints para todos os
  mapas originais e centenas de mapas personalizados: eles capturam
  bandeiras, usam classes e granadas, snipers ficam de tocaia etc.
  Adicione-os dentro do jogo, sem servidor.
- **Ranks e níveis persistentes (`dod_rank`)** — 20 patentes militares
  (Recruta → Lenda da Guerra), XP por kill (+100), sequência de kills
  (+50) e tempo vivo (+2/min). Subir de patente cura e anuncia na tela.
  O progresso é **salvo de forma atômica** (à prova de crash) e
  recarregado a cada partida — inclusive o último minuto parcial —,
  mesmo no listen server, onde o SteamID pode variar entre
  `STEAM_…` e LAN/pendente (o XP nunca se divide nem zera).
- **Modos de jogo (`dod_mode`)** — Team Deathmatch e Free-For-All com
  placar próprio sobre os mapas normais do DOD: vence quem atingir o
  número de kills ou liderar ao fim do tempo; o vencedor é anunciado
  na tela e o mapa reinicia. Padrão: **TDM, 30 kills / 15 minutos**
  (configurável em `dod/addons/metamod/dod_mode.cfg`).

## Requisitos

- Uma **cópia legítima do Day of Defeat no Steam** (app 30) — os
  arquivos do jogo **não** estão neste repositório.
- Windows 10/11 (64 bits) ou Linux. Os plugins são 32 bits e carregam
  pelo Steam Linux Runtime no Linux.

## Instalação rápida

### Linux

```bash
git clone https://github.com/HornetoMano/Day-of-Defeat-Classic-Ultimate.git
cd Day-of-Defeat-Classic-Ultimate
./install.sh
```

### Windows

Baixe/clone o repositório e dê **dois cliques em `install.bat`**
(ou rode `powershell -ExecutionPolicy Bypass -File .\install.ps1`).

Os instaladores localizam sua pasta `Half-Life/dod` (inclusive
bibliotecas do Steam em outros HDs), fazem backup do `liblist.gam`
original como `liblist.gam.orig.bak` e copiam o pacote `dod/` por
cima. Seu `ranks.dat` (níveis salvos) nunca é sobrescrito. Para
forçar o local: `DOD_DIR=/caminho/para/dod ./install.sh` (Linux) ou
`.\install.ps1 -DodDir C:\caminho\Half-Life\dod` (Windows).

Instalação manual: copie o conteúdo de `dod/` para dentro da pasta
`dod/` do jogo (a que contém o `liblist.gam`), mantendo a estrutura,
e aponte a linha `gamedll` (Windows) ou `gamedll_linux` (Linux) do
`liblist.gam` para `addons/metamod/dlls/metamod.dll` / `.so`.

## Controles (numpad, com NumLock ligado)

| Tecla | Ação |
|---|---|
| 1 (`KP_END`) | Menu de bots |
| 2 (`KP_DOWNARROW`) / F9 | Seu rank/XP/K-D |
| 3 (`KP_PGDN`) / F10 | Top 10 de ranks |
| 6 (`KP_RIGHTARROW`) | Placar do modo |
| 7 (`KP_HOME`) | Team Deathmatch (host do listen) |
| 8 (`KP_UPARROW`) | Free For All (host do listen) |
| 9 (`KP_PGUP`) | Modo Normal (host do listen) |

Bots no jogo: `addbot allies rifle 3`, `addbot axis assault 3`,
`botmenu`. Referência completa: `dod/addons/metamod/LEIA-ME_mods.txt`
e `dod/new_bot/_COMMANDS.txt`.

## Console do servidor

```
dod_mode_tdm | dod_mode_ffa | dod_mode_normal
dod_mode_kills <n>        objetivo de kills (TDM: do time; FFA: pessoais)
dod_mode_time <min>       limite de tempo da partida (0 = sem limite)
dod_mode_score            mostra placar/classificação
dod_mode_restart          encerra a partida e reinicia o mapa
dod_rank_save             salva os ranks na hora
dod_rank_reset <all|chave>  apaga o progresso
```

## Compilando os plugins do código-fonte

Veja `dod/addons/metamod/dod_rank_src/BUILDING.txt` e
`dod/addons/metamod/dod_mode_src/BUILDING.txt` (headers do HLSDK da
Valve e do MetaMod; Linux com `g++ -m32`, Windows com mingw-w64 i686).

## Desinstalação

Restaure `liblist.gam.orig.bak` sobre `liblist.gam` (ou valide os
arquivos do jogo pelo Steam) e apague `dod/addons/`, `dod/new_bot/`
e `dod/userconfig.cfg`.

## Créditos e licença

- **new_bot v0.3.0** por Martee (dayofdefeat.home.blog / sturmbot.org)
  — incluído por conveniência; todos os direitos são do autor.
- **MetaMod 1.21.1-am** (amxmodx.org) — GPL, incluído por conveniência
  (binários Linux/Windows compilados a partir do código-fonte).
- `dod_rank` e `dod_mode`: plugins originais criados para este pacote.

Lançado sob a **GNU GPL v3.0** (veja `LICENSE`); os componentes de
terceiros mantêm suas próprias licenças. Sem afiliação com a Valve.

Day of Defeat™ é marca registrada da Valve Corporation. Este é um
pacote de mod feito por fãs; você precisa da sua própria cópia do
jogo para jogar.
