# Build verification

The new `build.cmd` completed successfully on Windows with Clang 22.1.8,
MSVC/Windows SDK, CMake 3.31, Meson 1.12.1, and glslang 16.6.0.
The x86 native DLLs, SDL3, DXVK renderer, Radeon Rays, setup launcher, and x64
GI worker all built; the game patch reproduced the release tra.exe SHA-256
b9dea28024af78323661e6841f8c1b7b401727b78a2d7cb11935196359adc710.
The binaries ZIP build step and its CRC check passed. The dependency SDK
libraries were linked as described in DEPENDENCIES.md.

This verifies compilation, linking, architecture selection and executable-patch
reproduction. It does not claim a new gameplay acceptance pass on all rebuilt
binaries. The separate supplied GitHub binaries package uses the existing
release runtime. Build scratch and test copies were removed after verification.
