#!/bin/bash
# Super Mario 3D Land: starts the native port in /userdata/h700-ports/pocket-native (Pocket Native, built with this game)
port=/userdata/h700-ports/pocket-native; game=$port/games/0004000000054000
[ -f "$game/title.so" ] || { echo "Super Mario 3D Land is not in $game: see 3dland/README.md"; exit 1; }
# Pocket Native limits small handhelds to 30 fps. Settings that are there already stay.
[ -f "$game/data/settings.toml" ] || { mkdir -p "$game/data" && echo 'frame_cap = 60' > "$game/data/settings.toml"; }
exec "$port/run.sh" 0004000000054000
