# MK8 Redux

Mario Kart 8 for the Wii U on cheap ARM handhelds, rebuilt for them instead
of emulated.

**[Start here](START_HERE.md)** to play · [Settings](docs/settings.md) ·
[Known issues](docs/known-issues.md) ·
[Latest release](https://github.com/whovian64/mk8-redux/releases/latest)

[![Discord](https://img.shields.io/badge/Discord-join-5865F2?logo=discord&logoColor=white)](https://discord.gg/fZ7Q9hmWCd)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-support-FF5E5B?logo=ko-fi&logoColor=white)](https://ko-fi.com/whovian64)

You bring your own game: **no game data is included**, and it only works with a
copy you dumped from your own Wii U. This is an early version, made and tested
on the Anbernic RG DS, the R36S and the AYN Thor.

## How it runs

On my RG DS it runs at about 50 fps. In short races on all 32 tracks it was 42
to 54 fps, about 48 on average. It's **not a stable 60 yet**: busy tracks and
race starts go lower. When the frame rate drops, the game keeps its normal
speed, so races don't go into slow motion.

| Handheld | Chip | State |
|---|---|---|
| Anbernic RG DS | RK3568, Mali-G52, 3 GB | My test handheld, with BananaOS |
| R36S and similar | RK3326, Mali-G31, 1 GB | **Very early and unstable.** About 18 to 26 fps in races, sometimes slower than normal speed, and it can crash or freeze the handheld. Only an R36S with ArkOS was tested |
| Android 11 or newer | 64-bit ARM | New. Runs at 60 fps on my AYN Thor at full resolution |
| Anything else | | Not tested |

## What works

- The menus, Grand Prix races, sound and saving
- A taller view that fills a 4:3 or 1:1 screen, without stretching the picture
- A menu with settings, your own button layout, three save states, restart and quit
- Frame caps at 30, 40, 50 and 60 fps, and lower resolutions in your screen's shape
- It looks for your screen and controller by itself
- The GamePad's screen on a second screen, with touch
- An overlay with the frame rate, temperature, battery and clock
- It tells you when a new version is out and updates itself, if you let it
- Vulkan, with a graphics driver tuned for Mali handhelds

There's no online play, and only one player for now. The
[known issues](docs/known-issues.md) have the rest.

## How it works

An emulator translates a game's code while you play, and a small handheld
doesn't have the power to spare for that on top of a Wii U game. This does the
translating once, ahead of time: on the first start it turns the game's PowerPC
code into code for the handheld's ARM chip. What runs then is that code, plus new
versions of the parts of the console it needs: its system, graphics, sound and
files. The game's shaders are made ahead the same way.

It currently only works with the US version of Mario Kart 8, without updates.
The recompiler will let you know if you have the wrong version.

## Setting it up

[Start here](START_HERE.md) goes through it step by step. In short:

1. Unzip `mk8-redux-handheld-*version*-aarch64.zip` from the
   [latest release](https://github.com/whovian64/mk8-redux/releases/latest) into the
   ports folder on the card. It's the same for every handheld.
2. Copy your game into `MK8 Redux/roms`.
3. Open **MK8 Redux** under Ports. It sets your game up and starts it.

Or let a PC with Windows or Linux do that part, which is faster: drop your game on the kit's window,
or on Linux run this in the kit:

```bash
scripts/build.sh path/to/your/game
```

On Android there is an app that does it all on the device: [Start here](START_HERE.md#c-on-android).

**Don't share the folder once your game is in it.** `game` has the game's files and
code made from it. The same goes for shaders and save states.

## What goes where

Everything is in one folder, `MK8 Redux`, and what starts it is next to that.

```text
MK8 Redux.sh       starts the game
MK8 Redux/
  roms/            put your Mario Kart 8 in here
  saves/           your saves, save states and settings
  game/            your game, unpacked and rebuilt
  shaders/         the game's shaders
  engine/          MK8 Redux itself, an update replaces this folder
  mk8rlog.txt      what happened in the last start
```

You only put something in `roms`, the rest is made for you. If you copy things over
by hand, don't replace `saves`, your progress is in there.

## Controls

| Handheld | Wii U GamePad |
|---|---|
| A / B / X / Y | A / B / X / Y, where the Wii U has them |
| L1 / R1 | L / R |
| L2 / R2 | ZL / ZR |
| D-pad and sticks | D-pad and sticks |
| L3 / R3 | Pressing the sticks |
| Start / Select | + / − |

| Shortcut | Does |
|---|---|
| FN, or L3 + R2 | Opens the menu and pauses |
| FN + Start, or L3 + Start | Quits |

You can change the buttons in the menu, under **Settings > Controls**. The
shortcuts always stay the same.

## Roadmap

- Achieving stable 60 fps on most devices - high priority
- Fixing texture bugs - high priority
- Multiplayer - medium priority
- Mods, DLC and game updates - medium priority

## For developers

| Path | What's in it |
|---|---|
| `src/` | Unpacks the game and translates its code, to C or right to ARM64 |
| `runtime/` | The console's side: memory, threads, files, graphics, sound, the menu |
| `runtime/native.c`, `native.h` | What Mario Kart 8 gets on top: our own functions, and where the recompiler calls them in the game's |
| `driver/` | The patches for Mesa's Vulkan driver |
| `kit/` | The window that sets the game up on a PC |
| `scripts/` | Building, and what starts the game on the handheld |
| `tools/first-start.c` | The first start on the handheld, with its screens |
| `tools/` | Helpers that convert game files and shaders |
| `tests/` | Checks for translated instructions and for the graphics |

[MAINTAINING.md](MAINTAINING.md) is about taking new versions into this repository
and making a release.
`scripts/test.sh path/to/your/game` runs the tests, after
`scripts/compile.sh path/to/your/game pc`.

## Credits and license

See [CREDITS.md](CREDITS.md).

The recompiler (`src/`) and the engine (`runtime/`) are under the Apache License
2.0. Everything else is MIT. The details are in [LICENSE](LICENSE).

This project is not affiliated with or endorsed by Nintendo. Wii U and Mario
Kart are trademarks of Nintendo.
