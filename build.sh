#!/bin/bash
# build.sh <galaxy|brawl|nsmbw> [profile]: builds a game's program for the handheld into build/<game>.
# Needs Linux (or WSL), CMake 3.24 or newer (Ubuntu 24.04 has it) and these packages:
#   sudo apt install git cmake ninja-build clang lld llvm python3 gcc-aarch64-linux-gnu g++-aarch64-linux-gnu libsdl2-dev libgles-dev libegl-dev
# With CLANG=-22 the programs clang-22, clang++-22 and ld.lld-22 are used, which is what the releases are built with.
# A profile (.profdata, recorded on the handheld) makes the program faster.
set -euo pipefail
root=$(cd "$(dirname "$0")" && pwd); game=${1:-}; profile=${2:-}; v=${CLANG:-}; out=$root/build/$game
sysroot=$root/build/sysroot
case $game in galaxy | brawl | nsmbw) ;; *) echo "usage: build.sh <galaxy|brawl|nsmbw> [profile]   (the Nintendo 3DS games: 3ds/build_game.sh)"; exit 1 ;; esac
case $root in *[[:space:]]*) echo "The path $root has a space in it, which the compilers' flags cannot hold. Put the repository elsewhere."; exit 1 ;; esac
for tool in git cmake ninja python3 "clang$v" "clang++$v" "ld.lld$v"; do
	command -v "$tool" > /dev/null || { echo "Missing $tool. Install the packages named at the top of build.sh; CLANG=-18 uses clang-18 and so on."; exit 1; }
done
clang=$(command -v "clang$v"); clangxx=$(command -v "clang++$v"); lld=$(command -v "ld.lld$v")
[ -z "$profile" ] || profile=$(realpath "$profile")
git -C "$root" submodule update --init --recursive
bash "$root/engine/sysroot.sh" "$sysroot"
common=(-G Ninja -DCMAKE_BUILD_TYPE=Release)
# CMake adds these to the toolchain's own flags. (CMAKE_CXX_FLAGS on the command line would replace those, the Cortex-A53 ones too.)
export CFLAGS="-ffile-prefix-map=$root=." CXXFLAGS="-ffile-prefix-map=$root=."
case $game in
brawl | nsmbw)
	cmake -S "$root/$game/src" -B "$out" "${common[@]}" -DCMAKE_TOOLCHAIN_FILE="$root/engine/gekko-recomp/cmake/aarch64-linux.cmake" \
		-DGC_CLANG="$clang" -DGC_CLANGXX="$clangxx" -DGC_LLD="$lld" -DGC_SYSROOT="$sysroot" \
		-DGEKKO_DIR="$root/engine/gekko-recomp" -DGC_STARLET_DIR="$root/engine/starlet" \
		-DSDL2_INCLUDE_DIR="$sysroot/usr/include/SDL2" -DSDL2_LIBRARY="$sysroot/usr/lib/aarch64-linux-gnu/libSDL2.so" \
		-DGC_PROFILE_USE:FILEPATH="$profile"
	cmake --build "$out" --target "$game"
	;;
galaxy)
	cmake -S "$root/galaxy/port" -B "$out" "${common[@]}" -DCMAKE_TOOLCHAIN_FILE="$root/galaxy/port/cmake/aarch64-linux.cmake" \
		-DGALAXY_CLANG="$clang" -DGALAXY_CLANGXX="$clangxx" -DGALAXY_LLD="$lld" -DGALAXY_SYSROOT="$sysroot" \
		-DGALAXY_STARLET_DIR="$root/engine/starlet" -DGALAXY_GLES=ON -DGALAXY_SDL_AUDIO=ON -DGALAXY_SDL_INPUT=ON -DBUILD_TESTING=OFF \
		-DGALAXY_PROFILE_USE:FILEPATH="$profile"
	cmake --build "$out" --target galaxy galaxy-setup
	;;
esac
# The build decides on link-time optimization by a test that can fail under load; without it the program is slower.
grep -q -- -flto "$out/build.ninja" || echo "Note: built without link-time optimization. Delete $out and build again."
echo "done: $out"
