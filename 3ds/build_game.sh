#!/bin/bash
# build_game.sh <your dump.cci> [output folder]: turns your own decrypted cartridge dump (.cci or .3ds) into a native game for the
# handheld. Needs Linux (or WSL) on an x86-64 PC:  sudo apt install curl unzip python3 xz-utils
# It downloads the Pocket Native 0.6.6 kit, checks it, and lets it do the conversion. Ours are the changes in patch_power.py: the
# processor's normal speed is never exceeded, the graphics chip's clock is held up, and everything is put back.
# Run it again with another game and both are in the same folder. The result holds the game itself: keep it to yourself.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); rom=${1:?usage: build_game.sh <your dump.cci> [output folder]}
for tool in curl unzip python3 xz; do command -v $tool > /dev/null || { echo "Missing $tool. Install: sudo apt install curl unzip python3 xz-utils"; exit 1; }; done
[ -f "$rom" ] || { echo "no such file: $rom"; exit 1; }
rom=$(realpath "$rom"); out=$(realpath -m "${2:-$here/../build/3ds}"); cache=$(realpath -m "$here/../build/pocket-native-0.6.6")
kit=$cache/pocket-native-kit-0.6.6; sum=969286222026b86dea5eae706d3a26a83563f17e8aa6649c1ee0667c2f24eddc
work=; trap '[ -z "$work" ] || rm -rf "${work:?}"' EXIT
if [ ! -d "$kit" ]; then
	mkdir -p "$cache"; work=$(mktemp -d "$cache/part.XXXXXX")
	curl -fL -o "$work/kit.zip" https://github.com/whovian64/pocket-native/releases/download/v0.6.6/pocket-native-kit-0.6.6.zip
	echo "$sum  $work/kit.zip" | sha256sum -c --quiet - || { echo "The download is not the kit it should be."; exit 1; }
	unzip -q "$work/kit.zip" -d "$work"; chmod +x "$work/pocket-native-kit-0.6.6/bin/3dsrecomp"
	mv -T "$work/pocket-native-kit-0.6.6" "$kit"; rm -rf "${work:?}"; work=
fi
mkdir -p "$out"; work=$(mktemp -d "$out/part.XXXXXX")
bash "$kit/scripts/build.sh" "$rom" --precache --out "$work"
game=$work/"Pocket Native"/pocket-native; launcher=
for title in "$game"/games/*/; do
	id=$(basename "$title")
	case $id in
	0004000000030800) launcher="mk7/Mario Kart 7.sh" ;;
	0004000000054000) launcher="3dland/Super Mario 3D Land.sh" ;;
	*) echo "This dump is title $id. We have launchers for the USA versions of Mario Kart 7 (0004000000030800) and Super Mario 3D Land (0004000000054000)."; exit 1 ;;
	esac
	for f in title.so game.3ds; do [ -s "$title/$f" ] || { echo "The conversion did not make $f."; exit 1; }; done
done
[ -n "$launcher" ] || { echo "The conversion made no game."; exit 1; }
python3 -I "$here/patch_power.py" "$game"
mkdir -p "$out/pocket-native"; cp -a "$game/." "$out/pocket-native/"
echo; echo "Done. On the card:"; echo "  copy $out/pocket-native into h700-ports (an earlier copy there keeps its saves and settings: merge the folders)"
echo "  copy the launcher $launcher of this repository into roms/ports"
