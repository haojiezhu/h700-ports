#!/bin/bash
# Super Mario Galaxy: starts the native port in /userdata/h700-ports/galaxy
ports=/userdata/h700-ports
[ -f "$ports/common/h700.sh" ] || { echo "The folder h700-ports/common is missing: copy it beside h700-ports/galaxy."; exit 1; }
cd "$ports/galaxy" && . "$ports/common/h700.sh" && mkdir -p saves shadercache || exit 1
h700_run "Super Mario Galaxy" ./galaxy.aarch64 gamedata embedded saves shadercache
