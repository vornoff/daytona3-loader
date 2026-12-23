#!/usr/bin/env python3
"""Copies the part of PySide6 that the launcher needs:  prune-qt.py <unpacked wheels> <destination> linux|win"""
import os, re, shutil, sys
src, dst, kind = sys.argv[1:4]; win = kind == 'win'
MODS = ['Core', 'Gui', 'Network', 'Qml', 'Quick', 'OpenGL', 'QmlModels', 'QmlMeta', 'QmlWorkerScript', 'QuickControls2', 'QuickControls2Impl', 'QuickControls2Basic', 'QuickControls2BasicStyleImpl',
        'QuickTemplates2', 'QuickLayouts', 'QuickEffects', 'QuickShapes', 'QuickDialogs2', 'QuickDialogs2QuickImpl', 'QuickDialogs2Utils', 'LabsFolderListModel', 'Svg', 'DBus', 'XcbQpa', 'WaylandClient',
        'WaylandEglClientHwIntegration', 'WlShellIntegration', 'EglFSDeviceIntegration', 'Widgets']
shutil.rmtree(dst, ignore_errors=True); os.makedirs(dst + '/PySide6')
shutil.copytree(src + '/shiboken6', dst + '/shiboken6', ignore=shutil.ignore_patterns('__pycache__'))
S, D = src + '/PySide6', dst + '/PySide6'; Q = '' if win else 'Qt/'
def cp(rel):
    a, b = os.path.join(S, rel), os.path.join(D, rel); os.makedirs(os.path.dirname(b), exist_ok=True)
    if os.path.isdir(a): shutil.copytree(a, b, ignore=shutil.ignore_patterns('*.qmltypes', '*.debug', 'designer', 'objects-*'), dirs_exist_ok=True)
    elif os.path.exists(a): shutil.copy2(a, b)
    else: print('missing', rel)
for f in os.listdir(S):
    p = os.path.join(S, f)
    if not os.path.isfile(p): continue
    m = re.match(r'Qt(\w+?)\.(abi3\.so|pyd)$', f)
    if m: ok = m[1] in ('Core', 'Gui', 'Network', 'Qml', 'Quick', 'OpenGL')
    elif win and f.lower().startswith('qt6'): ok = f[3:-4] in MODS
    else: ok = f.endswith('.py') or f.startswith('libpyside6') or (win and re.match(r'(?i)(pyside6.*|msvcp.*|vcruntime.*|concrt.*)\.dll$', f))
    if ok: cp(f)
if not win:
    for f in os.listdir(S + '/Qt/lib'):
        m = re.match(r'libQt6(\w+)\.so', f)
        if (m and m[1] in MODS) or f.startswith('libicu'): cp('Qt/lib/' + f)
for d in ['QtQml', 'QtQuick/Window', 'QtQuick/Dialogs', 'QtQuick/Templates', 'QtQuick/Controls/Basic', 'QtQuick/Controls/impl', 'QtQuick/Layouts', 'QtQuick/Effects', 'QtQuick/Shapes', 'Qt/labs/folderlistmodel']: cp(Q + 'qml/' + d)
for d in ('QtQuick', 'QtQuick/Controls'):
    for f in os.listdir(os.path.join(S, Q + 'qml', d)):
        if os.path.isfile(os.path.join(S, Q + 'qml', d, f)) and not f.endswith('.qmltypes'): cp(f'{Q}qml/{d}/{f}')
plug = ['platforms/qwindows.dll', 'platforms/qoffscreen.dll', 'imageformats/qsvg.dll', 'iconengines/qsvgicon.dll'] if win else \
       ['platforms/libqxcb.so', 'platforms/libqwayland.so', 'platforms/libqoffscreen.so', 'imageformats/libqsvg.so', 'iconengines/libqsvgicon.so', 'platformthemes/libqxdgdesktopportal.so',
        'xcbglintegrations', 'wayland-shell-integration', 'wayland-graphics-integration-client', 'wayland-decoration-client']
for f in plug: cp(f'{Q}plugins/{f}' if win else f'Qt/plugins/{f}')
n = sum(os.path.getsize(os.path.join(r, f)) for r, _, fs in os.walk(dst) for f in fs); print(f'Qt: {n >> 20} MB')
