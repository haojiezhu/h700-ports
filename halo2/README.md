# Halo 2 controller bring-up on the RG CubeXX

These developer tools translate and check input for the Linux port. There is no game installer here.
The test covers the controller path. Startup, graphics, audio, saves and gameplay remain unverified.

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
