# Super Smash Bros. Brawl on H700 handhelds

A native port for the RG CubeXX, RG35XX H, RG40XX H and other Allwinner H700 handhelds. The game's own program is translated to ARM code on your handheld at the first start.

Speed on an RG CubeXX without overclocking: 35-60 fps with two fighters, about 30 with four. When the picture rate drops, the game skips pictures to keep the fight at its real speed. Measured in matches against computer players; with four fighters it can drop to about 20 in the busiest moments.

## What you need

- Your own disc, **USA, revision 1** (`RSBE01`). Another one is refused with a message in `log.txt`.
- The disc image as **`.rvz` with Zstandard compression**. [Dolphin](https://dolphin-emu.org/) makes it from `.iso` or `.wbfs`: right-click the game, **Convert File**, format RVZ, compression Zstandard. Other compressions do not work. It stays at 6 to 8 GB, so use a card with room.
- A 64-bit custom firmware with Mali drivers. We test with Knulli.

## Install

On Knulli the card's user partition is `/userdata`; over the network it is `\\KNULLI\share` (switch SAMBA on first, in **System Settings**, **Services**).

1. Download `h700-brawl-….zip` from [Releases](../../../releases) and unpack it. It holds the folder `h700-ports` and the launcher.
2. Copy `h700-ports` to `/userdata/h700-ports`. It brings `brawl` and `common`, and both are needed. `symbols.txt` and `brawl.cfg` must stay beside the program.
3. Put your disc image into `h700-ports/brawl` with the name `disc.rvz`.
4. Copy the launcher `Super Smash Bros. Brawl.sh` to `/userdata/roms/ports` and update the game list. For a Wii section with box art, see [the menu](../README.md#a-wii-3ds-and-xbox-section-in-the-menu).
5. Start it. The first start translates the program for your handheld and takes under a minute. The first fight on each stage takes a little longer too. Later starts use the stored result.

If it goes back to the menu, the reason is in `h700-ports/brawl/log.txt`.

## Controls

The buttons are those of a GameCube controller, by their labels.

| Handheld | Game |
| --- | --- |
| Left stick | Move |
| A | Attack |
| B | Special move |
| X or Y | Jump |
| L1, L2 or R2 | Shield |
| R1 | Grab |
| Right stick | Smash attack |
| D-pad | Taunt |
| Start | Pause |
| FN + Start | Quit |

**Handhelds without a left stick** (RG35XX Plus, 2024 and SP, RG34XX, RG28XX, RG SP): the D-pad moves, and Select + D-pad taunts. For a smash attack, press A together with the direction. Nobody has tried this on such a handheld yet, so please tell us how it plays.

Up to three more controllers join as further players.

Saves are in `h700-ports/brawl/saves`.

## Sources and licenses

Our program is built on Producdevity's [gekko-recomp](https://github.com/Producdevity/gekko-recomp) and [Starlet](https://github.com/Producdevity/starlet), both GPL-3.0 and modified by us ([what we changed](../engine/)). `symbols.txt` is the function list of the [Brawl decompilation](https://github.com/doldecomp/brawl) (CC0). That list is made for revision 2; we checked that every function lies at the same place in revision 1.
