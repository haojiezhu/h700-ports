# Halo 2 development on the RG CubeXX

See the [Halo 2 H700 repository](https://github.com/kirklandsig/halo-2-anbernic-h700)
for current device tests and [Cairo Station benchmarks](https://kirklandsig.github.io/halo-2-anbernic-h700/).
This directory preserves the development history.

These developer tools cover input and display for the Linux port. There is no game installer here.

## Current status

The experimental ARM build reaches the first firefight on Cairo Station
with stereo output. The [full-route test](#full-route-comparison) averaged
34.72 fps during scripted control and 26.59 fps in the firefight. The first
goal is a sustained 30 fps, with 60 fps as a longer-term target.

Automated controller events on the handheld created and reopened a named
profile. Speaker quality and extended manual play still need human review.

If you have a build, try reopening a profile after a normal exit. Note
the model, build, mission and the last input you made before any problem.
Hold FN and press Start to return to the Knulli menu. The
[testing guide](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/TESTING.md) explains how to help with or without a build.
[File a report](https://github.com/kirklandsig/halo-2-anbernic-h700/issues/new?template=test-report.yml) with the steps to reproduce the problem. Keep
game files and saves private.

## Early startup tests on the CubeXX

The experimental Linux port linked all 1,828 game source files with 66 platform files and ARM helpers.
The handheld's 32-bit compatibility support lets this build keep the original pointer sizes.
The build preserves 16-byte vector layout and uses unaligned reads and writes for packed game data.

On Knulli the game drew the title screen and profile keyboard. The display test scaled the game's
640 by 480 picture to 720 by 540, centered on the square screen. With a temporary profile and scripted
buttons the game reached Campaign Options and then drew the opening cinematic of The Heretic.
After fixes to packed animation data and two physics calls, a second test reached the first-person
view in The Armory. We verified this on the handheld display with the optional presenter below.

The software renderer finished 45 frames in 64.9 seconds in The Armory (0.69 fps).
The drawing thread spent 49.0 seconds of that sample on rasterization.
The prototype is too slow for play. Both runs used scripted inputs and disabled audio.
This early test did not check physical controls, speaker quality or persistent saves.

### Experimental OpenGL ES renderer

In a later test on the same CubeXX the game ran at 7.5–7.6 fps while looking at the calibration
station in The Armory. This test used a graphics worker thread, tracked texture changes and
compiled frequently used vertex programs to native ARM code. We compared 1,536 groups of
vertex results with the original implementation during the run. All matched for those inputs.

Scripted stick input changed the view. The frame rate depends on which part of the room
is visible. Audio was disabled and we have yet to test combat. Our first target is 30 fps
in gameplay, with 60 fps as the longer-term goal. The renderer remains experimental.

At 640×480 we measured the following changes while facing the calibration station.
These are separate runs on the same handheld, with scripted input and audio off.

| Rendering path | Average fps |
| --- | ---: |
| Direct display and deferred visibility checks | 9.87 |
| Fixed-function depth test | 12.24 |
| GPU clipping | 13.26 |
| Indexed vertices | 13.85 |
| Fewer temporary vertex operations | 14.29 |
| Smaller draws on the threaded vertex path | 14.78 |

The earlier path submitted about 41,400 triangles per frame. Moving the near-plane clip
to the GPU increased the submitted count to about 44,100 in the same view. We checked
the camera in captured frames and excluded shader compilation windows. The new depth
mapping changes how the available precision is distributed. We still need to check
moving geometry and distant surfaces in other levels.

In the 14.78 fps test all 39,178 sampled vertices matched the serial output. Another
run reached 30 fps facing the floor with substantially less geometry visible. We
exclude that view from the table.

With stereo output enabled, queuing the small surface conversions and limiting waits
to the locked memory brought the station view to 16.53 fps over 40.3 seconds. Another
run grouped consecutive draws with the same shader inputs, texture bindings and fixed
function state. That averaged 16.45 fps over 65.4 seconds. Both runs used the same
640×480 resolution. The displayed frames compared at 100 seconds matched pixel for pixel.

We reduced the number of times the game wakes the graphics worker while retaining immediate
delivery for requests that need an answer. The station view averaged 17.06 fps over 65.4
seconds. In the subsequent 130.7 seconds, scripted stick input tilted the view, walked
and strafed across the room. That interval averaged 17.48 fps including pauses in movement
and shader compilation. All 57,631 sampled vertices across the run matched the serial path.
This test used stereo output and stayed inside the tutorial. We have yet to measure combat.

### Vertex work on a separate thread

These station tests kept stereo output and the 640×480 game image. The scene had
about 44,000 triangles per frame. We excluded startup and intervals with shader compilation.

| Approach | Seconds | Mean fps |
| --- | ---: | ---: |
| Optimized path for smaller draws | 65.4 | 17.44 |
| Cache transformed vertices when every input matches | 70.3 | 15.38 |
| Queue decoded inputs and transform them on a worker | 65.4 | 17.18 |
| Queue packed inputs and let the worker decode and transform them | 65.4 | 19.35 |

The cache reused fewer than 1% of the vertices it checked, so we removed it from
the queued builds. The packed queue keeps a private copy of the input bytes and
shader constants until the worker finishes. The graphics thread waited for the
worker on 67,909 of 1,015,808 queued draws in the logged sample. All 60,064 sampled
vertices from those jobs matched the serial calculation. We still need a 55% speedup
to reach 30 fps in this scene.

In a follow-up we let the CPU write directly into a persistently mapped
GL buffer. The same view averaged 18.45 fps in 60.3 seconds. All 49,360
sampled vertices matched, but the driver thread waited on 304,312 of
786,432 queued draws. We kept the previous path for subsequent tests.

In the stationary Armory test the next build copied an average of 1,095
bytes of constants per transform job, down from 3,072. Shaders that use
dynamic indexing still receive the entire block. This measured 19.42 fps
over 90.3 seconds. With fewer locks when reserving space for commands
we measured 19.49 fps over 105.4 seconds. All 88,175 sampled vertices in
the second run matched. The main opaque and blended passes took about
11.9 and 11.3 ms respectively. The 30 fps goal remains open.

The next test kept coordinate checks in CPU memory and copied completed
vertices into a persistently mapped buffer. The graphics thread only writes
to that buffer. In the same view we recorded 1,708 frames over 85.4 seconds
at 640×480 with 48 kHz stereo output. The average was 20.00 fps and the
five-second samples ranged from 19.38 to 20.28 fps. The two main GPU passes
took a median 12.18 and 11.48 ms. All 75,814 sampled transform results
matched. These measurements cover a fixed view in The Armory. They do
not establish the speed of combat or later missions.

### Following the calibration prompts

A separate full campaign test averaged 19.43 fps over 100.4 seconds in the
fixed view. All 407,025 sampled vertices throughout the run matched the
reference. The scripted look inputs lasted 0.24 to 0.40 seconds, but the
player stayed at the calibration station.

On the next run the test controller followed the game's up and down
prompts. It released the stick when the game registered an answer. The
game counted four normal answers and zero inverted ones. The position
log and screen captures then confirmed movement off the platform. A
five-second window during that movement averaged 20.69 fps. Looking
down at the floor reached 30 fps with much less geometry visible. We
exclude that view from the gameplay target.

### From the shield console to Cairo Station

The controller reached the shield console and held the action button until
the game reported that the switch was on. It walked to the lift, rode up
one floor, crossed to the tram and travelled to Cairo Station. The log
tracks the player's position and the game's own device state. No save or
mission skip was needed.

The 2,952 frames from the first complete timing interval after walking
began through the tram ride took 135.6 seconds. The average was **21.76 fps**
and the five-second samples ranged from 13.89 to 27.84 fps. This includes
compilation, time waiting for the guide and 17,659 to 54,539 triangles per
frame. A separate fixed view with a write-only vertex buffer averaged 20.15
fps over 85.4 seconds.

The Cairo Station opening ran for about a minute before an ARM alignment
fault in an animation channel. The test build now handles the packed
reads with an ordinary unaligned load and a separate acquire fence.
It also includes 102 native vertex programs. All 26,112 comparisons of
the 30 vertex outputs passed in ARM emulation. Combat performance and
the 30 fps milestone remained open at that point.

### First Cairo Station encounter

The next CubeXX run passed the animation that crashed, completed the
opening and returned control to the player. The test controller walked
through the station and down the ramp. It then stopped behind cover.
The game kept running as the first firefight played out. This measures
the scene from a fixed position during the encounter. The controller did
not aim or fire. The 640×480 renderer used a 720×540 centered output,
with an active 48 kHz stereo stream. All 426,998 sampled vertices in
the transform queue matched.

| Interval in Cairo | Seconds | Mean fps | Five-second range |
| --- | ---: | ---: | ---: |
| Start of play through the ramp, including waits | 50.2 | 26.65 | 19.34–30.13 |
| First firefight, from behind cover | 70.6 | 14.79 | 7.61–21.30 |
| Final minute at the same position | 60.3 | 22.16 | 21.63–22.45 |
| All complete windows after control returned | 226.4 | 21.11 | 7.61–30.13 |

The three selected intervals leave gaps. The overall figure includes
every intervening window and shader compilation. A light view during a
wait sustained 30 fps for 20.1 seconds. The combat result is the main
performance problem. In a separate Armory comparison, halving both
internal dimensions raised the fixed view from 20.15 to 22.49 fps. That
setting remains experimental.

### Repeat at the same position

A second run used the same controller route, display size and stereo
output. The test reused 64,576 KiB of identical map pages, combined
mixer updates less than a millisecond apart and used 120 specialized
vertex programs. Available memory at the lowest periodic check rose
from 99,096 to 161,300 KiB. All 429,579 sampled vertices matched.

| Interval in Cairo | Seconds | Mean fps | Five-second range |
| --- | ---: | ---: | ---: |
| Approach and waits | 45.4 | 27.97 | 22.96–30.00 |
| First firefight | 65.4 | 18.46 | 10.78–24.92 |
| After the encounter | 65.3 | 25.66 | 25.11–26.03 |
| All complete windows after control returned | 221.2 | 24.22 | 10.78–30.00 |

The comparison uses the game's tick counter to select the encounter.
The same camera position can have different enemies and effects. For
example, the last view drew about 56,200 triangles in the repeat and
74,300 on the first run. The measured difference includes that variation.

### Stereo mixer repeat

The third run kept the same route, stereo output and resolution. The
mixer chooses the active stereo channels before it processes a block.
An ARM test compared the original and updated calculations on
26.7 million stereo frames and found identical results. During the run,
all 450,857 sampled vertices matched. Available memory stayed at or above
161,356 KiB at the periodic checks.

| Interval in Cairo | Seconds | Mean fps | Five-second range |
| --- | ---: | ---: | ---: |
| Approach and waits | 50.2 | 27.46 | 22.13–30.05 |
| First firefight | 60.3 | 19.59 | 15.88–23.33 |
| After the encounter | 75.3 | 26.70 | 25.81–27.17 |
| All complete windows after control returned | 231.0 | 25.16 | 15.88–30.05 |

The controller stopped behind cover before the encounter. The enemy
activity varied, so this comparison cannot isolate the mixer's effect.
A separate test grouping vertex buffer fences in the Armory averaged
20.34 fps over 85.4 seconds with stereo output and about 44,200 triangles.

### Framebuffer reuse and the Cairo repeat

Reusing framebuffer attachments brought the fixed Armory view to
22.55 fps over 80.4 seconds. A build with additional vertex changes
averaged 22.77 fps in the same view over 80.4 seconds. The device
rendered at the original internal resolution with stereo output.

We then repeated the Cairo route with the latter build. All 473,037
sampled vertices matched the reference. The log showed no GL errors or
software fallback draws in the measured intervals. The lowest periodic
memory reading was 160,172 KiB available.

| Interval in Cairo | Seconds | Mean fps | Five-second range |
| --- | ---: | ---: | ---: |
| Approach and waits | 45.2 | 27.89 | 22.56–30.00 |
| First firefight from behind cover | 65.5 | 17.60 | 10.65–23.06 |
| After the encounter | 75.4 | 25.01 | 24.06–25.40 |
| All complete windows after control returned | 231.3 | 23.76 | 10.65–30.00 |

The scripted player stopped behind cover and didn't aim or fire.
The last view showed about 61,700 triangles, up from about 58,100 on
the previous run. The previous build still has the best result in combat.

### Uniform uploads and sampler setup

These measurements use the fixed Armory view with about 44,200
triangles, full internal resolution and stereo output. The first two
rows used the same binary. The next two used ordinary uploads again.

| Change under test | Seconds | Mean fps | Five-second range | Sampled vertices matched |
| --- | ---: | ---: | ---: | ---: |
| Packed vertex reads | 80.3 | 22.74 | 21.89–23.37 | 102,685 |
| Same build with persistent uniforms and indices | 85.4 | 23.16 | 22.42–23.85 | 104,030 |
| Remove a redundant sampler clear | 85.3 | 22.83 | 22.21–23.58 | 103,792 |
| Add stereo resampling changes | 80.4 | 22.64 | 21.97–22.98 | 107,235 |

The persistent upload test changed pages 768 times without waiting for
one to become available. The frame-rate ranges overlap. These runs
measure one view and say little about the cost of combat on Cairo Station.

### Armory measurements with offscreen geometry removed

These tests used stereo sound and the same view at full resolution.
Rejecting offscreen draws left about 43,500 triangles in this view.

| Change | Seconds | Mean fps | Five-second range | Sampled vertices matched |
| --- | ---: | ---: | ---: | ---: |
| Reject offscreen draws | 200.9 | 23.46 | 22.42–24.23 | 233,832 |
| Also queue linear streams | 85.4 | 23.09 | 22.46–23.59 | 110,255 |
| Also gather whole attributes | 85.4 | 23.07 | 22.41–23.53 | 113,713 |
| Expand the transform queue from 48 to 128 jobs | 90.4 | 22.88 | 22.32–23.29 | 121,093 |

The larger queue occasionally filled up even with 128 slots. All sampled
vertex comparisons matched. None of these tests delivered 30 fps.
Use the Cairo Station results for combat performance.

### Cairo Station with the larger transform queue

The next campaign test used 128 transform slots, a four-millisecond
audio scheduling window and 48 kHz stereo output. We measured complete
intervals between game ticks after control returned. The approach,
firefight and later view are subsets of the entire run. We included
shader compilation during play and excluded the preceding cinematic.

| Part of Cairo Station | Seconds | Mean fps | Five-second range |
| --- | ---: | ---: | ---: |
| Approach | 45.4 | 27.92 | 23.48–30.00 |
| First firefight | 65.4 | 21.12 | 15.04–24.61 |
| Later view | 80.4 | 23.32 | 22.69–23.89 |
| All complete intervals under control | 236.8 | 24.03 | 15.04–30.00 |

The earlier run averaged 19.59 fps during the fight and 25.16 fps
overall. This run was faster in combat and slower overall. The later
view contained about 65,000 triangles per frame. The two runs can differ
in scene content and timing. Across the new campaign test all 470,866
sampled vertex results matched the reference.

### Cairo Station audio timing test

The same executable ran with a requested 3 ms audio service interval.
The device reported 48 kHz stereo throughout the test. Game tick windows
identify the approach and the first firefight. The measurements include
frames spent compiling shaders.

| Section | Seconds | Mean fps | Sample range |
| --- | ---: | ---: | ---: |
| Approach | 45.2 | 27.94 | 23.11–30.00 |
| First firefight | 60.4 | 21.85 | 13.48–26.04 |
| Later view | 80.3 | 27.91 | 27.36–28.75 |
| All controlled play | 231.1 | 26.31 | 13.48–30.03 |

The previous test averaged 24.03 fps overall and 21.12 in combat. The
later view drew about 47,000 triangles per frame this time, down from
65,000. That makes it difficult to separate the effect of audio timing
from the lighter workload. All 523,188 sampled vertex results agreed.

### Armory resolution comparison

At the same stationary view the full-size test averaged 22.62 fps over
85.3 seconds. Rendering at 480 by 360 gave 24.63 fps over 85.4 seconds.
The median GPU times for the two largest passes fell from 12.91 and
11.59 ms to 8.42 and 7.27 ms. The picture was visibly softer.

A separate experiment to accelerate individual vertices disagreed with
the interpreter on 14 programs. The test used the reference result on a
mismatch and disabled that path for the affected program. The campaign
measurements above used the earlier renderer.

### Armory checks after updating the game code

These measurements use the same handheld renderer and full internal
resolution in the stationary tutorial view. The newer game code drew
about 500 more triangles per frame.

| Test | Seconds | Mean fps | Sample range |
| --- | ---: | ---: | ---: |
| Updated game code | 105.4 | 21.70 | 21.12–22.40 |
| Same update with a shorter minimum campaign interval | 90.4 | 21.61 | 20.10–22.26 |
| Earlier game code with corrected single-vertex math | 90.5 | 22.89 | 22.10–23.20 |

The shorter interval gave no measurable improvement in this view.
Using scalar division and square root for individual vertices fixed
the discrepancies seen in the earlier test. All 45,554 sampled
single-vertex results and 110,711 worker results agreed with the
reference in that run. These are separate from the Cairo combat tests.

### Armory lighting and geometry

Two more tests of the updated game code averaged 21.73 fps each at
640×480 in the same stationary tutorial view. The second reused the
vertex order when it exactly matched a previous draw and copied two
vertices together. All 45,508 single-vertex and 105,299 worker comparisons
agreed with the reference.

The game's two-player graphics settings kept the single camera but
reduced lighting and geometry. Triangle counts fell from roughly 44,000
to 32,000 per frame. Time waiting for visibility results rose from about
3 ms to 9 ms per frame. This test averaged 21.41 fps over 206 seconds.
We kept the original lighting for subsequent comparisons.

### Waiting for visibility results in the Armory

In the stationary tutorial view at 640×480, the renderer used to wait
for every outstanding visibility query. Waiting only through the last
draw needed for the requested result raised the mean from **21.67 fps**
over 90.4 seconds to **23.48 fps** over 85.4 seconds. The latter ranged
from 22.79 to 23.86 fps and drew about 44,000 triangles per frame.

All 9,260 reads in the new test had a result available. For the last
900 complete frames, both builds returned the same answers for the six
stable query slots. All 117,352 worker and 45,547 single-vertex checks
matched the reference. These measurements cover one fixed camera.
The Cairo Station comparison below measures combat separately.

### Cairo Station at 480 by 360

A 32-bit build on the CubeXX completed the tutorial, tram ride and first
Cairo Station firefight with audio and a temporary profile. We used scripted
controls. The reduced internal resolution softens the picture. The clock
column compares the simulation ticks with elapsed time. The frame counts
include time spent loading assets and compiling graphics programs during play.

| Segment | Seconds | Mean fps | Five-second range | Windows at or above 30 fps | Clock speed |
| --- | ---: | ---: | ---: | ---: | ---: |
| All Cairo gameplay sampled | 251.0 | 29.94 | 17.98–58.13 | 11 of 50 | 99.2% |
| Approach | 50.1 | 44.25 | 25.85–58.13 | 8 of 10 | 98.2% |
| First firefight | 60.3 | 22.73 | 17.98–26.14 | 0 of 12 | 98.6% |
| After the firefight | 95.4 | 26.82 | 26.21–27.45 | 0 of 19 | 100.0% |

The three shorter samples exclude transitions. In the fight this build drew
about 59,400 triangles per frame. The earlier 21.85 fps run drew about
51,400. Resolution, game code and rendering also changed, so the difference
doesn't isolate the benefit of any one change.

The game can assign the same map to different cache slots across runs.
The cache now checks the bytes against the original maps and reads matching
pages from the corresponding file. A run with fixed slot assignments stopped
at sample 207 with about 85 MiB of RAM available. The revised run had about
401 MiB at sample 210 and 270 MiB at sample 660. Both used the same memory
reserve. All 318,840 visibility reads had results ready. The sampled vertex
outputs matched the reference in 613,762 worker and 75,364 individual checks.

### Follow-up graphics and CPU tests

Grouping visibility checks saved 30,076 submissions during 60.5 seconds
of combat. This run also recorded vertex instructions and averaged more
draws per frame. It reached **21.02 fps** in combat and **28.58 fps** over
246.1 seconds of scripted play. We kept the earlier build for comparison.

A separate Armory test at 480×360 compared the same game revision before
and after compiling thirteen additional vertex programs for ARM. Both runs
included audio. A fixed camera averaged **24.70 fps** over 85.4 seconds
before the change and **24.96 fps** over 85.3 seconds afterward. The last
900 complete frames returned identical results on 3,600 visibility checks.
All 30,765 sampled outputs from the new programs matched the reference.
These numbers cover a fixed view.

### Cairo Station with the extra ARM vertex programs

The initial campaign test found one vertex result that differed from the
reference. The revised build sends nonfinite results through the reference
path. The last counter report showed 1,500 replays and zero differences
in 62,411 sampled checks. All 276,033 visibility reads returned a result.

The CubeXX ran the scripted route at 480×360 with sound. The figures include
shader compilation. Each window lasts approximately five seconds.

| Section | Time | Mean fps | Window range | Windows at or above 30 fps | Simulation speed |
| --- | ---: | ---: | ---: | ---: | ---: |
| All scripted control | 211.0 s | 31.09 | 17.85–60.16 | 11 of 42 | 98.70% |
| Approach | 45.2 s | 45.84 | 28.32–60.16 | 8 of 9 | 97.96% |
| First firefight | 60.3 s | 23.55 | 17.85–29.90 | 0 of 12 | 98.14% |
| Later view | 60.2 s | 29.60 | 28.94–30.32 | 2 of 12 | 99.73% |

The total includes transitions between sections. The firefight averaged
52,904 triangles and 566 draws per frame. The earlier run averaged 59,445
triangles there, so the difference in frame rate cannot be attributed to
the new programs alone. Combat remains below the 30 fps target.

Two newer upstream revisions passed isolated ARM build checks. Revision
`617b9cef` lists 11,296 matches. Revision `a8b2ef73` adds a sound channel
update for 11,297. The campaign figures above use the earlier `b72d2c53`
build. Revision `36f99ae4` brings the total to 11,298 matches and passed
the ARM link and campaign timing tests. The table below compares two
earlier revisions with the updated platform code.

### Testing the updated sound and graphics runtime

Both runs use 480×360, include compilation time, and stop scoring before
campaign tick 5,600. This keeps the pause and save operation out of the
results. Sound effects were on. The device lacked the 32-bit music decoder
in these runs.

| Revision | Controlled time | Mean fps | First firefight | Combat range | Combat simulation speed |
| --- | ---: | ---: | ---: | ---: | ---: |
| `617b9cef` | 195.8 s | 29.15 | 18.44 fps | 8.80–34.44 | 86.92% |
| `a8b2ef73` | 190.8 s | 28.76 | 17.67 fps | 7.53–33.43 | 86.01% |

The second run averaged 39.80 fps on approach and 33.39 fps after combat.
It reached 30 fps in one of fourteen combat windows. The two firefights
averaged 52,549 and 56,466 triangles per frame respectively. The different
workloads rule out attributing that difference to a single matched function.

In the second fight, sound routines accounted for about 27% of main thread
samples. The earlier build with local audio optimizations measured about
8% in the same section. These are sampled CPU shares. Several other parts
of the runtime also changed.

### Restoring the optimized mixer on `a8b2ef73`

This run used the same scoring cutoff, camera location in the firefight
and resolution. The optimized mixer moved more work to the sound thread.
Sound routines fell to about 8.6% of main-thread samples in combat.
The game loaded the 32-bit decoder from its test folder. Two input sizes
produced identical output on the device. CPU samples confirmed activity
inside the decoder in the first minute. Listening checks are still open.

| Section | Mean fps | Window range | At least 30 fps | Simulation speed |
| --- | ---: | ---: | ---: | ---: |
| Scripted control, 185.7 s | 34.01 | 14.75–59.74 | 27 of 37 | 98.45% |
| Approach, 45.1 s | 43.69 | 23.55–59.74 | 8 of 9 | 97.75% |
| First firefight, 60.2 s | 26.76 | 18.73–35.97 | 5 of 12 | 98.41% |
| Later view, 30.1 s | 35.83 | 35.48–36.32 | 6 of 6 | 100.00% |

The firefight averaged 48,091 triangles per frame, about 15% fewer than
in the previous run. The difference in scene complexity and the change
in audio processing both matter when interpreting the gain. All 325,228
visibility reads were ready. The ARM build of `b2a2f901` also
passed the link and timing checks with 11,301 matched functions.

### Render state comparisons on the same game revision

A second run on `a8b2ef73` compared render state in blocks using NEON.
It reached the same position for the firefight. It averaged 48,830
triangles and 448 draws per frame there. Frame rates were lower through
the fight. A repeat is needed to separate the code change from normal
variation in the encounter.

| Section | Mean fps | Window range | At least 30 fps | Simulation speed |
| --- | ---: | ---: | ---: | ---: |
| Scripted control, 185.6 s | 33.18 | 17.15–59.95 | 24 of 37 | 98.77% |
| Approach, 45.1 s | 43.88 | 24.43–59.95 | 7 of 9 | 97.93% |
| First firefight, 60.2 s | 25.22 | 17.15–34.28 | 3 of 12 | 98.98% |
| Later view, 30.1 s | 35.35 | 34.63–35.86 | 6 of 6 | 100.00% |

All 346,002 visibility reads were ready. The renderer compared 601,226
worker outputs and 74,929 single vertices with no differences.

In a separate Armory test on `b72d2c53`, the fixed view measured 24.97 fps
over 110.5 seconds. Copying three vertex streams together measured 25.03 fps
over 85.3 seconds. Both returned the same answers in all six visibility
slots over the last 900 frames.

### Additional vertex programs and fewer clears

The next 480×360 run averaged 32.53 fps over 185.6 seconds of control and
22.15 fps over 60.2 seconds of combat. The fight ranged from 17.17 to
26.05 fps, with the simulation clock at 97.98%. None of the 12 intervals
reached 30 fps. The renderer submitted 59,142 triangles per frame during
the fight, compared with 48,091 in the faster mixer run. That difference
limits what a comparison of these two runs can tell us about CPU cost.

All 315,633 visibility reads were ready. The renderer compared 632,303
worker outputs and 74,985 single vertices without a difference.

### Full-route comparison

Both runs used 480×360 internal rendering. The scripted route moves the
player to the same spot before combat. Enemy activity and visible geometry
can still vary. The clock measures simulation progress relative to real time.

| Trial | Control | First fight | Five-second fight range | Fight intervals at 30 fps or more | Fight clock |
| --- | ---: | ---: | ---: | ---: | ---: |
| Vector state comparisons | 33.18 fps over 185.6 s | 25.22 fps over 60.2 s | 17.15–34.28 | 3 of 12 | 98.98% |
| Revision `b2a2f901` | 34.72 fps over 185.8 s | 26.59 fps over 60.3 s | 20.25–37.29 | 4 of 12 | 98.20% |

All 375,303 visibility reads in the second run were ready. The last worker
report showed 617,173 checked vertices and zero differences. Neither run
sustained 30 fps in the firefight.

### Campaign saves and batch r1630

The game saved an earlier checkpoint in Cairo. The first attempt to
resume from a separate copy stopped at a profile error. The profile file
passed the port's integrity check.

The guest code uses 16-bit characters. An ARM compiler optimization turned
a string operation into a host library call that expects 32-bit characters.
That shortened the saved profile name. Binding this call to the port's
UTF-16 helper preserved the name in 163,840 checked appends. Profile
validation stayed enabled.

On the handheld, the game created a named profile and selected it after
a fresh launch. The test verified the highlighted entry before confirming
it and reached Campaign. The exit combination returned to the menu and
restored the previous clocks.

Revision `e1ca335b` shares the placement table lookup across four
source files. The count remains 11,303 matches. All 1,830 game units
and 74 platform units built for ARM. The link and timing checks passed.
This build reached the first Cairo checkpoint before combat on Normal.
The game wrote a new test save and returned to the menu. This run stopped
before the firefight. On a fresh launch, the game offered Resume and
returned to Cairo Station from a copy of the saved profile. The first
reload had no game tick markers, so it supplies no combat frame rate.

### Checkpoint comparisons

The test now keeps a marker active after the menu inputs end. The game
resumed tick 1,669 on Normal with the same player position as before
the save. Each measurement uses complete reports from ticks 2,000
through 3,950 at 480×360 unless a row specifies a different resolution. This route starts a new process and includes
the work to prepare materials as the fight develops. The longer route
above reaches the same area after playing through the Armory.

| Build | First fight | Range | Intervals at 30 fps or more | Game clock | Triangles per frame |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original queue | 23.72 fps over 60.3 s | 13.76–33.64 | 2 of 12 | 96.37% | 57,433 |
| Grouped queue completion | 24.33 fps over 60.2 s | 13.88–35.60 | 1 of 12 | 96.44% | 55,225 |
| Revision `b9154fb3` with material logging | 23.30 fps over 60.2 s | 13.88–30.95 | 1 of 12 | 96.64% | 57,937 |
| Same revision with 66 materials prepared at launch | 25.48 fps over 60.3 s | 15.27–36.26 | 3 of 12 | 97.99% | 52,598 |
| Revision `414993ee` (r1632) | 23.24 fps over 60.2 s | 14.31–26.98 | 0 of 12 | 96.44% | 58,657 |
| r1632 with NEON vertex decoding | 25.09 fps over 60.3 s | 13.92–36.11 | 4 of 12 | 95.90% | 51,486 |
| r1632 at 400×300 | 22.88 fps over 60.3 s | 14.39–30.16 | 1 of 12 | 96.70% | 59,280 |
| Revision `8a960420` (r1633) | 22.93 fps over 60.3 s | 14.25–31.77 | 1 of 12 | 96.49% | 59,658 |
| r1633 with thread timing | 24.96 fps over 60.3 s | 14.10–37.29 | 2 of 12 | 96.37% | 52,657 |
| r1633 with grouped quad conversion | 21.59 fps over 60.3 s | 13.91–24.97 | 0 of 12 | 96.06% | 62,618 |
| r1631 repeat with 66 materials prepared | 27.33 fps over 60.3 s | 16.78–38.09 | 4 of 12 | 98.65% | 49,697 |
| Revision `2d71afe1` (r1634) | 25.79 fps over 60.2 s | 13.64–36.09 | 3 of 12 | 96.77% | 54,859 |
| Revision `1be8096b` (r1635) | 24.07 fps over 60.3 s | 14.42–33.88 | 2 of 12 | 96.71% | 59,944 |
| r1635 with a second transform worker | 26.43 fps over 60.2 s | 13.98–35.73 | 3 of 12 | 96.95% | 52,064 |
| r1635 with 66 materials prepared | 26.67 fps over 60.3 s | 18.00–35.50 | 3 of 12 | 99.02% | 54,256 |
| r1635 with both changes | 26.58 fps over 60.3 s | 17.55–36.10 | 3 of 12 | 98.85% | 51,940 |
| r1635 with prepared materials and binding reuse | 24.79 fps over 60.3 s | 17.03–34.23 | 2 of 12 | 98.53% | 56,230 |
| r1635 with the same changes and two workers | 26.59 fps over 60.2 s | 16.98–36.29 | 3 of 12 | 98.81% | 51,980 |
| r1636 with 66 materials prepared | 25.12 fps over 60.3 s | 16.25–28.40 | 0 of 12 | 98.87% | 57,235 |
| r1636 with frequently used code grouped | 27.10 fps over 60.3 s | 17.57–36.98 | 3 of 12 | 98.85% | 50,302 |
| r1636 with graphics state reuse | 27.36 fps over 60.2 s | 17.03–37.59 | 4 of 12 | 98.84% | 52,075 |
| r1636 with state and binding reuse | 26.27 fps over 60.2 s | 17.10–36.37 | 3 of 12 | 98.67% | 53,515 |
| r1636 with 24 source files compiled to Thumb-2 | 27.38 fps over 60.2 s | 17.97–37.05 | 4 of 12 | 98.73% | 49,823 |
| r1636 with Thumb-2 and grouped code | 25.29 fps over 60.3 s | 17.13–33.83 | 2 of 12 | 98.92% | 54,715 |
| 6e8a4079 with graphics state reuse | 26.33 fps over 60.3 s | 16.88–35.65 | 3 of 12 | 98.80% | 52,646 |
| r1636 with aligned vertex copies | 27.43 fps over 60.2 s | 17.14–36.49 | 4 of 12 | 98.95% | 51,724 |
| r1637 with graphics state reuse | 27.13 fps over 60.2 s | 17.29–37.49 | 4 of 12 | 99.03% | 51,285 |
| r1637 with state reuse, Thumb-2 and aligned copies | 26.63 fps over 60.2 s | 18.34–36.08 | 3 of 12 | 98.88% | 52,524 |
| r1637 checking active texture levels | 26.13 fps over 60.3 s | 17.29–34.60 | 3 of 12 | 98.42% | 55,977 |
| r1637 with separate vertex positions | 27.03 fps over 60.3 s | 17.54–37.50 | 3 of 12 | 98.81% | 50,945 |
| r1637 with 128-byte vertex records | 24.84 fps over 60.3 s | 17.08–33.58 | 3 of 12 | 98.41% | 57,268 |
| r1639 with graphics state reuse | 25.49 fps over 60.2 s | 19.20–32.67 | 3 of 12 | 98.71% | 59,729 |
| r1639 without the visibility log | 27.13 fps over 60.2 s | 19.28–36.15 | 3 of 12 | 98.84% | 54,217 |
| r1639 with 2 ms audio wakeups | 26.73 fps over 60.3 s | 19.41–37.84 | 3 of 12 | 98.80% | 53,193 |
| r1639 with 1 ms audio wakeups | 24.85 fps over 60.2 s | 19.04–27.89 | 0 of 12 | 99.36% | 56,787 |
| r1640 with graphics state reuse | 26.35 fps over 60.2 s | 18.58–36.97 | 2 of 12 | 98.96% | 53,658 |
| r1641 with graphics state reuse | 25.72 fps over 60.3 s | 18.30–34.78 | 3 of 12 | 98.47% | 55,368 |
| r1640 with shared pixel state | 27.67 fps over 60.2 s | 18.57–38.68 | 4 of 12 | 99.03% | 50,767 |
| r1641 with NEON vertex writes | 27.09 fps over 60.2 s | 17.57–36.89 | 4 of 12 | 98.93% | 51,780 |
| r1641 with shared pixel state | 25.32 fps over 60.3 s | 18.59–35.36 | 3 of 12 | 98.40% | 59,085 |
| r1641 with shared pixel state and NEON vertex writes | 25.69 fps over 60.4 s | 18.11–36.37 | 2 of 12 | 98.45% | 55,133 |
| r1641 measuring time waiting for audio and mixing | 26.80 fps over 60.2 s | 17.96–36.74 | 3 of 12 | 98.90% | 51,933 |
| r1641 counting mix time toward the audio interval | 27.29 fps over 60.2 s | 18.59–35.77 | 4 of 12 | 99.11% | 52,521 |
| r1642 with graphics state reuse | 26.77 fps over 60.2 s | 17.97–35.09 | 3 of 12 | 98.89% | 55,905 |
| r1640 checking busy textures once | 27.40 fps over 60.2 s | 17.56–38.31 | 3 of 12 | 98.92% | 50,232 |
| r1642 keeping filter coefficients in registers | 25.14 fps over 60.3 s | 17.71–33.99 | 1 of 12 | 98.72% | 55,938 |
| r1642 with filter and audio timing changes | 23.93 fps over 60.3 s | 18.59–32.89 | 1 of 12 | 98.92% | 59,560 |
| r1642 counting mix time toward the audio interval | 27.28 fps over 60.3 s | 18.12–36.63 | 4 of 12 | 98.96% | 54,057 |
| r1642 with a corrected reciprocal for audio interpolation | 26.21 fps over 60.3 s | 18.09–36.23 | 4 of 12 | 98.53% | 52,459 |
| r1642 with interpolation, filtering and timing | 25.34 fps over 60.2 s | 16.90–33.78 | 3 of 12 | 98.91% | 60,490 |
| r1642 comparing the pixel settings used by each program | 25.84 fps over 60.2 s | 16.37–35.37 | 2 of 12 | 98.71% | 55,470 |
| r1642 game with updated upstream sound and mixer timing | 22.39 fps over 60.2 s | 18.49–25.90 | 0 of 12 | 98.54% | 63,510 |
| Updated sound and ARM pixel descriptor clear | 25.48 fps over 60.3 s | 19.15–34.18 | 2 of 12 | 99.08% | 59,018 |
| Assign each of four threads to a separate core | 25.52 fps over 60.2 s | 20.78–35.00 | 2 of 12 | 98.90% | 57,195 |
| Measure audio lock waits and mixer time | 27.70 fps over 60.3 s | 18.88–37.83 | 4 of 12 | 99.00% | 50,126 |
| Keep common vertex data together in the transform queue | 24.60 fps over 60.2 s | 19.14–30.06 | 1 of 12 | 99.07% | 58,799 |
| r1643 with the newly matched effects function | 28.05 fps over 60.2 s | 20.08–37.66 | 3 of 12 | 99.12% | 50,134 |

All r1636 entries prepared the same 66 materials before gameplay.

Reducing the picture to 400×300 did not improve the average in this
test. The usual setting remains 480×360. Even with the same starting
position the number of triangles varies, so these runs cannot isolate
the effect of a single optimization.

Both builds already combine visibility checks. The queue test also
groups completion updates for adjacent vertex commands. The change
in workload makes the small frame rate difference inconclusive.

Batch r1631 added two matches. The ARM build verified that exactly two
graphics imports went away. The newer code uses shared operations
for depth bias and vertex constants. Batch r1632 added another match
for 11,306 total. All 1,830 game units and 74 platform units built and
linked. The timing checks passed, including 100,000 consecutive frames.
The material logging test counted 66 newly prepared materials between
the checkpoint and the end of combat. Twenty-two first appeared in
the combat window. Rounded counters attribute about 0.82 s to shader
translation and compilation during the measured minute.

Preparing those 66 materials at launch took 5.82 s. Only one new material
appeared during the timed fight. The same counters recorded about 0.06 s
of shader work in that interval. The second run also drew about 9% fewer
triangles per frame, so the frame rate change has more than one possible
cause. Both tests resumed the same checkpoint near 130 s.

Batch r1633 (`8a960420`) brings the upstream total to 11,307 matches.
A clean ARM build linked with no missing link symbols. The change
touches voice code. The first device run averaged 22.93 fps in combat.

Batch r1634 (`2d71afe1`) added ten matches for 11,317 total. A clean build
linked 1,832 game units and 74 platform units for ARM. The timing checks
passed, including 100,000 consecutive frames.

Batch r1635 (`1be8096b`) reached 11,319 matched functions. The ARM build
uses the port's compression writer while two functions the new writer
calls remain unfinished. The ARM version passed 71 compression tests.
A second transform worker handled bursts of vertex work. The
renderer read the results in the original draw order. Both workers
matched the serial output for all 174,651 vertices sampled in the
first test. See the [worker comparison](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/BENCHMARKS.md#does-a-second-worker-improve-combat-speed)
for the triangle counts and frame rates.

Batch r1636 (`bc3e09e8`) revised a lighting record. Rebuilding the one
changed game file preserved the ARM symbol list across 1,833 game units.

[The next upstream merge](https://github.com/kirklandsig/halo2-decompiled/commit/6e8a4079ed18a08ff7db0a6ed1ed7821905637e1)
changed the PC port and ten game source files. The ARM cross-build compiled
1,833 game files and 80 platform files. It linked and passed 1,638,400
timing cases. The CubeXX comparison pairs that game code with the existing
OpenGL ES renderer to keep the graphics settings constant.

The same approach on [r1637](https://github.com/kirklandsig/halo2-decompiled/commit/41dab3bcdab4b791e37f77eb435f0c016f2ac72e)
averaged **27.13 fps** in the first Cairo firefight. The slowest five
seconds averaged 17.29 fps. Three of twelve intervals reached 30 fps
when we added Thumb-2 code and aligned vertex copies. The latter run
also drew more triangles.

[Revision r1639](https://github.com/kirklandsig/halo2-decompiled/commit/6c4b04865010a6df3a71f4a29cfad860692865b1)
matches 11,321 of 11,326 game functions. It changes three source files,
including the routine for a character taking a step along a path.
The handheld ARM build linked all 1,833 game units and 80 platform
units and passed 1,638,400 timing cases. The match count tracks progress
on the game's source code. We measure speed separately on the CubeXX.

The r1639 run with the visibility log disabled averaged **27.13 fps**.
The renderer still checked visibility. The slowest five seconds averaged
19.28 fps. The run with 2 ms audio wakeups averaged **26.73 fps**, with
a low of 19.41 fps. Both reached 30 fps in three of twelve intervals.

[Revision r1640](https://github.com/kirklandsig/halo2-decompiled/commit/08ee375f6e82be3449d2286def73cc5e18f360eb)
matched the function that reads vehicle values. The upstream count reached
11,322 of 11,326 game functions. The ARM build linked cleanly and kept
the same graphics and audio code.

[Revision r1641](https://github.com/kirklandsig/halo2-decompiled/commit/1f1fa3f84914828a3c0675bc36ad4967f9b43994)
matched the function that starts, updates and stops looping sounds. This
brought the upstream count to 11,323 of 11,326 game functions. With the
same renderer and audio settings, r1640 averaged **26.35 fps** in the
Cairo Station fight and r1641 averaged **25.72 fps**. Each ran once.
The second run drew about 3% more triangles per frame, so the difference
cannot be attributed to the sound change alone.

On r1639, a 1 ms audio interval moved 97.5% of mixing to the sound thread.
The game averaged 24.85 fps and missed 30 fps in all twelve intervals.
The regular setting remains 3 ms.

On r1641, writing vertex attributes with NEON raised the measured mean
from 25.72 to 27.09 fps, but the slowest interval fell from 18.30 to
17.57 fps. Each run drew a different amount of geometry. The
[side-by-side comparison](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/BENCHMARKS.md#do-the-two-rendering-changes-help-together-on-r1641)
includes both changes together and the triangle counts.

[Revision r1642](https://github.com/kirklandsig/halo2-decompiled/commit/14f19f67a77b11dd5900c2b159d84252f0a4945c)
matched the code that calculates force and torque for hovering vehicles.
The upstream total reached 11,324 of 11,326 game functions. The RG CubeXX
completed the Cairo Station test at 26.77 fps. The scene has no vehicle
handling test.

**Can Halo 2 reopen a named profile on the RG CubeXX?** Yes. The
development build that averaged 27.28 fps in Cairo Station created a
test profile, reopened it after a restart and selected it by name.
The campaign menu appeared and the handheld returned to its system
menu on exit. These automated checks used a separate test profile.

The [upstream sound update](https://github.com/kirklandsig/halo2-decompiled/commit/e127e3e7ac1a9252a2407f861d2f0dd6b854ed71)
uses the 48 kHz output clock as the pitch reference. The handheld test
rebuilt all 21 sound components together. [Benchmark details](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/BENCHMARKS.md)
cover the audio comparison and its limits. The updated run averaged
22.39 fps with about 17% more triangles per frame.

**Does CPU placement improve Halo 2 on the Anbernic RG CubeXX?**
The comparison averaged 25.48 fps with normal scheduling and 25.52
fps with the four threads assigned to separate cores. Both reached
30 fps in two of twelve intervals. We kept normal scheduling.

[Upstream r1643](https://github.com/kirklandsig/halo2-decompiled/commit/9891387f122882ce01d2264667c7ec98e9ef5d30)
matched another effects function, taking the original game code to
11,325 of 11,326 functions at that revision. The last row checks that
revision in the same Cairo Station fight. It drew about 15% fewer
triangles per frame than the 25.48 fps comparison, so the faster
run alone cannot establish a gain from the updated code.

With the audio timing change alone, Cairo Station averaged **27.28 fps**
on r1642. Four of the twelve intervals reached 30 fps. That run drew
54,057 triangles per frame, compared with 55,905 in the reference run.
[Compare all four audio tests](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/BENCHMARKS.md#does-changing-the-halo-2-audio-clock-improve-cairo-station-performance).

The earlier r1641 timing test measured 6.5% of game-thread time waiting
for audio and 11.1% mixing sound early in the fight. Counting the previous
mix toward the next clock interval gave 27.29 fps in a separate test.
Four of twelve intervals reached 30 fps.
[Audio timings and data](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/BENCHMARKS.md#when-does-audio-slow-down-halo-2-on-the-rg-cubexx).

### Decomp revision `a6b59bf4`

Batch r1629 added two matches, bringing the total to 11,303. The ARM build
includes both functions and kept the same platform code and external
references. It passed the timing checks. The gameplay figures above are
from earlier revisions.

The separate Armory check of the nonfinite fallback and streamed buffers
averaged 25.03 fps over 85.3 seconds. All 9,564 visibility reads were ready.
The final 3,600 decisions agreed across three fixed-view tests.

## Audio on the 32-bit build

On the Knulli image we tested, the top-level 32-bit link for libpulsecommon pointed
at a 64-bit file. The game's automatic output selection fell back to silence. The
32-bit version was available under /usr/lib32/pulseaudio. We used the following
environment inside the test launcher's subshell, keeping the system libraries intact.

~~~sh
export LD_LIBRARY_PATH=/usr/lib32/pulseaudio:/usr/lib32:/lib32
export PULSE_SERVER=unix:/var/run/pulse/native
export HALO2_PORT_SOUND_OUTPUT=auto
export HALO2_PORT_SOUND_CHANNELS=2
~~~

The game selected PulseAudio. Eight checks with the audio server found an active,
unmuted 48 kHz stereo stream belonging to the game. This verifies the connection.
We still need a listening test for distortion, dropouts and audio sync.

## Optional CubeXX display

The test handheld uses a 720 by 720 framebuffer. The 32-bit SDL window failed to open EGL on this image.
The optional presenter in [h2-fb.c](h2-fb.c) draws directly to the active framebuffer page at its
current offset. It keeps the video mode and centers a 720 by 540 picture between two black bars.
It expects a 640 by 480 input with a multiple of four bytes per row, a 32-bit BGRX or BGRA pixel
format and a fixed pan offset for the whole run.

Compile the presenter with the same target as the Linux port. Add its object and
`-Wl,--wrap=port_window_present` at link time. Only enable it in a process that owns the screen.
Set both `HALO2_PORT_WINDOW=1` and `HALO2_CUBEXX_VIDEO=1` for that process. Leave the second variable
unset to keep the normal window code. This helper only presents frames. The launcher still has to
handle gamepad input, the exit shortcut and restoring the handheld menu.

To test the scaling and layout checks on a Linux PC without a framebuffer or game files, run the
following from this directory. It checks both page offsets, row padding, repeated frames, the
disabled path, an invalid pitch and an incompatible color layout.

```sh
cc -std=c11 -O2 -Wall -Wextra -Werror h2-fb-check.c -o /tmp/h2-fb-check
for mode in front back reject badpitch
do
    /tmp/h2-fb-check "$mode" || exit 1
done
```

## Input tests

The built-in pad on the tested Knulli image reports three system keys before the game buttons.
EmulationStation counts those keys first. The port's Linux event reader counts joystick
buttons first. Using the controller line unchanged made the right trigger act like Start.
The adapter looks up each button by its Linux event code. It preserves the face-button
preference, directional pad and stick bindings. It stops if the device name or key set differs.

## Controller mapping

On the 64-bit CubeXX, run these commands from the root of a checkout with Python 3.
Keep the override in the process that launches the input test. Other games use the
standard SDL numbering.

```sh
mapping=$(python3 common/sdl_mapping.py | python3 halo2/cubexx_pad.py) || exit 1
export HALO2_PORT_GAMEPAD_MAP="$mapping"
```

The local test used 32-bit fields for the console's input state on a 64-bit Linux host.
It sent that state to the game's controller update compiled for AArch64 with 32-bit pointers.
The test passed with a centered pad, both stick limits and a held button across 301 updates.
The controller check then passed all 24 actions through the game update using automated
events on the built-in input device. A direct run without the mapping failed.

## Check a trace

The checker reads a text trace from a separate controller probe. A session begins with
`Ready pad=18 state=24 feedback=70`. Each `pad` line has 13 decimal integers in this order.

* One digital mask for Up, Down, Left, Right, Start, Back, left stick click and right stick click, low bit first.
* Eight analog bytes for A, B, X, Y, Black, White, left trigger and right trigger.
* Four signed axes for left X, left Y, right X and right Y. Up is positive.

Start at rest. Press the eight analog buttons in order, then the eight digital buttons
in order. Use full travel on each stick, left stick first, in the order right, left,
down, up. Release to neutral between actions. End the trace at rest with a separate
`Closed` line. The checker expects the endpoints produced by the automated test.
A hand-operated stick can produce intermediate samples outside this test format.

```sh
python3 halo2/check_pad.py < pad.log
python3 -B -m unittest discover -s halo2
```

## ARM math and timer tests

These standalone C routines implement the scalar conversions, reciprocal square root, bit
scans, floating-point status changes and timestamp reads used by the experimental ARM port.
They need no game files. The timer uses the ARM virtual counter. A caller must calibrate its
frequency. The reciprocal uses a full division, so low bits can differ from x86 estimates.

On Ubuntu with Clang 22, an AArch64 cross toolchain and QEMU user mode, run the following
from this directory. On the handheld you can run the resulting program directly.

```sh
clang-22 --target=aarch64-linux-gnu -mcpu=cortex-a53 -O2 -ffp-contract=off -fno-math-errno \
    -static h2-native.c h2-native-check.c -lm -o /tmp/h2-native-check
qemu-aarch64-static -cpu cortex-a53 /tmp/h2-native-check
```

These checks exercise the helpers in isolation. They do not establish that the game starts,
that its simulation stays in sync or that its platform services are complete.
