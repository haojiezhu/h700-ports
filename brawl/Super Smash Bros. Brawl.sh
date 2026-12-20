#!/bin/bash
# Super Smash Bros. Brawl: starts the native port in /userdata/h700-ports/brawl
ports=/userdata/h700-ports
[ -f "$ports/common/h700.sh" ] || { echo "The folder h700-ports/common is missing: copy it beside h700-ports/brawl."; exit 1; }
cd "$ports/brawl" && . "$ports/common/h700.sh" && mkdir -p saves cache || exit 1
h700_run "Super Smash Bros. Brawl" ./brawl "$(h700_disc)" saves cache
