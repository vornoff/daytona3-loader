#!/usr/bin/env bash
# Downloads the third-party parts of the packages into .work (Qt for Python, Python for Windows). Versions are pinned.
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")/.."; mkdir -p .work
qt=6.12.1; py=3.13.9
get() { local d="$1"; shift; [[ -n "$(ls "$d"/*.whl 2>/dev/null)" ]] || python3 -m pip download -q --no-deps --only-binary=:all: "$@" --python-version 3.12 --abi abi3 -d "$d" "PySide6-Essentials==$qt" "shiboken6==$qt"; }
get .work/wheels-linux --platform manylinux_2_28_x86_64 --platform manylinux_2_34_x86_64
get .work/wheels-win --platform win_amd64
for p in linux:pyside win:pyside-win; do d=".work/${p#*:}"; [[ -d "$d/PySide6" ]] || { mkdir -p "$d"; for f in .work/wheels-${p%:*}/*.whl; do unzip -qo "$f" -d "$d"; done; }; done
mkdir -p .work/pywin; [[ -f .work/pywin/python-$py-embed-amd64.zip ]] || curl -fL -o ".work/pywin/python-$py-embed-amd64.zip" "https://www.python.org/ftp/python/$py/python-$py-embed-amd64.zip"
# GE-Proton for the AppImage, checked against a pinned SHA-512
ge=GE-Proton11-12; sum=2e37447902529c9fc39138dc0b3f24aed3513b59a190b825e6b4a668e49e2033bdf6b8a7998e8686e067bbb3f61f3a6633e2408f0cc96f6dad983bd18e2db31e
if [[ "${1:-}" == linux && ! -d ".work/ge/unpacked/$ge-x86_64" ]]; then
    mkdir -p .work/ge; echo "$sum  .work/ge/GE.tar.gz" | sha512sum -c --quiet 2>/dev/null || curl -fL -o .work/ge/GE.tar.gz "https://github.com/GloriousEggroll/proton-ge-custom/releases/download/$ge/$ge-x86_64.tar.gz"
    echo "$sum  .work/ge/GE.tar.gz" | sha512sum -c --quiet
    rm -rf .work/ge/tmp; mkdir .work/ge/tmp; tar -xzf .work/ge/GE.tar.gz -C .work/ge/tmp; rm -rf .work/ge/unpacked; mv .work/ge/tmp .work/ge/unpacked
fi
