# Third-party notices

## Petari

The pristine `third_party/petari` dependency is the work of SMGCommunity and
Petari contributors: https://github.com/SMGCommunity/Petari.
Its CC0-1.0 dedication is retained in `third_party/petari/LICENSE`.
Petari also credits the doldecomp bte, tp JSystem and ogws projects; its upstream
notices remain intact. The exact source revision is recorded in the submodule
and `third_party/petari.lock.json`.

Game data is user supplied and is not covered by Petari's source license.

## Starlet

The game draws through Starlet, the GameCube and Wii compatibility layer in
`third_party/starlet` (or `GALAXY_STARLET_DIR`), licensed under the GNU General
Public License, version 3.
The PortMaster package ships its licence as `licenses/LICENSE.starlet.txt`.

## Zstandard

`galaxy-setup` contains the Zstandard decompressor
(https://github.com/facebook/zstd) through Starlet's disc module. It is
BSD-licensed, and the PortMaster package ships its licence as
`licenses/LICENSE.zstd.txt`.

## sbc-port-overlay

The in-game menu and performance overlay come from
[sbc-port-overlay](https://github.com/Producdevity/sbc-port-overlay), pinned in
`third_party/sbc-port-overlay` and licensed under the MIT License. The
PortMaster package ships its licence as `licenses/LICENSE.sbc-port-overlay.txt`.

## Kenney Input Prompts

The handheld button glyphs in `src/platform/button_glyphs` are drawn from
Kenney's Input Prompts 1.5a (https://kenney.nl/assets/input-prompts), dedicated
to the public domain under CC0 1.0. Its licence file is kept as
`src/platform/button_glyphs/LICENSE.kenney.txt`, and the PortMaster package ships
it as `licenses/LICENSE.kenney.txt`.
