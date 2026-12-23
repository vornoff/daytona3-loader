#!/usr/bin/env bash
# Builds build/dinput8.dll. Uses i686-w64-mingw32-gcc from PATH, otherwise the container from packaging/Containerfile.
set -euo pipefail
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"; mkdir -p "$repo/build"
cmd='i686-w64-mingw32-gcc -std=gnu11 -O2 -Wall -Wextra -Wno-cast-function-type -Wno-missing-field-initializers -shared -static-libgcc -s -fno-ident -Wl,--no-insert-timestamp -Wl,--kill-at \
  -o build/dinput8.dll loader/loader.c loader/video.c loader/interp.c loader/record.c loader/state.c loader/wrap.c loader/pack.c loader/menu.c loader/options.c -ldxguid -luser32 -lgdi32 -lwinmm'
if command -v i686-w64-mingw32-gcc >/dev/null; then (cd "$repo" && eval "$cmd")
else
    e="$(command -v podman || command -v docker)"
    "$e" image exists daytona3-build:2 2>/dev/null || "$e" build -q -t daytona3-build:2 -f "$repo/packaging/Containerfile" "$repo/packaging"
    "$e" run --rm -v "$repo:/src:Z" -w /src daytona3-build:2 bash -c "$cmd"
fi
ls -la "$repo/build/dinput8.dll"
