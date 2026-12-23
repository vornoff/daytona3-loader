#!/usr/bin/env bash
# Builds release/Daytona3-Loader-<version>-x86_64.AppImage. Needs podman or docker, python3 with pip, curl, unzip.
#   APPIMAGETOOL=/path/to/appimagetool packaging/build-appimage.sh
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")/.."; v="$(cat VERSION)"; eng="$(command -v podman || command -v docker)"
tool="${APPIMAGETOOL:-$(command -v appimagetool || true)}"; [[ -x "$tool" ]] || { echo "appimagetool not found (set APPIMAGETOOL)" >&2; exit 1; }
"$eng" image inspect daytona3-build >/dev/null 2>&1 || "$eng" build -t daytona3-build -f packaging/Containerfile packaging
packaging/fetch.sh; loader/build.sh; input/build.sh
A=.work/AppDir; rm -rf "$A"; P="$A/usr/share/daytona3-loader"; mkdir -p "$P/build" "$A/usr/share/doc/third-party" release
"$eng" run --rm -v "$PWD:/src:Z" -w /src daytona3-build python3 packaging/appimage/collect-python.py "$A"
python3 packaging/prune-qt.py .work/pyside "$P/python" linux
cp -r launcher "$P/"; rm -rf "$P/launcher/__pycache__"; cp VERSION LICENSE README.md "$P/"; cp build/{dinput8.dll,d3input,libSDL2-2.0.so.0} "$P/build/"
cp packaging/third-party.md launcher/fonts/OFL.txt "$A/usr/share/doc/third-party/"
cp packaging/appimage/AppRun packaging/appimage/daytona3-loader.desktop "$A/"; cp launcher/icon.svg "$A/daytona3-loader.svg"; ln -s daytona3-loader.svg "$A/.DirIcon"
ARCH=x86_64 "$tool" --appimage-extract-and-run --no-appstream "$A" "release/Daytona3-Loader-$v-x86_64.AppImage" 2>&1 | tail -3
(cd release && sha256sum "Daytona3-Loader-$v-x86_64.AppImage" > "Daytona3-Loader-$v-x86_64.AppImage.sha256"); ls -la release
