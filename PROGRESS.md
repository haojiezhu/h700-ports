# Progress

Dated updates on the work in progress, newest first. Handheld figures are from one RG CubeXX at its normal 1.5 GHz;
PC measurements and fixed tests are labelled as such. Nothing here is in a release yet unless it says so: the
[games table](README.md#games) shows what the current release does.

## 2026-12-21

### What you can play

The [v0.1.0 packages](https://github.com/kirklandsig/h700-ports/releases/tag/v0.1.0) cover Brawl and New Super Mario Bros. Wii. The [Mario Kart 7](mk7/), [Super Mario 3D Land](3dland/) and [Super Mario Galaxy](galaxy/) guides cover the other playable ports. All require your own game files. The newer Galaxy and Brawl changes below are in the source tree. The existing release packages are unchanged.

### On-screen checks on the RG CubeXX

All four checks used the stock CPU limit and separate saves. These are short gameplay samples. We have
yet to test a full campaign, a whole cup or four human players.

| Game | What we checked | What we measured |
| --- | --- | --- |
| [Brawl](brawl/) | Halberd with Mario and three CPU fighters, Kirby, Fox and Samus. The HUD, stage transition and effects were visible. | Translator 1065 displayed an average of 29.3 and 31.4 pictures per second over two 18-second intervals. The lowest three-second sample was 22.7. |
| [New Super Mario Bros. Wii](nsmbw/) | World 1-1, including a restart, jumps and collecting coins. | With translator 1065, the last two in-level readings were both 59.9 frames per second. We excluded an earlier run that only reached the Items panel. |
| [Mario Kart 7](mk7/) | Eight karts, steering, pause and resume on Pocket Native 0.6.6 with the cap set to 60. | The top screen showed 2,089 pictures in 35 seconds of racing, about 59.7 per second. Game speed ranged from 98% to 100%. |
| [Galaxy](galaxy/) | Comet Observatory with zero stars. The platforms looked equally dark with the worker enabled and disabled. | The separate run with the worker disabled averaged 51.6 pictures per second over 18 seconds. The run with it enabled averaged 50.0. |

On the same stage with the same roster, the installed Brawl build averaged 24.8 and 27.9
pictures per second in two 18-second intervals. That gives about 26.4 on the installed build
and 30.4 on the candidate. The fighters took different actions, so the gap is a rough comparison.
The CPU comparison below used separate runs with the display disabled.

### Halo CE

The local [Halo CE](https://github.com/kirklandsig/halo-ce-anbernic-rg35xx) candidate
averaged 51.2 fps over the final 30 seconds of a campaign check with a warm cache. The
first 85-second run was still building the cache. The candidate passed 1,720 host tests
and four two-player checks against the release on Blood Gulch and Beaver Creek. With a
newer OpenCE host, two Beaver Creek sessions failed during setup before a retry passed.
Dedicated-server play still needs verification.

### Early ports

An experimental ARM64 build of [Red Two](https://github.com/gminustwo/red_two)
reached the Rogue Squadron II profile screen, the X-wing hangar and flight in Death
Star Attack. The HUD and laser fire were visible. Two 30-second flight samples averaged
5.0 fps with inline rendering and 6.7 fps with threaded rendering. The second run used
a warmer shader cache and different input timing. Both had audio gaps. The prototype
needs substantial performance work.

The [Halo 2 controller tools](halo2/) cover the built-in CubeXX pad on Knulli. All 16 buttons
and eight stick directions reached the game's controller update, compiled for the H700.
An initial compile check also combined 1,536 of 1,828 game source files into a
relocatable ARM object. That leaves 292 files to address and 3,140 symbols unresolved.
The game has yet to boot on the handheld.

### Testing the square screen

The [3D Land patch and controls](3dland/square/) are available for developers using Pocket Native 0.6.6. On the CubeXX the camera shows more of the course vertically. Select brings up the touch panel on the map and uses the stored item during a course. The standard installer still builds the two-screen version.

The patch passed 280 tests across the core, graphics and frontend crates with three ignored. A clean ARM64 build reached World 1-1 through the usual menus. In the final 40 seconds it reported 100% game speed and drew 1,194 top-screen pictures, about 30 per second. The frontend itself updates about 60 times per second.

### Measurements on the RG CubeXX

**Super Mario Galaxy** now shares drawing and animation work with a helper thread. On the RG CubeXX
at stock speed, the new build of [Producdevity's port](https://github.com/Producdevity/galaxy-linux-arm-port)
gave the following results. Each figure is the average number of pictures shown per second in a sampled
part of the level. The game continues to run 60 simulation steps per second.

| Location | Before the split | Earlier test | Current test | Lowest sample in the current test |
| --- | ---: | ---: | ---: | ---: |
| Honey Hive | 41.9 | 48.3 | 48.4 | 47.6 |
| Comet Observatory | 47.8 | 51.0 | 50.0 | 49.3 |

The three columns come from separate runs. The change helps most in Honey Hive. We still want 60 in both
places. The dark Observatory also appears with the worker disabled at zero stars. The game
changes the platform lighting as domes open. We still need to check a later save with lit domes.

The game state and audio matched the reference for 6,200 steps in each of nine PC runs across Honey Hive,
the Observatory and Freezeflame. Both standard runs of each level also matched the reference pictures.
Under ThreadSanitizer some pictures differed in Honey Hive and the Observatory. The tool reported the
same five known thread conflicts and no new ones. Set `GALAXY_SPLIT=0` before launching to disable the
helper thread for comparisons.

**Super Mario 3D Land** reached full speed in a side-by-side test of the square view on
[whovian64's Pocket Native](https://github.com/whovian64/pocket-native). The camera and touch-screen
layout follow [gminustwo's 3DNewLand](https://github.com/gminustwo/3DNewLand). We checked the title,
map, pause screen and World 1-1 on the CubeXX. The title now shows one logo. Across comparable 35-second
sections, the square build drew 1,047 top-screen pictures and the installed build drew 1,044. Both showed
100% game speed. Both also reported the same 8 MiB buffer mapping warning and switched to regular GL
writes. The square view is still a test build. The installer here uses the original two-screen kit.

**Super Smash Bros. Brawl** now uses an updated version of Producdevity's gekko-recomp
translator. The game thread used **5.8% fewer CPU cycles** for a comparable mix of simulation and
drawing work across two four-fighter matches on the CubeXX. The matches ran in real time with
screen rendering disabled. The visible Halberd test above used the updated translator.

We switched between translator versions during each match. The two matches gave reductions of
6.2% and 5.7% across 73 complete rounds of 64 pictures. We checked the roster before counting
a match and excluded runs with only three fighters. In a separate fixed-clock comparison, all
4,555 steps, 3,500 pictures and 6,190 actor records matched the original run.

The translator cache version changes from 1060 to 1065. Games using that cache need to translate
their code again on the first launch with the new build.

**Halo 3** has its own repository: see the [Halo 3 devlog](https://github.com/kirklandsig/halo-3-anbernic-h700/blob/main/docs/DEVLOG.md).
