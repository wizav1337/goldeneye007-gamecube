# Changelog

Every preview build, newest first. Each one was tested in Dolphin, and many on
a real GameCube (Swiss / PicoBoot). The bugs found on the real console were
often ones the emulator doesn't show, so real-hardware reports drove a lot of
this list.

---

## Preview 27

**End of the match**
- Bots no longer press anything once a match ends. Their fire, action and
  Start presses used to drive the end-of-match screens at random, so whether
  the game left the match was a lottery.
- Bots always count as finished on the end-of-match screen. The game returns
  to the menu as soon as every human player presses Start.
- Bots also stay still while a pause or score menu is open for their slot.

## Preview 26

**Bots**
- A gun with no ammo left now counts as unarmed. A bot that emptied its gun
  used to keep chasing people with it; now it goes for a weapon on the floor,
  which also refills its ammo.

## Preview 25: renderer CPU time roughly halved

Measured in the heaviest case, 4-player split-screen Temple:

| Per frame | Before | After |
| --- | --- | --- |
| Renderer CPU time | 16–20 ms | 7–10 ms |
| Frames that missed 30 fps | about half | none |

- Texture fingerprints are kept across frames instead of being recomputed for
  every texture in view on every frame (about 280 per frame in 4-player). Eight
  sampled words still catch a texture replaced in place, and a full recheck
  runs every 128 frames as a safety net.
- Palette lookups ask only for the colours a texture actually uses. Short
  palettes used to send most palette-based textures down a much slower path;
  slow-path lookups fell from about 150 to about 35 per frame.
- Texture memory loads copy in blocks instead of one byte at a time.
- Profiling build (`GC_PERF_REPORT`): per-step timing (texture lookups by path,
  vertices, triangles, GPU flush) and a frame-pacing headroom report.

## Preview 24

- **Steady 30 fps.** The frame rate used to alternate between 60 and 30 frames
  per second, which showed as judder. Frames are now shown at a steady
  33.3 ms each.
- **Dam flicker fixed.** Two near planes: depth-tested scenery uses 8 units
  (precise depth far away; at 1 unit, distant overlapping surfaces on Dam
  flickered), while the held gun keeps 1 unit so nothing on it is cut.
- **Sharper bot aim.** Bots turn more firmly onto a visible target: average
  aim error went from 14° to about 9°, and they fire 22% more often. The
  deliberate miss for each difficulty setting is unchanged, so they stay
  beatable.

## Preview 23

- **Bots route around doors that never open.** Using the game's own rule,
  doors that need a key, and padlocked doors, count as walls for route
  planning and for picking places to roam to. In multiplayer nobody carries
  keys, so bots used to get stuck pressing B at those doors.
- **Dead ends are remembered.** A spot a bot can't get through (such as a
  one-way door from the wrong side) stays blocked for every bot for the rest
  of the match, instead of for 10 seconds.

## Preview 22

- **The held gun is never hidden by the world.** The original draws the held
  gun with the depth test off; the port had it on, so stairs and walls in
  front of Bond covered the gun (the PP7 sank behind the Dam stairs). Depth is
  now tested only when the draw mode asks for it, as on the N64.

## Preview 21

- **White guns on guards fixed.** Some surfaces mix three or four colour
  sources. Only the first two can vary across a model; the third and fourth
  are fixed per draw. Shading landed in the third slot on guards' guns and was
  read as plain white. Shading now always goes into one of the first two.
- **Z + A + Start** returns to Swiss if it is still in memory. Otherwise the
  console now does a full hardware reset, the same as pressing Reset, so
  PicoBoot, cubiboot or a modchip start again. It used to start the GameCube's
  own menu.

## Preview 20

- **Near clipping at 1 unit.** The rocket launcher's lower body and walls up
  close are no longer sliced off.
- **Multiplayer Exit is a vote.** The match ends only when every human player
  has confirmed Exit (bots count as agreeing). Choosing "No" withdraws the
  vote.

## Preview 19

- **Everything unlocked, no memory card.** All 20 missions including Aztec
  and Egyptian, every difficulty including 007 mode, all multiplayer maps and
  characters, and all cheats are open from the start. The card is never
  touched, so a slow or faulty card can't hang the boot.

## Preview 18

- **Near clipping.** The cutoff went from 16 to 2 units, so the full rocket
  launcher and walls right in front of Bond are drawn.
- **Edge-smoothing pass off by default.** It caused edge flicker and a muddy
  look (worst in split-screen). Z + D-pad Up still switches it on.

## Preview 17

- **The intro plays in full again**: Rare logo, the white dots, Bond walking
  into the gun barrel, the shot and the blood.
  - The cause went deeper than the intro. After the memory layout changed in
    preview 12, buffers above 16 MB were mistaken for references into the
    font data. The fix covers every such buffer, not just the intro's.
- **Handicap and control-style screens no longer trap you with bots in the
  match.** Bots can't press A, so they now count as confirmed.

## Preview 16

- **Startup screen on every boot**, so there's no green flash, plus a short
  wait for the video signal to settle.
- **The memory card check has a 6-second limit.** A card that stops answering
  no longer leaves a black screen; the message shows which step stopped.
- Hold B while booting to start without the memory card.

## Preview 15

- **Fonts on real hardware.** The real GameCube can only repeat textures whose
  sizes are powers of two; text glyphs (for example 8×12) came out stretched.
  Such textures are now clamped. The 480i picture filter was also made lighter
  so text isn't smeared vertically.
- **Glass is see-through again.** Windows drew solid black because a third
  colour input was read as pure white.
- **Held weapons and guards' guns:** the same colour-input fix, part one.

## Preview 14

- **Detail textures.** Many walls and floors (Temple, Caves and others) blend
  a real picture with a fine detail pattern. Only the detail pattern was
  drawn, so walls looked like noise; they now show the proper picture with a
  light touch of detail, as on the N64.

## Preview 13

- **Explosions render properly.** The second texture of two-texture effects
  used the first texture's coordinates, so fire and smoke showed as coloured
  noise.
- **Bots strafe without running into walls.** The side check looked the wrong
  way.
- **Bots** no longer get stuck going for an unreachable weapon or circling at
  tile edges; path planning was fixed so long routes are followed correctly.
- **Lighting:** the game's own light direction is used for reflections, with
  protection against a zero direction (this fixed a hang on Frigate).
- Fixed a crash after the Cradle mission-failed debrief.

## Preview 12

- **Boots on a real GameCube.** The game data is now built into the program
  itself, so Swiss, an optical drive emulator or the IPL load the whole game
  and the disc drive is never needed again. Earlier previews read the disc
  while running, which Swiss doesn't support (black screen with drive noise).
- **Bots without wallhacks:** they react to what they can actually see or
  hear, remember where they last saw you, follow hunches, and roam the whole
  map instead of homing in through walls.
- **Z + A + Start exit**, as in other Swiss and cubiboot games.
- **Texture formats chosen per texture** (intensity formats for grey ones),
  saving about 800 KB of RAM during play.
- **Mipmaps with anisotropic filtering** reduce shimmering.

## Previews 1–11

The groundwork. These builds turned the decompiled game into a playable native
GameCube program and fixed the first big wave of bugs:

- The port itself: an N64 OS replacement (threads, messages, timers,
  controller, EEPROM), a GX renderer for the N64 display lists, and the audio
  microcode done on the CPU.
- All single-player missions and multiplayer maps made playable.
- Multiplayer bots added, first in 1–4 player split-screen, with selectable
  map, weapon set and difficulty.
- Intro sequence, menus (stripes and backgrounds), and the multiplayer blood
  effect fixed.
- Texture fixes checked level by level against the original, for example the
  Archives walls and the white parts on soldiers' guns.
- 480p / 480i video, memory card saves, and a bootable ISO with a banner.
