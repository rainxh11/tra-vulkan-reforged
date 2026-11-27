# Tomb Raider: Anniversary - Vulkan Reforged

Source repository for the portable native components and modified Vulkan renderer.

- [Nexus Mods — Data Only archive](https://www.nexusmods.com/games/tombraideranniversary/mods/154)
- [Google Drive mirror — data and binaries](https://drive.google.com/drive/u/0/folders/1827STpR9Hb6oOsHymnQJcbq3Exr3N-uo)
- [Download prebuilt EXEs and DLLs](https://github.com/rainxh11/tra-vulkan-reforged/releases/latest)
- [Build it yourself](BUILDING.md)

First extract the Nexus **Data Only** ZIP. It contains only `bigfile.trazst`, the texture/audio archive. Then extract the matching GitHub binaries ZIP
into the same folder, or copy your own build outputs there. Close the game before
updating. Keep existing `user_data` when updating; the binaries ZIP contains clean default configs, documentation and a `license/`
folder, but no personal saves, profiles or settings.toml. Preserve customized configs. The GitHub repository and its first release must be uploaded by the owner
before the download link becomes available.

The game is x86, with an x64 Vulkan GI worker. `tra.exe` is produced by applying a
verified patch to a user-supplied original executable. It is not a complete source
recompilation. No original executable, saves, game archive, or AI texture pack is
stored in this repository. The original PC save/profile formats remain supported;
100 manual saves per profile and working Yes/No callbacks are part of `tra_port.dll`.

## Layout

- `tools/`: custom C/C++ runtime, launcher, worker, shaders, patching and asset tools.
- `vendor/dxvk/`: complete already-patched DXVK 3.1.1 source, including Vulkan and
  SPIR-V headers, DXBC-SPIRV, libdisplay-info, ImGui, and the custom effects.
- `vendor/sdl`, `vendor/opus`, `vendor/zstd`, `vendor/radeonrays`, `vendor/spdlog`:
  upstream source snapshots; Radeon Rays includes the TRA integration patch.
- `tools/vendor/`: Clay, SMAA references, and toml++.
- `vendor/fidelityfx-sdk/`: SDK 1.1.4 headers, license and four x64 static libraries
  used to link the GI worker. These SDK dependency libraries are precompiled;
  the worker itself is built from source. See `DEPENDENCIES.md`.
- `patches/tra-executable.json`: original-to-release changed byte spans and SHA-256
  guards; `tools/build_game_exe.py` verifies the exact resulting executable.
- `license/`: accompanying upstream license notices.

`build/`, `dist/`, and `inputs/` are local-only and ignored by Git. Development
and historical patch tools are retained under `tools/`; `build.cmd` is the supported
portable build entry point, rather than the earlier workspace-specific helper CMDs.

## License

Original project code and documentation use the [MIT License](LICENSE.md).
[Licensing scope](LICENSING.md) explains the third-party and game/artwork
boundaries. Dependencies retain their upstream licenses; see
[DEPENDENCIES.md](DEPENDENCIES.md) and the notices under `license/`.

Google Drive binaries may be outdated. Update them with the latest GitHub
Binaries ZIP before playing, preserving existing saves and customized configs.
