# Super Mario Galaxy on H700 handhelds

**This is [Producdevity's port](https://github.com/Producdevity/galaxy-linux-arm-port).** They made it run natively on ARM handhelds, the H700 included, from the game's decompiled source code ([Petari](https://github.com/SMGCommunity/Petari)). What you find here is their port with our speed changes, tested on an RG CubeXX. Their project also supports other chips and firmwares and has a PortMaster package.

Most stages run at 60 fps on an RG CubeXX at stock speed. The latest build averaged 48.4 pictures
per second in Honey Hive and 50.0 in the Comet Observatory. The game skips pictures to maintain
its simulation speed. See [the measurements and remaining issues](../PROGRESS.md).

## What you need

- Your own disc, **USA, revision 0** (`RMGE01`). The upstream project also supports the European disc (`RMGP01`); we have not tried it.
- The disc image as **`.rvz` with Zstandard compression**. [Dolphin](https://dolphin-emu.org/) makes it from `.iso` or `.wbfs`: right-click the game, **Convert File**, format RVZ, compression Zstandard. Other compressions do not work.
- About 3.5 GB free on the card for the prepared game files.
- A 64-bit custom firmware with Mali drivers. We test with Knulli.

## Install

There is no download yet: the program is compiled from the decompiled game, so you build it yourself.

1. Build it: `bash build.sh galaxy` (see [Build the Wii ports](../README.md#build-the-wii-ports)). This makes `build/galaxy/galaxy` and `build/galaxy/galaxy-setup`.
2. On the handheld's card, make the folder `/userdata/h700-ports`. Over the network, `/userdata` is `\\KNULLI\share` (switch SAMBA on first, in **System Settings**, **Services**). Copy this repository's `common` folder into it.
3. Make `h700-ports/galaxy` beside it. Copy `build/galaxy/galaxy` there as `galaxy.aarch64`, and also `build/galaxy/galaxy-setup` and `galaxy/port/tools/assets/RMGE01-rev0-gamedata.sha1`.
4. Make the folder `h700-ports/galaxy/gamefiles` and put the disc image into it. Open a terminal on the handheld (SSH) in `h700-ports/galaxy` and run `./galaxy-setup "$PWD/gamefiles" . RMGE01-rev0-gamedata.sha1`. It checks the disc and prepares the game files, which takes a few minutes. You can delete the image afterwards.
5. Copy the launcher `galaxy/Super Mario Galaxy.sh` to `/userdata/roms/ports` and update the game list. For a Wii section with box art, see [the menu](../README.md#a-wii-3ds-and-xbox-section-in-the-menu).
6. Start it. Shaders are built while you play the first time, so expect short stops at first.

## Controls

| Handheld | Game |
| --- | --- |
| Left stick | Move Mario |
| A or R1 | A: jump, confirm |
| B or R2 | B: shoot Star Bits |
| X | Spin |
| Y | Camera behind Mario |
| L1 | Z: crouch |
| L2 | Slow pointer |
| Right stick | Pointer |
| D-pad | Camera |
| Start | + (pause) |
| Select | Center the pointer; hold to skip a cutscene |
| FN + Start | Quit |

On handhelds with fewer sticks (not tried on one yet):

| | One stick (RG40XX V) | No stick |
| --- | --- | --- |
| Move Mario | Left stick | D-pad |
| Pointer | R2 + D-pad | R2 + D-pad |
| Camera | D-pad | L2 + D-pad |

Saves are in `h700-ports/galaxy/saves`.

## What we changed

We tuned the graphics code for the Mali-G31 and the matrix and animation code for the Cortex-A53.
A helper thread shares the drawing and animation work with the game thread. If you see a new glitch,
try running with `GALAXY_SPLIT=0` and include the level name and both results in your report.

## Sources and licenses

**This is a modified version**, changed in December 2026. `port/` is [Producdevity/galaxy-linux-arm-port](https://github.com/Producdevity/galaxy-linux-arm-port) with our changes, under the GPL-3.0; the commit we started from is in [engine/SOURCES](../engine/SOURCES). `port/third_party/petari` points to the decompilation, which is not part of this repository.
