# Building on Windows

## Required tools

Use 64-bit Windows and install:

1. Visual Studio 2022 Build Tools, **Desktop development with C++**, the Windows SDK,
   and both x86/x64 MSVC tools. `build.cmd` locates this installation with vswhere.
2. LLVM/Clang with `clang-cl`, `clang`, `lld-link`, `llvm-lib`, `llvm-objdump`, and
   `llvm-objcopy` on PATH. Clang builds the native components; MSVC supplies SDK headers
   and libraries.
3. CMake 3.21 or later on PATH, Git, and Python 3.11 or later.
4. The [LunarG Vulkan SDK](https://vulkan.lunarg.com/sdk/home), including **32-bit
   libraries**. Check `VULKAN_SDK`, `Lib32/vulkan-1.lib`, `Include/vulkan/vulkan.h`,
   and `Bin/glslangValidator.exe`. Add the SDK Bin folder to PATH. The x86 Radeon
   Rays build must link the 32-bit Vulkan library, not the x64 one.
5. Install the Python build tools from this repository:

```powershell
python -m pip install -r requirements-build.txt
```

The sources and headers for the runtime dependencies are vendored; no Git submodule
initialization is required. Compiler/Windows/Vulkan SDK installations are external
prerequisites. The FidelityFX x64 static SDK dependencies and Vulkan import library
are included under vendor; they do not contain the game executable.

## One build command

```powershell
git clone https://github.com/rainxh11/tra-vulkan-reforged.git
cd tra-vulkan-reforged
.\build.cmd 'C:\Games\Tomb Raider Anniversary\tra.exe'
```

Supply the unmodified, supported original `tra.exe` with SHA-256:

```text
5ca17c3a1e40d12a54392b984aa2df0d2ecfbc65c8eab0f06e361a195525e2ed
```

A mismatched executable is rejected. The original file is never modified. The
patch embeds the release icon/setup resources, Bink removal, native I/O/input hooks,
and the other executable changes. The resulting SHA-256 is verified automatically.
Native DLLs and the GI worker are compiled from the included sources.

The build switches from the x86 compiler environment for the game DLLs, SDL3,
DXVK, and Radeon Rays to x64 for `tra-gi-worker.exe`. It produces these in `dist/`:

- `tra.exe`, `setup_launcher.exe`, `tra-gi-worker.exe`
- `tra_io.dll`, `tra_port.dll`, `tra_pad.dll`
- `d3d9.dll` (proxy), `d3d9_dxvk.dll` (modified renderer)
- `radeonrays.dll`, `SDL3.dll`
- `license/` with third-party license notices
- `user_data/` with clean `tweaks.toml`, `geometry.toml`, and `dxvk.conf`
- README, version, changelog, installation notes, and descriptions
- `Vulkan-Reforged-1.2-Binaries.zip` containing all these files, plus its SHA-256 file

The Nexus Data Only ZIP contains only `bigfile.trazst`. Extract it first, then
extract the binaries ZIP over it. Preserve existing customized configuration
files under `user_data` when updating; the packaged configs are clean defaults.
Run `setup_launcher.exe` to configure Display Settings / Advanced, then `tra.exe`.
Building does not regenerate the texture/audio archive; that archive comes from
Nexus. The offline asset tools are provided separately for development.

For a second clean build, remove only this repository's ignored `build/` and
`dist/` directories after preserving any wanted outputs. The game patch refuses to
overwrite an existing destination. A complete original game source rebuild is not
available; the supported original executable remains required.

## Publishing

This folder is a separate Git repository with origin set to
`https://github.com/rainxh11/tra-vulkan-reforged.git`. Create that repository on GitHub,
then run `git push -u origin main`. Create a release tagged `v1.2` and upload the binaries ZIP and
its checksum. Mark it as the latest release. The Nexus description points to
`https://github.com/rainxh11/tra-vulkan-reforged/releases/latest`.

Keep `build/`, `dist/`, `inputs/`, personal settings/saves, and game archives out of
Git. No credentials or account tokens are needed by these build scripts.
