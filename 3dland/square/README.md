# Square view for Super Mario 3D Land

This experimental [patch](one-screen.patch) gives the game a square camera on the RG CubeXX. It keeps the horizontal field of view, shows more of the course above and below, and positions the HUD separately. On the world map you can bring up the touch panel with Select.

The standard [installer](../README.md) still uses the original two-screen layout. This source patch targets **Pocket Native 0.6.6** and the **US revision 1** of the game, title ID `0004000000054000`. The test system was a 720×720 CubeXX running Knulli. Other regions and revisions have not been tested.

## Controls

| Where | Input | Action |
| --- | --- | --- |
| Course | Left stick | Move |
| Course | D-pad left or right | Turn the camera |
| Course | Select | Use the stored item |
| Course | Start | Pause |
| World map | Select | Toggle the touch panel |
| Touch panel | D-pad, A, B | Pick a course, confirm, or dismiss |
| Touch panel | L or R | Switch world tabs |
| Menus | Right stick, R2 | Move the cursor and tap |
| Cursor mode | L2 | Toggle a view of the original lower screen |

## Build a local test copy

Apply the patch at the top of a separate [Pocket Native](https://github.com/whovian64/pocket-native) 0.6.6 source tree. It changes the Rust frontend, graphics code, shared interface and per-title files. It contains no game data. Use the upstream toolchain and dependencies.

```sh
git apply --check /path/to/one-screen.patch
git apply /path/to/one-screen.patch
cargo test --release --locked -p zakuro-core -p zakuro-gpu -p pocket-native
cargo build --release --locked --target aarch64-unknown-linux-gnu -p pocket-native
```

1. In a private copy of the matching kit, use the new ARM64 frontend and the patched `titles/0004000000054000` directory, including the camera override and profile. The standard 0.6.6 converter works.
2. Rebuild the title from your own dump with that kit. The new frontend needs its matching `title.so` for the camera change. Keep the rebuilt game, caches and binaries private.
3. Test with a copy of the game directory and save. For an existing configuration, merge `frame_cap = 60` at the top level and `"Square view" = true` under `[options]`. Keep other settings intact.
4. To go back, turn off **Square view** under **This game** and restart. BigTop remains available. The standard two-screen path also handles an older title library without the new camera interface.

## Checks and limits

The initial CubeXX check covered the title, file menu, map, World 1-1, camera controls and pause. Over 35 seconds the square build drew 1,047 top-screen pictures against 1,044 in the installed version. Both reported 100% game speed. The frontend updates about 60 times a second. The game normally supplies about 30 new top-screen pictures a second in this sample. Both builds recovered from the same 8 MiB buffer mapping warning by switching to regular GL writes.

We then applied the patch to a fresh 0.6.6 source tree and rebuilt the ARM64 frontend. The core, graphics and frontend suites passed 280 tests with three ignored. On the CubeXX the clean build reached World 1-1 through the normal menus. We checked the touch panel, camera, pause and return to play. The final eight five-second samples reported 100% game speed and 1,194 top-screen pictures in 40 seconds. Loading and transitions had slower samples. The buffer mapping fallback was still active.

More levels, transitions, menu layouts and other screens still need testing.

## Credits

Built on [Pocket Native](https://github.com/whovian64/pocket-native) by whovian64 and contributors. [gminustwo’s 3DNewLand](https://github.com/gminustwo/3DNewLand) informed the camera and layout research. This implementation is specific to Pocket Native. The source changes here follow the [Pocket Native MIT license](LICENSE). No logos or artwork are included.
