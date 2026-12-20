#!/bin/bash
# New Super Mario Bros. Wii: starts the native port in /userdata/h700-ports/nsmbw
ports=/userdata/h700-ports
[ -f "$ports/common/h700.sh" ] || { echo "The folder h700-ports/common is missing: copy it beside h700-ports/nsmbw."; exit 1; }
cd "$ports/nsmbw" && . "$ports/common/h700.sh" && mkdir -p saves cache || exit 1
h700_run "New Super Mario Bros. Wii" ./nsmbw "$(h700_disc)" saves cache
