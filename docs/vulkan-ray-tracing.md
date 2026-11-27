# Vulkan ray tracing integration

## Scene capture

The experimental x86 renderer captures opaque static-world triangles from the existing Direct3D 9 indexed draw interception. It converts packed positions and 16-bit indices into float positions and 32-bit indices. Each draw contributes its shader transform. The capture converts the draws into a shared coordinate system when their transforms agree on the projection, then uploads a bounding-volume hierarchy to a Vulkan storage buffer.

The camera transform is updated from matching terrain draws on subsequent frames. Mesh matching uses a fingerprint of sampled triangle positions so Direct3D 9 buffer renaming does not invalidate the camera transform. Two distinct captured meshes must agree before a replacement anchor drives the camera. If no match is available for three frames, the next eligible frame seeds a new hierarchy. Geometry outside the captured draws, including characters and surfaces that were off screen at capture, is unavailable to the hierarchy.

## Preview modes

`[raytracing]` `enabled` in `user_data/tweaks.toml` defaults to `true` in the experimental build. Restart after changing it or `debug_view`.

| `debug_view` | Output |
| --- | --- |
| `"off"` | Normal raster and configured AO. This is the preview setting shipped in the source template. |
| `"albedo"` | Sampler 0 RGB without vertex lighting or fog on the verified opaque static-world passes. |
| `"ao"` | Ray-traced ambient visibility. Gray denotes pixels that could not be matched to the captured geometry. |
| `"lighting"` | Relights covered static surfaces with a test sun, triangle-traced shadows and ambient visibility, and an approximate first diffuse bounce. |
| `"pathtrace"` | Traces camera visibility and diffuse light transport at up to three lighting vertices on the captured static world. Uses spatial filtering and camera-reprojected temporal history by default. |

The two Peru opaque world shaders forward UV0 and vertex diffuse. The fixed-function pixel path applies `MODULATE2X(TEXTURE, DIFFUSE)` in stage 0 and disables stage 1. The albedo override selects the texture RGB at this stage and retains the original alpha operation. Color embedded in the texture itself remains visible. The lighting preview weights the ambient term with AO and evaluates the direct term separately. The first bounce samples the albedo of secondary hits visible in the camera image. The preview uses a fixed light direction and does not cover all material and geometry paths.

For `"ao"` and `"lighting"`, `backend = "radeon"` selects the Radeon Rays bridge when its DLL is present beside the game executable. The renderer generates rays on the GPU, records the SDK's geometry build and closest-hit dispatch on the game’s Vulkan command buffer, and uses the resulting hit IDs and barycentrics to compose AO and lighting. The AMD backend evaluates a 320×180 ray grid at 2560×1440 to limit scratch memory in the 32-bit process. `backend = "native"` uses the existing traversal at one quarter of the width and height. The renderer also uses this traversal if the Radeon bridge cannot initialize.

In `"pathtrace"`, the Radeon Rays backend submits three successive intersection batches at 320×180 at the same 2560×1440 render resolution. A camera ray checks that the captured static mesh agrees with the raster surface. The lighting shader traces one cosine-weighted diffuse continuation and a sun visibility ray at each lighting vertex. It uses the visible albedo at matching secondary hits, a neutral material at other captured hits, and a synthetic sky for misses. The full-resolution composite applies the resulting illumination to the original albedo. Characters, transparent surfaces, uncaptured geometry, and source texture shading limit coverage. The renderer uses the earlier native lighting preview if the Radeon backend cannot run path tracing.

The path denoiser uses position and normal guides for spatial filtering, reprojects the previous frame into the current view, rejects disocclusions, and clamps history to the current neighborhood. History is scoped to the mesh and resolution and capped at 12 frames. Set `denoise = false` to compare against the unfiltered samples. For development, set `TRA_RT_PATH_DUMP` to a path to read back the 16th path frame of a stable capture. It contains the eight bytes `TRAPATH1`, two uint32 values for grid width and height, and row-major pixels. Each pixel contains three float32 vec4 values for world position and validity/tolerance, normal and unfiltered indirect luminance, and filtered irradiance RGB and history length.

### Live FidelityFX Brixelizer GI

Install the preview DLLs and `tra-gi-worker.exe` beside `tra.exe` in a copy of the portable release. In `user_data/tweaks.toml`, update the existing `[raytracing]` section and restart the game.

```toml
[raytracing]
enabled = true
backend = "radeon"
debug_view = "pathtrace"
denoise = true
fidelityfx_gi = true
```

The x86 renderer sends full-resolution depth, normals, lit color and static-surface camera motion vectors through shared Vulkan memory to an x64 worker on the same adapter. The worker builds a Brixelizer distance field for the captured terrain, supplies previous-frame depth, normals, lighting and camera matrices to the SDK, and returns diffuse and specular GI. The composite reprojects the returned buffers to the current camera and checks their depth and normals against the current surface. Newly visible surfaces and rejected samples use the Radeon Rays path preview. The same fallback applies while the worker starts or if it is unavailable.

On adapters with Vulkan ray-query support, the worker builds a BLAS and TLAS from captured terrain and traces one sun shadow ray per pixel at the render resolution. Other adapters use the masks derived from the existing Radeon Rays sun grid. The worker dispatches the FidelityFX shadow denoiser with captured depth, normals, motion and camera history, and the composite uses its filtered visibility for direct sunlight. Dynamic casters and authored game lights require further integration. The hierarchy contains source triangles and omits rendered tessellation displacement.

The live pass uses uniform roughness, a synthetic environment and static terrain capture. Dynamic characters and other uncaptured draws retain their existing rendering. The `denoise` option controls the Radeon Rays preview filter. Brixelizer GI also runs its own temporal accumulation and spatial filtering, which stay enabled when `denoise = false`. The worker creates its GI context at half internal resolution with the default flags. The standalone FidelityFX reflection denoiser and FSR require additional integration. [Brixelizer GI filtering passes](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/brixelizer-gi/) For a development readback, set `TRA_RT_GI_REPORT` to a writable file path before launch. The worker appends diffuse and specular pixel counts and checksums after its fourth live dispatch and measures motion vectors when it receives a subsequent camera change.

The [1440p motion verification](../analysis/tra-fidelityfx-gi-motion-1440p-verification.json) records the motion vectors, both GPU lighting buffers and fallback with the previous worker on a Radeon RX 7900 GRE. The [motion preview ZIP](../output/TRA-FidelityFX-GI-Motion-Preview.zip) provides the two renderer DLLs, Radeon Rays bridge, x64 worker and installation instructions. [Brixelizer GI dispatch inputs](https://gpuopen.com/manuals/fidelityfx_sdk/reference_documentation/structs/ffx_brixelizer_g_i_dispatch_description/)

### Hardware shadow verification

Run `<x64.exe> --hardware-shadow-check` to test unoccluded and occluded geometry at 2560×1440. The [GPU and game verification](../analysis/tra-vulkan-hardware-shadows-1440p-verification.json) records both controls, live denoised visibility, camera motion and pause tests. The [hardware shadow preview](../output/TRA-Vulkan-Hardware-Shadows-Preview.zip) contains matching renderer binaries and the worker. Visual quality and frame-time acceptance remain pending.

The worker embeds `tools/tra_rt/tra_hardware_shadows_spv.h`, compiled from `tra_hardware_shadows.comp`. Regenerate it with `glslang -V --target-env vulkan1.2 --vn traHardwareShadowSpirv tools/tra_rt/tra_hardware_shadows.comp -o tools/tra_rt/tra_hardware_shadows_spv.h`.

The [surface-alignment preview](../output/TRA-Vulkan-Surface-Shadows-Preview.zip) casts a camera ray to find the nearby source surface before emitting a shadow ray. It accepts the match within 64 scene units when the source normal agrees with the raster normal by at least 0.85. This prevents the shadow origin from starting inside the source mesh after raster displacement. The hierarchy still omits the displaced silhouette. The [regression verification](../analysis/tra-vulkan-surface-shadows-verification.json) reproduces the failure with the earlier shader and checks both the corrected surface and a separate blocker. Live camera motion and valid shadow buffers passed at 1440p. In-game visual quality remains unverified.

## Rebuilding and exporting

The [startup-fix preview](../output/TRA-Vulkan-Startup-Fix-Preview.zip) also supplies a rebuilt `tra_port.dll`. The original profile parser crashes when a valid save/profile launch contains no quote characters because it starts a second quote search from address `0x2`. The portable runtime skips the redundant legacy working-directory block after validation. It already establishes the executable directory before the original entry point runs. The [debugger and 1440p verification](../analysis/tra-portable-startup-fix-verification.json) covers quoted and unquoted startup and an unquoted gameplay launch. The save-confirmation GPU device-loss issue remains unresolved.

The [dynamic shadow preview](../output/TRA-Vulkan-Dynamic-Shadows-Preview.zip) captures referenced vertices from CPU-skinned opaque indexed draws on the main color target. It transforms them into the terrain capture's coordinates and publishes the pose through the shared control mapping. The hardware worker rebuilds its captured scene when those vertices change. The [1440p verification](../analysis/tra-vulkan-dynamic-shadows-verification.json) records changing poses and GPU shadow hits on the added triangles. Brixelizer's distance field remains static and character materials retain raster lighting. Visual alignment and frame-time acceptance remain pending.

For this preview, apply `tools/dxvk-3.1.1-rt-dynamic.patch` after the shadow patch and copy the current source overlays. Install the matching worker and DXVK DLL together. The dynamic exchange uses protocol v4.

Apply the native AO patch and copy its source files into the DXVK tree. Apply `tools/dxvk-3.1.1-rt-scene.patch`, `tools/dxvk-3.1.1-rt-visibility.patch`, `tools/dxvk-3.1.1-rt-albedo.patch`, `tools/dxvk-3.1.1-rt-radeon.patch`, `tools/dxvk-3.1.1-rt-path.patch`, `tools/dxvk-3.1.1-rt-gi-capture.patch`, `tools/dxvk-3.1.1-rt-gi-live.patch`, `tools/dxvk-3.1.1-rt-gi-motion.patch`, and `tools/dxvk-3.1.1-rt-gi-anchors.patch` in that order.

| Source under `tools/tra_rt/` | DXVK destination |
| --- | --- |
| `d3d9_tra_rt.cpp` and `tra_rt_bvh.h` | `src/d3d9/` |
| `tra_rt_frame.h`, `dxvk_tra_radeon.h`, `dxvk_tra_radeon.cpp`, and `tra_radeon_bridge.h` | `src/dxvk/` |
| `dxvk_tra_gi_worker.h`, `dxvk_tra_gi_worker.cpp`, and `tra_gi_exchange.h` | `src/dxvk/` |
| `tra_rt_visibility.glsl`, `tra_rt_radeon.glsl`, `tra_rt_surface.glsl`, and `dxvk_tra_raygen.comp` | `src/dxvk/shaders/` |
| `dxvk_tra_path.comp`, `dxvk_tra_denoise.comp`, and `tra_rt_path_data.glsl` | `src/dxvk/shaders/` |
| `dxvk_tra_gi_capture.comp` | `src/dxvk/shaders/` |

Rebuild the x86 DXVK DLL and the x86 renderer proxy. Set `TRA_RT_SCENE_FILE` to an output path before launching the experimental build to export the indexed triangles for external verification. The installed release uses its existing raster renderer.

The preview archive contains the replacement renderer DLLs and the Radeon Rays bridge. It can be applied to a separate copy of the existing portable release. The archive contains no game executable, asset archive, or save data.

The Peru save was tested at 2560×1440 on the Radeon RX 7900 GRE with live Radeon Rays in both AO and lighting modes. The tests also exercised the native backend, the fallback with the bridge DLL absent, and ray tracing disabled. The lighting preview passed ten pause and resume cycles. The synthetic window-close message timed out both with the preview running and with ray tracing disabled. This check did not verify the in-game Quit command.

The little-endian export starts with the eight ASCII bytes `TRASCNE1`, followed by four uint32 values for vertex count, index count, viewport width, and viewport height. The next 64 bytes are the column-major float32 clip-from-scene matrix. The payload is tightly packed float32 XYZ vertices followed by uint32 triangle indices.

## AMD SDK verification

Apply `tools/radeonrays-4.1-tra-bridge.patch` to Radeon Rays 4.1. Configure it for `Win32` with `ENABLE_VULKAN=ON`, `EMBEDDED_KERNELS=ON`, `ENABLE_TESTING=OFF`, and `TRA_RADEON_BRIDGE` set to the absolute path of `tools/tra_rt/tra_radeon_bridge.cpp`. Use an x86 Vulkan import library and an x86 spdlog build. The patch selects the portable scan and sort kernels for a borrowed Vulkan device. DXVK tracks the bridge context and its buffers until the corresponding GPU work has finished. Copy the resulting `radeonrays.dll` next to the game executable. [Radeon Rays Vulkan interop API](https://github.com/GPUOpen-LibrariesAndSDKs/RadeonRays_SDK/blob/4.1/src/core/include/radeonrays_vlk.h)

For the standalone comparison, build `tools/tra_rt/radeon_rays_probe.cpp` as x86 against the SDK and keep its DLL beside the probe. Run `python tools/tra_rt/verify_radeon_rays.py <probe.exe> <exported.scene>` with NumPy installed. The 1440p Peru export matched all 26 CPU reference results, including 25 exact triangle IDs and one miss.

The stock FidelityFX SDK 1.1.4 Vulkan build targets x64. The x86 game can share a GPU allocation with an x64 worker on the same adapter. On the tested RX 7900 GRE, the driver exposes inline ray queries through the x64 Vulkan loader. The x86 loader exposes the Win32 memory and semaphore extensions needed for sharing. [FidelityFX SDK Vulkan backend configuration](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v1.1.4/sdk/CMakeLists.txt)

### Vulkan worker verification

Build the pinned SDK with `FFX_API_BACKEND=VK_X64` and enable `FFX_BRIXELIZER`, `FFX_BRIXELIZER_GI`, `FFX_DENOISER`, `FFX_SSSR` and `FFX_FSR3`. Build `tools/tra_rt/vulkan_worker_probe.cpp` as x86 against the Vulkan loader, and build it again as x64 with `TRA_FFX_PROBE` defined, the SDK include directory, and the Vulkan loader, Brixelizer, Brixelizer GI and `ffx_backend_vk_x64` libraries. The worker enables `VK_KHR_get_memory_requirements2` because SDK 1.1.4 resolves the extension spelling of that entry point.
Name the x64 build `tra-gi-worker.exe` for live use and install it together with the matching DXVK DLL. The shadow-enabled exchange uses protocol v3. Apply `tools/dxvk-3.1.1-rt-ffx-shadows.patch` after the GI motion and anchor patches.

Link `ffx_denoiser_x64.lib` when rebuilding the worker. Run `<x64.exe> --shadow-check` to exercise the standalone FidelityFX shadow denoiser on the Vulkan device at 2560×1440. It dispatches the SDK with unoccluded and fully occluded 8×4 tile masks and verifies every output pixel and the expected mean visibility. The [GPU verification](../analysis/tra-fidelityfx-shadow-denoiser-verification.json) records the control results.

Run `python tools/tra_rt/verify_vulkan_worker.py <x86.exe> <x64.exe> --scene <exported.scene>`. The transport test alternates ownership of one device-local allocation using a shared timeline semaphore and matches the adapter LUID across both processes. It verifies all 14,745,600 bytes in each direction. The SDK test separately registers the exported terrain triangles, executes an SDF update on the GPU and reads back its brick map.

To replay game input, enable `debug_view = "pathtrace"` with `backend = "radeon"` and set both `TRA_RT_SCENE_FILE` and `TRA_RT_GI_CAPTURE` in the same game run. The latter exports a full-resolution frame on the 16th path-traced frame. It starts with `TRAGBUF1`, two uint32 values for width and height, and a column-major float32 scene-from-clip matrix. Each following pixel holds normalized float32 device depth, an RGBA8 packed scene normal and validity mask, and RGBA16F lighted color estimated from raster color and path-tracing history. Run `<x64.exe> --scene <exported.scene> --frame <captured.frame>` or append `--frame <captured.frame>` to the verifier.

The replay splits the captured camera transform into view and projection, supplies the captured depth, normals, and lit color, dispatches Brixelizer GI at half internal resolution, and verifies both output textures at the source resolution. It repeats the same frame for history and uses zero motion, uniform roughness, seeded noise, and a synthetic environment.

Capsaicin’s GI-1.x sample uses Direct3D 12. AMD describes Brixelizer GI as a simplified implementation of GI-1.0 with a Vulkan backend. AMD FSR Ray Regeneration 1.2.1 requires an RX 9000-series GPU or newer, DirectX 12 with Shader Model 6.6, and Windows 11. The path preview runs on the RX 7900 GRE using the Radeon Rays bridge and an analytical denoiser. [Capsaicin](https://gpuopen.com/capsaicin/) · [Brixelizer GI](https://gpuopen.com/fidelityfx-brixelizer/) · [FSR Ray Regeneration](https://gpuopen.com/manuals/fsr_sdk/techniques/denoising/)

Brixelizer can build sparse distance fields from the captured triangles. Brixelizer GI also needs per-frame surface and lighting data, including depth, normals, roughness, motion, and history. For hybrid shadows and reflections, the AMD samples combine classification and raster inputs with ray tracing and the effect-specific denoisers. Those effects still need producer passes and composition with the game’s lighting. [Brixelizer GI](https://gpuopen.com/fidelityfx-brixelizer/) · [Hybrid shadows](https://gpuopen.com/fidelityfx-hybrid-shadows/) · [Hybrid reflections](https://gpuopen.com/fidelityfx-hybrid-reflections/) · [Denoiser](https://gpuopen.com/fidelityfx-denoiser/)

## Traced water reflections

The path-traced view reflects the captured static world on the pool's planar water sheets. Coverage comes from the actual SHORT4 world triangles, with opaque-depth rejection for stone, rubble, and characters in front of the water. It does not alter the game's stencil operations. Small sheets are supported; there is no minimum 100-triangle rule.

The reflection ray starts on the captured water plane and uses the same scene coordinates as the BVH. Visible hits use the raster color cache. Hits outside that cache use barycentrically interpolated baked vertex colors carried in the BVH, so offscreen hits can contribute without the GI worker. This fallback is coarse and does not evaluate offscreen textures. A Fresnel blend with water F0 of 0.02 preserves the underlying game water at normal incidence. Misses retain the existing game rendering.

The current capture supports one coplanar group per frame, up to 512 water triangles. The ray scene contains captured static terrain; it does not supply a complete dynamic-character reflection or geometry that was never captured. This is a static-world reflection enhancement, not a replacement of every game material.

Development views use `TRA_RT_MIRROR_TEST=show` (white coverage over a dim scene), `trace` (green hit/red miss), `refl` (reflected color), or `material` (force the baked triangle-color fallback). These views use the real water coverage, not a tag-all override. Unset the variable for normal rendering. `analysis/.toolchain/walkback_hold.py` loads the staged pool checkpoint, waits for the composite, walks backward with scan-code input, and samples downward camera views. It restores the staging autosave in a finally block. `TRA_REFLECTION_SAVE` selects another staged save and `TRA_WALK_SECONDS=0` disables movement.

Run `tools\tra_rt\run_material_bvh_test.cmd` from the workspace root to verify color payloads after BVH reordering, degenerate-triangle exclusion, and the missing-color fallback. The integration source is under `analysis/.toolchain/dxvk-hdr-src/src`; the reflection source snapshots are under `tools/tra_rt`.

The [visible-water verification record](../analysis/tra-water-reflections-verification.json) lists six validation runs, the retained images, and the installed renderer hash. Recheck the retained probes with `python -B tools/tra_rt/verify_water_reflections.py`; add `--install` to copy the matching built renderer into `output/release`.

## Baked-light composite correction

TRA already stores authored lighting and shadows in its raster color. The path-traced composite therefore bounds worker specular enhancement relative to that color (up to eight percent), limits additional occlusion darkening to five percent, and rejects non-finite lighting. It does not add absolute gray radiance to black texels. The no-worker brightness enhancement is bounded to 0.98�1.04 of the baked surface color.

For a developer regression comparison, run `python -B tools/tra_rt/probe_visual_composite.py <prefix>` from the workspace root. It uses the existing staged Pool checkpoint and cycles normal, raster base, no reflections, no GI contribution, and the previous composite formula without reloading the scene. The old formula is available only in this explicit developer probe. `TRA_RT_GRID_OVERRIDE=50` forces a 50 percent grid for this check without editing saved configuration. The probe restores the staging autosave and stops its process when finished.

The [GI composite correction record](../analysis/tra-visual-composite-fix-verification.json) documents the installed renderer, the settled legacy/base/corrected comparison, and the separate 1280�720-ray workload check. The earlier water probes remain pinned to their original renderer hash.
