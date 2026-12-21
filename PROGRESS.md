# Progress

Dated updates on the work in progress, newest first. Handheld figures are from one RG CubeXX at its normal 1.5 GHz;
PC measurements and fixed tests are labelled as such. Nothing here is in a release yet unless it says so: the
[games table](README.md#games) shows what the current release does.

## 2026-12-21

**Super Mario Galaxy: the heaviest levels are getting faster.** Part of the drawing work moved from the game thread
(the thread that runs the game) to a helper thread on another core, and the drawing code now sends its commands in
bigger batches. In our development build on the handheld, Honey Hive went from 41.9 to 48.3 pictures a second (lowest
reading 47.0) and the Comet Observatory from 47.8 to 51.0 (lowest 50.0). On the PC, the processor time per game step
in Honey Hive went from 18.3 ms to 12.2-12.9 ms over the latest changes. The goal is 60 pictures a second on the
handheld. Every change has to pass nine checks before it is kept: Honey Hive, the Comet Observatory and Freezeflame,
each played for 6,200 scripted steps three times (two ordinary runs and one under a thread sanitizer, which looks for
threads using the same data unsafely), with the game state, the sound and every picture the same as the unchanged
game's.

**Super Mario 3D Land: one square screen.** The 3DS has two screens; the RG CubeXX has one square 720x720 screen. We are
adding a single-screen view to [Pocket Native](https://github.com/whovian64/pocket-native): the game's camera widened
to fill the square, and the parts of the touch screen you need (the stored item, the map and the menus) drawn into
the main picture. The idea comes from [gminustwo's 3DNewLand](https://github.com/gminustwo/3DNewLand). Their whole
port ran at about 4-10 fps on the CubeXX, so we are bringing its approach into Pocket Native instead
of using the port. First handheld runs: the speed reading stayed at 100%, and in the first run most 5-second windows
counted all 300 of 300 frames, with two windows at 256 and 288; the second run counted 300 of 300 throughout, the same
as the current two-screen view. When it is finished it will be the default on the CubeXX.

**Super Smash Bros. Brawl: a change to the code translator.** gekko-recomp converts the game's PowerPC code into ARM
code on the handheld. In a fixed test with the game clock controlled, a new version of that conversion used 10.57%
fewer processor cycles and gave identical output. A first comparison in real time on the handheld did not show a clear
difference yet: the game thread is busy all the time in both versions, and the picture rate varies too much from run
to run. We are measuring it differently before it goes in.

**Halo 3** has its own repository: see the [Halo 3 devlog](https://github.com/kirklandsig/halo-3-anbernic-h700/blob/main/docs/DEVLOG.md).
