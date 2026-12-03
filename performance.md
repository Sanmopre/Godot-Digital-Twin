# Performance: Manzanares on an RTX 2080 Ti

Measured on 2026-12-03 with `test_project/scenes/cdb_tileset.tscn` and the Manzanares tileset, standalone (not from the
editor), 1920×1080, vsync off, debug build of the extension. Scripted flights: forest edge at 15 m/s
(`--lat=40.7122 --lon=-3.8695 --height=1012 --pitch=-8 --heading=55`), a fast flight at 200 m/s and 1100 m, and the
reservoir at 960 m (`--lat=40.7255 --lon=-3.8370`).

The tree tileset was regenerated during the session (12:05: level 17 and `trees/assets` are gone). Every before/after
pair below was measured on the same data.

## How to measure

* The test HUD (`GeoFlyCamera`) shows frame, GPU and render-CPU time, draw calls, objects, and the tileset's own cost.
* `Cesium3DTileset.get_frame_stats()` returns the last `update_tileset` call: `view_ms` (traversal), `load_ms`
  (`loadTiles`: tile creation and unloading on the main thread), `create_ms`, `nodes_ms` (showing and detaching tiles),
  `origin_ms` (last origin shift), `tiles_rendered`, `tiles_created`, `load_queue`, `tile_nodes`.
* Run standalone (`godot --path test_project`), not with F5 from the editor. The editor renders too, and its debugger
  tracks every tile node that is created and freed. The extension is always a debug build in the editor.

## Where the time went (before)

| case | fps | frame avg / p95 (ms) | GPU (ms) | objects | main cause |
|---|---|---|---|---|---|
| forest flight, 96 m cells | 95 | 10.6 / 12.9 | 3.3 | 3126 | CPU: one `MultiMeshInstance3D` per cell |
| fast flight, 96 m cells | 120 | 8.3 / 12.8 | 2.5 | 1404 | CPU: nodes, and hidden tiles kept in the tree |
| reservoir, water shader (512 SSR steps) | 67 | 14.8 / 17.0 | **14.0** | 721 | GPU: traced reflection per water pixel |
| reservoir, no water material | 251 | 4.0 / 5.8 | 3.1 | 723 | |

What was *not* the problem:
* The atmosphere, celestial-lights and cloud scripts: disabling their `_process` changes the frame by < 0.5 ms.
* Clouds and haze on the GPU: about 1 ms together at 1080p.
* The extension's own per-frame work: traversal 0.3 ms, node updates 0.2 ms, origin shift ≤ 1 ms.
* Tile loading: `mainThreadLoadingTimeLimit` (5 ms per frame) keeps creation hitches small. The worst frame creating
  tiles took 24 ms.

The fps you saw (24) is probably several of these stacked up: a higher resolution than 1080p (the water cost grows with
the pixel count), water on screen, 96 m cells in the forest, and running from the editor.

## Done in the extension and addon

| change | where | effect (same data, same flight) |
|---|---|---|
| **`instancing_cell_size` default 96 → 0** (one `MultiMeshInstance3D` per model and tile) | `CesiumGDTileset.h` | forest 95 → 241 fps; objects 3126 → 1002; GPU +0.2 ms (coarser culling) |
| **Tiles out of view are detached from the tree** instead of hidden. Cached tiles stopped receiving origin shifts and georeference rotations, taking part in culling, and keeping collision in the physics space. They are re-added, placed for the current origin, when shown again. | `Cesium3DTileset::despawn_tile`, `GodotPrepareRenderResources::free` | 96 m cells: 95 → 110 fps; tile nodes 377 → 243. With cell 0: within noise |
| **Origin shift skipped when the origin did not change** | `CesiumGeoreference::move_origin` | removes ~1 ms per frame for callers that set the same origin every frame |
| **Water reflection: 64 traced steps, 200 m far clip** (was 512, 50 m) | `water/realistic_water_material.tres` | water GPU 14.0 → 5.0 ms at 1080p; reflections look the same (checked) |
| `get_frame_stats()` and the HUD performance lines | `CesiumGDTileset.*`, `geo_fly_camera.gd` | measurement |

After: forest flight 224–241 fps (p95 ~7 ms), fast flight 270 fps (p95 5.8 ms), reservoir ~170 fps.

## Still open

### Extension (can be done here)
1. **The georeference rotates every frame while moving** (`update_frame` keeps +Y up at the camera). Godot propagates
   that transform to every tile and every batch node. An alternative is to rotate (and re-place) only when the camera has
   moved more than, say, 1 km, and move the camera in between. That needs the atmosphere and clouds to accept a camera
   that isn't exactly at the origin, so it's a design decision, not a quick fix.
2. **Tile nodes → RenderingServer instances.** A `Cesium3DTile` is a `MeshInstance3D` with child nodes. Driving
   `RenderingServer` instances directly (`instance_create`, `multimesh_create`) would remove node overhead (tree
   notifications, transform propagation). This is a large change: scripts use the nodes (`for_each_tile`, metadata).
3. **Main-thread tile creation in one frame.** `prepareInMainThread` uploads meshes with `add_surface_from_arrays`. Big
   tiles (terrain, up to 24 ms) could be split across frames, or uploaded from a worker with
   `RenderingServer.mesh_add_surface` on a thread-safe RenderingServer (Project Settings, Rendering → Driver → Thread
   Model). The 5 ms `mainThreadLoadingTimeLimit` could become a tileset property.
4. **`maximum_screen_space_error`** (16) trades detail for tile count. 24–32 would halve the tiles at distance. Expose it
   in the test scene and pick the value by eye.
5. **Shadows:** cascades and distance on the sun aren't tuned for 1–3 km views. Tree batches cast shadows at every
   distance. Set `cast_shadow` off for far batches, or use per-LOD shadow settings when LODs exist (`multimesh.md` §4.3).
6. **Release build for exports.** The figures above are from the debug build. Use `target=template_release` for exported
   builds.

### Content (tileset side)
7. **Tree LODs and impostors** (`multimesh.md` §4.1–4.2): with cell 0, culling is per tile. LOD chains with
   visibility ranges make far trees cheap again.
8. **Water:** the shader assumes a full-screen surface. Traced refraction is off already. If the water is still
   expensive at 1440p or 4K, use `ssr_type = Simple` (3.7 ms → 0.6 ms of water at 1080p) or half-resolution reflections.

## Not measured yet
* Higher resolutions (1440p, 4K) and the editor (F5) case. Run them with the HUD to confirm where the 24 fps comes from.
* Memory: about 480 MB of video memory. Physics: `create_physics_meshes` is off in this scene.
