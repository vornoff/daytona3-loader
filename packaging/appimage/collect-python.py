#!/usr/bin/env python3
"""Runs in the build container (Ubuntu 24.04): copies Python and the libraries that hosts often lack into an AppDir."""
import glob, os, re, shutil, subprocess, sys
APP = sys.argv[1]; LIB = APP + '/usr/lib'; V = f'{sys.version_info.major}.{sys.version_info.minor}'; ARCH = '/usr/lib/x86_64-linux-gnu'
# taken from the host; libxkbcommon must match the keyboard data and X server of the host
HOST = re.compile(r'^(ld-linux.*|libc|libm|libdl|libpthread|librt|libutil|libresolv|libstdc\+\+|libgcc_s|libxcb|libX11.*|libXau|libXdmcp|libGL.*|libEGL|libz|libexpat|libfontconfig|libfreetype|libdbus-1|libglib.*|libpng.*|libbsd|libmd|libselinux|libuuid|libxkbcommon.*|libxcb-(xkb|shm|render|randr|shape|sync|xfixes|glx|dri.*))\.so.*$')
os.makedirs(APP + '/usr/bin', exist_ok=True); os.makedirs(LIB, exist_ok=True); shutil.copy2(os.path.realpath(f'/usr/bin/python{V}'), APP + '/usr/bin/python3')
skip = {'test', 'idlelib', 'tkinter', 'turtledemo', 'ensurepip', 'lib2to3', 'pydoc_data', '__pycache__', 'venv', f'config-{V}-x86_64-linux-gnu', 'sitecustomize.py', 'EXTERNALLY-MANAGED'}
shutil.copytree(f'/usr/lib/python{V}', f'{LIB}/python{V}', ignore=lambda d, n: [x for x in n if x in skip])
libs = {}
def need(p):
    for m in re.finditer(r'(\S+) => (/\S+)', subprocess.run(['ldd', p], capture_output=True, text=True).stdout):
        if not HOST.match(m[1]) and m[1] not in libs: libs[m[1]] = m[2]; need(m[2])
need(f'/usr/bin/python{V}')
for so in glob.glob(f'/usr/lib/python{V}/lib-dynload/*.so'): need(so)
for n in ('libxcb-cursor.so.0', 'libxcb-icccm.so.4', 'libxcb-image.so.0', 'libxcb-keysyms.so.1', 'libxcb-render-util.so.0', 'libxcb-xinerama.so.0'):
    p = f'{ARCH}/{n}'
    if os.path.exists(p): libs[n] = p; need(p)
for n, p in libs.items(): shutil.copy2(os.path.realpath(p), f'{LIB}/{n}')
def rpath(p, r): subprocess.run(['patchelf', '--force-rpath', '--set-rpath', r, p], check=True)
rpath(APP + '/usr/bin/python3', '$ORIGIN/../lib')
for n in libs: rpath(f'{LIB}/{n}', '$ORIGIN')
for so in glob.glob(f'{LIB}/python{V}/lib-dynload/*.so'): rpath(so, '$ORIGIN/../..')
# licences of the copied packages
doc = APP + '/usr/share/doc/third-party'; os.makedirs(doc, exist_ok=True); names = set()
for p in [f'/usr/bin/python{V}', *libs.values()]:
    for q in (p, os.path.realpath(p), os.path.realpath(p).replace('/usr/lib', '/lib', 1)):
        r = subprocess.run(['dpkg', '-S', q], capture_output=True, text=True)
        if r.returncode == 0: names.add(r.stdout.split(':')[0]); break
for n in sorted(names):
    if os.path.exists(f'/usr/share/doc/{n}/copyright'): shutil.copyfile(f'/usr/share/doc/{n}/copyright', f'{doc}/{n}.copyright')
print(f'Python {V}, {len(libs)} libraries')
