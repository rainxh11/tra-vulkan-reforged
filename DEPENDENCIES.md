# Vendored dependencies and provenance

The repository contains source snapshots, not nested Git repositories. Upstream
license files are preserved in each tree; the release notices are in `license/`.

| Dependency | Snapshot / source |
| --- | --- |
| DXVK, patched | [3.1.1](https://github.com/doitsujin/dxvk), plus the custom effects already integrated into vendor/dxvk |
| DXBC-SPIRV, libdisplay-info, Vulkan-Headers, SPIRV-Headers | Complete DXVK dependency snapshots beneath vendor/dxvk; exact content recorded in VENDOR-MANIFEST.sha256 |
| SDL3 | [3.4.0](https://github.com/libsdl-org/SDL/tree/release-3.4.0), commit a962f40bbba175e9716557a25d5d7965f134a3d3 |
| Opus | [1.5.2](https://github.com/xiph/opus/tree/v1.5.2) |
| Zstandard | [1.5.7](https://github.com/facebook/zstd/tree/v1.5.7), plus the generated standalone decompressor |
| Radeon Rays | [4.1](https://github.com/GPUOpen-LibrariesAndSDKs/RadeonRays_SDK/tree/4.1), commit 0ae7b214b8dcfb1efe22e0ab3ef6b3788ebd186c, TRA bridge patch applied |
| spdlog / bundled fmt | [1.15.3](https://github.com/gabime/spdlog/tree/v1.15.3), commit 6fa36017cfd5731d617e1a934f0e5ea9c4445b13 |
| FidelityFX SDK | [1.1.4](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/v1.1.4), headers + prebuilt x64 Vulkan/Brixelizer/GI/denoiser SDK libraries |
| Clay | [Clay](https://github.com/nicbarker/clay), source/header + license in tools/vendor/clay |
| toml++ | [3.4.0](https://github.com/marzer/tomlplusplus/tree/v3.4.0), header + license in tools/vendor |
| SMAA | [reference](https://github.com/iryoku/smaa), source and lookup tables in tools/vendor/smaa and vendor/dxvk |
| ImGui | [1.91.9](https://github.com/ocornut/imgui/tree/v1.91.9), integrated snapshot in vendor/dxvk/src/dxvk/imgui |
| Vulkan loader import library | x64 SDK import library, vendor/vulkan/vulkan-x64.lib; the installed GPU driver supplies vulkan-1.dll |

To rebuild the precompiled FidelityFX SDK dependency libraries themselves, use the
upstream SDK 1.1.4 source/build guide and its Vulkan backend/effect targets. The
provided runtime build links the included SDK libraries and does not rebuild
those four third-party static libraries. All game-specific worker sources are here.

The project MIT license applies to original project contributions, not to the
upstream dependencies. See [LICENSING.md](LICENSING.md) for the licensing scope.
