# New Super Mario Bros. Wii on H700 handhelds

A native port for the RG CubeXX, RG35XX H, RG40XX H and other Allwinner H700 handhelds. The game's own program is translated to ARM code on your handheld at the first start, and runs at about 60 fps on an RG CubeXX without overclocking.

## What you need

- Your own disc, **USA, revision 2** (`SMNE01`).
- The disc image as **`.rvz` with Zstandard compression**. [Dolphin](https://dolphin-emu.org/) makes it from `.iso` or `.wbfs`: right-click the game, **Convert File**, format RVZ, compression Zstandard. Other compressions do not work.
- A 64-bit custom firmware with Mali drivers. We test with Knulli.

## Install

On Knulli the card's user partition is `/userdata`; over the network it is `\\KNULLI\share` (switch SAMBA on first, in **System Settings**, **Services**).

1. Download `h700-nsmbw-….zip` from [Releases](../../../releases) and unpack it. It holds the folder `h700-ports` and the launcher.
2. Copy `h700-ports` to `/userdata/h700-ports`. It brings `nsmbw` and `common`, and both are needed.
3. Put your disc image into `h700-ports/nsmbw` with the name `disc.rvz`.
4. Copy the launcher `New Super Mario Bros. Wii.sh` to `/userdata/roms/ports` and update the game list. For a Wii section with box art, see [the menu](../README.md#a-wii-3ds-and-xbox-section-in-the-menu).
5. Start it. The first start translates the program for your handheld and takes about half a minute.

If it goes back to the menu, the reason is in `h700-ports/nsmbw/log.txt`.

## Controls

| Handheld | Game |
| --- | --- |
| D-pad or left stick | Move |
| B | Jump, confirm |
| Y or X | Run, grab, fireball |
| A or R2 | Spin (shaking the remote) |
| L1 or L2 | A on the remote: bubble with more players |
| R1 | - (minus) |
| Start | + (pause) |
| Right stick left or right | Tilt the Wii Remote (experimental) |
| Select + D-pad left or right | Full tilt without a right stick (experimental) |
| FN + Start | Quit |

Tilt requires a build newer than v0.1.0. Release the stick or the D-pad to return to level. The change is gradual to avoid triggering a shake. We have tested the controller reports and still need to verify the direction on a moving platform.

Up to three more controllers join as further players.

Saves are in `h700-ports/nsmbw/saves`.

## Sources and licenses

Our program is built on Producdevity's [gekko-recomp](https://github.com/Producdevity/gekko-recomp) and [Starlet](https://github.com/Producdevity/starlet), both GPL-3.0 and modified by us ([what we changed](../engine/)).
