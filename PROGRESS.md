# Progress

Dated updates on the work in progress, newest first. Handheld figures are from one RG CubeXX.
The CPU targets 1.5 GHz and can slow down under sustained load. We label PC measurements and fixed tests.
The [games table](README.md#games) lists releases and playable development builds.

## 2026-12-24

### Does reading graphics commands in groups help Rogue Leader?

Two Endor flights tested separate changes to the [timed control](#how-much-cpu-time-does-rogue-squadron-ii-use-at-endor). All three used 416×312, 468 cached programs, the same controls and the same graphics settings. The first three measurements cover the full flight under control. The last five cover frames with at least 8,000 game draws. Late frames exceeded 1/30 second.

| Trial | Mean fps | Low 5 s | Late / total | Fleet late / total | Interval ms | Game CPU ms | FIFO wait ms | Submit ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| scan | 28.56 | 21.23 | 3,040 / 5,721 | 238 / 239 | 45.04 | 34.26 | 7.63 | 21.42 |
| registers | 29.31 | 20.56 | 2,859 / 5,792 | 320 / 321 | 45.86 | 35.60 | 7.04 | 21.85 |

**scan** grouped 35,651,585 five-byte commands into 6,449,998 runs on the game thread. Of those runs, 5,286,105 contained more than one command. It stops at incomplete data, a different command size, a copy or a synchronization marker. Host and emulated ARM64 checks agreed with the scalar reader for 820,897 inputs each.

**registers** ran separately on the graphics worker. It forwarded 32,505,858 register writes in 5,777,092 runs, including 1,086,374 single writes. It preserved write order and updated the register mask and texture state for every write. Special commands took the existing path. Host and emulated ARM64 checks each matched 786,432 state transitions.

Command totals include loading and stop at the last complete sample. Across the two flights, **558 of 560 fleet frames missed the 30 fps deadline**. The game thread alone used more than 33.33 ms of CPU in 406 fleet frames. The drawing part alone exceeded that threshold in 304. These counts overlap. The game still waits for queued work before reusing memory. Run `python docs/check_renderer.py` to verify the [frame times](docs/renderer-gaps.csv) and [thread measurements](docs/endor-threads.csv).

#### How long do the frame drops last?

The longest continuous stretch of late frames lasted **19.916 s (456 frames)** in `scan` and **17.078 s (373 frames)** in `registers`. On the unchanged `player468` it lasted 16.551 s (390 frames). These stretches include every frame between the first and last missed deadline in a row. A single on-time frame or a break in player control ends the stretch.

Run `python docs/check_pacing.py player468 scan registers` to find the longest late and on-time stretches in each flight. The [checker](docs/check_pacing.py) uses integer nanoseconds for the deadline. It accepts `--fps 60` for the higher target. For Halo 2, download the [Cairo frame data](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/docs/renderer-gaps.csv) as `cairo-gaps.csv` and run `python docs/check_pacing.py --csv cairo-gaps.csv selector rgba overlap_idle overlap_idle_repeat`. Run `python docs/test_pacing.py` to verify the boundary cases and published totals.

### How much CPU time does Rogue Squadron II use at Endor?

We timed four more flights at 416×312 on the same CubeXX. Each started with 468 cached graphics programs and the same controller inputs. **All four still dip below 30 fps.** Mean fps, the five-second low and the late count cover the full flight under player control. The fleet columns cover individual frames with at least 8,000 game draw calls.

| Trial | Mean fps | Low 5 s | Late / total | Fleet frames | Interval ms | Game CPU ms | FIFO wait ms | Submit ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| timed | 29.49 | 21.24 | 2,883 / 5,924 | 294 | 45.01 | 34.63 | 7.20 | 21.25 |
| combined | 28.83 | 21.08 | 3,107 / 5,866 | 313 | 45.51 | 34.66 | 7.72 | 21.46 |
| planes | 29.93 | 21.39 | 2,659 / 6,113 | 264 | 45.72 | 35.07 | 7.68 | 20.50 |
| queue | 29.34 | 21.54 | 2,820 / 5,771 | 250 | 44.68 | 34.06 | 7.33 | 21.26 |

**timed** adds clocks to the current player. **combined** compiles 13 frequently sampled game modules together at a higher optimization level. **planes** starts from the timed build and defers perspective division while every vertex lies outside a common clipping plane. If the next group crosses the plane, it rechecks the whole draw. Across 28,573,696 checks through the last counter report, including menus, 6,980,732 avoided the extra work and 152,788 required a second pass. The visibility decisions and fallbacks matched the previous code on 2,036,000 synthetic inputs.

**queue** lets the game thread publish up to four graphics packets together. It publishes immediately after 512 bytes, before a wait for space and when the game needs the queue to drain. The last complete counter sample recorded 1,040,844 publications for 2,097,152 packets, including synchronization markers and time outside the flight. This cut updates to the shared queue position by 50.4%. The test preserved order across two million records in a small queue on the host and another 240,000 under emulated ARM64.

The game thread alone used more than the 33.33 ms frame budget on average in the fleet sample. Of 1,121 fleet intervals across the four flights, 1,118 exceeded the budget. We kept the current player build.

Game CPU measures the time the game thread ran between consecutive frame completions. FIFO wait measures elapsed time waiting for the graphics command queue. Submission runs on another thread. These numbers overlap and cannot be added. Flights can differ in draw count, shader compilation and timing, so small changes in one flight need another run.

Run `python docs/check_renderer.py` to recalculate the table and the slowest five seconds from the [thread measurements](docs/endor-threads.csv) and [frame intervals](docs/renderer-gaps.csv). The earlier [fleet comparison](#what-slows-down-the-endor-fleet-battle) groups frames by the average draw count of a whole report.

### Did seven more cached programs help Rogue Squadron II?

The unchanged player started an Endor flight with **475 cached graphics programs**. It averaged **29.35 fps** in 205.29 seconds under control. The slowest five seconds averaged **15.27 fps**. The busiest complete reports, each with at least 8,000 game draws per frame, measured 22.5, 22.8 fps.

The [frame intervals](docs/renderer-gaps.csv) and [load reports](docs/renderer-load.csv) label this test `player475`. It used the same settings, controls and executable as `player468`. Seven unique entries collected on this handheld increased the cache by 78,956 bytes. Late in the flight a new shader took 765.6 ms to compile. The adjacent graphics submission took 1,468.99 ms. These timings can overlap. The last printed counter reported one compile. The saved cache contained two additional programs. P95 was 46.84 ms, P99 was 60.00 ms and the longest interval was 1571.06 ms. 3,006 of 6,025 intervals exceeded 1/30 second.

The earlier queue trial recorded an 845.9 ms shader compilation and a 1,039.61 ms frame interval. The cache can only cover programs the device has seen before. Battle load and flight paths vary between trials. The 30 fps floor is still open.

### What slows down the Endor fleet battle?

The same **Rogue Squadron II** player with two extra cached shaders averaged **30.38 fps** over 205 seconds of Endor flight at 416×312. It compiled no new programs during this run. The slowest five seconds averaged **21.71 fps**. The two busiest fleet reports averaged **22.8 and 22.3 fps**. The player still drops below 30 fps in combat.

In **Rogue Squadron II** at 416×312, a worker prepared texture updates while the graphics thread submitted draws. Two Endor flights with the same build averaged **30.31 and 29.86 fps**. The slowest five seconds averaged **22.07 and 20.39 fps**. The busiest fleet sections still fall below 30 fps.

| Build | Seconds | Mean fps | Low 5 s | P95 ms | P99 ms | Max ms | Late at 30 fps |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| reference | 206.12 | 28.39 | 20.87 | 48.85 | 91.34 | 209.52 | 2782 / 5852 |
| larger_cache | 208.15 | 28.53 | 20.46 | 48.46 | 85.25 | 211.00 | 2881 / 5939 |
| worker | 205.19 | 28.70 | 16.16 | 48.97 | 86.72 | 931.13 | 2652 / 5889 |
| direct | 200.82 | 29.10 | 20.91 | 47.79 | 87.09 | 228.38 | 2754 / 5843 |
| exchange | 192.06 | 28.02 | 21.05 | 47.92 | 87.39 | 222.02 | 3007 / 5381 |
| pooled | 207.50 | 29.01 | 8.18 | 47.13 | 89.44 | 1991.55 | 2653 / 6020 |
| partial | 198.22 | 26.99 | 18.62 | 50.73 | 82.69 | 818.76 | 3190 / 5351 |
| distance | 197.82 | 27.79 | 20.11 | 49.23 | 86.14 | 218.38 | 2998 / 5498 |
| packed | 197.72 | 27.58 | 20.24 | 49.49 | 80.63 | 1250.37 | 3053 / 5454 |
| split | 204.64 | 28.87 | 20.18 | 48.32 | 81.41 | 224.66 | 2766 / 5908 |
| joined | 205.98 | 29.06 | 20.03 | 48.72 | 89.43 | 124.05 | 2774 / 5986 |
| expanded | 205.62 | 29.44 | 21.42 | 46.13 | 89.36 | 209.74 | 2832 / 6054 |
| triple | 201.36 | 28.14 | 18.70 | 48.15 | 54.92 | 455.84 | 3108 / 5666 |
| bounds | 194.49 | 29.68 | 22.56 | 44.87 | 61.94 | 879.76 | 2843 / 5772 |
| warmed | 209.34 | 29.38 | 20.59 | 47.58 | 54.02 | 75.98 | 3038 / 6150 |
| texture | 208.10 | 27.02 | 17.56 | 80.85 | 98.94 | 331.26 | 2939 / 5623 |
| player | 200.96 | 29.47 | 20.56 | 47.35 | 56.80 | 237.33 | 2827 / 5923 |
| short | 204.01 | 28.80 | 21.31 | 47.41 | 66.60 | 238.85 | 3137 / 5875 |
| parallel | 204.99 | 30.31 | 22.07 | 46.98 | 60.14 | 209.52 | 2706 / 6213 |
| repeat | 204.91 | 29.86 | 20.39 | 47.69 | 58.69 | 208.29 | 2597 / 6119 |
| third | 206.53 | 30.33 | 20.65 | 47.18 | 52.58 | 211.55 | 2568 / 6264 |
| stereo | 211.04 | 29.85 | 20.24 | 48.94 | 60.85 | 227.73 | 2789 / 6300 |
| packets | 211.47 | 30.10 | 21.65 | 47.36 | 58.49 | 237.72 | 2854 / 6366 |
| decode | 205.71 | 29.16 | 20.91 | 48.20 | 64.81 | 1074.97 | 2859 / 5999 |
| warm | 206.04 | 29.54 | 18.39 | 47.84 | 60.73 | 814.63 | 2803 / 6087 |
| player468 | 205.20 | 30.38 | 21.71 | 47.12 | 56.13 | 203.73 | 2614 / 6234 |

The reference flight also appears in the earlier resolution comparison. All flights used Knulli, audio and a cache of 774 pipelines. The first three used 458 stored graphics programs. The later runs used 460, including two encountered on the worker run.

- **larger_cache** tracks up to 384 rows of data per upload instead of 256. **worker** prepares row updates on another CPU core.
- **direct** uses the larger cache and sends matching triangle strips to the driver without expanding them. **exchange** also swaps the buffers used for row history.
- **pooled** adds bounded reuse of geometry buffers to exchange. One gap lasted 1.99 seconds, with 1.83 seconds in graphics submission. We excluded a separate larger trial after the memory guard stopped it during startup.
- **partial** uses direct submission and keeps the visible triangles of partially clipped strips and fans. **distance** also reduces detail in small projected groups of at least twelve vertices. This can change distant geometry.
- **packed** stores shorter triangle strips alongside the original data. Its longest pause was 1.25 seconds, including 1.19 seconds submitting graphics work.
- **split** skips an unchanged block between two texture updates. In the two heaviest reports, uploads averaged 5.80 ms per frame, close to the 5.89 ms in three comparable reports for direct submission.
- **joined** connects the shorter strips using repeated vertices to avoid graphics state changes. **expanded** separately checks whether a whole group of lines or points lies outside the camera view, allowing for their onscreen width.
- **triple** runs the same executable as **direct** with three sets of graphics buffers in rotation instead of two. The driver compiled three more programs during this run. One compilation report came 26 ms before the end of the longest pause. The logs cannot isolate how much of that pause came from compilation.
- **bounds** builds on **expanded** and tells the graphics driver the lowest and highest vertex indices used by each eligible large draw. In samples from reports with at least 8,000 draws per frame, submission time fell from 32.17 ms in **expanded** to 22.24 ms. Total time fell from 45.06 to 43.00 ms. The longest pause coincided with a new shader program.
- **warmed** repeats **triple** with 463 programs in the shader cache. The driver compiled no new programs. The longest interval fell from 455.84 to 75.98 ms and the reports recorded no audio gaps.
- **texture** sends selected integer textures directly through the graphics context to avoid one copy. This run averaged 27.02 fps and recorded 31 audio gaps and nine dropped blocks.
- **player** repeats **bounds** with 466 cached programs. The player build averaged 29.47 fps over 200.96 seconds of flight. Its slowest five seconds averaged 20.56 fps. Three dense fleet reports ranged from 22.6 to 23.7 fps.
- **short** also supplies index ranges for small triangle draws. The five-second low rose to 21.31 fps, while the mean fell to 28.80 fps. Each row covers one flight, so small differences need a repeat test.
- **parallel** uses the same visibility tests, draw calls and 466 cached programs as **player**. A worker compares the vertex and attribute textures while the render thread submits work. It only uploads changed rows and keeps the frame data until both tasks finish.
- **repeat** uses the same executable and settings. The two flights averaged 30.31 and 29.86 fps. The slowest five seconds averaged 22.07 and 20.39 fps. The busiest fleet reports still fell below 30 fps.
- **third** rotates three graphics buffers with the same worker. The mean reached 30.33 fps. The two busiest reports averaged 21.8 and 22.1 fps. The third buffer did not improve the fleet battle in this test.
- **stereo** converts existing stereo samples and tracks the peak in one pass. The PC and emulated ARM checks matched all 8,262,643 samples and peak readings. The flight averaged 29.85 fps with a five-second low of 20.24 fps.
- **packets** keeps the original audio path. The game thread copies short graphics commands directly into its queue. The ordering test passed two million records. The flight averaged 30.10 fps with a five-second low of 21.65 fps. Both experiments use the two-buffer **parallel** settings. Both keep the same resolution, effects and visibility tests.
- **decode** starts from **parallel** and combines the graphics command length check with its state update. The PC and emulated ARM tests each matched the original decoder on 190,464 input sequences, including truncated commands and synchronization events. The flight averaged 29.16 fps. Reports with at least 8,000 game draws per frame ranged from 22.5 to 23.1 fps. One new shader program took 872 ms to compile during the longest pause, 1,074.97 ms.
- **warm** repeats **decode** with the same executable, route and inputs. Its cache retains all 466 previous programs and adds the one compiled in that flight. This run averaged 29.54 fps with a five-second low of 18.39 fps and a longest interval of 814.63 ms. The driver compiled a different program in 528.5 ms. The resulting cache contained all 467 original entries and that new one. The extra entry from the previous flight did not prevent another pause.
- **player468** uses the same player executable and inputs as **player**, adding the two shader programs found in **decode** and **warm**. It started with 468 cached programs and recorded 0 new shader compilations. The flight averaged 30.38 fps, with a five-second low of 21.71 fps and a longest interval of 203.73 ms. Fleet density varies across flights.

In reports with at least 8,000 game draws per frame, the worker reduced average upload time from 6.10 ms in **player** to 5.07 and 5.02 ms. The gap between finishing the previous frame and reaching the end of recording the next frame grew from 11.73 ms to 12.55 and 14.16 ms. The full frame intervals averaged 43.35, 43.65 and 44.44 ms respectively. We excluded the first and last quarter second of each five-second report to align the clocks. These samples cover 308, 203 and 200 frame intervals. A third buffer gave 45.73 ms across 194 intervals using the same rule.

The game thread also needs attention. In one scheduler sample per flight with at least 99% of its duration inside the busy fleet reports, the game thread used 34.41 and 34.19 ms of CPU time per frame in **parallel** and **repeat**. The render thread used 29.62 and 28.76 ms. Those threads run concurrently, so their times overlap. The 30 fps budget is 33.33 ms.

#### Frame times in the fleet battle

The [stage timings](docs/renderer-stages.csv) split each interval in those busy reports into four consecutive parts. Before upload includes waiting for the next frame and the last preparation steps. Submission includes driver calls. Display ends when the presentation call returns. These are elapsed times, so they include waiting. Each row below gives means in milliseconds. The last column counts whole frames longer than 1/30 second.

| Build | Before upload | Upload | Submit | Display | Total | Late frames |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| player | 12.58 | 6.10 | 21.66 | 3.00 | 43.35 | 303/308 |
| parallel | 13.92 | 5.07 | 21.69 | 2.97 | 43.65 | 199/203 |
| repeat | 15.48 | 5.02 | 20.89 | 3.05 | 44.44 | 199/200 |
| third | 15.56 | 5.26 | 21.98 | 2.94 | 45.73 | 193/194 |
| stereo | 19.23 | 4.14 | 19.09 | 2.68 | 45.15 | 393/394 |
| packets | 16.46 | 4.50 | 20.96 | 2.87 | 44.79 | 296/299 |
| decode | 13.85 | 5.11 | 21.88 | 2.91 | 43.75 | 200/204 |
| warm | 15.05 | 5.18 | 20.88 | 3.13 | 44.23 | 200/201 |
| player468 | 13.59 | 6.10 | 21.85 | 2.82 | 44.36 | 198/201 |

The two runs of **parallel** missed the deadline on 398 of 403 busy frames. Both copy experiments still fall below 30 fps in combat. The next test should measure which work holds up the next frame before it can reach the graphics driver. Flight paths and scene density vary between runs.

Run `python docs/check_renderer.py` to match each row to the recorded frame, sum its four durations and check that each busy report has data.

#### How much time does each stage take in the slowest five seconds?

The two flights with the same player missed the 33.33 ms deadline on **every frame** in their slowest five seconds. With 468 programs cached, the gap before the game reached the end of recording the next frame averaged **19.68 ms**. The submission callback averaged **18.71 ms**. Those two parts alone total **38.39 ms**. This makes both the game thread and graphics submission worth profiling further.

| Player cache | Segment | Intervals | Late | Previous tail | Recording gap | Dispatch | Upload | Submit | Display | Total |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 466 programs | 3 | 123–225 | 103/103 | 0.07 | 18.45 | 1.07 | 4.15 | 21.92 | 2.98 | 48.64 |
| 468 programs | 3 | 1–109 | 109/109 | 0.08 | 19.68 | 0.96 | 3.50 | 18.71 | 3.14 | 46.06 |

Each row gives mean milliseconds per frame. The previous tail runs from the last display return to the end of that frame's presentation loop. The recording gap runs from there until the game calls `end_recording()`, or zero if the game reached it earlier. Dispatch covers the remaining time before upload begins. The last three columns of work use the same boundaries as the fleet table above. These elapsed times include waiting. The recording gap cannot tell us how much CPU time the game thread used.

The [individual frame timings](docs/renderer-lows.csv) cover the lowest rolling window of each flight, which can fall outside the busiest fleet reports. Run `python docs/check_renderer.py` to find those windows independently in the full interval series, check all 212 frames and sum the six durations. The two samples cover different parts of the flight, so they cannot establish a speedup from the extra shaders.

#### Fleet density and sound

These [complete game reports](docs/renderer-load.csv) usually cover five seconds. They exclude partial reports at the ends of control segments. One worker report covers six seconds. The five-second lows above use the individual frame intervals so they can include slowdowns that cross report boundaries.

| Build | Reports | Reports at 8,000+ draws per frame (fps) | Audio gaps | Dropped blocks |
| --- | ---: | --- | ---: | ---: |
| reference | 38 | 21.9, 21.4, 22.0 | 2 | 0 |
| larger_cache | 36 | 21.8, 21.1 | 1 | 0 |
| worker | 36 | 21.5, 20.9 | 3 | 0 |
| direct | 37 | 22.2, 21.6, 22.3 | 3 | 0 |
| exchange | 34 | 22.5, 21.7, 22.0 | 3 | 0 |
| pooled | 39 | 21.8, 22.1 | 5 | 0 |
| partial | 36 | 21.0, 20.5 | 3 | 0 |
| distance | 34 | 21.6, 20.9 | 1 | 0 |
| packed | 35 | 21.8, 21.3 | 5 | 0 |
| split | 36 | 21.5, 21.1 | 1 | 0 |
| joined | 36 | 21.9, 21.5 | 0 | 0 |
| expanded | 38 | 22.9, 21.6, 22.4 | 2 | 0 |
| triple | 36 | 21.8, 21.9 | 3 | 0 |
| bounds | 34 | 23.7, 22.7 | 4 | 0 |
| warmed | 37 | 21.8, 22.1 | 0 | 0 |
| texture | 38 | 22.6, 22.5 | 31 | 9 |
| player | 34 | 23.7, 22.6, 22.8 | 3 | 0 |
| short | 37 | 23.5, 22.5 | 4 | 1 |
| parallel | 36 | 23.3, 22.4 | 2 | 0 |
| repeat | 35 | 22.7, 22.3 | 2 | 0 |
| third | 35 | 21.8, 22.1 | 1 | 0 |
| stereo | 38 | 23.0, 22.2, 22.4, 20.8 | 3 | 0 |
| packets | 39 | 22.4, 22.4, 22.1 | 3 | 0 |
| decode | 36 | 23.1, 22.5 | 3 | 0 |
| warm | 37 | 22.7, 22.5 | 5 | 0 |
| player468 | 37 | 22.8, 22.3 | 1 | 0 |

We measured the time between returns from the main display call. A late interval exceeds 1/30 second. The five-second low uses each possible start and the first return at least five seconds later within the same control segment. P95 and P99 use nearest ranks. The results describe delivery to the display system. A camera would be needed to measure the panel directly.

The [summary](docs/renderer-results.csv) and [individual frame intervals](docs/renderer-gaps.csv) come with a [Python verifier](docs/check_renderer.py). Run `python docs/check_renderer.py` from the repository root to reproduce the table without a game build. Each configuration has one run on one RG CubeXX. Enemy activity, loading and time under control vary between runs.

### Rogue Squadron II

**Battle of Endor** is a heavier test than the Death Star Attack opening. We verified level 9, player control and the fleet battle on an RG CubeXX. Both flights used the same program, scripted controller inputs, reduced resolution and distant detail. The second flight reused the first flight's OpenGL program cache. No change to those graphics settings was needed.

| Starting cache | Control time | Mean fps | Lowest rolling 5 s | Longest frame gap | Gaps over 50 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Earlier missions | 177.3 s | 23.29 | 4.77 fps | 3,039 ms | 187 |
| Includes Endor | 198.2 s | 25.73 | 15.66 fps | 790 ms | 199 |

The [flight data](docs/endor.csv) contains 9,229 intervals between successful presentations, measured in nanoseconds. Flight 1 has three continuous segments and flight 2 has four. Keep each segment separate when calculating the lowest rolling rate.

Each flight had three complete reports with at least 8,000 game draw calls per frame. Those fleet scenes ran at **13.0–19.4 fps** on the first visit and **17.6–20.9 fps** on the repeat.

The game compiled 125 programs on the first visit and 15 on the return visit, including menus and cinematics. In complete performance reports during flight, audio had 33 gaps and 7 dropped blocks on the first visit, then 32 gaps and no dropped blocks. The worst stalls were shorter with the extra cache. Scene complexity varied and both flights fell short of sustained 30 fps.

The table uses time between completed frame presentations while the player had control. We exclude cutscenes and never count across a break in control. For each starting frame, we take the first ending frame at least five seconds later. The slowest such interval can fall between two of the game's regular reports. This matters when comparing the table with the earlier five-second reports below.

#### What helps during the Endor battle?

We repeated Endor with sound on and measured only intervals with flight control. The first two tests started with 420 cached graphics programs. The last three started with the same expanded cache of 452. All five used the same controller script. The flight paths and encounters varied, so treat small differences as provisional.

| Experiment | Internal size | Control time | Mean fps | Lowest rolling 5 s | Longest gap | Fleet reports at 8,000+ draws/frame |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Repeat from the table above | 416×312 | 198.17 s | 25.73 | 15.66 | 790 ms | 17.6–20.9 fps |
| Smaller frame | 320×240 | 195.19 s | 26.48 | 0.57 | 4,896 ms | 16.5–20.3 fps |
| Expanded cache | 416×312 | 206.91 s | 25.86 | 14.55 | 1,081 ms | 16.5–20.0 fps |
| Less peripheral detail under load | 416×312 | 200.79 s | 25.96 | 16.38 | 726 ms | 16.5–21.2 fps |
| Upload only changed row ranges | 416×312 | 194.40 s | 26.43 | 16.28 | 909 ms | 17.9–19.6 fps |

The row test compared both ends of each texture with its previous contents and sent the range between the first and last changed rows. Over complete counter intervals in flight it avoided sending 48% of vertex rows and 31% of attribute rows. The two streams use separate counters. Sampled texture updates averaged 3.68 ms per frame, down from 5.79 ms in the expanded-cache run. The comparison itself took CPU time. This result keeps the original image size and detail settings, and still falls short of steady 30 fps in fleet combat.

#### Can we reduce the long pauses in Endor?

A profiling run reported zero new OpenGL program compilations. Even so, 413 of 569 render-worker CPU samples during submissions lasting at least 150 ms landed in Tint, the shader translator. The engine keeps separate pipeline and shader databases. We tried preparing pipelines before flight, then reusing both databases from a completed battle.

| Starting state at 416×312 | Preparation | Control time | Mean fps | Lowest rolling 5 s | Longest gap | Fleet reports at 8,000+ draws/frame |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Earlier missions | 469 pipelines in 3.0 s | 202.79 s | 26.96 | 13.73 | 748 ms | 16.9–20.9 fps |
| Includes Endor | 774 pipelines in 5.0 s | 194.15 s | 29.79 | 21.46 | 219 ms | 21.4 fps |
| Includes Endor and six more OpenGL programs | 774 pipelines in 4.4 s | 206.12 s | 28.39 | 20.87 | 210 ms | 21.4–22.0 fps |

The first two flights used the same build with changed-row uploads, the same 452 OpenGL programs and the same detail settings. The second flight had one complete report above the fleet threshold, down from three. Its average came close to 30 fps, but 2,192 of 5,784 frames took longer than 33.33 ms.

The third run reused the second run's starting databases and added six verified OpenGL program records. The engine reported zero new OpenGL compilations and no draws skipped for missing programs. In the three busiest reports, submitting graphics work alone used **36.71 ms of CPU time per frame**. That exceeds the 33.33 ms budget for 30 fps before uploads or display. This sample covers 290 complete frame intervals in the central 4.5 seconds of each five-second report. Both runs with Endor data had two audio gaps and zero dropped blocks in complete reports.

#### Does reducing resolution help after the shaders are ready?

**Battle of Endor averaged 30.49 fps at 320×240, with a low of 20.86 fps over five seconds.** The lower resolution helped most during lighter flight. It did little for the slowest part of the fleet battle.

We repeated the last test above with the same executable, controller input, 774-pipeline databases, 458 OpenGL program records, sound and detail settings. Each run prepared pipelines in 4.4 seconds. Both reported zero new OpenGL compilations. We changed the internal size for the whole run. The encounters varied with game timing.

| Internal size | Control time | Mean fps | Lowest rolling 5 s | Longest gap | Frames over 50 ms | Reports at 8,000+ draws/frame |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 416×312 | 206.12 s | 28.39 | 20.87 | 210 ms | 237 of 5,852 | 21.9, 21.4, 22.0 fps |
| 320×240 | 203.89 s | 30.49 | 20.86 | 94 ms | 68 of 6,217 | 21.8, 22.0 fps |

In the smaller frame test, 2,578 intervals exceeded the 33.33 ms budget. All 37 complete flight reports recorded zero audio gaps and zero dropped blocks. During the two densest reports, graphics submission still used 36.25 ms of CPU time per frame across 195 intervals measured as above. Distant ships and the HUD looked softer. A fixed lower resolution remains a test option. The default is unchanged.

The [321 complete performance reports](docs/endor-load.csv) list draw counts, frame rates and audio interruptions in table order. We calculated the totals and rolling lows from [49,291 individual frame intervals](docs/endor-gaps.csv). To reproduce a run, divide the interval count by the sum of elapsed nanoseconds, then multiply by one billion. For each rolling measurement, stop at the first frame at least five seconds after the start. Never join two segments across a break in control.

#### Does the ordinary mission menu work?

The same texture change in a build without the Endor mission override opened Death Star Attack. Controlled flight averaged **31.27 fps** in 155.09 seconds. The slowest rolling five seconds averaged **22.94 fps**. All 24 complete performance reports showed zero audio gaps or dropped blocks. An earlier run with pipeline preparation averaged 32.37 fps in 125.35 seconds and had a five-second low of 27.08. The flights cover different encounters.

### Halo 2 on the RG CubeXX

The ARM build reached the Delta Halo landing on Normal. A packed animation field triggered an alignment fault. The revised animation code passed 65,536 isolated ARM checks and the handheld completed the landing test.

Four encounters facing troops on the Delta Halo shoreline averaged **15.37 fps** over 48.13 seconds. The slowest rolling five seconds averaged **13.76 fps**. We excluded the approach and checkpoint reloads. The opening stretch of the Metropolis bridge averaged **23.08 fps** on foot over 86.06 seconds. The Scorpion run averaged **17.25 fps** over 176.81 seconds. Driving to the barricade averaged **12.19 fps** and firing from there averaged **18.68 fps**. See the [Halo 2 measurements](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/BENCHMARKS.md) for the mission tests and the separate Cairo Station checkpoint series.

#### Faster pixel transfers on the bridge

During the tank approach, one CPU worker spent most of its sampled time calculating pixel addresses and moving rows. A new ARM NEON routine converts 4×4 pixel blocks. At 480×360 with sound, the same stretch rose from **11.40 fps to 14.88 and 16.79 fps** on two runs. The corresponding five-second lows improved from 10.44 to 13.19 and 15.56 fps. Including the longer fight at the barricade, the two full runs averaged 20.19 and 19.74 fps. Neither held 30 fps.

Reducing the internal resolution to 320×240 reached only 11.77 fps on that approach. A different experiment saved 10.5 MiB of vertex storage but turned road surfaces black, so we rejected it. See the [bridge comparisons](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/BENCHMARKS.md#does-lowering-resolution-help-on-the-bridge) and [standalone conversion test](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/TESTING.md#check-the-arm-pixel-conversion-without-game-files).

In a follow-up test the renderer kept a 512×256 surface on the GPU until the CPU needed its contents. In the first 3,072 uses the CPU never needed to read or change those pixels. That run reached **17.11 fps** on the approach and **21.41 fps** over the full tank fight. The five-second lows were 14.92 and 14.31 fps respectively.

Spreading scheduled texture checks across frames brought the approach to **17.87 fps**, with a five-second low of **15.18**. The [render thread's recurring spike](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/BENCHMARKS.md#what-caused-the-slowdown-every-32-frames) fell from 56.93 to 39.71 ms. The second tank got past the barricade, so the full drives cover different fighting. The second full drive averaged 20.42 fps, with a five-second low of 12.73. These changes are still experimental.

## 2026-12-23

### Death Star Attack

An earlier Star Wars Rogue Squadron II: Rogue Leader test averaged
**32.83 fps** over two minutes of controlled flight in Death Star Attack.
Twenty of 24 five-second intervals reached 30 fps. The low was **27.7 fps**.
The game clock ran at 99.4% over 80.07 seconds of timing data. One audio
gap occurred during flight. This build groups visibility checks for
triangle strips and fans. All 55,287 sampled checks agreed with the
reference. Reusing upload buffers as well gave 31.00 fps with no gaps
during controlled flight. Both tests used the 100 ms sound queue.

Death Star Attack averaged **31.56 fps** over 110 seconds of controlled
flight with the 100 ms audio queue. The slowest five seconds averaged
**28.5 fps**. That run recorded no audio gaps.

The first two runs used 65% resolution per axis, 30% terrain distance, an
eight-pixel detail threshold and an 80 ms audio queue. These settings reduce
distant detail and can add sound latency. The clock column uses the portions
with game time measurements.

| Run | Flight time | Mean fps | Five-second range | Windows at or above 30 fps | Clock speed | Audio gaps |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Flight | 125 s | 30.30 | 26.6–33.1 | 16 of 25 | 95.9% | 0 |
| Flight with graphics timing | 95 s | 30.48 | 27.3–35.6 | 10 of 19 | 96.0% | 1 |
| Three buffer sets | 130 s | 29.10 | 24.3–36.8 | 8 of 26 | 92.6% | 1 |
| Framebuffer reuse | 90 s | 31.23 | 28.1–34.7 | 12 of 18 | 97.6% | 2 |
| Default scheduling, CPU sampling off | 125 s | 29.72 | 24.2–33.5 | 14 of 25 | 94.6% | 2 |
| Reuse within a draw group | 115 s | 30.31 | 26.5–33.3 | 12 of 23 | 96.5% | 3 |
| Reuse across groups in a pass | 110 s | 30.94 | 27.5–33.2 | 15 of 22 | 99.1% | 0 |
| Mapped texture uploads | 95 s | 30.31 | 27.2–33.9 | 9 of 19 | 94.9% | 0 |
| Framebuffer reuse with revised timers | 115 s | 30.44 | 23.8–33.4 | 15 of 23 | 96.9% | 3 |
| Paired arithmetic | 125 s | 30.19 | 23.9–35.6 | 10 of 25 | 95.1% | 0 |
| GX command sizing | 90 s | 31.08 | 27.7–36.6 | 11 of 18 | 97.9% | 1 |
| GX command sizing and 100 ms audio queue | 110 s | 31.56 | 28.5–35.6 | 15 of 22 | 99.4% | 0 |
| Combined graphics changes with 80 ms audio queue | 125 s | 30.19 | 26.1–34.8 | 16 of 25 | 96.3% | 0 |
| Combined graphics changes plus material reuse | 85 s | 30.35 | 27.4–36.3 | 8 of 17 | 95.8% | 2 |
| Skip unneeded resets after display copy | 115 s | 31.39 | 25.0–35.0 | 20 of 23 | 100.4% | 1 |
| Sparse projection and shared clipping tests | 120 s | 30.95 | 20.5–36.5 | 16 of 24 | 97.7% | 4 |
| Short copies in the graphics code | 105 s | 31.46 | 23.9–36.1 | 17 of 21 | 98.3% | 2 |
| 100 ms queue with CPU sampling off | 115 s | 30.64 | 25.5–33.6 | 14 of 23 | 97.0% | 0 |
| Mapped uploads with 100 ms queue | 130 s | 29.53 | 23.0–38.2 | 8 of 26 | 94.3% | 0 |
| Block audio decoding | 115 s | 30.43 | 23.2–34.7 | 12 of 23 | 96.1% | 0 |
| Block audio and four-wide projection | 100 s | 31.39 | 25.2–35.2 | 14 of 20 | 97.8% | 1 |
| Post-copy reset and block audio decoding | 110 s | 31.15 | 27.7–35.8 | 14 of 22 | 96.7% | 0 |
| Depth discard after the last use | 125 s | 30.61 | 25.5–35.9 | 10 of 25 | 95.9% | 0 |
| Depth discard with sparse projection | 110 s | 32.45 | 24.3–36.4 | 20 of 22 | 100.0% | 1 |
| Same projection with reusable upload buffers | 125 s | 31.60 | 28.1–35.8 | 20 of 25 | 100.2% | 1 |
| Grouped checks for triangle strips and fans | 120 s | 32.83 | 27.7–36.8 | 20 of 24 | 99.4% | 1 |
| Same checks with reusable upload buffers | 125 s | 31.00 | 25.1–36.0 | 17 of 25 | 98.6% | 0 |
| Paired audio decoding with four-wide projection | 135 s | 30.32 | 26.8–36.2 | 12 of 27 | 96.2% | 0 |
| Paired audio decoding with fewer resets | 85 s | 30.99 | 26.5–35.7 | 11 of 17 | 95.8% | 0 |
| Paired audio decoding with depth discard and sparse projection | 105 s | 31.36 | 28.1–35.1 | 15 of 21 | 98.7% | 2 |
| Repeat of depth discard with sparse projection | 120 s | 29.35 | 25.4–34.3 | 10 of 24 | 94.7% | 0 |
| Grouped triangle checks and paired audio decoding | 125 s | 28.76 | 25.3–36.2 | 6 of 25 | 92.4% | 0 |
| Wake the command processor on queue drain | 135 s | 29.22 | 22.7–34.5 | 7 of 27 | 92.9% | 0 |
| Cache vertex attribute layouts | 125 s | 28.73 | 25.5–34.6 | 7 of 25 | 93.4% | 0 |
| Queue drain wakeup and cached vertex layouts | 130 s | 28.70 | 23.4–34.9 | 7 of 26 | 92.4% | 3 |
| Frequently used functions grouped by flight profile | 135 s | 29.31 | 26.7–35.0 | 8 of 27 | 93.7% | 0 |
| Swapped graphics command worker cores | 125 s | 29.02 | 25.2–35.3 | 9 of 25 | 92.2% | 0 |
| Repeat of the 32.83 fps build with full texture checks | 140 s | 28.87 | 25.0–34.9 | 8 of 28 | 92.1% | 1 |
| Combined depth and stencil cleanup | 120 s | 29.06 | 25.1–34.8 | 8 of 24 | 92.1% | 0 |
| Reuse texture upload buffers | 120 s | 28.77 | 25.7–35.9 | 5 of 24 | 93.2% | 0 |
| Group graphics queue notifications | 135 s | 29.58 | 26.0–34.1 | 9 of 27 | 94.2% | 0 |
| Separate the draw decoder from its caller | 130 s | 29.33 | 23.5–34.7 | 9 of 26 | 93.7% | 0 |
| Share CPU time between graphics workers | 130 s | 29.25 | 26.0–35.1 | 9 of 26 | 93.4% | 0 |
| Separate draw decoding and scan vertex indices together | 140 s | 29.36 | 25.7–35.2 | 9 of 28 | 92.3% | 0 |
| Wait longer for large graphics command batches | 135 s | 29.49 | 25.9–35.0 | 10 of 27 | 94.4% | 0 |
| Report completed graphics work in batches | 125 s | 28.96 | 24.0–34.7 | 8 of 25 | 93.2% | 0 |
| Scan paired vertex index ranges with ARM NEON | 120 s | 29.87 | 26.6–35.5 | 11 of 24 | 94.5% | 0 |
| Delay detaching framebuffer textures | 105 s | 30.07 | 26.4–33.1 | 9 of 21 | 96.3% | 0 |
| Combine texture stage selection, register writes and visibility checks | 140 s | 29.35 | 25.7–35.2 | 9 of 28 | 94.0% | 0 |
| Record CPU activity during the full texture checks | 135 s | 29.35 | 26.0–34.3 | 8 of 27 | 93.2% | 0 |
| Repeat the visibility and register build with texture tracking | 115 s | 31.76 | 26.0–36.5 | 16 of 23 | 99.5% | 0 |
| Record CPU activity with tracking restored | 115 s | 31.53 | 27.7–35.8 | 16 of 23 | 99.4% | 0 |
| Reuse attribute layouts and scan vertex indices together | 130 s | 30.97 | 24.5–37.2 | 15 of 26 | 96.2% | 1 |
| Delay the projected size check until other visibility tests finish | 115 s | 31.95 | 26.2–35.5 | 19 of 23 | 99.6% | 0 |
| Use fixed lengths for common graphics commands | 120 s | 32.35 | 29.6–36.8 | 22 of 24 | 99.7% | 0 |
| Wake the command processor on queue drain with texture tracking | 90 s | 32.39 | 29.0–35.4 | 17 of 18 | 99.7% | 0 |
| Combine queue wakeups with changes to command delivery | 95 s | 31.97 | 27.9–35.3 | 16 of 19 | 97.4% | 0 |
| Combine faster command decoding and cached vertex layouts | 115 s | 33.55 | 28.8–36.3 | 22 of 23 | 101.7% | 0 |
| Combine vertex layout reuse and queue wakeups | 70 s | 31.84 | 28.4–35.6 | 9 of 14 | 99.8% | 1 |
| Read several drawing commands in one pass | 95 s | 32.57 | 28.4–36.0 | 17 of 19 | 101.8% | 0 |
| Limit the game clock adjustment during flight | 130 s | 30.84 | 26.9–35.9 | 17 of 26 | 97.5% | 0 |
| Track changed textures and recheck palettes | 120 s | 30.94 | 26.3–35.5 | 16 of 24 | 98.0% | 0 |
| Combine texture tracking with the new command parser | 110 s | 32.47 | 28.3–35.1 | 20 of 22 | 99.4% | 0 |

#### How often did individual frames take longer than 33.33 ms?

Skipping empty overlays avoided 7,732 of 9,984 overlay passes counted
across one test. Flight averaged 31.87 fps, with no audio gaps and a
five-second low of 29.1 fps. Even so, 891 of 4,195 intervals between
successful frame submissions took more than 1/30 second.

| Death Star Attack test | Timed flight | Mean fps | Low fps | At least 30 fps | Audio gaps | Game clock | Over 1/30 s | 99th percentile |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Reference with per-frame timing | 115 s | 32.14 | 23.4 | 19 of 23 | 1 | 97.51% over 90 s | 753 of 5,054 | 85.1 ms |
| Revised command parser | 115 s | 31.49 | 27.7 | 16 of 23 | 0 | 97.73% over 120 s | 1,053 of 4,984 | 89.6 ms |
| Skip empty overlays | 95 s | 31.87 | 29.1 | 15 of 19 | 0 | 100.80% over 60 s | 891 of 4,195 | 58.7 ms |
| Revised parser and skip empty overlays | 95 s | 32.07 | 29.1 | 17 of 19 | 1 | 99.29% over 70 s | 734 of 4,004 | 77.9 ms |
| Repeat with empty overlays skipped | 125 s | 31.80 | 26.0 | 20 of 25 | 2 | 98.04% over 90 s | 989 of 5,078 | 75.9 ms |
| Draw eligible overlays in the main pass | 80 s | 32.07 | 28.7 | 14 of 16 | 1 | 100.21% over 70 s | 703 of 3,973 | 79.5 ms |
| Update only changed rows in two textures | 115 s | 31.27 | 27.3 | 14 of 23 | 0 | 98.76% over 100 s | 1,367 of 4,856 | 64.2 ms |

The first five measurements use complete five-second stretches of
controlled flight. The clock column uses the available timing samples.
For the last two columns we record the time after each successful
buffer swap. We use consecutive swaps within the same stretch of
player control, including partial stretches, and exclude gaps across
cutscenes. This measures application timing. The screen can refresh
on a different schedule. Flight paths vary between runs.

#### Earlier flight tests

Delaying framebuffer detachment averaged 30.07 fps for 105 seconds.
Only nine of 21 intervals reached 30 fps, and the game clock advanced
at 96.3% of real time. The next flight issued 3,879 draws per frame
against 3,704 in that run and averaged 29.35 fps. Neither flight had
an audio gap during controlled play.

**What happened when texture tracking returned?** The same executable
averaged 29.35 fps with full texture checks and **31.76 fps** after
tracking returned. The game clock went from 94.0% to 99.5% of real time.
The median wait for the graphics worker fell from 4.51 to 1.37 ms per
frame. Tracking skipped 85.4% of the eligible texture bytes during
measured flight. All 19,548 sampled checks agreed with a full comparison.
The second run issued 3,817 draws per frame versus 3,879 in the first.
Seven of its 23 intervals still fell below 30 fps.

With CPU profiling on, the median graphics worker wait changed from
5.11 to 1.31 ms per frame when tracking returned.
The test launcher checks the archived validation log before it enables
tracking. A missing or changed copy keeps full checks active. The
separate player launcher already had tracking enabled.

**Did Rogue Leader hold 30 fps in Death Star Attack?** The two-minute
test with faster command decoding averaged **32.35 fps**. Its two
slowest five-second intervals averaged 29.6 and 29.8 fps. The other
22 reached at least 30 fps. No audio gaps were logged during controlled
flight. The simulation clock ran at 99.7% of real time during the
100 seconds with timing data. The build kept the same resolution and
detail settings. All 19,680 sampled texture checks passed.

The preceding test issued 3,754 draw calls per frame on average, compared
with 3,748 draw calls in this one. The two routes are close in draw
count, but each uses a separate flight. Neither held 30 fps throughout.

Combining faster command decoding with cached vertex layouts averaged
**33.55 fps over 115 seconds**. One of the 23 five-second intervals fell
below 30 fps. The game clock advanced 91.67 seconds during the 90.17
seconds with complete timing samples. That is 1.7% fast. The two-minute
run remains the reference while we check the clock and repeatability.

**Do the RG CubeXX controls work in Rogue Leader?** The development
build used for the two-minute run registered both tested face buttons
and the analog stick. Holding FN and pressing Start returned to the
handheld menu and restored the previous CPU settings. This was an
automated input check during startup. The flight measurements above
come from separate first-mission tests.

**Does Rogue Leader stay above 30 fps in flight?** The two-minute
reference reached 30 fps in 22 of 24 intervals and ran at 99.7% of
real time. Limiting the game clock adjustment kept the clock close
to real time in the faster sections but lost time during dips. Over
100 seconds of complete timing samples it advanced at 97.5% speed.
The slowest five seconds of that flight averaged 26.9 fps. The
two-minute build remains the reference for controls and timing.

**Correction on the repeat flights.** We archived an earlier validation
log to the PC to save space on the handheld. The test launcher still
looked for it on the device. Without that evidence, it checked texture
contents in full. This affected the repeats of both the 32.45 and
32.83 fps builds, along with the later tests through the 29.35 fps
texture and visibility run. The original flights used memory tracking
to skip checks for unchanged textures. Both the tracking setting and
the scene workload varied, so these pairs cannot isolate the cost of
texture checking.

The same executable averaged 32.45 and 29.35 fps in two controlled
flights. The second flight averaged about 3,801 draws per frame versus
3,727 in the first. Median wait for the GX graphics worker rose from
1.58 to 5.63 ms per frame. Both runs reported the same processor and
GPU clock rates. The faster run had one audio gap and the repeat had
none during the measured flight. The two runs illustrate why a single
average above 30 fps cannot establish a steady 30 fps.

The 32.83 fps build averaged **28.87 fps** over 140 seconds on a repeat.
That flight averaged 3,901 draws per frame, up from 3,584. The median wait
for the GX worker increased from 1.79 to 5.62 ms per frame. Both flights
used the same processor and GPU clock rates and recorded one audio gap.
The controlled portions differed in length and scene complexity.

Reusing upload buffers lowered the measured time spent on texture
transfers from 2.74 to 1.54 ms per frame across two builds. The second
flight still averaged 28.77 fps. Grouping graphics queue notifications
averaged 29.58 fps with no audio gaps, but game time advanced at 94.2%
of real time. The current builds still dip below 30 fps.

The 100 ms queue gave five-millisecond audio blocks four more chances
to catch up at normal speed. It can add latency. In the 31.56 fps run,
seven of 22 windows fell below 30 fps. The controller check confirmed
input during the intro and a clean return to the handheld menu.
The projection test reported zero differences in 48,119 checks. Its
one audio gap and six slower windows warrant another flight test.
The next run had no gaps in complete flight windows. Gaps still occurred
during loading and around transitions between flight and cutscenes.

The sparse projection run maintained the game clock over a 70.13 s sample.
In that run the slowest five seconds averaged
24.3 fps. The game issued 5,540 draws per frame during that interval,
up from 3,643 in the preceding one. The audio gap occurred earlier
during a 32.4 fps interval. A test reusing upload buffers had a higher
minimum over 125 s, with five intervals under 30 fps. The game clock
sample covered 100.17 s. Flight paths and loads vary between runs.

With the 80 ms queue and the reset change, three of 23 windows fell below
30 fps. The slowest averaged 4,947 game draw calls per frame. Across the
whole run, including menus, the last counter showed 9,726 of 9,728 resets
skipped. Flight conditions varied. The game clock figure covers 80.12
seconds with timing data, including small variations at window boundaries.

In the separate mapped upload test, texture image calls took 1.33 ms per
frame across 416 sampled frames. The earlier timed flight measured 2.62 ms
across 472 frames. The mapped run uploaded about 6% fewer pixels per frame.
Routes, profiling and command queues varied. Repeat tests are needed to
measure the change in whole-game performance.

The GX command test maintained the original test's picture settings and
finished with 45,047 sampled visibility checks in agreement. Seven of its
18 windows fell short of 30 fps. In the framebuffer timing run, the
23.8 fps window averaged 6,168 game draw calls per frame before grouping.
Flights vary in scene complexity and time under control. The mean alone
does not establish a 30 fps minimum.

### Halo 2

The [Halo 2 project](https://github.com/kirklandsig/halo-2-anbernic-h700) now
publishes [benchmark data and the test method](https://kirklandsig.github.io/halo-2-anbernic-h700/).
The opening campaign is playable in testing. From the same Cairo Station
save, r1635 averaged **24.07 fps** in the first fight. Preparing 66 materials
at launch gave 26.67 fps with one transform worker and 26.58 fps with
two. The scene workload varied. Combat still drops below 30 fps.

With 66 materials prepared, reusing graphics settings across command
lists on r1636 averaged **27.36 fps**. Four of twelve intervals reached
30 fps. Compiling 24 frequently used game files to Thumb-2 averaged
**27.38 fps** in a separate run that drew fewer triangles. The difference
is too small to pick a winner.

Game code from r1637 with the handheld renderer averaged **27.13 fps**
in the same test. The slowest interval averaged 17.29 fps. The simulation
clock ran at 99.03% of real time. With the visibility log off,
r1639 averaged **27.13 fps** and its slowest interval averaged 19.28 fps.
The same Cairo Station fight with visibility logging on averaged 26.35 fps on r1640 and 25.72 fps on r1641. See the [Cairo Station measurements](https://github.com/kirklandsig/halo-2-anbernic-h700/blob/main/BENCHMARKS.md).

Two Cairo Station runs with the optimized mixer and music decoder averaged
**34.01 and 33.18 fps** at 480×360. The first firefight averaged **26.76
and 25.22 fps**. These runs cover about 186 seconds of scripted control
each, stopping before the pause and save. The test includes shader compilation.
See [the mixer comparison](halo2/#restoring-the-optimized-mixer-on-a8b2ef73)
for scene complexity and simulation speed.

A third configuration averaged **32.53 fps** in scripted control and
**22.15 fps** during the fight. It submitted more triangles. Those runs
vary enough that we're testing checkpoint reloads to compare the same
encounter. The first attempt returned to the menu with a profile error.
It contributes no gameplay samples.

In a later run the whole control window averaged **34.72 fps**. The
fight averaged **26.59 fps** and four of 12 intervals reached 30 fps.
The ARM build now creates and reopens a named profile using the handheld
controller mapping. The game saved a new checkpoint on Cairo Station. A fresh launch loaded
that save and returned to gameplay. Repeated runs resumed the same tick
and position on Normal. See the [checkpoint comparisons](halo2/README.md#checkpoint-comparisons)
for combat timing, including shader compilation.

## 2026-12-22

### Current CubeXX measurements

Death Star Attack averaged **30.69 to 30.88 fps** over three more flights
of 120 to 125 seconds. The game clock advanced at about 97% of real time.
The slowest five-second stretch averaged **23.0 fps**. Halo 2 averaged **26.31 fps** under player
control on Cairo Station, including **21.85 fps** in the first firefight.
Neither game has sustained 30 fps throughout a test.
See the [Cairo Station comparison](halo2/#cairo-station-audio-timing-test)
for the combat range and the difference in scene complexity.

### First Halo 2 campaign test

On the CubeXX the experimental 32-bit build drew the council chamber in The Heretic. After two
physics fixes, another run reached the first-person tutorial in The Armory. We used scripted
input and a temporary profile with audio disabled. The [display helper and tests](halo2/#optional-cubexx-display)
are available for developers.

The software renderer finished 45 frames in 64.9 seconds in The Armory (0.69 fps).
The drawing thread spent 49.0 seconds of that sample on rasterization.
The prototype is too slow for play.

A later OpenGL ES test measured 7.5–7.6 fps facing the calibration station in The Armory.
The two builds used different profiling settings. Scripted stick input moved the view, and all
1,536 runtime comparisons of the optimized vertex code matched the original results.
Audio was off. We have yet to test combat.

At 640×480, direct display output and deferred visibility checks brought the average to
9.87 fps. Two GPU passes took roughly 41 and 33 ms. Using the GPU's depth test instead
of writing depth in the fragment shader brought those passes down to about 13 and 12 ms.
That run averaged 12.24 fps. We still need to check depth precision in other scenes.

With hardware clipping the same view averaged 13.26 fps. A follow-up using indexed
geometry averaged 13.85 fps over 60.6 seconds. Both tests used scripted input and disabled
audio. Reducing temporary work in the vertex programs brought the same view to
14.29 fps over 65.4 seconds. Including smaller draws in the threaded vertex path
raised it to 14.78 fps over 65.2 seconds. The game also reached 30 fps when scripted stick input
pointed the camera at the floor. That view submitted about 14,000 triangles per frame
compared with 44,000 facing the station. We track the full station view here.

We then queued the 64×64 surface conversions and limited texture lock waits to known
memory ranges. With stereo output active, the station view averaged 16.53 fps over
40.3 seconds. Grouping adjacent draws with matching rendering state cut graphics
submission time from about 33 ms to 27 ms. That run averaged 16.45 fps over 65.4
seconds. The comparison captures at 100 seconds were identical. Neither run tested combat.

With fewer wakeups on the graphics queue the station averaged 17.06 fps for 65.4
seconds. The following 130.7 seconds averaged 17.48 fps and included scripted movement,
time standing still and shader compilation. These tests stayed in The Armory.

The station benchmark reached 19.35 fps over 65.4 seconds at 640×480 with stereo
output. The game queues packed vertex data, a worker decodes and transforms it,
and the graphics thread submits the draws in order. The [Halo 2 notes](halo2/README.md)
include the comparisons with a simpler approach and a vertex cache trial.

A follow-up with a persistently mapped buffer averaged 18.45 fps over 60.3
seconds. In a longer run with the faster build the scripted controls stalled at
calibration. Later runs reached Cairo Station as described below.

Copying only the constants a shader can use gave 19.42 fps over 90.3 seconds.
A follow-up that also reduced queue locking averaged 19.49 fps over 105.4 seconds.
Both tests used the full calibration view with stereo output enabled. The small
difference between these samples needs repeat testing.

A change to how the graphics thread writes vertex data brought the station
average to 20.00 fps over 85.4 seconds. All 75,814 sampled vertices matched
the reference. A separate test with an indexed material lookup averaged
19.63 fps over 85.5 seconds. Both used 640×480 and stereo sound.

The full campaign test on the handheld now reads the prompts for the four
look directions and moves the test controller until the game acknowledges
each one. The game recorded all four normal responses. The player then
walked off the calibration platform. The next milestone is a repeatable
route to a combat encounter. The 30 fps goal remains open.

The controller has since completed shield calibration, ridden the lift
and taken the tram to Cairo Station. The trip averaged **21.76 fps**
over 135.6 seconds, including shader compilation. The first run crashed in the
next level's opening. The patched build reached the first firefight in
Cairo Station and ran through the remainder of the test.

In that run the first 226.4 seconds of full timing windows under player
control in Cairo averaged **21.11 fps**. The opening walk and waits averaged
26.65 fps, but the first 70.6 seconds sampled during the firefight averaged
14.79 fps. See the [test conditions](halo2/README.md#first-cairo-station-encounter).
A second run averaged **24.22 fps** overall and **18.46 fps** in the
firefight. With the revised stereo mixer the next run averaged **25.16 fps**
overall and **19.59 fps** in the firefight. The next graphics build
averaged **23.76 fps** over 231.3 seconds, including **17.60 fps**
during the firefight. Its gains in the [fixed Armory view](halo2/README.md#framebuffer-reuse-and-the-cairo-repeat)
didn't carry over to this run. Enemy positions and visible geometry
varied between runs. Sustained 30 fps in action is still the
first milestone for Halo 2 and Rogue Squadron II. The goal is 60 fps.

### Rogue Squadron II flight test

In Death Star Attack we counted full five-second intervals with player control, excluding
cutscenes. The first build averaged 6.33 fps over 150 seconds. We then tested tighter
visibility checks and grouped consecutive draws while retaining their original order.

| Change | Seconds in flight | Mean fps | Five-second range | Audio gaps |
| --- | ---: | ---: | ---: | ---: |
| Visibility checks | 135 | 7.14 | 3.6–10.1 | 423 |
| Groups of up to four | 135 | 10.89 | 6.2–13.8 | 112 |
| Groups of up to eight | 125 | 11.21 | 6.5–14.2 | 69 |
| Additional triangle lists and larger uniform blocks | 125 | 12.21 | 8.1–14.9 | 23 |
| Warm cache and additional blending states | 130 | 13.15 | 8.5–15.9 | 24 |
| Grouped line and point instances | 120 | 15.37 | 8.9–18.0 | 14 |
| Larger groups for small uniform blocks | 110 | 15.44 | 8.7–18.5 | 22 |
| Skip unused vertex and attribute buffer uploads | 135 | 15.83 | 11.6–18.9 | 17 |
| Pack grouped shader parameters once | 140 | 15.75 | 11.3–19.5 | 12 |
| Compact line and point transforms | 105 | 15.69 | 10.0–19.7 | 19 |
| Group across gaps between projected objects | 135 | 16.16 | 12.3–19.5 | 20 |

The last trial allowed a draw to move ahead of another when their projected
bounds had a clear gap. We saw few such moves in many frames. In a separate
trial with a new light layout and a cold cache, we saw long stalls as scenes changed.
That build averaged 10.62 fps including the stalls over 159 seconds of control,
with 81 audio gaps. Several measurement intervals lasted longer than five seconds.

Collision and respawn timing varied, so each run covered a different mix of views.
The last column counts the gaps reported by the audio system during the same intervals.

Both prototypes are still below our first goal of 30 rendered frames per second in gameplay.
The longer-term target is 60 fps.

We also tested the compact line and point build with each internal render
dimension at 75%. At the same display size we measured 17.33 fps in 125 seconds
of flight, ranging from 13.6 to 21.2 with 12 audio gaps. The gain was too small
to justify changing the default. A separate full-size trial with larger groups
and a cold shader cache averaged 12.83 fps over 137 seconds with 70 audio gaps.
The game advances slowly at these frame rates. In a 10-second stretch at
roughly 16.6 fps it advanced about 5.5 seconds.

Two more runs at full internal resolution averaged 14.95 fps over 120 seconds
and 14.94 fps over 150 seconds of player control. The latter reused the shader
cache and recorded 46 audio gaps. During 120.33 seconds of complete timing
intervals the simulation advanced 57.97 seconds. We observed lower CPU and
GPU clocks near 70 °C. An experiment with immediate OpenGL execution failed
at startup with EGL_BAD_ACCESS. Subsequent builds use deferred execution.

Reading several vertex components together at full resolution measured
16.38 fps over 115 seconds of controlled flight. A second run used a warm
shader cache and let the graphics worker sleep during longer waits.
It averaged 16.48 fps over 140 seconds of control, with five-second samples
from 10.8 to 20.8 fps and 35 audio gaps. The flight path varies between runs.
Over 110.33 seconds of complete timing intervals the game advanced 58.65
seconds. Graphics submission took a median 40.4 ms. The first target of
30 fps allows 33.3 ms for a whole frame.

The next full-resolution tests used the same scripted mission. Only
five-second windows fully inside player control count toward these averages.

| Change under test | Controlled seconds | Mean fps | Five-second range | Audio gaps |
| --- | ---: | ---: | ---: | ---: |
| Reuse identical vertex data within a draw | 135 | 16.79 | 10.8–20.4 | 22 |
| Also widen selected mesh indices | 125 | 15.74 | 9.2–19.6 | 25 |
| Also cache default controller bindings | 115 | 15.28 | 10.8–19.9 | 27 |

The first run advanced the simulation by 66.80 seconds in 120.36 seconds
of complete timing intervals. Median graphics submission took 39.7 ms.
The route and time spent near the surface varied between flights. The
last two runs give no evidence of a speedup.

Two follow-up flights measured the impact of pixel load and the way the
vertex shader looks up objects in a group. The 65% test used the previous
binary and scaled each internal dimension. The new lookup used full size.

| Trial | Controlled seconds | Mean fps | Five-second range | Audio gaps | Game time / wall time |
| --- | ---: | ---: | ---: | ---: | ---: |
| 65% resolution | 125 | 18.14 | 15.2–21.8 | 3 | 59.66 / 100.27 s |
| Full size with object lookup table | 90 | 16.82 | 13.9–19.1 | 7 | 44.47 / 80.24 s |
| Earlier terrain detail transition | 95 | 16.82 | 11.0–21.8 | 24 | 48.05 / 90.32 s |
| Full size with vector reads of 16-bit attributes | 100 | 17.09 | 14.0–20.2 | 3 | 44.97 / 80.11 s |

The time ratio uses only complete simulation timing intervals. With the
vector reads, the game clock advanced at 56.1% of real time. Graphics
submission alone took a median 39.4 ms, above the 33.3 ms budget for a
whole frame at 30 fps. The 65% resolution and earlier terrain detail
transition remain diagnostic settings.

Two full-size tests shared material data across draws. The first averaged
14.17 fps over 123 seconds of control. A second run reused shader
descriptions and changed the audio command code. It averaged 16.34 fps
over 105 seconds with 26 audio gaps. The driver still compiled shaders.
Median submission took 41.1 ms, and the simulation ran at 55.3% of
real time. The earlier vector read test averaged 17.09 fps.

Two runs of the same executable tested the driver's compiled shader cache.
The first reached the menu in 68.5 seconds and the repeat in 10.4.
In the last cache report the repeat loaded 306 programs and compiled
three. The cache reported zero skipped draws in both runs.

| Mission 1 at full size | Seconds in control | Mean fps | Five-second range | Audio gaps | Simulation speed |
| --- | ---: | ---: | ---: | ---: | ---: |
| First run | 115 | 15.58 | 10.7–19.8 | 39 | 51.2% |
| Cached repeat | 165 | 17.05 | 13.0–21.6 | 33 | 55.8% |

Median submission time fell from 41.1 to 39.0 ms. The repeat reached
flight sooner, so the two runs cover different stretches of the mission.
Timing windows exclude the menu, opening crawl and respawns. Simulation
speed compares game time with wall time over complete ten-second samples.
The cache helped startup. Flight still runs too slowly for regular play.

Further tests kept the full internal resolution. In the first row we
changed the audio delay loop. The second also tested texture reuse and
clipping. In the third we assigned the four busiest threads to separate
cores for the duration of that run. The final test used the delay loop
and a different way to upload vertex data.

| Mission 1 | Seconds in control | Mean fps | Five-second range | Audio gaps | Simulation speed |
| --- | ---: | ---: | ---: | ---: | ---: |
| Audio delay loop | 170 | 16.66 | 10.7–22.0 | 42 | 54.0% |
| Texture reuse and clipping | 156 | 15.20 | 11.8–18.0 | 9 | 48.3% |
| Same settings with thread placement | 160 | 15.22 | 12.0–17.4 | 6 | 47.8% |
| Vertex data in texture buffers | 110 | 16.96 | 13.2–21.3 | 22 | 55.3% |

The two runs with fewer audio gaps also advanced game time more slowly.
Thread placement made little difference to frame rate. These are private
tests and leave the installed settings unchanged.

#### Terrain and scene detail on the RG CubeXX

In Death Star Attack an earlier test averaged **24.23 fps**
over 120 seconds. It ran the game clock at 75% of real time. This still
falls short of the first target of 30 fps. The 60 fps target is further away.

| Test | Seconds in control | Mean fps | Five-second range | Audio gaps | Simulation speed |
| --- | ---: | ---: | ---: | ---: | ---: |
| Group some pairs of texture sets, warm cache | 175 | 14.68 | 8.3–20.0 | 86 | 48.3% |
| Skip repeated internal uniform writes | 125 | 15.65 | 10.7–19.4 | 41 | 50.5% |
| Also reduce resolution and scene detail | 120 | 24.23 | 21.2–28.8 | 0 | 75.0% |

The last test used 75% of each internal dimension, switched to simpler
terrain at half the usual distance and omitted eligible geometry under
eight pixels. The image looked softer. The settings changed together,
so this comparison cannot tell us what each change contributed.
Median submission time fell from 40.3 ms to 24.1 ms. We left the installed
settings unchanged.

We checked each of the three rows against captures showing the radar and
ship indicators in the same periods of control. Counting only complete
windows starting six seconds after the last logged event at the first
such capture in each period gave 23.75 fps over 55 seconds for the last
test. The full result above uses the same control flag as earlier runs.
Respawn scenes are excluded. Different passes through the mission can
include different scenery and effects.

#### Follow-up flight tests

We used the same control flag and checked a capture with the flight
instruments visible in each period. We excluded respawns and cutscenes.

| Test | Seconds in control | Mean fps | Five-second range | Audio gaps | Simulation speed |
| --- | ---: | ---: | ---: | ---: | ---: |
| Full resolution with repeated texture settings filtered out | 120 | 17.12 | 14.1–20.1 | 25 | 55.9% |
| Reduced resolution and earlier terrain transition | 140 | 25.47 | 18.2–31.3 | 1 | 80.6% |
| Same view settings with revised audio processing | 145 | 25.92 | 21.9–30.7 | 1 | 81.7% |
| Also remove more peripheral detail | 160 | 25.30 | 20.0–30.2 | 3 | 79.8% |

The reduced settings used 65% of each internal dimension and changed
terrain detail at 30% of the original distance. The picture was softer
and the transition on the ground was visible. With the revised audio processing, the
game clock advanced 90.01 seconds in 110.20 seconds of matched intervals.
Brief readings over 30 fps did not translate to full-speed play.
Removing more peripheral detail gave no measurable advantage in this run.
All four tests used private builds and left installed settings unchanged.

#### Texture reuse in flight

The test build tracks writes to texture memory. When the game changes
tracked memory, the renderer resumes checking the texture contents.
The first run rechecked all 168,229 matches. Later runs tracked textures
from the start of flight and sampled the matches. All sampled checks agreed.

| Death Star Attack test | Seconds in control | Mean fps | Five-second range | Audio gaps | Simulation speed |
| --- | ---: | ---: | ---: | ---: | ---: |
| Recheck every match | 75 | 25.78 | 22.5–32.4 | 0 | 80.8% |
| Start tracking in flight | 115 | 26.78 | 18.7–34.6 | 14 | 84.3% |
| Reuse compiled shaders and send smaller groups of draws | 140 | 27.26 | 22.5–33.0 | 0 | 86.9% |
| Reduce resolution and change terrain detail earlier | 125 | 27.56 | 23.9–36.3 | 0 | 88.4% |

We counted complete five-second intervals with player control. The first
three runs used 65% internal dimensions and 30% terrain distance. The last
used 55% and 25% with the original draw group size. Restricting the last two
runs to control periods with a matching flight instrument capture gave
27.59 and 27.20 fps over 120 seconds each. The softer picture brought no
clear advantage. The game clock advanced 79.74 seconds in 90.20 seconds
of matched intervals in the last run.

#### Flight with ARM vector instructions

The first change evaluates the three coordinates of a position together.
The second tests four positions at a time to decide whether the whole draw
can be skipped. In the two latest flights, all 42,999 and 45,047 sampled
decisions agreed with the original visibility test.

| Projection method | Internal dimensions | Seconds in control | Mean fps | Five-second range | Audio gaps | Simulation speed |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| One position | 65% | 75 | 27.76 | 24.6–33.8 | 1 | 89.5% |
| One position | 55% | 125 | 28.46 | 24.1–37.0 | 0 | 91.1% |
| Four positions | 65% | 105 | 29.05 | 25.7–34.3 | 3 | 93.4% |
| Four positions | 55% | 105 | 29.42 | 24.4–34.4 | 1 | 93.6% |

The 65% tests used 30% terrain distance and the 55% tests used 25%.
The first test sent draws in groups of 16 and the others used eight.
Flight paths varied. The second pair still had intervals below 26 fps.
The simulation percentages use complete ten-second intervals during
player control. In the last run, 65.61 seconds of game time elapsed
over 70.09 seconds of real time.

#### Flight timing and audio

The game clock and display rate can differ. The frame rates below cover
complete five-second windows with flight controls active. Clock percentages
use complete ten-second game timing samples inside those windows. Audio
gaps are counts from the game's log.

| Death Star Attack test | Flight seconds | Mean fps | Range | Clock speed | Audio gaps |
| --- | ---: | ---: | ---: | ---: | ---: |
| Thread placement, 55% | 130 | 29.27 | 22.7–35.4 | 93.6% | 3 |
| Faster reverb path, 65% | 125 | 28.24 | 24.1–33.4 | 92.4% | 4 |
| Faster reverb path, 55% | 115 | 30.26 | 26.3–35.3 | 96.4% | 3 |
| Faster reverb and thread placement, 65% | 105 | 29.95 | 26.5–34.3 | 93.6% | 6 |

Resolution percentages apply to both axes. The 55% tests used a 25%
terrain distance setting and the 65% tests used 30%. Both used an
eight-pixel threshold for small details. The flight paths diverged,
so the table cannot isolate the effect of any one change.

In the fastest flight, 2,695 updates advanced the game by 86.86 seconds
in 90.15 real seconds. All 52,215 sampled visibility decisions and
22,906 texture checks agreed with the reference calculations.

#### Controlled flight with a longer audio buffer

All three flights below used the same thread placement and detail
threshold as the preceding 65% run. The two smaller renders used 25%
terrain distance and the larger one used 30%.

| Internal scale per axis | Audio target | Mean fps | Five-second range | Windows at or above 30 fps | Clock speed | Audio gaps |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 55% | 50 ms | 30.88 | 25.6–36.8 | 15 of 24 | 97.0% | 10 |
| 65% | 50 ms | 30.69 | 26.9–34.1 | 16 of 24 | 96.8% | 10 |
| 55% | 80 ms | 30.85 | 23.0–37.6 | 16 of 25 | 96.9% | 2 |

The last flight also separated the command queue counters in memory.
Its audio log showed no dropped or skipped blocks. More queued audio can
add latency. The routes differed, so these results alone cannot say how
much each change helped. The next goal is to keep the slow sections
above 30 fps while the game clock keeps up.

### Galaxy lighting

The Observatory restores parts of its scenery as the story advances. In a separate test build we
changed only the scenery check to show the first restored state. The dark platforms lit up with
the worker enabled. The scene averaged 49.9 displayed pictures per second over 18 seconds.
This checks rendering of the restored scene. We still need a naturally progressed save to test
the transition. The regular build and saves are unchanged.

## 2026-12-21

### What you can play

The [stable packages](https://github.com/kirklandsig/h700-ports/releases/tag/v0.1.1) cover Brawl and New Super Mario Bros. Wii. See [Mario Kart 7](mk7/), [Super Mario 3D Land](3dland/) and [Super Mario Galaxy](galaxy/) for the other playable ports. All require your own game files.

### Wii packages in v0.1.1

Both packages use translator 1065 with the reviewed Starlet renderer. The programs in v0.1.1 match the downloads tested on the handheld in v0.1.1-rc.1. Both read their disc, created a translation cache, reused it on a second run, drew the startup screen and exited normally under QEMU with software graphics.

New Super Mario Bros. Wii adds experimental sideways tilt. Use the right stick or hold Select and press left or right on the D-pad. The controller tests covered neutral, both directions and return to level. We still need to check the direction on a moving platform.

### On-screen checks on the RG CubeXX

These checks used the stock CPU limit and separate saves. These are short gameplay samples. We have
yet to test a full campaign, a whole cup or four human players.

| Game | What we checked | What we measured |
| --- | --- | --- |
| [Brawl](brawl/) | Mario and three CPU fighters on Halberd with Kirby, Fox and Samus. | The release build averaged 28.9 and 29.2 displayed pictures per second in two 18-second samples. The lowest three-second sample was 22.0. |
| [New Super Mario Bros. Wii](nsmbw/) | World 1-1 with running, jumps and 12 coins collected. | The release build averaged 59.6 displayed pictures per second in both 18-second samples. |
| [Mario Kart 7](mk7/) | Eight karts, steering, pause and resume on Pocket Native 0.6.6 with the cap set to 60. | The top screen showed 2,089 pictures in 35 seconds of racing, about 59.7 per second. Game speed ranged from 98% to 100%. |
| [Galaxy](galaxy/) | Comet Observatory with zero stars. The platforms looked equally dark with the worker enabled and disabled. | The separate run with the worker disabled averaged 51.6 pictures per second over 18 seconds. The run with it enabled averaged 50.0. |

The older Brawl build on the same handheld averaged 24.8 and 27.9 pictures per second on Halberd with the same roster. An earlier development build averaged 29.3 and 31.4. The fighters took different actions each time. The CPU comparison below used separate runs with the display disabled.

### Changes proposed for Starlet

We sent two patches upstream. [Starlet #1](https://github.com/Producdevity/starlet/pull/1) keeps the current framebuffer bound during eligible draws. [Starlet #2](https://github.com/Producdevity/starlet/pull/2) skips redundant texture unit selections. Both leave the CPU governor and graphics settings alone.

We tested each patch separately with five four-frame Galaxy captures on the CubeXX and on a PC with software rendering. All 20 pictures matched the corresponding unmodified build byte for byte on each driver. Framebuffer switches fell from 142 to 137 with the first change. Calls to glActiveTexture fell from 803 to 472 with the second. These counts describe the captures. We have no gameplay speed measurement for either patch alone.

### Halo CE

[Halo CE v2026.12.21.1](https://github.com/kirklandsig/halo-ce-anbernic-rg35xx/releases/tag/v2026.12.21.1) includes [PR #10](https://github.com/kirklandsig/halo-ce-anbernic-rg35xx/pull/10) for gamepad settings. The Knulli release averaged 51.4 fps over the last 30 seconds of a warm-cache campaign run on the CubeXX. All 1,720 host tests passed. We checked upgrades of the Knulli, PortMaster and Batocera PC packages with existing settings and saves.

The preceding build passed four two-player checks against the November release, joined a local version 44 dedicated server and voted. One of six games with OpenCE 46 stalled before play. A control run between two copies of OpenCE 46 also stalled.

### Early ports

An experimental ARM64 build of [Red Two](https://github.com/gminustwo/red_two)
reached the Rogue Squadron II profile screen, the X-wing hangar and flight in Death
Star Attack. The HUD and laser fire were visible. Two 30-second flight samples averaged
5.0 fps with inline rendering and 6.7 fps with threaded rendering. The second run used
a warmer shader cache and different input timing. Both had audio gaps. A test at 60% internal width and height averaged 4.1 to 5.3 fps in three flight samples. The full-size comparison reached 5.8 fps. The action differed between runs. We kept the original resolution. Flight is too slow for regular play.

The [Halo 2 controller tools](halo2/) cover the built-in CubeXX pad on Knulli. All 16 buttons
and eight stick directions reached the game's controller update, compiled for the H700.
All 1,828 game source files compiled for ARM. A separate 32-bit build links with 66 platform files and the ARM helpers. It uses the handheld kernel's support for 32-bit applications. The [math and timer tests](halo2/#arm-math-and-timer-tests) ran under Cortex-A53 emulation.

The 32-bit executable reached the Halo 2 title screen and profile keyboard on the CubeXX. We verified both screens by reading the displayed framebuffer. Scripted input also reached Campaign Options. The software renderer drew fewer than one frame per second in the animated menus. See the December 22 update above for the campaign test.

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
