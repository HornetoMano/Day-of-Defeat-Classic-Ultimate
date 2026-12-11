# Day of Defeat Classic Ultimate

A complete mod pack for **Day of Defeat 1.3** (GoldSrc, Steam app 30) that
turns a listen server into a full offline/online-ready experience with
bots, persistent ranks and custom game modes (TDM / FFA).

> Pacote completo de mods para Day of Defeat clássico: **bots,
> ranks/níveis persistentes e modos Team Deathmatch / Free For All**.

## Features

- **Bots (new_bot v0.3.0)** — full bot AI with waypoints for all stock
  maps and hundreds of custom maps: they capture flags, use classes,
  grenades, snipers, etc. Add them in-game, no server required.
- **Persistent ranks & levels (`dod_rank`)** — 20 military ranks
  (Recruta → Lenda da Guerra), XP for kills (+100), kill streaks (+50)
  and surviving time (+2/min). Level-ups heal and announce on screen.
  Progress is **saved atomically** (crash-safe) and reloaded every
  match, including the partial last minute of play — even on a listen
  server where the SteamID can flap between `STEAM_…` and LAN/pending.
- **Game modes (`dod_mode`)** — Team Deathmatch and Free-For-All match
  scoring on top of normal DOD maps: first to N kills or leader at the
  time limit wins, winner announced on screen and the map restarts.
  Default: **TDM, 30 kills / 15 minutes** (`dod/addons/metamod/dod_mode.cfg`).

## Requirements

- A **legitimate copy of Day of Defeat** on Steam (app 30) — game files
  are **not** included in this repository.
- Linux tested (32-bit plugins via Steam Linux Runtime). The bot plugin
  also ships a Windows `.dll`.

## Quick install (Linux)

```bash
git clone https://github.com/HornetoMano/Day-of-Defeat-Classic-Ultimate.git
cd Day-of-Defeat-Classic-Ultimate
./install.sh
```

`install.sh` finds your `Half-Life/dod` folder (including external Steam
libraries), backs up the original `liblist.gam` to `liblist.gam.orig.bak`
and copies the `dod/` payload over it. Your saved `ranks.dat` is never
overwritten. Override the location with `DOD_DIR=/path/to/dod ./install.sh`.

Manual install: copy the contents of `dod/` into your game's `dod/`
folder (the one with `liblist.gam`), keeping the folder structure.

## Controls (numpad, NumLock on)

| Key | Action |
|---|---|
| 1 (`KP_END`) | Bot menu |
| 2 (`KP_DOWNARROW`) / F9 | Your rank/XP/K-D |
| 3 (`KP_PGDN`) / F10 | Top 10 ranks |
| 6 (`KP_RIGHTARROW`) | Mode score |
| 7 (`KP_HOME`) | Team Deathmatch (listen host) |
| 8 (`KP_UPARROW`) | Free For All (listen host) |
| 9 (`KP_PGUP`) | Normal mode (listen host) |

In-game bots: `addbot allies rifle 3`, `addbot axis assault 3`, `botmenu`.
Full reference: `dod/addons/metamod/LEIA-ME_mods.txt` (Portuguese) and
`dod/new_bot/_COMMANDS.txt`.

## Server console

```
dod_mode_tdm | dod_mode_ffa | dod_mode_normal
dod_mode_kills <n>        kill target (TDM: team kills, FFA: personal)
dod_mode_time <min>       match time limit (0 = none)
dod_mode_score            print score/standings
dod_mode_restart          end match now and restart map
dod_rank_save             save ranks now
dod_rank_reset <all|key>  erase progress
```

## Building the plugins from source

See `dod/addons/metamod/dod_rank_src/BUILDING.txt` and
`dod/addons/metamod/dod_mode_src/BUILDING.txt`
(Valve HLSDK + MetaMod headers, `g++ -m32`).

## Uninstall

Restore `liblist.gam.orig.bak` over `liblist.gam` (or reinstall/verify
the game on Steam) and delete `dod/addons/`, `dod/new_bot/` and
`dod/userconfig.cfg`.

## Credits & license

- **new_bot v0.3.0** by Martee (dayofdefeat.home.blog / sturmbot.org) —
  included for convenience; all rights belong to its author.
- **MetaMod 1.21.1-am** (amxmodx.org) — GPL, included for convenience.
- `dod_rank` and `dod_mode`: original plugins written for this pack.

Released under the **GNU GPL v3.0** (see `LICENSE`); third-party
components keep their own licenses. Not affiliated with Valve.

Day of Defeat™ is a trademark of Valve Corporation. This is a fan-made
mod pack; you need your own copy of the game to play.
