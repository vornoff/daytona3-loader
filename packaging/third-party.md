# Third-party software in the packages

| Part | Licence | Source |
|---|---|---|
| Qt 6 and Qt for Python (PySide6, shiboken6) 6.12.1, unmodified files of the official wheels | LGPL-3.0 | https://download.qt.io/official_releases/QtForPython/ and https://download.qt.io/official_releases/qt/ |
| Python (Linux: Ubuntu 24.04 package, Windows: embeddable package 3.13.9) | PSF-2.0 | https://www.python.org/ |
| SDL 2 (Linux: Ubuntu 24.04 package, Windows: 2.32.10) | Zlib | https://github.com/libsdl-org/SDL |
| Barlow Condensed | OFL-1.1 | https://github.com/google/fonts/tree/main/ofl/barlowcondensed |

The Qt libraries are separate files and can be replaced by the user. The AppImage also contains libraries of Ubuntu 24.04
packages; their licences are the `*.copyright` files next to this file, their sources are at https://launchpad.net/ubuntu.
GE-Proton is not included, the launcher downloads it from its GitHub release on request.
