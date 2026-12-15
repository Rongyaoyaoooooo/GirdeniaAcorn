# Liftoff

**Liftoff** runs *Pikmin 1* and *Pikmin 2* (Nintendo Switch, 2023) natively on a PC, as **Liftoff 1** and **Liftoff 2**: the games'
code is statically recompiled, and their own Vulkan drawing runs on the computer's graphics driver. **Liftoff 3** (*Pikmin 3
Deluxe*) is planned.

> **No game files are included.** You need your own copies, version **1.1.0** of each (the game with its update),
> extracted: a folder holding `exefs` and `romfs`. Nothing from the games is in this repository.

Status (2026-12-13): both games boot and reach play (Pikmin 1: day 1 at The Impact Site; Pikmin 2: day 1 in the Valley
of Repose), with sound, movies and saves. The start screen has a bubble for each game: its number is spelled in flowers
when it's ready to play, in buds when its game code needs building again, in leaves until you add your own game files.

## Building and running (Windows)

[docs/BUILD-windows.md](docs/BUILD-windows.md) has the tools. With the games in `extracted/liftoff1/` and
`extracted/liftoff2/`:

    make gen-all    # recompiles the games' code into generated/
    make games      # the program and each game's library, in build/
    build/liftoff.exe    # the start screen; --play --title=liftoff1 (or liftoff2) goes straight into a game

Saves are in `user/<game>/save`, settings in `user/liftoff.ini`.

## Texture packs

Pikmin 1 and 2 still draw the GameCube's textures, so packs made for the GameCube and Wii games in Dolphin work: put the
pack's folder in `mods/` (PNG or DDS, named `tex1_...`). The Mods tab turns them on and off, can load a pack ahead of time,
and *Dump textures* saves what the game draws to `dump/<game>/` under the names a pack uses. Where the games come with a
sharper picture of their own, a pack's is drawn instead.

## Button prompts

The buttons the games show - in menus, in messages and on their Controls page - are drawn for whatever you used last:
Xbox, PlayStation, Switch, GameCube and Wii Remote buttons, keyboard keys or mouse buttons, after your own bindings. The
Controls tab's *Button icons* picks one for good. In menus A or Cross confirms; in play the buttons sit where the Switch
has them.

## How it works

- `tools/gen.py` turns each game's ARM64 code into C; `tools/patches.py` has the few instructions changed, by game.
- `runtime/ui/liftoff_ui.mm` draws the start screen's flowers, leaves and bubbles; the grounds behind them are read from
  your own game files.
- `runtime/title.c` lists the games. Each has its own library; they share the SDK module's code.
- `runtime/hle/gvk.c` is the games' Vulkan: they were built on Nintendo's Hagi library, which draws what the GameCube
  and Wii code asks for with Vulkan, so its calls go to the computer's driver instead of being translated.

## Credits and license

MIT (see [LICENSE](LICENSE)). Built on OrigamiRecomp, and through it TTYDRecomp, PrimeRecomp and LAS Recomp (Peiikai).
