# Contributing

Contributions are welcome: bug reports, fixes, device support and performance work.

## Understand what you submit

Be ready to explain every line you add or remove, and why, in your own words. AI assistants
are fine to use: review what they write as you would anyone else's code, and say in the pull
request that you used one. If you can't explain a change yet, open an issue or a draft pull
request and ask; that is a good way to start.

## What belongs here

This repository holds the Super Mario Galaxy port: its platform layer, build and
packaging. Changes to Petari's game code go into the patch series under `patches/petari`;
the `third_party/petari` submodule stays unmodified. Console and SDK behaviour that other
ports share belongs in [Starlet](https://github.com/Producdevity/starlet).

## Pull requests

- Keep each pull request to one change a reviewer can read line by line. Keep related changes
  together and unrelated ones apart.
- Fix a reported problem or a clear gap. For larger features, open an issue first to agree on
  the approach before building it.
- Follow the surrounding code.
- Say in your own words what the change does and how you tested it. For performance changes,
  include before/after numbers and the device.

## Comments

Comments are rare, factual and justified. Write one only for a non-obvious console or format
fact, an external constraint, an invariant or an edge case, at the line it explains. Put API
contracts (thread ownership, lifetime, failure) in one or two lines on the public declaration.
Designs that span files go in `docs/`. Leave out narration, restated names and history: git has
the history.

## Testing

- Run the host tests described in the README.
- Test on a handheld through its frontend and the PortMaster launcher, and name the device,
  firmware and GPU driver (for example Mali r20p0 or Panfrost).

## Game data

Keep game files out of the repository: disc images, executables, extracted assets, saves,
and code copied from a game or the console SDK. Players supply their own disc.

## License

Contributions are licensed under the GNU General Public License v3.0, like the port's own
code.
