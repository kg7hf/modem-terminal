# Dependencies and redistribution

Owned terminal source and documentation are Copyright (C) 2026 Paul R. Decker,
GPL-3.0-or-later; see [COPYING](COPYING). Dependencies retain their own terms.
The public core and radio packages use their supplied GPL notices. Include
those packages' complete source and notices when distributing linked binaries.

Windows packages use shared Qt 6.8.3 and the Microsoft Release C++ runtime.
See [Qt's exact notices and source plan](third_party/qtbase-6.8.3/README.md)
and [Microsoft runtime terms](third_party/microsoft/README.md). The included
Qt notices describe the reviewed SDK, not an arbitrary replacement SDK.
Retain the actual SDK's attribution and corresponding source when rebuilding.
Linux builds use system Qt, libcurl and runtime packages; they are not copied
by this project's install rules. If bundling them, retain the exact distro
packages' licences, notices and source obligations as well.

Tests fetch Catch2 v3.16.0 at the immutable revision in the CMake files. Catch2
is BSL-1.0 and is not installed into the operator runtime. Its source includes
its licence. The independent ION2G waveform test package carries its own
COPYING, capture credit and regeneration description; do not strip them.

Source export and local rehearsal do not publish a binary. Before binary
publication, verify the installed notice files, exact dependency versions,
Release-only runtime, and accessible corresponding source downloads. No
private runner, credential, local fixture path or private Git pin is required
by the public source build.
