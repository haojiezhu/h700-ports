> This is [galaxy-linux-arm-port](https://github.com/Producdevity/galaxy-linux-arm-port) with changes for the Allwinner H700 (December 2026).
> Build and install it as [the guide for H700 handhelds](../README.md) says; below is the original readme. Its PortMaster package and
> shader list are not in this repository.

# Galaxy Linux ARM

Super Mario Galaxy running natively on Linux ARM handhelds through
[PortMaster](https://portmaster.games). No emulator: the game code is
[Petari](https://github.com/SMGCommunity/Petari), SMGCommunity's decompilation,
and this repo is everything underneath it: graphics, audio, input, disc and
saves.

You need your own copy of the game: USA revision 0 (`RMGE01`) or Europe
(`RMGP01`), as an RVZ image. The first launch turns the image into game
files on the device. Install steps and controls are in the
[package README](https://github.com/Producdevity/galaxy-linux-arm-port/blob/main/packaging/ports/smg/README.md).

This is an unofficial fan project, not affiliated with Nintendo.

## Status

Playable on Allwinner H700 and Rockchip RK3326, RK3566 and RK3568 handhelds
under muOS, KNULLI, spruce, AmberELEC, dArkOS and ROCKNIX. Game logic runs at
60 Hz. When a scene is too heavy to draw every frame, it draws every second,
third or fourth frame instead and the game keeps its speed. Wide screens get
the game's widescreen mode, others 4:3.

## Layout

- `third_party/petari`: the pinned decompilation. It's never edited.
- `patches/petari`: the patch series applied to a generated copy at build time.
- `third_party/starlet`: [Starlet](https://github.com/Producdevity/starlet),
  the GameCube and Wii layer. It draws the game (GX command core and OpenGL ES
  renderer) and reads the disc. Use `-DGALAXY_STARLET_DIR=/path` to build
  against another checkout.
- `third_party/sbc-port-overlay`: [the in-game menu and performance
  overlay](https://github.com/Producdevity/sbc-port-overlay).
- `src/graphics`, `src/platform`, `src/compat`, `src/assets`, `src/setup`: the
  port's services. They build against the Wii SDK, JSystem and nw4r headers
  only.
- `src/game`: port code that needs Galaxy's own classes (fatal screen, HOME
  menu, file loading, collision, star pointer, audio resources).
- `src/application`: the executable.

The `source_layers` test fails if a service layer includes game code. More
detail for contributors: [compatibility layer](docs/compatibility-layer.md),
[platform services](docs/platform-services.md),
[assets and graphics](docs/assets-and-graphics.md) and
[updating Petari](docs/updating-petari.md).

## Build and test on the host

You need CMake 3.24+, Ninja, Python 3.9+, Git and a C++17 compiler.

```sh
git submodule update --init --recursive
cmake -S . -B build/host -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/host
ctest --test-dir build/host --output-on-failure
```

The build checks the Petari revision and applies `patches/petari` to a
generated tree, so the submodule stays untouched. Nothing is downloaded during
configure.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).

## License

GPL-3.0, see [LICENSE](LICENSE). Petari is CC0-1.0, Starlet is GPL-3.0 and
sbc-port-overlay is MIT. Details are in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
