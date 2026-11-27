# DirectX 9 Geometry Enhancement Plan

## Objective
Increase the polygon density and improve the silhouettes of models in older DirectX 9 games, initially targeting Tomb Raider: Anniversary (2007), without requiring original engine source code. Preserve textures, animation, hard edges and rendering behavior.

## 1. Available approaches

### Offline asset enhancement
Extract models, subdivide them in Blender and export them back into the game. Automate processing with Blender Python.

Candidate tools to investigate:
- [cdcEditor](https://github.com/Raq1/cdcEditor)
- [TR7AE Mesh Exporter](https://github.com/Raq1/TR7AE-Mesh-Exporter)
- [TRLAU Modding Tools](https://tombraidermodding.com/tool/trulau-mod-tools)
- Yura asset extraction and TRLAU Menu Hook.

Verify tool compatibility and native format limits before implementation. Previously discussed exporter limits of 21,850 vertices per model and 10,922 triangles per mesh are provisional, not independently verified here. Split meshes only where supported by the engine.

### Runtime DX9 proxy (recommended for a reusable tool)
Build a C++ d3d9.dll proxy that forwards Direct3D calls and selectively replaces original geometry with enhanced vertex and index buffers. This could bypass some asset-format limits, but not device capabilities or shader assumptions.

### Modified DXVK (advanced alternative)
Fork [DXVK](https://github.com/doitsujin/dxvk) to introduce Vulkan tessellation stages for compatible DX9 draws. This requires shader interface and pipeline changes; it is not an existing DXVK setting. Start with a conventional proxy before pursuing this approach.

## 2. Subdivision algorithms

- Linear subdivision: baseline for validating buffer replacement; does not improve silhouette by itself.
- PN triangles: construct curved patches from positions and normals; useful for runtime enhancement.
- Loop subdivision: smooth triangulated meshes using adjacency information.
- Catmull-Clark: useful for offline processing where suitable topology exists.
- Adaptive subdivision: allocate detail according to curvature and projected size.
- Displacement mapping: optional geometric detail from suitable height maps; not equivalent to normal mapping.

Uniform triangular subdivision multiplies triangle count by four per level:

| Level | Example triangles |
|---|---:|
| Original | 5,000 |
| 1 | 20,000 |
| 2 | 80,000 |
| 3 | 320,000 |

Subdivision cannot recover missing artistic detail automatically.

## 3. Runtime architecture

```mermaid
flowchart TD
 A[DX9 game] --> B[d3d9.dll proxy]
 B --> C[Device and resource tracking]
 C --> D[Draw classification and mesh reconstruction]
 D --> E[Subdivision and attribute interpolation]
 E --> F[Enhanced GPU buffer cache]
 F --> G[Original DX9 device or compatible translation layer]
 D --> H[Unmodified draw fallback]
 H --> G
```

### Interception layer
Forward the original DLL exports, wrap Direct3DCreate9 and device creation, and track relevant COM interfaces. Match the game's process architecture.

Track at minimum:
- CreateVertexBuffer, CreateIndexBuffer, and resource Lock/Unlock.
- SetStreamSource, SetStreamSourceFreq, SetIndices, SetVertexDeclaration and SetFVF.
- SetVertexShader, SetPixelShader, relevant constants and render state.
- DrawIndexedPrimitive, DrawPrimitive, and user-pointer draw variants (initially pass through unsupported variants).
- Device Reset, resource release, and device loss.

Maintain CPU-side buffer shadows where necessary; do not assume write-only GPU buffers can be read back. Respect partial writes, offsets, strides, index formats, base vertex indices and resource lifetime.

### Geometry reconstruction
Decode vertex declarations and reconstruct triangle lists. Initially support static indexed meshes with position, normal and UV attributes. Identify shared edges, duplicated seam vertices, material boundaries, hard normals and degenerate triangles. Reject unsupported layouts safely.

### Geometry enhancement
Generate subdivided positions and interpolate UVs, colors and other supported attributes. Normalize normals and rebuild tangent frames where required. Preserve sharp edges and texture seams. Ensure adjacent patches agree along shared edges to prevent cracks. Add adaptive subdivision only after uniform subdivision is stable.

### Animated geometry
Add support for skinned meshes after static meshes work. Interpolate bone influences, merge matching bone indices, enforce the original shader's influence limit and normalize weights. Handle CPU-skinned dynamic geometry separately. Validate animation and shadow passes; do not assume every draw exposes bind-pose data.

### Mesh cache and draw replacement
Cache enhanced buffers using source resource identity, content revision, draw range, layout and enhancement settings. Invalidate on writes and releases. Use 32-bit indices when supported and necessary, or partition safely. Respect device caps and memory budgets. Bind replacement buffers, issue the adjusted draw and restore original state. Fall back to the original draw on failure.

### Controls
Provide a configuration file and optional debug overlay with global enable/disable, subdivision level, curvature threshold, distance-based LOD where camera information is reliably available, triangle and memory budgets, per-mesh exclusions, and game-specific profiles.

## 4. Implementation milestones

1. **Pass-through proxy:** launch the game with no visual changes; verify resource tracking and device reset.
2. **Capture and inspection:** log vertex layouts, draw ranges, shader signatures and mesh identities; export selected static meshes for inspection.
3. **Static geometry MVP:** replace a selected triangle-list mesh with linearly subdivided geometry; validate identical appearance before smoothing.
4. **Curved subdivision:** implement PN triangles or Loop subdivision, hard-edge preservation and seam handling.
5. **Caching and performance:** avoid repeated processing, enforce budgets, profile CPU/GPU frame time and memory.
6. **Game integration:** test characters, statues, rounded pillars, caves and architecture; add exclusions for UI, particles and incompatible draws.
7. **Animation support:** implement supported skinning layouts, validate motion and shadow consistency.
8. **Adaptive detail:** add stable LOD, crack prevention and per-object controls.
9. **Optional GPU backend:** investigate a modified DXVK with Vulkan tessellation for compatible pipelines.

The first proxy build forwards the named DXVK exports, including both Direct3D 9 factories. An x86 probe verified both factories, device and vertex-buffer creation, and device reset. The proxy reads `user_data/geometry.toml` beside the executable. Set `subdivisions` under `[geometry]` to an integer from 1 to 16. The default is 4, including when the file or value is invalid.

The CPU linear subdivision routine shares edge midpoints by index, preserves distinct seam vertices, interpolates UVs, normalizes new normals, and enforces triangle and vertex budgets. It passed a two-triangle mesh test at levels 1–7 and rejected level 16 before allocating when the result exceeded x86 limits. The proxy currently forwards draw calls directly to DXVK. Draw capture, mesh selection and binding replacement buffers are the next integration milestones.

## 5. Testing and acceptance criteria

- Pass-through mode produces the original rendering and does not introduce crashes.
- Selected static meshes show increased triangle counts and visibly smoother silhouettes.
- Texture seams, hard edges, UV mapping and material boundaries remain intact.
- No unintended changes to UI, particles or unsupported geometry.
- Shadow, depth and color passes remain geometrically consistent.
- Cache invalidation works for modified buffers and device resets.
- Animated meshes retain correct deformation when animation support is enabled.
- Record baseline and enhanced frame times, triangle counts and memory usage; compare identical scenes.
- Unsupported draws always have a safe original-rendering fallback.

## 6. Expected results and limitations

| Geometry | Expected benefit |
|---|---|
| Faces, limbs, animals | High with suitable normals and skinning |
| Rounded pillars and statues | High |
| Rocks and caves | Moderate to high |
| Flat walls | Minimal |
| Stairs and sharp architecture | Risk of unwanted rounding |
| Vegetation and billboards | Limited; usually exclude |
| Collision geometry | Unchanged by a rendering-only proxy |

The main risks are undocumented vertex layouts, shader assumptions, split meshes, dynamic geometry, shadow consistency, topology seams and excessive GPU/CPU cost. DirectX 9 is not inherently limited to the original game's polygon density, but hardware caps and engine constraints still apply.

## 7. Recommended direction

For a Tomb Raider: Anniversary-only remaster, first evaluate offline asset processing with cdcEditor and Blender Python. For a reusable geometry-enhancement tool, prioritize the C++ DX9 proxy, starting with static meshes and cached CPU subdivision. Treat modified DXVK tessellation as a later research project.

The long-term goal is a ReShade-like geometry enhancement layer rather than a pixel post-processing effect.

## Scope note
This is a proposed engineering plan, not a tested implementation. Tool compatibility, exporter limits and the game's exact vertex layouts require verification. The milestones and acceptance criteria expand the original discussion into an actionable development plan.
