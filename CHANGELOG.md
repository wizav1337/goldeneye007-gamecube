# Changelog

Every preview build, newest first. Each one was tested in Dolphin, and many on
a real GameCube (Swiss / PicoBoot). The bugs found on the real console were
often ones the emulator doesn't show, so real-hardware reports drove a lot of
this list.

---

## Version 1.0

The first full release, after 33 preview builds, a long series of tests on
a real GameCube, and a full play-through with no issues found.

**What 1.0 is**
- GoldenEye 007 running natively on GameCube (and on a Wii in GameCube
  mode), built from your own N64 ROM dump, not emulated.
- All 20 solo missions and every multiplayer map, everything unlocked.
- 1–4 player split-screen at a steady 30 fps, with up to 3 bots. Bots have
  four personalities, use every weapon type properly (rockets, sniper zoom,
  grenade lobs, mines), find each other, and explore the whole map.
- Choose how many humans play; bots fill the rest.
- 480p / 480i, PAL60 on PAL consoles, controller rumble (can be turned off),
  a bootable ISO with its own banner.

**Since preview 33**
- The disc banner says "Native GameCube port v1.0".

## Preview 33

- **Fixed a multiplayer crash** (red exception screen, DSI at address 0x10,
  reported on real hardware). An object whose model description was missing
  was asked for its size before drawing. On the N64 that read harmless low
  memory; the GameCube stops with an exception. Such an object is now
  treated as having no size and simply isn't drawn.

## Preview 32: bots know their weapons

**Every kind of weapon has its own way of being used**

| Weapon | How bots use it |
| --- | --- |
| Slappers, knife | close in |
| Pistols (PP7, DD44, Klobb...) | aimed shots from middle range |
| Automatics (KF7, ZMG, D5K, AR33, RCP90, laser) | bursts, middle range |
| Shotguns | get in close (about 220 units), one shot at a time |
| Cougar Magnum, Golden Gun | one careful shot at a time, only when the aim is tight |
| Sniper rifle | keeps far back, stands still, zooms in (holds R), single shots; fired from the hip up close |
| Rocket launcher | fights from about 1200 units; never fires inside 450 (its own blast), backs off instead |
| Grenade launcher | lobs (aims up with distance), never inside 380 |
| Hand grenades | lobbed by distance, then the bot gets clear |
| Throwing knives | short-middle range, aimed slightly high |
| Proximity mines | planted on the floor by doors and weapon spawns |
| Remote mines | planted the same way, set off (B + A, as players do) when someone walks up to one while the bot is clear of the blast |
| Timed mines | thrown at people, then the bot runs |

- **Choosing the right weapon:** bots switch to whatever they carry that suits
  the distance (rockets far, a gun up close) and don't flip-flop.
- **Fetching the set's special weapon:** bots go and get rocket launchers,
  sniper rifles, magnums and shotguns lying nearby, and the mines, grenades and
  knives that come in the ammo crates.
- **Mines are remembered:** bots keep off mines they've seen or planted, and
  don't fetch a weapon someone has mined.
- **Up and down aim:** bots now look up and down (C-buttons, as players do),
  for lobbing and for planting mines.
- **Never fights with the detonator:** the remote-mine detonator isn't
  treated as a gun.
- **Renderer safety net:** a broken drawing list (such as a held-weapon model
  replaced mid-frame) now costs at most one frame, never a hang.

## Preview 31

**Bots spread over the whole map, and still find the fight**
- Each bot remembers which parts of the map it has been to lately (the map is
  cut into 800-unit areas) and prefers places it hasn't been, so on big maps
  like Archives they stop circling one corner. Two bots no longer head for
  the same place.
- Gunfire draws bots in: shots mark the area (and the ones around it) for
  15 seconds, and roaming bots head for it.
- A bot that hasn't seen anyone for 15 seconds stops exploring and heads for
  where someone was.
- Archives, 4 players, two 5-minute runs each: the 3 busiest areas fell from
  21–24% of the bots' time to 18–20%, with the same kills (7.5 per match on
  average).

## Preview 30

- **Choose how many humans play.** Multiplayer starts as 1 human and 3 bots.
  On the multiplayer options screen, D-pad left / right sets the number of
  humans (up to the number of controllers plugged in), and the bots fill the
  rest automatically: 2 humans means players 1–2 are human and 3–4 are bots,
  3 humans means 1–3 are human and 4 is a bot. Lowering Players also
  recounts the bots.

## Preview 29

- **The intro runs at 60 fps again.** The steady-30 fps pacing from
  preview 24 also slowed the intro (Rare logo, gun barrel, title screen) and
  the menus. Now it applies only inside levels; the intro and menus run at
  60 fps, as on the N64.

## Preview 28

**Rumble**
- GameCube controller rumble when you fire and when you take a hit, as the
  N64 Rumble Pak did. Bot slots never rumble.
- Switch it on or off with L on the multiplayer options screen, or with
  Z + D-pad Down at any time, including in single player. On by default.

**Bot personalities**
- Every match deals the bots different personalities, so matches don't all
  play the same:
  - **Soldier:** the all-rounder.
  - **Rusher:** charges in close.
  - **Camper:** holds a spot and watches, keeps its distance, rarely chases.
  - **Hunter:** remembers longer, follows every sound and keeps after its
    target.
- **Bots no longer get stuck walking on the spot.** A bot pushing into a wall
  or a prop was jiggled back and forth, which the old stuck check didn't
  catch; one Facility bot spent most of a match like that. Bots now check
  every 3 seconds whether they have actually got anywhere. Facility, 4
  players: 1 kill in 5 minutes before, 10 after.

**Sound**
- Every single-player level was recorded and measured: music and effects play
  on all 20, with no clipping.
- **Fewer clicks.** On a slow frame the sound buffer could run dry, which
  dropped in 8 ms of digital silence (a click). The game now keeps one more
  frame of sound queued. If the buffer still runs dry, the sound fades out and
  back in instead of cutting. In a 4-player Facility match, dropouts went from
  10 to 3, and the 3 left are soft.

**PAL consoles**
- A PAL GameCube now outputs PAL60 (EURGB60) in 480i and 480p, the same
  60 Hz timing as NTSC, so the game, music and voices run at full speed on
  PAL TVs.

**Checked**
- Multiplayer lighting was compared on all 11 multiplayer maps in 4-player
  split-screen. No dark patches were found.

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
