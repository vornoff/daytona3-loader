#!/usr/bin/env python3
"""Runs in the build container (Ubuntu 24.04): copies Python and libraries into an AppDir that already contains Qt.

usr/lib           libraries only Python uses, found through its RPATH
usr/lib/fallback  everything else that Python, Qt, SDL and Wine may need; setup.py offers a file only if the host lacks it"""
import glob, os, re, shutil, subprocess, sys
APP = sys.argv[1]; LIB = APP + '/usr/lib'; FB = LIB + '/fallback'; V = f'{sys.version_info.major}.{sys.version_info.minor}'; ARCH = '/usr/lib/x86_64-linux-gnu'
QT = APP + '/usr/share/daytona3-loader/python/PySide6'
GLIBC = re.compile(r'^(ld-linux.*|libc|libm|libdl|libpthread|librt|libutil|libresolv|libanl)\.so.*$')
# shared with the graphics drivers and desktop libraries of the host, so its own version comes first
SHARED = re.compile(r'^(libstdc\+\+|libgcc_s|libz|libexpat|libuuid)\.so.*$')
os.makedirs(APP + '/usr/bin', exist_ok=True); os.makedirs(FB); shutil.copy2(os.path.realpath(f'/usr/bin/python{V}'), APP + '/usr/bin/python3')
skip = {'test', 'idlelib', 'tkinter', 'turtledemo', 'ensurepip', 'lib2to3', 'pydoc_data', '__pycache__', 'venv', f'config-{V}-x86_64-linux-gnu', 'sitecustomize.py', 'EXTERNALLY-MANAGED'}
shutil.copytree(f'/usr/lib/python{V}', f'{LIB}/python{V}', ignore=lambda d, n: [x for x in n if x in skip])
libs, fall, missing = {}, {}, set()


def ldd(p):
    out = subprocess.run(['ldd', p], capture_output=True, text=True).stdout
    missing.update(f'{m[1]} ({os.path.basename(p)})' for m in re.finditer(r'(\S+) => not found', out) if not m[1].startswith('libQt6'))  # Qt modules left out by prune-qt.py
    return [(m[1], m[2]) for m in re.finditer(r'(\S+) => (/\S+)', out) if not GLIBC.match(m[1]) and not os.path.realpath(m[2]).startswith(os.path.realpath(APP))]


for p in [f'/usr/bin/python{V}', *glob.glob(f'/usr/lib/python{V}/lib-dynload/*.so')]:
    for n, q in ldd(p): (fall if SHARED.match(n) else libs)[n] = q
# opened at run time by Wine, SDL and Qt
for n in ('X11.so.6', 'X11-xcb.so.1', 'Xext.so.6', 'Xcomposite.so.1', 'Xcursor.so.1', 'Xfixes.so.3', 'Xinerama.so.1', 'Xi.so.6', 'Xrandr.so.2', 'Xrender.so.1', 'Xxf86vm.so.1', 'Xss.so.1',
          'freetype.so.6', 'fontconfig.so.1', 'gnutls.so.30', 'dbus-1.so.3', 'vulkan.so.1', 'GL.so.1', 'EGL.so.1', 'udev.so.1', 'pulse.so.0', 'asound.so.2',
          'wayland-client.so.0', 'wayland-cursor.so.0', 'wayland-egl.so.1', 'xkbcommon.so.0', 'xkbcommon-x11.so.0', 'xkbregistry.so.0'):
    fall['lib' + n] = f'{ARCH}/lib{n}'; fall.update(ldd(f'{ARCH}/lib{n}'))
for p in glob.glob(QT + '/**/*.so*', recursive=True) + [f'{ARCH}/libSDL2-2.0.so.0']: fall.update(ldd(p))
if missing: sys.exit('missing in the build container: ' + ', '.join(sorted(missing)))
for d, x in ((LIB, libs), (FB, fall)):
    for n, p in x.items(): shutil.copy2(os.path.realpath(p), f'{d}/{n}')


def rpath(p, r): subprocess.run(['patchelf', '--force-rpath', '--set-rpath', r, p], check=True)
rpath(APP + '/usr/bin/python3', '$ORIGIN/../lib')
for n in libs: rpath(f'{LIB}/{n}', '$ORIGIN')
for so in glob.glob(f'{LIB}/python{V}/lib-dynload/*.so'): rpath(so, '$ORIGIN/../..')
# licences of the copied packages
doc = APP + '/usr/share/doc/third-party'; os.makedirs(doc, exist_ok=True); names = set()
for p in [f'/usr/bin/python{V}', *libs.values(), *fall.values()]:
    for q in (p, os.path.realpath(p), os.path.realpath(p).replace('/usr/lib', '/lib', 1)):
        r = subprocess.run(['dpkg', '-S', q], capture_output=True, text=True)
        if r.returncode == 0: names.add(r.stdout.split(':')[0]); break
for n in sorted(names):
    if os.path.exists(f'/usr/share/doc/{n}/copyright'): shutil.copyfile(f'/usr/share/doc/{n}/copyright', f'{doc}/{n}.copyright')
print(f'Python {V}, {len(libs)} libraries, {len(fall)} fallbacks')
