# Qt 6.8.3 attribution bundle

These files accompany the Windows development package built with the shared
Qt 6.8.3 msvc2022_64 SDK. The SDK's unmodified SPDX bill of materials is
`qtbase-6.8.3.spdx.json`. It records its build configuration, file inventory,
component copyrights and dependencies, including components not shipped by
this terminal. Those upstream build paths are provenance, not user settings.

The `LICENSES/`, attribution JSON and referenced licence files are unmodified
files from Qt qtbase commit `c07c2d5a527a644d36e7853d55132ae38921682f`:
https://github.com/qt/qtbase/tree/c07c2d5a527a644d36e7853d55132ae38921682f
`inventory.json` records their original relative paths, sizes and SHA-256.
The broad qtbase attribution bundle includes build support and optional
components; inclusion does not mean that every component is loaded.

The terminal uses shared QtCore, QtGui, QtWidgets and qwindows. Their open
source distribution may use LGPL-3.0-only (with GPLv3 text supplied). The
small Qt EntryPoint library is separately BSD-3-Clause, including its static
entry-point linkage. FreeType's FTL licence is the selected compatible
alternative; its alternate GPL-2.0-only text is retained as upstream material,
not selected for this combined package. Third-party portions retain their
individual notices, including PCRE2, zlib, PNG, FreeType, HarfBuzz and wintab.

The source archive for this exact upstream revision is:
https://github.com/qt/qtbase/archive/c07c2d5a527a644d36e7853d55132ae38921682f.tar.gz
Qt's source build instructions are https://doc.qt.io/qt-6.8/windows-building.html
and licensing information is https://doc.qt.io/qt-6.8/licensing.html.
Before publishing a binary release, stage and verify the exact corresponding
Qt source (including any SDK patches and build configuration), terminal and
linked project sources beside that release and provide durable download links.
The upstream archive alone is not a claim that a modified SDK is reproduced.
No corresponding-source release has been published by this preparation work.

An interface-compatible replacement Qt build can replace the adjacent shared
DLLs and platform plugin. No signature or hash check prevents replacement.
Keep a consistent Qt configuration/architecture and rebuild the terminal as
needed using the public build guide. Debug CRT files are development-only.
Do not apply the terminal owner's GPL notice to these upstream files.
