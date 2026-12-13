# Microsoft C++ runtime

The Windows Release package copies the Visual Studio redistributable runtime
chosen by CMake's InstallRequiredSystemLibraries. The qualified build used
Visual Studio 2022, MSVC tools 14.44.35207 and runtime 14.44.35112. These
Microsoft binaries are not licensed under this project's GPL grant.

`Redist.txt` is the unmodified list supplied with the development installation.
The current official list and conditions are at:
https://learn.microsoft.com/en-us/visualstudio/releases/2022/redistribution
Redistribution is subject to the applicable Visual Studio licence; only the
unmodified allowed Release files are included. Debug runtime files staged by
the Visual Studio development workspace must not be included in a release.
A downstream packager must use a properly licensed toolchain and preserve the
applicable redistribution terms. This notice is not a new licence grant.
