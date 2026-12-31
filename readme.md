# GoldenEye 007 — native GameCube port

A native PowerPC port of GoldenEye 007 for the Nintendo GameCube, built on the
[n64decomp/007](https://github.com/n64decomp/007) decompilation. The game code is
compiled for the GameCube's CPU and drawn with its own GPU (GX). It is not an
emulator.

**No game data is included.** This repository holds only source code. To build
it you need your own dump of the US cartridge (`baserom.u.z64`). The DOL and ISO
you build contain that data, so keep them for yourself and don't share them.

**Current version: 1.0.** See **[CHANGELOG.md](./CHANGELOG.md)** for every build and what it fixed.

## What the port does

- **Native game code:** the decompiled game logic runs on the GameCube's PowerPC
  CPU through a small replacement for the N64 OS (`gc/os.c`: threads, messages,
  timers, controller, EEPROM, cartridge reads).
- **Renderer:** a GX backend for the N64 display lists (`gc/fast3d/`, based on the
  fast3d renderer from the Super Mario 64 PC port). It reproduces the N64 RDP:
  two-cycle colour combiner, texture memory and palette loads, detail and mip
  textures, fog, decals, texgen, lighting, and glass and other translucency.
- **Audio:** the N64 audio microcode is done on the CPU (`gc/audio_hle.c`) and
  played through the GameCube's audio DMA.
- **Bots:** computer players for 1–4 player split-screen multiplayer
  (`gcgame/gebots.c`), with path-finding over the level's walkable tiles, line of
  sight, memory of the last seen enemy, weapon pick-ups and adjustable difficulty.
  Each match deals the bots different personalities: Soldier (all-rounder),
  Rusher (charges in close), Camper (holds spots and keeps its distance) and
  Hunter (long memory, follows every sound).
- **Rumble:** GameCube controller rumble when you fire and when you're hit, as
  with the N64 Rumble Pak. It can be switched off.
- **Everything unlocked:** every mission (including Aztec and Egyptian), every
  difficulty including 007 mode, all multiplayer maps and characters, and all
  cheats. There is no memory card use and nothing is saved.
- **Video:** 480p when a component or digital video cable is connected, 480i
  otherwise. PAL consoles get PAL60 (EURGB60), so the game runs at full speed
  on PAL TVs.
- **Disc image:** `gc/build_iso.sh` makes a bootable ISO with a banner. The ROM
  data is embedded in the DOL, so Swiss, an ODE or the IPL load the whole game
  and the drive isn't used afterwards.

## Controls

The N64 controller layout is mapped to the GameCube pad (stick, A, B, Z, L, R,
C-buttons on the C-stick, Start).

- **A + Z + Start** (held briefly), or the Reset button: exit back to Swiss if it
  is still in memory. Otherwise the console is fully reset, so PicoBoot /
  cubiboot / a modchip start again.
- **Z + D-pad Up:** turn the optional edge-smoothing pass on or off (off by
  default).
- **Z + D-pad Down:** rumble on or off (on by default).
- **Multiplayer options screen:** X turns bots on or off, Y sets their
  difficulty, D-pad left / right sets how many players are human (bots take
  the slots after them), L turns rumble on or off.

## Building

You need:

- the US ROM as `baserom.u.z64` in the repository root (its SHA-1 is in
  `ge007.u.sha1`),
- [devkitPro](https://devkitpro.org/) with **devkitPPC** and **libogc**
  (`DEVKITPRO` and `DEVKITPPC` set as devkitPro's installer does),
- the host tools of the decompilation (see the
  [Setup Guide](./docs/SetupGuide.md)), plus Python 3 with Pillow.

Then, from the repository root:

```sh
# 1. extract the game's assets from your own ROM (decomp tooling)
make extract_u convert_props convert_chrs convert_guns

# 2. build the GameCube program -> ge007.dol
make -f Makefile.gc -j4

# 3. optional: a bootable disc image -> build/ge007-gamecube.iso
sh gc/build_iso.sh
```

Run `ge007.dol` from Swiss or another DOL loader, or burn or load the ISO in
your ODE. The port has been tested in Dolphin and on a real GameCube.

## Repository layout

| Path | What it is |
| --- | --- |
| `gc/` | GameCube platform layer: OS replacement, audio, video, boot, ISO tools |
| `gc/fast3d/` | N64 display list renderer for GX |
| `gcgame/` | Port-only game code: multiplayer bots, small stubs |
| `shim/` | Headers that adapt the decomp's types to a modern GCC |
| `Makefile.gc`, `files.mk` | GameCube build |
| `src/`, `include/` | The decomp's sources, with port changes marked `#ifdef TARGET_GC` |

The changes to the decomp's own files are kept behind `TARGET_GC`, so the N64
build is unaffected.

## License

The GameCube port's own code is licensed under the **GNU General Public
License v3.0 or later** (see [LICENSE](./LICENSE)). That covers the files
marked `SPDX-License-Identifier: GPL-3.0-or-later`:

- `gc/` — the libultra OS layer, platform, audio, boot screen, apploader,
  disc and banner tools (except `gc/sm64inc/` and the fast3d files below)
- `gc/fast3d/gfx_gx.c`, `gfx_gx.h`, `gfx_gx_wm.c`, `gfx_gx_wm.h`,
  `gc_tmem.h` — the GameCube GX renderer back end
- `gcgame/` — the bots and other GameCube-only game code
- `Makefile.gc` and `.github/`

**Not covered by this license** (it can only cover code we wrote):

- The decompilation (`src/`, `include/` and the rest of the n64decomp/007
  tree), including the port's changes inside those files.
- The renderer core taken from the Super Mario 64 PC port (`gfx_pc.c`,
  `gfx_cc.*` and the other `gc/fast3d` headers) and `gc/sm64inc/`.
- GoldenEye 007 itself: its code, assets and names belong to their owners.
  No game data is included; you build from your own ROM dump.

## Credits

- The n64decomp/007 team, for the decompilation this is built on.
- The Super Mario 64 PC port authors, for the original fast3d renderer.
- devkitPro and libogc.

GoldenEye 007 is the property of its respective owners. This project is not
affiliated with or endorsed by them.

---

# Goldeneye 007

[![NTSC-Status][NTCS-badge]][NTCS-link]
[![JP-Status][JP-badge]][JP-link]
[![PAL-Status][PAL-badge]][PAL-link]

[NTCS-link]: https://kholdfuzion.github.io/goldeneyestatus/
[NTCS-badge]: ../../workflows/NTSC-Status/badge.svg

[JP-link]: https://kholdfuzion.github.io/goldeneyestatus/JPN.htm
[JP-badge]: ../../workflows/JP-Status/badge.svg

[PAL-link]: https://kholdfuzion.github.io/goldeneyestatus/EU.htm
[PAL-badge]: ../../workflows/EU-Status/badge.svg

## About this repository

This is a WIP decompilation of Goldeneye 007!

It builds the following ROMs:

* ge007.u.z64 `sha1: abe01e4aeb033b6c0836819f549c791b26cfde83`
* ge007.j.z64 `sha1: 2a5dade32f7fad6c73c659d2026994632c1b3174`
* ge007.e.z64 `sha1: 167c3c433dec1f1eb921736f7d53fac8cb45ee31`

**Note: This repository does not include all assets necessary for compiling the ROMs. A prior copy of the game is required to extract the assets.**

## Documentation

* [Setup Guide:](./docs/SetupGuide.md) useful information about installing the necessary dependencies and how to use it
* [Structure Guide:](./docs/StructureGuide.md) learn more about the project structure of this repository
* [Style Guide:](./docs/StyleGuide.md) code style conventions if you want to contribute code
