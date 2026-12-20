#!/bin/bash
# sysroot.sh <folder>: the aarch64 headers and libraries the ports are built against, from Ubuntu's or Debian's packages:
#   apt install gcc-aarch64-linux-gnu g++-aarch64-linux-gnu libsdl2-dev libgles-dev libegl-dev python3
# SDL2, EGL and OpenGL ES are only linked against: small stand-ins made from their headers, the handheld has the real ones.
set -euo pipefail
out=${1:?usage: sysroot.sh <folder>}; cross=/usr/aarch64-linux-gnu
[ ! -f "$out/made-by-sysroot.sh" ] || exit 0
[ ! -e "$out" ] || rmdir "$out" 2>/dev/null || { echo "$out is there and is not a finished system root: choose another folder or delete it."; exit 1; }
gcc=$(ls -d /usr/lib/gcc-cross/aarch64-linux-gnu/* 2>/dev/null | sort -V | tail -n 1)
for need in "$gcc" $cross/include/stdio.h /usr/include/SDL2/SDL.h /usr/include/GLES3/gl32.h /usr/include/EGL/egl.h; do
	[ -n "$need" ] && [ -e "$need" ] || { echo "Missing ${need:-/usr/lib/gcc-cross/aarch64-linux-gnu}. Install the packages named at the top of $0."; exit 1; }
done
mkdir -p "$(dirname "$out")"; work=$(mktemp -d "$out.XXXXXX"); trap 'rm -rf "${work:?}"' EXIT; chmod 755 "$work"
mkdir -p "$work/usr/lib/gcc/aarch64-linux-gnu" "$work/usr/lib/aarch64-linux-gnu" "$work/usr/include"
cp -a $cross/include/. "$work/usr/include/"; cp -a $cross/lib/. "$work/usr/lib/aarch64-linux-gnu/"; cp -aL "$gcc" "$work/usr/lib/gcc/aarch64-linux-gnu/"
ln -s usr/lib "$work/lib"
grep -rlIZ "$cross/lib" "$work"/usr/lib/aarch64-linux-gnu/*.so | xargs -0 -r sed -i "s#$cross/lib/#/usr/lib/aarch64-linux-gnu/#g"
for d in SDL2 GLES2 GLES3 EGL KHR; do cp -aL /usr/include/$d "$work/usr/include/"; done
# Debian's SDL_config.h forwards to the one of the architecture: the PC's, without its x86 header.
for d in /usr/include/*-linux-gnu/SDL2; do [ ! -d "$d" ] || { mkdir -p "$work/usr/include/aarch64-linux-gnu"; cp -aL "$d" "$work/usr/include/aarch64-linux-gnu/"; break; }; done
find "$work/usr/include" -name "*SDL_config.h" -exec sed -i '/define HAVE_IMMINTRIN_H/d' {} +
python3 -I - "$work" <<'PY'
import glob, re, subprocess, sys
root = sys.argv[1]
for soname, link, headers, pattern in (
        ('libSDL2-2.0.so.0', 'libSDL2.so', 'SDL2/*.h', r'extern\s+DECLSPEC\b[^;]*?SDLCALL\s+(\w+)\s*\('),
        ('libGLESv2.so.2', 'libGLESv2.so', 'GLES3/gl32.h', r'GL_APICALL\s[^;]*?\b(gl[A-Z]\w*)\s*\('),
        ('libEGL.so.1', 'libEGL.so', 'EGL/egl.h', r'EGLAPI\s[^;]*?\b(egl[A-Z]\w*)\s*\(')):
    names = sorted({n for h in glob.glob(f'{root}/usr/include/{headers}') for n in re.findall(pattern, open(h, errors='replace').read())})
    assert len(names) > 20, (soname, len(names))
    source = ''.join(f'void {n}(void) {{}}\n' for n in names)
    subprocess.run(['aarch64-linux-gnu-gcc', '-shared', '-fPIC', '-fno-builtin', '-w', '-nostdlib', f'-Wl,-soname,{soname}', '-xc', '-',
                    '-o', f'{root}/usr/lib/aarch64-linux-gnu/{link}'], input=source.encode(), check=True)
PY
touch "$work/made-by-sysroot.sh"; mv -T "$work" "$out"; trap - EXIT; echo "system root: $out"
