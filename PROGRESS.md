# Progress

Dated updates on the work in progress, newest first. Handheld figures are from one RG CubeXX at its normal 1.5 GHz;
PC measurements and fixed tests are labelled as such. Nothing here is in a release yet unless it says so: the
[games table](README.md#games) shows what the current release does.

## 2026-12-21

**Super Mario Galaxy** now shares drawing and animation work with a helper thread. On the RG CubeXX
at stock speed, the new build of [Producdevity's port](https://github.com/Producdevity/galaxy-linux-arm-port)
gave the following results. Each figure is the average number of pictures shown per second in a sampled
part of the level. The game continues to run 60 simulation steps per second.

| Location | Before the split | Earlier test | Current test | Lowest sample in the current test |
| --- | ---: | ---: | ---: | ---: |
| Honey Hive | 41.9 | 48.3 | 48.4 | 47.6 |
| Comet Observatory | 47.8 | 51.0 | 50.0 | 49.3 |

The three columns come from separate runs. The change helps most in Honey Hive. We still want 60 in both
places. The Observatory looked unusually dark in our capture, so the lighting needs a separate check.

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
screen rendering disabled. We still need to measure the effect on visible frame rates.

We switched between translator versions during each match. The two matches gave reductions of
6.2% and 5.7% across 73 complete rounds of 64 pictures. We checked the roster before counting
a match and excluded runs with only three fighters. In a separate fixed-clock comparison, all
4,555 steps, 3,500 pictures and 6,190 actor records matched the original run.

The translator cache version changes from 1060 to 1065. Games using that cache need to translate
their code again on the first launch with the new build.

**Halo 3** has its own repository: see the [Halo 3 devlog](https://github.com/kirklandsig/halo-3-anbernic-h700/blob/main/docs/DEVLOG.md).
