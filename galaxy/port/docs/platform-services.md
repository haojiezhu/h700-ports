# Platform services

`src/platform` implements the Wii SDK services Petari calls. GX, the OS layer, DVD, NAND and the
host SDL services live in [Starlet](https://github.com/Producdevity/starlet); the port adds the
pieces below.

## Controls

The port reads face buttons by their printed Nintendo labels (A right, B below, X above, Y left).
SDL names them by Xbox position, so label A is SDL B. A firmware setting that swaps the face
buttons swaps them in the game too. The player-facing control table is in the
[package README](../packaging/ports/smg/README.md).

`options.txt` in the save directory moves Remote A and B, the shake and C and Z (`jump`,
`star_bit`, `spin`, `camera`, `crouch`) to any of `a b x y l1 r1 l2 r2`. It also sets `display=`
to `auto`, `fill` or a shape such as `3:2`. The game creates it with every option commented out;
bad lines are logged with their line number and keep the default. The environment variable
`GALAXY_ASPECT` overrides `display=`.

`settings.txt` holds what the pause menu's Options screen changes: Star Bit Reach, Pointer Speed
and Language. `swap_r=1` and `swap_l=1` exchange R1 with R2 and L1 with L2.

Button prompts in the game's text and talk icon are redrawn to show the mapped handheld buttons.

## Cutscene skip

Holding Select runs in-engine cutscenes at up to four logic frames per retrace. Holding it for
30 frames during a movie skips the movie. Messages still wait for A.

## Second screen

On a device with two screens the second screen shows the pause menu's status plates and works as a
touch pointer. A touch on the game screen points where it lands. In play, a short tap fires a Star
Bit at that point. Touch on the game screen needs SDL 2.0.12 or later.

## Time and threads

- The timebase is 60,750,000 ticks per second (243 MHz bus / 4). Wall time is read once at start;
  later reads follow `CLOCK_MONOTONIC`.
- Game threads are host pthreads. There is no priority scheduling, so correctness must not depend
  on priorities. Cancellation and remote suspension take effect only at blocking waits, yields and
  checkpoints.
- Callbacks that the console runs as interrupts (alarms, DVD, NAND, audio) run on service threads
  under the OS critical-section gate. Alarm callbacks must not block or call GLES.

## Frames

Game logic advances once per retrace at 60000/1001 Hz. Drawn frames come every 1 to 4 retraces,
chosen by `RenderPacer` from measured cost; `GALAXY_RENDER_INTERVAL` (CMake cache, 1 or 2) sets the
shortest interval. A frame that is not drawn skips drawing-only work and keeps the last copied
XFB. The XFB is published only after its display copy finishes.

## Audio

The AI transport pulls fixed slices from the SDL output at the rate JASDriver programs (32028 or
48043 Hz). Petari's DSP driver (`dsptask`, `dspproc`, `osdsp`) talks to `starlet::dsp`, which
models the game's microcode at the mailbox (`src/platform/native_dsp.cpp`);
`GALAXY_DSP_RECORD=FILE` records a run for Starlet's `dsp-replay`. Output uses the firmware's
default route and leaves the system volume alone.

## Memory

The startup owner hands the port two arenas, primary and secondary (ARAM and graphics). The root
heaps are created inside them, so no fixed console addresses are needed. The secondary arena
reserves the SDK's ARAM prefix and the audio payload before the graphics heap.

## Disc setup

`galaxy-setup` extracts the user's RVZ or WIA image into `gamedata/` and `embedded/` using
`starlet::disc`. It accepts the USA (RMGE01) and PAL (RMGP01) discs. One build plays both; the
presence of an `EuEnglish` folder selects PAL languages.
