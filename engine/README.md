# The engine

What the Wii games run on. `SOURCES` names the upstream commit each part started from.

| Folder | What it does | Upstream | License |
| --- | --- | --- | --- |
| `gekko-recomp` | Translates the game's PowerPC program to ARM64 on the handheld, and runs it | [Producdevity/gekko-recomp](https://github.com/Producdevity/gekko-recomp) | GPL-3.0 |
| `starlet` | Graphics, sound, controls and disc | [Producdevity/starlet](https://github.com/Producdevity/starlet) | GPL-3.0 |

**Both are modified versions**, changed in December 2026 for the Allwinner H700.

## What we changed

**gekko-recomp**
- Super Smash Bros. Brawl runs: calls between the game and its loadable modules, module wrappers, the function list from the decompilation project.
- Smaller and faster code for the Cortex-A53: guest memory at address zero, single-precision values in S registers, byte swaps with SIMD, fewer stores of registers nobody reads, constants folded.
- Fixed: negated multiply-adds that end in an exact zero, `addic.` in module references, tail calls to functions with a frame.
- Damaged or incomplete translations are noticed and made again; a full card no longer ends the game.
- Up to four controllers, as GameCube controllers or Wii Remotes held sideways. A sideways remote takes tilt from the right stick or Select and the D-pad.
- Tests compare the translated code with a C version over thousands of random programs.

**starlet**
- Less work for the Mali driver: fewer render passes, textures in their own bit depth, CMPR as ASTC, only changed parts of large textures, programs identified by what their shaders read.
- Faster vertex conversion and a cache for display lists.
- The picture is shown from the frame buffer itself instead of a copy.
- Brawl's sound program, and up to four Wii Remotes.

Improvements that are useful everywhere will be offered to the upstream projects.

`sysroot.sh` makes the headers and libraries for building; `../build.sh` calls it.
