#!/usr/bin/env bash
# Builds release/Daytona3-Loader-<version>-x86_64.AppImage. Needs podman or docker, python3 with pip, curl, unzip.
#   APPIMAGETOOL=/path/to/appimagetool packaging/build-appimage.sh
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")/.."; v="$(cat VERSION)"; eng="$(command -v podman || command -v docker)"
tool="${APPIMAGETOOL:-$(command -v appimagetool || true)}"; [[ -x "$tool" ]] || { echo "appimagetool not found (set APPIMAGETOOL)" >&2; exit 1; }
"$eng" image inspect daytona3-build:2 >/dev/null 2>&1 || "$eng" build -t daytona3-build:2 -f packaging/Containerfile packaging
packaging/fetch.sh linux; loader/build.sh; input/build.sh
A=.work/AppDir; rm -rf "$A"; P="$A/usr/share/daytona3-loader"; mkdir -p "$P/build" "$A/usr/share/doc/third-party" release
python3 packaging/prune-qt.py .work/pyside "$P/python" linux
"$eng" run --rm -v "$PWD:/src:Z" -w /src daytona3-build:2 python3 packaging/appimage/collect-python.py "$A"
packaging/appimage/collect-wine.sh .work/ge/unpacked/GE-Proton*-x86_64 "$P/$(basename .work/ge/unpacked/GE-Proton*-x86_64 -x86_64)"
cp -r launcher "$P/"; rm -rf "$P/launcher/__pycache__"; cp VERSION LICENSE README.md "$P/"; cp build/{dinput8.dll,d3input,libSDL2-2.0.so.0} "$P/build/"
cp packaging/third-party.md launcher/fonts/{OFL,D3Symbols-LICENSE}.txt "$A/usr/share/doc/third-party/"
cp packaging/appimage/AppRun packaging/appimage/setup.py packaging/appimage/daytona3-loader.desktop "$A/"; cp launcher/icon.svg "$A/daytona3-loader.svg"; ln -s daytona3-loader.svg "$A/.DirIcon"
ARCH=x86_64 "$tool" --appimage-extract-and-run --no-appstream "$A" "release/.new.AppImage" 2>&1 | tail -3
mv -f release/.new.AppImage "release/Daytona3-Loader-$v-x86_64.AppImage"      # the old file may still be running
(cd release && sha256sum "Daytona3-Loader-$v-x86_64.AppImage" > "Daytona3-Loader-$v-x86_64.AppImage.sha256"); ls -la release
