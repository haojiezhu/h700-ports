#!/bin/sh
# Fetches the Dolphin sources the DSP replayer builds against: the DSP core, Common headers and
# the free DSP ROM. Usage: fetch_dolphin.sh DIR
set -eu
dir=${1:?usage: fetch_dolphin.sh DIR}
commit=44f6a703cbf2c49cbb31264126afc28a0debd827
if [ ! -d "$dir/.git" ]; then
    git clone --filter=blob:none --no-checkout https://github.com/dolphin-emu/dolphin.git "$dir"
fi
git -C "$dir" sparse-checkout set --no-cone '/Source/Core/Core/DSP/' '/Source/Core/Common/' '/Data/Sys/GC/' '/docs/DSP/' '/COPYING' '/LICENSES/'
git -C "$dir" fetch --depth 1 origin "$commit"
git -C "$dir" checkout --detach "$commit"
