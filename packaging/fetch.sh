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
