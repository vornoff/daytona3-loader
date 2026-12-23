#!/usr/bin/env bash
# collect-wine.sh <GE-Proton folder> <target>: copies the parts of GE-Proton that the game needs, files unchanged.
# Left out: Gecko, Mono, the Steam scripts, Direct3D 12, media, speech and VR parts.
# i386-unix stays although nothing in it is loaded: without that folder Wine cannot create a WoW64 prefix.
set -euo pipefail
src="$1"; dst="$2"; f="$src/files"; mkdir -p "$dst/files/bin" "$dst/files/lib/wine/dxvk" "$dst/files/share/wine"
cp "$f/bin/wine" "$f/bin/wineserver" "$dst/files/bin/"
cp -r "$f/lib/wine/i386-windows" "$f/lib/wine/x86_64-windows" "$f/lib/wine/x86_64-unix" "$f/lib/wine/i386-unix" "$dst/files/lib/wine/"
cp -r "$f/lib/wine/dxvk/i386-windows" "$dst/files/lib/wine/dxvk/"
cp -r "$f/share/wine/fonts" "$f/share/wine/nls" "$f/share/wine/winmd" "$f/share/wine/wine.inf" "$dst/files/share/wine/"
for n in winedmo wineopenxr protontts windows.media.speech vrclient vrclient_x64 amd_ags_x64; do rm -f "$dst/files/lib/wine/x86_64-unix/$n.so"; done
cp "$src/LICENSE" "$src/version" "$dst/"; chmod -R u+w "$dst"
