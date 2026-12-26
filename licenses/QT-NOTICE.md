# Qt notice

The prebuilt `talise-config` GUI is dynamically linked against **Qt 6.2.4** as shipped with Ubuntu 22.04
(libQt6Core, libQt6Gui, libQt6Widgets; libQt6DBus is pulled in at run time). Qt is not modified and not
included in the binary.

Qt is licensed under the GNU Lesser General Public License v3.0 (`LGPL-3.0.txt`), which incorporates the GNU
General Public License v3.0 (`GPL-3.0.txt`). Qt is a trademark of The Qt Company Ltd.

* Qt source: https://download.qt.io/archive/qt/6.2/6.2.4/ and the Ubuntu source package `qt6-base`.
* You may replace the Qt libraries with your own build of a compatible Qt 6 version: the GUI loads them
  through the normal dynamic linker (for example by placing them earlier in `LD_LIBRARY_PATH`), and the
  GUI's own source is in this repository, so it can be relinked.
* The GUI's own code is MIT (see `LICENSE`).

Any package that contains the GUI binary must also contain `LICENSE`, this file, `LGPL-3.0.txt` and `GPL-3.0.txt`.
