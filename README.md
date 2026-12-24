# H700 Ports: native games for Allwinner H700 handhelds

Native ports of Wii, Nintendo 3DS, GameCube and Xbox games for handhelds with the **Allwinner H700** chip, such as the Anbernic RG35XX H, RG40XX H, RG34XX SP and RG CubeXX. The games run as ARM programs on the handheld's own processor and draw with its Mali-G31 graphics chip. There is no processor emulation, and no overclocking.

**Whose work this is:** [Super Mario Galaxy](galaxy/) is [Producdevity's port](https://github.com/Producdevity/galaxy-linux-arm-port), which already ran on H700 handhelds. New Super Mario Bros. Wii and Super Smash Bros. Brawl run on Producdevity's [gekko-recomp](https://github.com/Producdevity/gekko-recomp) and [Starlet](https://github.com/Producdevity/starlet). The Nintendo 3DS games are made with [Pocket Native](https://github.com/whovian64/pocket-native) by whovian64. Our part is making these ports faster on the H700, testing them on an RG CubeXX, and the launchers and guides.

**You need your own copy of each game.** This repository has programs, patches and guides. It has no game files.

**Halo 2 and Rogue Leader are playable in development builds on the RG CubeXX. Neither has a public installer yet.** [Halo 2 benchmarks](https://kirklandsig.github.io/halo-2-anbernic-h700/) · [Rogue Leader flight tests](PROGRESS.md#rogue-squadron-ii) · [Endor renderer tests](PROGRESS.md#what-slows-down-the-endor-fleet-battle)

## Games

| Game | Original | Speed on an RG CubeXX | Status |
| --- | --- | --- | --- |
| [Mario Kart 7](mk7/) | Nintendo 3DS | 60 fps | Playable |
| [Super Mario 3D Land](3dland/) | Nintendo 3DS | Full speed, about 30 top-screen pictures/s in World 1-1 | Playable |
| [New Super Mario Bros. Wii](nsmbw/) | Wii | 60 fps | Playable |
| [Super Mario Galaxy](galaxy/) | Wii | 60 fps in most levels, 41-56 in the heaviest | Playable |
| [Super Smash Bros. Brawl](brawl/) | Wii | 35-60 fps with 2 fighters, about 30 with 4 | Playable |
| [Star Wars Rogue Squadron II: Rogue Leader](PROGRESS.md#rogue-squadron-ii) | GameCube | Death Star Attack averaged 31.27 fps. The [Endor player build](PROGRESS.md#what-slows-down-the-endor-fleet-battle) averaged 29.47 fps at 416×312 and 20.56 fps over its slowest five seconds | Playable in testing, drops in fleet battles |
| [Halo: Combat Evolved](https://github.com/kirklandsig/halo-ce-anbernic-rg35xx) | Xbox / PC | see its page | Playable, own repository |
| [Halo 2](https://github.com/kirklandsig/halo-2-anbernic-h700) | Xbox | The [A500 test build](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/BENCHMARKS.md#cairo-station-map-cache) averaged 31.44 fps from a Cairo Station checkpoint with a five-second low of 23.06 fps. All 15 solo campaign entries are selectable | Playable in testing, drops in outdoor battles |
| [Halo 3](https://github.com/kirklandsig/halo-3-anbernic-h700) | Xbox 360 | see its page | In development, own repository |

Halo 2 and Rogue Leader both drop below 30 fps. The averages above come from separate runs with automated input on the handheld. Rogue Leader also reduces resolution and distant detail. On the tested Knulli builds, hold FN and press Start to return to the menu.

Testing Halo 2? Record your handheld model, build, mission and what happened. [Read the testing guide](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/TESTING.md) or [send a test report](https://github.com/kirklandsig/halo-2-anbernic-h700/issues/new?template=test-report.yml).

Speeds were measured on one RG CubeXX at its normal 1.5 GHz, in the levels and matches we played. When the picture rate drops, the Wii games skip pictures to keep their real speed.

**What we are working on:** dated updates in [PROGRESS.md](PROGRESS.md).

## Which handhelds have the H700 chip?

| Handheld | Screen | Analog sticks | Shape |
| --- | --- | --- | --- |
| Anbernic RG CubeXX | 3.95", 720x720 | 2 | horizontal |
| Anbernic RG40XX H | 4.0", 640x480 | 2 | horizontal |
| Anbernic RG40XX V | 4.0", 640x480 | 1 | vertical |
| Anbernic RG35XX H | 3.5", 640x480 | 2 | horizontal |
| Anbernic RG35XX Pro | 3.5", 640x480 | 2 | vertical |
| Anbernic RG35XX Plus | 3.5", 640x480 | none | vertical |
| Anbernic RG35XX (2024) | 3.5", 640x480 | none | vertical |
| Anbernic RG35XX SP | 3.5", 640x480 | none | clamshell |
| Anbernic RG34XX | 3.4", 720x480 | none | horizontal |
| Anbernic RG34XX SP | 3.4", 720x480 | 2 | clamshell |
| Anbernic RG SP (2026) | 3.4", 720x480 | none | clamshell |
| Anbernic RG28XX | 2.83", 640x480 | none | horizontal |

All of them have four Cortex-A53 cores at 1.5 GHz, a Mali-G31 MP2 graphics chip and 1 GB of memory (some RG34XX SP have 2 GB). The original RG35XX from 2022 has another chip and is not supported.

**Tested on:** RG CubeXX with Knulli. The other handhelds use the same chip, but our builds have not been tried on them yet. If you have one, please send a [test report](../../issues/new/choose).

## Install

1. Use a custom firmware with Mali graphics drivers and 64-bit programs. [Knulli](https://knulli.org/) is the one we test with.
2. Open the guide of your game in the table above. It says which version of the game you need and where everything goes.

| Game | How you get the program |
| --- | --- |
| New Super Mario Bros. Wii, Super Smash Bros. Brawl | Download it from [Releases](../../releases) |
| Mario Kart 7, Super Mario 3D Land | One script on your PC turns your cartridge dump into the game, in one to three minutes |
| Super Mario Galaxy | Build it from source with `build.sh` |

**FN + Start** quits every game.

### A Wii, 3DS and Xbox section in the menu

Instead of the Ports section, the games can have their own sections with box art:

1. Copy the launchers to `/userdata/roms/ports`, and this repository's `menu` folder to `/userdata/h700-ports/menu` (it is part of the Wii downloads).
2. With Wi-Fi on for the artwork, log in to the handheld over SSH (on Knulli: **System Settings**, **Services**, SSH) and run `python3 /userdata/h700-ports/menu/install.py`.
3. Restart the handheld.

It moves our launchers to `roms/wii` and `roms/3ds`, and adds an Xbox entry for a Halo that is installed in Ports. Titles and pictures you set yourself come along. Run it again after an update.

## Questions

**Can the RG CubeXX run Rogue Squadron II: Rogue Leader?**
Yes. A two-minute Death Star Attack flight on the RG CubeXX averaged 32.35 fps. Two of 24 five-second intervals fell below 30 fps, averaging 29.6 and 29.8 fps. No audio gaps were logged during controlled flight. That flight used reduced resolution and distant detail. A later Death Star Attack test averaged 31.27 fps over 155 seconds with a five-second low of 22.94. Endor first averaged 23.29 fps. Two flights at 416×312 with cached shaders averaged 29.79 and 28.39 fps, with five-second lows of 21.46 and 20.87 fps. At 320×240 the average reached 30.49 fps and the five-second low stayed at 20.86 fps. Direct triangle strip submission at 416×312 averaged 29.10 fps, with a five-second low of 20.91 fps. The 416×312 player build started with 466 cached shader programs and averaged 29.47 fps. Its three busiest reports averaged between 22.6 and 23.7 fps.

**Is Halo 2 playable on the Anbernic RG CubeXX?**
Yes. The native ARM build reaches the Armory and Cairo Station with controller input and stereo output. The first Cairo Station fight averaged 26.59 fps on an earlier route through the campaign. In A500, a separate run from a checkpoint averaged 31.44 fps. The temporary map cache peaked at 11.8 MiB in that test. You can [choose a campaign mission](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/TESTING.md#choose-a-campaign-mission) on a fresh test profile. A full playthrough remains unverified. Four short firefights at the Delta Halo shoreline averaged 15.37 fps. With reduced detail and 84 materials prepared before play, the Metropolis tank approach averaged 22.37 fps with a five-second low of 20.57 fps. The full tank test averaged 23.28 fps.

**Can I download Halo 2 or Rogue Leader for H700?**
Neither port has a public installer yet. Both are development builds tested on one RG CubeXX running Knulli. Full campaign playthroughs still need testing. You will need your own game files.

**Can the RG35XX H run Wii games?**
Not with an emulator at a playable speed. These ports run them because the game itself is rebuilt as a program for the handheld's processor, and the Wii's graphics and sound chips are replaced by code made for this one.

**Do I need to overclock?**
No. All speeds here are at the normal 1.5 GHz.

**Where do I get the games?**
Copy them from your own disc or cartridge. We cannot help with anything else.

**Which version of the game do I need?**
The guide of each game names the version we tested. Most ports are made for one exact program, so other regions and revisions usually do not work.

**Why is one processor core the limit?**
These games did almost everything on one processor. A good part of our work is spreading that over the four small cores of the H700.

**Does it run on Batocera, muOS, ROCKNIX or the stock firmware?**
We only test Knulli. Other systems with ARM's Mali driver may work.

**Will more games come?**
Yes, when a good recompilation or decompilation exists and the H700 can run it. Open an issue with a link to the project.

## How it works

- **New Super Mario Bros. Wii and Brawl:** Producdevity's [gekko-recomp](https://github.com/Producdevity/gekko-recomp) translates the game's PowerPC program to ARM code on your handheld at the first start, and [Starlet](https://github.com/Producdevity/starlet) replaces the Wii's graphics, sound and disc hardware.
- **Super Mario Galaxy:** Producdevity's [galaxy-linux-arm-port](https://github.com/Producdevity/galaxy-linux-arm-port), compiled from decompiled source code, with Starlet for the graphics.
- **Nintendo 3DS games:** [Pocket Native](https://github.com/whovian64/pocket-native) converts your cartridge dump on a PC.
- **Our part:** tuning for the H700. Faster graphics for the Mali-G31, translated code that suits the Cortex-A53, work spread over four cores, steady frame pacing, controls, memory use that fits 1 GB, and the menu.

| Folder | Content |
| --- | --- |
| `nsmbw`, `brawl`, `galaxy`, `mk7`, `3dland` | A guide and the launcher for each game, and its own source |
| `engine` | gekko-recomp and Starlet with [our changes](engine/) |
| `3ds` | The script for the Nintendo 3DS games |
| `common`, `menu` | What the launchers share, and the menu sections |

### Build the Wii ports

On Ubuntu 24.04 or newer, also in WSL, in a folder without spaces in its path:

```sh
sudo apt install git cmake ninja-build clang lld llvm python3 gcc-aarch64-linux-gnu g++-aarch64-linux-gnu libsdl2-dev libgles-dev libegl-dev
git clone --recursive https://github.com/kirklandsig/h700-ports
cd h700-ports
bash build.sh brawl      # or nsmbw, galaxy
```

The releases are built with clang 22 (`CLANG=-22 bash build.sh brawl`).

## Help

Test reports, bug reports and pull requests are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md).

## Credits and licenses

- **Producdevity** made the [Super Mario Galaxy port](https://github.com/Producdevity/galaxy-linux-arm-port), [gekko-recomp](https://github.com/Producdevity/gekko-recomp) and [Starlet](https://github.com/Producdevity/starlet). Galaxy uses the first and Starlet; New Super Mario Bros. Wii and Brawl use gekko-recomp and Starlet.
- **whovian64** made [Pocket Native](https://github.com/whovian64/pocket-native), which turns the Nintendo 3DS games into native programs.
- The [Super Mario Galaxy decompilation](https://github.com/SMGCommunity/Petari) and the Brawl and New Super Mario Bros. Wii decompilation projects worked out how the games themselves work.

Thank you. If you like these ports, please star their projects.

Unless a folder says otherwise, everything here is under the **[GPL-3.0](LICENSE)**.

| Part | From | License |
| --- | --- | --- |
| `engine/gekko-recomp`, `engine/starlet` | [gekko-recomp](https://github.com/Producdevity/gekko-recomp), [Starlet](https://github.com/Producdevity/starlet), **modified by us in December 2026** | GPL-3.0 |
| `galaxy/port` | [galaxy-linux-arm-port](https://github.com/Producdevity/galaxy-linux-arm-port), **modified by us in December 2026** | GPL-3.0 |
| `brawl/src/symbols.txt` | [doldecomp/brawl](https://github.com/doldecomp/brawl) | CC0 |
| zstd (submodule, part of the programs) | [facebook/zstd](https://github.com/facebook/zstd) | BSD |
| sbc-port-overlay, Petari (submodules, only for Galaxy) | their own repositories | see there |
| Pocket Native (downloaded by `3ds/build_game.sh`) | [whovian64/pocket-native](https://github.com/whovian64/pocket-native) | MIT, its logo apart |

The commits we started from are in [engine/SOURCES](engine/SOURCES). The complete source of every program in Releases is this repository at the release's tag.

This project has no connection to Nintendo, Microsoft or Anbernic. All names belong to their owners.
