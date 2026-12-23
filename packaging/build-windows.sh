#!/usr/bin/env bash
# Builds release/Daytona3-Loader-<version>-windows.zip (portable: Python, Qt, loader, input program and a small starter EXE).
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")/.."; v="$(cat VERSION)"; eng="$(command -v podman || command -v docker)"
packaging/fetch.sh; loader/build.sh; input/build.sh
W=".work/win/Daytona3-Loader"; rm -rf .work/win; mkdir -p "$W/app/build" "$W/python" release
unzip -q .work/pywin/python-*-embed-amd64.zip -d "$W/python"
python3 packaging/prune-qt.py .work/pyside-win "$W/python/site" win
printf 'python313.zip\n.\nsite\n' > "$W/python/python313._pth"
cp -r launcher "$W/app/"; rm -rf "$W/app/launcher/__pycache__"; cp VERSION "$W/app/"; cp build/{dinput8.dll,d3input.exe,SDL2.dll} "$W/app/build/"
python3 packaging/windows/icon.py launcher/icon.svg .work/win/icon.ico
printf '1 ICON "icon.ico"\n1 24 "app.manifest"\n' > .work/win/app.rc; cp packaging/windows/app.manifest .work/win/
"$eng" run --rm -v "$PWD:/src:Z" -w /src daytona3-build:2 bash -c "
    set -e; cd .work/win; i686-w64-mingw32-windres app.rc -O coff -o app.o
    i686-w64-mingw32-gcc -std=gnu11 -O2 -Wall -municode -mwindows -static-libgcc -o 'Daytona3-Loader/Daytona 3 Loader.exe' ../../packaging/windows/starter.c app.o"
mkdir -p "$W/licenses"; cp packaging/third-party.md launcher/fonts/{OFL,D3Symbols-LICENSE}.txt "$W/licenses/"; cp LICENSE README.md "$W/"
rm -f "release/Daytona3-Loader-$v-windows.zip"; (cd .work/win && zip -qr -9 "../../release/Daytona3-Loader-$v-windows.zip" Daytona3-Loader)
(cd release && sha256sum "Daytona3-Loader-$v-windows.zip" > "Daytona3-Loader-$v-windows.zip.sha256"); ls -la release
