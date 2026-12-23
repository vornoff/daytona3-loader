#!/usr/bin/env bash
# Builds the input program for Linux (build/d3input) and Windows (build/d3input.exe + SDL2.dll) in the build container.
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")/.."; mkdir -p build .work
sdl=2.32.10; w="$(echo .work/sdlx/SDL2-*/i686-w64-mingw32)"
if [[ ! -d "$w" ]]; then
    mkdir -p .work/sdl .work/sdlx
    curl -fL -o .work/sdl/SDL2-devel.tar.gz "https://github.com/libsdl-org/SDL/releases/download/release-$sdl/SDL2-devel-$sdl-mingw.tar.gz"
    tar xzf .work/sdl/SDL2-devel.tar.gz -C .work/sdlx; w="$(echo .work/sdlx/SDL2-*/i686-w64-mingw32)"
fi
f="-std=gnu11 -O2 -Wall -Wextra -Wno-missing-field-initializers"
"$(command -v podman || command -v docker)" run --rm -v "$PWD:/src:Z" -w /src daytona3-build:2 bash -c "
    set -e
    gcc $f -o build/d3input input/d3input.c \$(sdl2-config --cflags) -lSDL2 -lm -Wl,-rpath,'\$ORIGIN'
    cp -L /usr/lib/x86_64-linux-gnu/libSDL2-2.0.so.0 build/
    i686-w64-mingw32-gcc $f -DSDL_MAIN_HANDLED -o build/d3input.exe input/d3input.c -I$w/include/SDL2 -L$w/lib -lSDL2 -lwinmm -lm -static-libgcc
    cp $w/bin/SDL2.dll build/"
ls -la build
