# Super Mario 3D Land on H700 handhelds

A native version for the RG CubeXX, RG35XX H, RG40XX H and other Allwinner H700 handhelds, made with [Pocket Native](https://github.com/whovian64/pocket-native). Pocket Native turns your own cartridge dump into an ARM program on your PC; we add the settings and the menu entry for the H700.

World 1-1 ran at full game speed on the RG CubeXX at stock clocks. The frontend renders about 60 frames per second. The game supplies about 30 new top-screen pictures per second in this course. The [handheld measurements](../PROGRESS.md) count both separately.

## Optional square view

A separate [source patch for Pocket Native 0.6.6](square/) fills the CubeXX display with a square camera, repositions the HUD and adds controls for the touch panel. The build steps below still use the standard two-screen layout.

## What you need

- Your own cartridge dump, **USA, revision 1 (title ID 0004000000054000)**, decrypted, as `.cci` or `.3ds`.
- A PC with Linux (or WSL on Windows) for the conversion.
- A 64-bit custom firmware with Mali drivers. We test with Knulli.

## Install

1. On the PC, in Linux or WSL: `sudo apt install curl unzip python3 xz-utils`, download this repository, and run `bash 3ds/build_game.sh "your dump.cci"`. It fetches Pocket Native 0.6.6, checks it, and takes one to three minutes. Give it another dump later and both games end up in the same folder.
2. On Knulli the card's user partition is `/userdata`; over the network it is `\\KNULLI\share` (switch SAMBA on first, in **System Settings**, **Services**). Make the folder `h700-ports` there and copy `build/3ds/pocket-native` into it. If one is there already, merge the folders: saves and settings (`games/…/data`) stay.
3. Copy this repository's launcher `3dland/Super Mario 3D Land.sh` to `/userdata/roms/ports` and update the game list. For a Nintendo 3DS section with box art, see [the menu](../README.md#a-wii-3ds-and-xbox-section-in-the-menu).
4. Start it. The first start prepares the shaders and takes several minutes; later starts take seconds.

If it goes back to the menu, the reason is in `pocket-native/games/0004000000054000/data/log.txt`.

## Settings

Pocket Native limits small handhelds to 30 fps; our launcher sets 60 at the first start (`games/0004000000054000/data/settings.toml`). The game's own menu in Pocket Native can change it.

**FN + Start** quits the game.

The converted game contains Nintendo's code and data. Keep it to yourself and do not upload it.

## Sources and licenses

[Pocket Native](https://github.com/whovian64/pocket-native) is made by whovian64 (MIT license; its logo has its own terms). It is downloaded from its own releases and is not part of this repository.
