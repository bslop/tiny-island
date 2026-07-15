# Tiny Island

A first-person voxel island builder & survival game for the **Atari Jaguar**,
with a Linux SDL2 twin that plays the identical game from the identical
shared core. Every world is one large island in the sea — explore it, mine
it, build on it, survive on it.

Built on a dual-target engine convention (a portable fixed-point core plus
thin platform shells), and — the interesting part — **every pixel is drawn by
the Jaguar's GPU (Tom)**. The 68000 is a pure manager: it never touches the
framebuffer.

![Tiny Island title](docs/title.png)

## What it is

- **Islands, not infinite terrain.** Four island types — Green, Snowy, Caves,
  and Random — each generated deterministically so the Jaguar and Linux builds
  produce a byte-identical world.
- **Two ways to play.** *Freeform* (creative or survival on the island of your
  choice) and *Missions* — four objective-driven scenarios: **Timber** (gather
  wood), **Prospector** (find a diamond in the caves), **Homestead** (build),
  and **Night Watch** (survive the night).
- **Three save slots** with real persistence — mission progress is written back
  to the GameDrive SD card and reloaded on boot.
- **A cinematic front-end.** The attract screen is a smooth orbit around the
  island (streamed frame-by-frame from the SD card), and world selection is a
  rotating turntable you spin through with left/right.
- **The voxel staples.** Break and place blocks, gather and craft, dig caves
  and mine depth-banded ores, watch a day/night sky cycle, wade into rippling
  water.

![Gameplay](docs/gameplay.png) ![Island](docs/island.png)

## Play it

**On a real Jaguar** (with a RetroHQ GameDrive): copy the release payload to
the SD card and boot `TINYISLE.COF` from the GameDrive menu.

| File           | What it is                                    |
|----------------|-----------------------------------------------|
| `TINYISLE.COF` | the game (boot this)                          |
| `ORBITH.STR`   | the orbiting-island attract footage           |
| `SELECT.STR`   | the world-select island previews              |
| `MUSIC.RAW`    | title music                                   |
| `TINYISLE.SAV` | save file (created/updated by the game)       |

The game runs fully standalone — no PC tether. All five files live in the
GitHub Release for this version.

**On Linux:**

```sh
./build_linux.sh run
```

## Controls

| Action            | Linux                | Jaguar pad     |
|-------------------|----------------------|----------------|
| Move / turn       | W/S, ←/→ (or arrows) | D-pad          |
| Strafe            | A / D                | keypad 4 / 6   |
| Look up/down      | R / F                | keypad 8 / 2   |
| Jump              | Space                | A              |
| Break block       | Left mouse           | B              |
| Place block       | Right mouse          | C              |
| Cycle held block  | Tab                  | Option         |
| Menus / pause     | P                    | Pause          |

The front-end is a chain of **Pause**-driven menus: attract → save slot →
mode (Freeform / Mission) → world or mission select → play.

## Build the GameDrive files — one command

You do **not** need a Jaguar toolchain installed — only Docker. One command
builds the ROM, renders all the streamed data, and drops the finished SD-card
files into an output folder:

```sh
./build.sh                    # -> ./TinyIsland-Jaguar/
./build.sh ~/Desktop/mybuild  # ...or an output folder of your choice
```

Everything is built inside the container from a pinned toolchain (the Motorola
68000 cross-compiler, the `rmac` Jaguar assembler, SDL2 and ffmpeg), so the
build is reproducible on any machine — Linux, macOS, or Windows (WSL2 / Git
Bash). Copy every file from the output folder (`TINYISLE.COF`, `ORBITH.STR`,
`SELECT.STR`, `MUSIC.RAW`, `TINYISLE.SAV`) to the root of your GameDrive SD card
and boot `TINYISLE.COF`.

Under the hood: `docker run -v "$PWD/TinyIsland-Jaguar:/out" tiny-island` runs
the build inside the container and writes the finished files to the folder you
mount at `/out`.

## Build natively (for development)

If you already have the toolchain (`gcc-m68k-linux-gnu`, `rmac`, `libsdl2-dev`,
`python3`, `ffmpeg`) — point `RMAC` at your rmac binary if it isn't on your
`PATH` (e.g. `make RMAC=/path/to/rmac`; the Docker build sets this for you):

```sh
make            # Jaguar ROM            -> build/jaguar/ti.cof
make dist       # ROM + all SD data     -> dist/  (same output as Docker)
make run        # build + play the Linux twin
./build_linux.sh          # Linux engine + headless render gate (GATE PASS/FAIL)
make -C jaguar NOGD=1     # Skunkboard flavor (USB debug console, no GameDrive)
test/boot_test.sh         # headless BigPEmu smoke test (boots + renders + no crash)
```

The headless gate renders the game with no display attached and dumps
`build/linux/preview_*.ppm` snapshots so the output can be eyeballed in CI.

## How it renders — all graphics on Tom

The distinctive engineering is that the **68000 does zero graphics math**. Per
frame it walks a precomputed pool of exposed block faces, back-face-culls with
a single integer compare, and hands Tom a small parameter block. Tom then does
everything: it ring-walks the face pool straight out of DRAM, expands each
block+face to four world-space corners, transforms world→view, clips, projects,
winding-culls, edge-walks, and programs the Blitter per span — all in ~3.5 KB
of GPU SRAM.

- **CRY16 color with native Gouraud shading.** The pipeline runs in the
  Jaguar's CRY color space so the Blitter's intensity interpolator gives every
  face clean directional shading with no per-pixel cost.
- **Concentric-ring paint order** gives correct back-to-front occlusion for
  opaque cubes without a sort.
- **Streamed FMV front-end.** The attract orbit and world-select previews are
  pre-rendered by the Linux twin and streamed from the SD card, worked around
  the GameDrive's ~250 KB/s SPI transport ceiling with a half-resolution codec.

The Linux twin runs the same portable core through an SDL2 shell and a software
rasterizer, so it's the reference the Jaguar output is checked against.

### Layout

- `core/` — portable C, 16.16 fixed point, no floats: world gen & meshing
  (`world.c`), block palette (`block.c`), player physics / raycast / game loop
  and the whole front-end state machine (`game.c`), the reference software
  renderer (`render.c`), CRY color (`cry.c`).
- `jaguar/` — the Jaguar shell: the GPU voxel kernel (`gpu_span.gas`) + driver
  (`gpu.c`), video/OP triple-buffered flip (`video.c`), SD streaming for the
  attract/select footage and saves (`orbit.c`, `select_stream.c`, `save.c`),
  startup + crash beacon (`startup.S`).
- `linux/` — SDL2 dev harness + the headless render gate.
- `tools/` — offline asset bakers (orbit footage, select previews).

## Status

Playable on real hardware and on Linux. The Jaguar build boots, generates its
island, and renders it on the GPU with day/night, water, caves, missions, saves
and the streamed attract — verified on an actual Atari Jaguar, not just in an
emulator. Further GPU-path performance work is noted in the source.

## License

Released under the [BSD 3-Clause License](LICENSE) — take it, learn from it,
build on it, or train models on it. That's the intent.

The title music (`res/music/midnight_coffee.wav`) is an original work by bslop
(generated with Suno), included with the game under the same license — see
[res/music/README.md](res/music/README.md). "Atari" and "Jaguar" are trademarks
of their respective owner and are used here only descriptively, to say what
hardware this homebrew game runs on.
