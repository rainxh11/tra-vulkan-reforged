# Tomb Raider: Anniversary — Vulkan Reforged

**Experimental Path Tracing, 4× AI Textures & High-Poly Meshes**

Version 1.2

## Short description

A Vulkan renderer with experimental path tracing, 4× AI-upscaled textures, high-poly meshes, DualSense and Xbox controller support, portable saves, intro and copyright screen skips, loading screen skip, and a modernized setup dialog.

## Full description

### Description

Vulkan Reforged modernizes the PC version of Tomb Raider: Anniversary with a modified DXVK renderer, custom native components, and repacked assets. The game remains a 32-bit executable; a separate 64-bit Vulkan worker supplies experimental FidelityFX global illumination and supported hardware-shadow work.

The visual upgrade combines 4× AI-upscaled textures with refined Lara meshes and optional world tessellation. Experimental path tracing builds on the game's original baked lighting, adding ray-traced occlusion, sun shadowing, indirect/specular lighting, and captured-scene reflections on supported water surfaces. This is an experimental hybrid renderer, with visible limitations and a higher GPU cost than the original game.

### Main features

- **Experimental path-traced lighting and reflections.** A custom Vulkan path tracer uses Radeon Rays, temporal/spatial denoising, and an AMD FidelityFX Brixelizer GI worker. Supported water surfaces reflect the captured scene, including geometry outside the current screen view when available in that capture.
- **4× AI-upscaled textures.** World and character textures have four times their source width and height, with outputs reaching 8192×8192. Character textures receive a High Fidelity pass, including targeted color correction for Lara's skin. This is a 4× upscale rather than a uniform 4K texture set.
- **High-poly mesh options.** The repack includes refined Lara meshes. Optional runtime refinement adds eight times the triangle count to supported Lara meshes after skinning, while retaining material boundaries.
- **Vulkan world tessellation and relief.** Supported floors, walls, and rock surfaces can receive configurable GPU subdivision and procedural geometric relief. Collision retains the original geometry. World tessellation is bypassed while path tracing is active to keep traced and rasterized surfaces aligned.
- **Modern image-quality controls.** SMAA Ultra, adapted CACAO/ASSAO ambient occlusion, a custom GTAO-style mode, anisotropic filtering, borderless fullscreen, an adjustable FPS cap, and optional SDR-to-HDR conversion.
- **New Clay settings window.** Open `setup_launcher.exe` for Display Settings and Advanced tabs. Advanced controls update `tweaks.toml`, `geometry.toml`, and `dxvk.conf`; Save applies changes, Cancel discards drafts, and Reset tab resets the selected page or file. The launcher runs the adjacent `tra.exe -setup`.
- **Controller support.** An SDL3-backed XInput bridge supports Xbox-style controllers and compatible DualSense input.
- **100 manual save slots per profile.** The native save list, loading, saving, and capacity checks now support 100 slots. Autosave remains separate. Yes/No confirmation buttons work with the expanded list.
- **Portable operation.** Saves and settings live in `user_data` beside the executable. The release package includes clean configuration files and excludes personal saves, profiles, logs, and generated shader caches.

### New .trazst archive and Opus audio

The numbered Bigfile volumes are consolidated into **`bigfile.trazst`**, a custom indexed archive with the `TRAZREL1` signature. The runtime presents the virtual volumes expected by the game and decompresses independently addressable **1 MiB Zstandard blocks** as needed. The game reads the single archive directly; players do not need to unpack it before launching.

The archive also contains **4,182 Ogg Opus audio assets**. The custom I/O layer decodes Opus in memory and adapts the samples to the audio layout expected by the original engine. Opus encoding and the compatibility conversion are lossy; this is a smaller replacement audio representation, not a lossless restoration. Music, dialogue, and sound-bank/stream audio use this runtime integration.

### Bink video DLL removal

The executable's Bink video calls are patched to no-op stubs and the **`binkw32.dll` dependency is removed**. Bink movie playback is disabled, so the original Bink intro/movie sequences are skipped. The release does not require the Bink DLL or loose `.bik` movie files. Audio repacking is handled separately through the Opus-backed archive.

### Downloads and mirrors

- [Nexus Mods — Data Only download](https://www.nexusmods.com/games/tombraideranniversary/mods/154): contains only `bigfile.trazst`.
- [Latest GitHub binaries](https://github.com/rainxh11/tra-vulkan-reforged/releases/latest): the current runtime EXE/DLL package, configuration files, documentation, and licenses.
- [Google Drive mirror — data and binaries](https://drive.google.com/drive/u/0/folders/1827STpR9Hb6oOsHymnQJcbq3Exr3N-uo): an alternative download location for both packages.

**Google Drive binaries may be outdated.** After downloading from Drive, install the latest Binaries ZIP from the GitHub release over the same game folder. Close the game first and preserve your existing `user_data` saves and customized configuration files when updating.

### Installation instructions

The Nexus **Data Only** ZIP contains exactly one file: **`bigfile.trazst`**. It contains no EXE, DLL, configuration, license, or text files. The matching GitHub Binaries ZIP (or your own build output) supplies the executables, DLLs, a **`license/`** folder, README/version/release notes, descriptions, and **`user_data/`** with clean default configuration files. Install the matching native binaries separately using either option below. Close the game before updating and preserve existing saves and settings in `user_data`.

#### Option 1: Download prebuilt binaries

1. Extract the Nexus **Vulkan Reforged 1.2 Data Only** ZIP to a writable game folder.
2. Open the [latest GitHub release](https://github.com/rainxh11/tra-vulkan-reforged/releases/latest) and download the matching **Binaries** ZIP containing the EXE and DLL files.
3. Extract the binaries ZIP into the same folder, beside `bigfile.trazst`. Keep every runtime file together; replace matching binaries when updating.
4. Open **`setup_launcher.exe`**, configure Display Settings and Advanced options, click **Save settings**, then start **`tra.exe`**.

#### Option 2: Build it yourself

1. Extract the same Nexus **Data Only** ZIP.
2. Clone [rainxh11/tra-vulkan-reforged](https://github.com/rainxh11/tra-vulkan-reforged). The repository includes custom C/C++ sources, shaders, the modified DXVK source tree, vendored dependencies, and executable patch data.
3. Follow the [Windows build guide](https://github.com/rainxh11/tra-vulkan-reforged/blob/main/BUILDING.md). Install Visual Studio C++ Build Tools/Windows SDK, LLVM/Clang, CMake, Python, and the Vulkan SDK with 32-bit libraries, then install `requirements-build.txt`.
4. Run `build.cmd "C:\Games\Tomb Raider Anniversary\tra.exe"`, supplying the supported unmodified original game executable. The build compiles the native DLLs, setup launcher, and x64 GI worker, and patches your original `tra.exe`; it is not a full game source recompilation.
5. Extract the resulting `dist/Vulkan-Reforged-1.2-Binaries.zip` into the folder containing the Nexus data files, then run `setup_launcher.exe` followed by `tra.exe`.

Restart the game after changing Advanced settings. When updating an existing installation, keep your current `user_data` files; the GitHub binaries ZIP contains clean default configuration files but no personal saves, profiles, or `settings.toml`.

The packaged defaults enable experimental path tracing, denoising, and FidelityFX GI, with a 25% ray-grid resolution and no diagnostic overlay. Lara's additional 8× runtime refinement and world tessellation are optional and disabled in the clean configuration. Enable Lara refinement in Advanced → Geometry. To use world tessellation, disable path-traced lighting in Advanced → Tweaks, then enable tessellation in Geometry. The initial tessellation level is 4 with relief 35.

### Original PC save-game compatibility

Version 1.2 expands each profile to **100 manual save slots**, while preserving the original save/profile file formats. Overwrite confirmations remain enabled by default: **Yes** proceeds and **No** cancels without replacing the existing save or autosave. Restart the game after installing the update.

Original PC `.TRASave` and `.TRAProfile` files retain their native format and validation. To import downloaded saves, copy the complete profile folder into `user_data`, including its `Profile.TRAProfile` file and the wanted saves, then choose that profile under **Change Profile**. For example, use `user_data/Profile 1/Profile.TRAProfile` with `user_data/Profile 1/City of Vilcabamba 1.TRASave`. If a download contains only `.TRASave` files, copy them into an existing profile folder and use Load Game. Keep your existing `Profile.TRAProfile` file and a backup; normal loading updates the autosave.

Version 1.1.1 fixes direct `-SAVEGAME` and `-PROFILE` launches with quoted paths containing spaces, including an installation folder with spaces and save names containing apostrophes. Downloaded saves do not need renaming or conversion. This applies to the original PC format; saves from other platforms or incompatible game versions remain subject to the game's native checks.

### Requirements and experimental limitations

- A 64-bit Windows system with a recent Vulkan-capable graphics driver. The renderer is based on DXVK 3.1.1; the game and its main proxy DLLs remain x86, with Large Address Aware support.
- FidelityFX GI uses the bundled x64 worker and requires compatible Vulkan Win32 external-memory/semaphore support and the x64 Microsoft Visual C++ runtime. Hardware-shadow functionality also depends on the necessary ray-query capabilities. The renderer has fallbacks when the GI worker or accelerated path is unavailable.
- World tessellation requires Vulkan tessellation shader support. HDR requires an HDR display and Windows HDR enabled.
- High-resolution textures and tracing increase GPU memory use and frame time. Lower the ray-grid percentage or disable path tracing if needed. The development system uses a Radeon RX 7900 GRE; compatibility and performance across other hardware are not fully established.
- Path tracing uses captured geometry and a reduced-resolution ray grid. Lighting, water reflections, dynamic objects, material estimates, silhouette reconstruction, and temporal stability can show artifacts. Geometry outside the captured scene cannot contribute accurately. The original baked lighting remains part of the final image.
- Allow roughly 13 GB for the extracted release, plus space for the downloaded ZIP and generated caches.

### Libraries and technologies used

#### Runtime rendering, settings, input, and storage

- [DXVK 3.1.1](https://github.com/doitsujin/dxvk) — the modified Direct3D 9-to-Vulkan renderer.
- [Vulkan](https://www.vulkan.org/) — GPU rendering, compute shaders, tessellation, synchronization, shared GPU allocations, and supported ray-query work.
- [Radeon Rays 4.1](https://github.com/GPUOpen-LibrariesAndSDKs/RadeonRays_SDK/tree/4.1) — accelerated scene intersection through the custom Vulkan bridge.
- [AMD FidelityFX SDK 1.1.4](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/v1.1.4) — Brixelizer, Brixelizer GI, and denoising components used by the x64 worker.
- [SMAA](https://github.com/iryoku/smaa) — reference anti-aliasing implementation and lookup textures adapted for the Vulkan renderer.
- [AMD FidelityFX CACAO](https://github.com/GPUOpen-Effects/FidelityFX-CACAO) and [Intel ASSAO](https://github.com/GameTechDev/ASSAO) — upstream ambient-occlusion references adapted into the shared native Vulkan AO pass. These modes are custom adaptations rather than the complete original SDK pipelines.
- [DXBC-SPIRV](https://github.com/doitsujin/dxbc-spirv) — DXVK's shader translation dependency.
- [libdisplay-info](https://github.com/doitsujin/libdisplay-info) — display/EDID information support in the DXVK build.
- [SDL 3.4.0](https://github.com/libsdl-org/SDL) and [Microsoft XInput](https://learn.microsoft.com/en-us/windows/win32/xinput/xinput-game-controller-apis-portal) — controller discovery, mapping, and the game's compatible input interface.
- [Clay](https://github.com/nicbarker/clay) — layout for the completely redrawn setup client area, including the Display Settings and Advanced pages.
- [Windows Win32](https://learn.microsoft.com/en-us/windows/win32/) and [GDI+](https://learn.microsoft.com/en-us/windows/win32/gdiplus/-gdiplus-gdi-start) — native window/input/process handling and rendering of the Clay UI and embedded artwork.
- [toml++ 3.4.0](https://github.com/marzer/tomlplusplus) and [TOML](https://toml.io/) — portable settings parsing and serialization, with custom comment-preserving updates in setup.
- [Zstandard 1.5.7](https://github.com/meta/zstd) — block compression and on-demand decompression in the custom `.trazst` archive.
- [Opus 1.5.2](https://github.com/xiph/opus) and [Ogg](https://xiph.org/ogg/) — compressed audio assets embedded in that archive; libopus is linked into the runtime I/O adapter.
- [fmt](https://github.com/fmtlib/fmt) and [spdlog](https://github.com/gabime/spdlog) — formatting and logging dependencies used by the native SDK/build components.
- **Custom native technologies** — the indexed `TRAZREL1` container, virtual Bigfile I/O, in-memory audio adaptation, BVH scene capture, hybrid path tracing, captured-scene water reflections, dynamic-geometry exchange, Vulkan tessellation, mesh refinement, portable settings hooks, Bink no-op patches, and the single-purpose setup launcher.

#### Asset processing, reverse engineering, and build tools

- [Upscayl](https://github.com/upscayl/upscayl), [upscayl-ncnn](https://github.com/upscayl/upscayl-ncnn), and [ncnn](https://github.com/Tencent/ncnn) — offline AI texture upscaling with the `upscayl-lite-4x` and `high-fidelity-4x` models. The AI upscaler is used during asset preparation, not during gameplay.
- [DirectXTex / texconv](https://github.com/microsoft/DirectXTex) — texture format conversion, BC compression, and mip generation for repacking.
- [FFmpeg / ffprobe](https://ffmpeg.org/) — offline audio conversion, Opus encoding, and media inspection.
- [Python](https://www.python.org/), [Pillow](https://python-pillow.github.io/), and [NumPy](https://numpy.org/) — archive/PE tooling, texture processing, data checks, and verification scripts.
- [REA](https://rea.tools/) and [Ghidra](https://github.com/NationalSecurityAgency/ghidra) — executable analysis, decompilation evidence, and patch research. The shipped game is a patched x86 binary with rebuilt native components, not a full source recompilation or an x64 game port.
- [LLVM / Clang / LLD](https://llvm.org/) and [Microsoft Visual C++ Build Tools](https://visualstudio.microsoft.com/visual-cpp-build-tools/) — native C/C++ compilation, linking, resources, and runtime support.
- [Meson](https://mesonbuild.com/), [Ninja](https://ninja-build.org/), and [CMake](https://cmake.org/) — native renderer and SDK build systems.
- [glslang](https://github.com/KhronosGroup/glslang), [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers), and [SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers) — shader compilation and API/bytecode definitions. Custom effects use C/C++, GLSL/HLSL, and SPIR-V.
- [Codex](https://openai.com/codex/) — AI assistance for custom code, testing, tooling, and documentation.

Runtime libraries are supplied or linked into the release as appropriate. Asset-generation and development tools are credited here but are not required to play. Third-party license notices are included with the download.

### Credits and AI disclosure

Thanks to the upstream library, renderer, SDK, and tooling contributors listed above. Upscayl generated the enlarged texture detail; AI-upscaled detail is inferred rather than recovered original artwork. Codex assisted with authoring custom code, implementing the settings UI and tools, testing, and writing this description.

The original game and its assets belong to their respective rights holders. The source HD texture pack's original author and redistribution terms still need to be credited and confirmed before publishing a repack based on those assets.

## Nexus setup notes

- **Suggested mod name:** Tomb Raider: Anniversary — Vulkan Reforged.
- **Subtitle:** Experimental Path Tracing, 4× AI Textures & High-Poly Meshes.
- **Version:** 1.2.
- **Category:** Visuals and Graphics.
- **Suggested tags:** Textures, Quality of Life, Bug Fixes, Graphics, Controllers.
- **AI disclosure:** Apply the appropriate content and page-media labels for the AI-authored code, AI-upscaled assets, and AI-assisted description, following the [Nexus AI disclosure policy](https://help.nexusmods.com/article/180-ai-policy-changes-2026).

The Nexus Data Only ZIP contains only `bigfile.trazst`. Native executables and DLLs are distributed separately through the [GitHub releases](https://github.com/rainxh11/tra-vulkan-reforged/releases/latest), with sources and a build guide in the repository. The data archive still contains repacked game assets; its redistribution terms remain applicable.
