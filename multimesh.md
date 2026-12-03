# MultiMesh instancing for `EXT_mesh_gpu_instancing` (tree performance)

This note covers what the extension needs so that instanced content, mainly the tree layer of the spain-tiler tilesets, loads
and draws quickly. File and function names refer to the current code in `cesium_godot/`.

## Status (2026-12-03)

**Done: steps 1–4 of §7** (§3.1–§3.6):
- Textures, materials and prototype meshes are shared across tiles through a reference-counted `TileResourceCache`
  (`Utils/TileResourceCache.h`), owned by `GodotPrepareRenderResources`. The worker skips converting images that already
  have a texture; the main thread converts them itself if the texture was dropped in between.
- `build_tile_data` keeps `EXT_mesh_gpu_instancing` nodes as prototypes and per-cell transform buffers (cells in the local
  east/north plane). Nodes with a mirrored instance are flattened.
- Prototype key: `extras.prototype` (+ `prototype_version`), otherwise a hash of the baked geometry; the material identities
  are added on the main thread.
- Tiles with only instanced content are created with a null mesh. The collision shape is found by type, so tiles without
  collision are shown too. `Cesium3DTile.get_instanced_batches()` returns the `MultiMeshInstance3D` nodes.
- `Cesium3DTileset.instancing_mode` (`MultiMesh` default, `Flatten`) and `instancing_cell_size` (default 0 = one cell per
  prototype and tile, chosen from the measurements in `performance.md`).

Measured at the "inside forest" view (§6), whole Manzanares tileset, 1280×720:

| | Flatten | MultiMesh, cell 96 m | cell 256 m | cell 0 |
|---|---|---|---|---|
| tile mesh vertices | 27.6 M | 0.22 M | 0.22 M | 0.22 M |
| video memory | 2256 MB | 283 MB | 282 MB | 283 MB |
| MultiMesh nodes / draw calls | 0 / 229 | 3294 / 2717 | 1404 / 1563 | 217 / 461 |
| longest frame while loading | 279 ms | 556 ms | 126 ms | 29 ms |

The renders are identical. Small cells create thousands of nodes (the proxy tiles are large), which costs more CPU per
frame than finer culling saves, so the default is 0 (see `performance.md`).

**Not done:** custom data per instance (nothing writes it yet), keeping unused prototypes in an LRU, the optional worker-side
prototype key set and `RenderingServer`-only batches (§3.2, §3.4: only if profiling asks for them), and all of §4 (foliage
shading, per-LOD shadows, LOD chains, impostors).

## 1. Why the trees lag today

`CesiumGDModelLoader::build_tile_data` (worker thread) **flattens** `EXT_mesh_gpu_instancing`:
`read_gpu_instances()` returns one matrix per instance, and every instance pushes a full copy of the primitive into
`primitives`. All copies are then baked into one `TileSurfaceData` per material. `create_tile_meshes` (main thread) uploads it
with `add_surface_from_arrays`.

The textured tree tiles (level 17, from about 350 m) hold about 185 trees of 1,600 to 4,000 triangles each:

| | today (flattened) | with MultiMesh |
|---|---|---|
| vertices built on the worker per tile | ~185 × 2,500 ≈ 460,000 | ~2,500 per model (once per model, see §3.2) |
| bytes uploaded on the **main thread** per tile | ~20–25 MB (position, normal, UV, colour, index) | ~185 × 48 B ≈ 9 KB of transforms |
| GPU memory per tile | ~20 MB | ~9 KB + shared model |
| textures | one `ImageTexture` per tile (`create_tile_meshes` creates them from `data.images`) | one per image, shared |
| draw calls per tile | 1 per material, but huge | 1 per model and material, instanced |
| culling and LOD granularity | whole tile | per cell (§3.4) |

The hitch is mostly the main-thread upload of tens of MB every time a tile appears (`prepareInMainThread` → `create_tile_meshes`),
plus GPU memory and vertex load for millions of duplicated vertices. Proxy tiles (levels 11–15, low-poly cones and blobs)
suffer the same flattening, with less data.

## 2. Target design

```
Cesium3DTile (MeshInstance3D, as today; mesh = the non-instanced part, may be empty)
├── [collision node, if create_physics_meshes]      ← keep it as child 0 (see §3.6)
└── InstancedBatches (Node3D)
    ├── MultiMeshInstance3D  model "Pine_2", cell (0,0)   ← shared ArrayMesh from the prototype cache
    ├── MultiMeshInstance3D  model "Pine_2", cell (1,0)
    ├── MultiMeshInstance3D  model "CommonTree_3", cell (0,0)
    └── ...
```

* **Prototype cache:** each distinct instanced glTF mesh becomes one Godot `ArrayMesh` with its materials. It is built once and
  shared by every tile that uses it.
* **Per tile:** only the instance transforms, written straight into `MultiMesh` buffers.
* **Shared textures and materials:** one `ImageTexture` per source image and one material per distinct material, across tiles.
* **Cells:** a tile's instances are split into small square cells, so frustum culling and visibility ranges (distance LOD and fade)
  work at that granularity and not per tile.
* **Optional:** LOD chains and impostors per prototype, using Godot's `visibility_range_*` with dithered fade (§4).

## 3. Changes, step by step

### 3.1 Worker thread: keep instances instead of flattening (`build_tile_data`)

Add instanced batches to `TileBuildData` (`CesiumGDModelLoader.h`):

```cpp
/// Geometry of one instanced glTF mesh in its own frame (no instance or tile transform applied).
struct PrototypeData {
	std::string key;                       // see §3.2
	std::vector<TileSurfaceData> surfaces; // one per primitive; materialIndex refers to TileBuildData::materials
	AABB aabb;                             // local bounds, for cell AABBs
};

/// Every instance of one glTF mesh in this tile.
struct TileInstancedBatch {
	int32_t prototype;                     // index into TileBuildData::prototypes
	PackedFloat32Array transforms;         // 12 floats per instance (Godot MultiMesh TRANSFORM_3D layout), anchor-relative
	PackedFloat32Array customData;         // optional, 4 floats per instance (tint, random, ...)
	std::vector<Vector3> positions;        // instance origins, anchor-relative, for cell splitting
};

struct TileBuildData {
	...                                    // as today
	std::vector<PrototypeData> prototypes;
	std::vector<TileInstancedBatch> batches;
};
```

In the `forEachPrimitiveInScene` loop, when `read_gpu_instances(gltf, node)` is **not empty**, do not push the copies into
`primitives`. Instead:

1. Bake the mesh's primitives **once**, in the mesh's local glTF frame, into a `PrototypeData`. Reuse the existing per-primitive
   code (positions, normals, UVs, colours, indices with the winding flip). Factor it into a helper that takes a
   `glm::dmat4 local` and call it with the identity.
2. For each instance, compute `M = toAnchor * toEcef * instance` (double precision, exactly what is used today) and write its
   3×4 part as floats into `transforms`. The layout for `MultiMesh::set_buffer` with `TRANSFORM_3D` is row-major:
   `basis.x.x, basis.y.x, basis.z.x, origin.x, basis.x.y, basis.y.y, basis.z.y, origin.y, basis.x.z, basis.y.z, basis.z.z, origin.z`
   (check against the Godot docs for `MultiMesh.buffer`).
3. **Winding:** today the winding is flipped per baked copy unless the transform mirrors the geometry. With instancing the
   prototype is baked once, so flip it once, assuming non-mirrored instances. If an instance has a negative determinant (negative
   scale), either put it in a separate batch with an unflipped prototype or fall back to flattening for that node. The tiler never
   writes negative scales.
4. **Anchor:** the current anchor averages primitive centres, so include the instance origins in that average.

Keep the flattening path as a fallback, behind a tileset property `instancing_mode` (`multimesh` default, `flatten`). That keeps
behaviour identical for tilesets that rely on it, and helps debugging.

### 3.2 Prototype cache (main thread)

The point is to create each model's `ArrayMesh` once, not once per tile.

* **Key:** the tiler will write an explicit key in the glTF mesh `extras`: `{"prototype": "Pine_2", "prototype_version": 1}`
  (the mesh `name` is already the model name). Fallback for other tilesets: a hash of (buffer URI or buffer pointer, accessor
  indices, material). `extras` is available through `CesiumGltf::Mesh::extras`.
* **Where:** a `PrototypeCache` owned by `Cesium3DTileset`, main thread only. `std::unordered_map<std::string, Entry>`, where
  `Entry { Ref<ArrayMesh> mesh; int64_t users; }`.
* **Flow:** the worker always bakes `PrototypeData`. It is small (a few thousand vertices), so there's no need for cross-thread
  checks. On the main thread, `prepareInMainThread` looks up the key. On a hit it drops the worker's copy. On a miss it creates the
  `ArrayMesh` with `add_surface_from_arrays` and materials (§3.3) and stores it.
* **Lifetime:** increase `users` when a tile uses it, and decrease it in `GodotPrepareRenderResources::free`. Store the keys used in
  `TileRenderResources`. Evict when it reaches 0, or keep a small LRU, because trees come back as the camera moves.
* **Optional:** a worker-side `std::shared_mutex`-protected set of baked keys, so the worker skips baking a known prototype. This
  only matters if the profiler says so.

### 3.3 Shared textures and materials

Even without MultiMesh this is worth doing for every layer that reuses images (trees, later building facades).

* cesium-native already shares decoded images: `TilesetExternals::pSharedAssetSystem` defaults to
  `TilesetSharedAssetSystem::getDefault()`, and external images are fetched through its image depot. So two tiles referencing
  `../../assets/textures/leaves_pine.png` get the **same `ImageAsset` pointer** (`model.images[i].pAsset.get()`).
* Today `build_tile_data` converts every used image with `to_godot_image` (a copy on the worker), and `create_tile_meshes` calls
  `ImageTexture::create_from_image` (an upload) per tile.
* Change:
  * Carry the `ImageAsset*` (or an `IntrusivePointer<ImageAsset>`, to keep it alive) per image in `TileBuildData`.
  * Add a `TextureCache` on the tileset: `ImageAsset*` → `Ref<ImageTexture>`.
  * The worker skips `to_godot_image` when the image was converted before. Use a thread-safe set of known pointers, or always
    convert and let the main thread discard the copy.
* Materials: cache `Ref<StandardMaterial3D>` by a hash of `TileMaterialData` (with the texture identity instead of the image index)
  plus `hasColors`, across tiles, not only per tile as today (`materials` map in `create_tile_meshes`).
* Generate **mipmaps** once (`Image::generate_mipmaps`) before `create_from_image` if the image has none. Alpha-masked leaves
  shimmer badly without them. Check whether `to_godot_image` already does this.

### 3.4 Main thread: MultiMesh nodes and cells (`prepareInMainThread`)

```cpp
for (const TileInstancedBatch& batch : data->batches) {
	Ref<ArrayMesh> mesh = prototypeCache.acquire(data->prototypes[batch.prototype], materials);
	for (const Cell& cell : split_into_cells(batch, cellSize)) {   // e.g. 96 m cells
		Ref<MultiMesh> mm;
		mm.instantiate();
		mm->set_transform_format(MultiMesh::TRANSFORM_3D);
		mm->set_use_custom_data(!batch.customData.is_empty());
		mm->set_instance_count(cell.count);
		mm->set_buffer(cell.buffer);   // one call, no per-instance set_instance_transform loop
		mm->set_mesh(mesh);
		// optional: mm->set_custom_aabb(cell.aabb) to avoid recomputing it
		MultiMeshInstance3D* mmi = memnew(MultiMeshInstance3D);
		mmi->set_multimesh(mm);
		mmi->set_cast_shadows_setting(...);   // see §4
		mmi->set_visibility_range_end(...);   // see §4
		batchesNode->add_child(mmi);
	}
}
```

* **Do the splitting on the worker.** Group instances into cells by their anchor-relative position and build one
  `PackedFloat32Array` per cell in `build_tile_data`, so the main thread only creates resources.
* **Cell size:** 64–128 m. Godot culls a `MultiMeshInstance3D` and applies its visibility range by the whole node's AABB.
  Smaller cells mean finer culling and LOD, but more nodes and draw calls. A level-17 tree tile (~300 m) gives about 9–16 cells.
  Make it a tileset property, `instancing_cell_size`.
* `MultiMeshInstance3D` children inherit the tile's transform (`apply_position_on_globe`) and visibility (`show()`/`hide()`
  in `render_tile_as_node`/`despawn_tile`), so no change is needed there.
* **Even lower overhead (later):** skip nodes and use `RenderingServer::instance_create` + `multimesh_create` directly, owned by
  `TileRenderResources`. Nodes are fine to start with.

### 3.5 What `Cesium3DTile` sets as its mesh

`prepareInMainThread` returns early if `meshes.empty()`. A tile whose content is **only** instanced has no flattened surfaces.
It must still create the `Cesium3DTile` node, with a null mesh, and the batch children. Change the early return to
`meshes.empty() && data->batches.empty()`.

### 3.6 Collision and scripts that walk tile children

* `render_tile_as_node` and `despawn_tile` find the collision shape as `get_child(0)->get_child(0)`. Add the batches node
  **after** the collision node, or better, look the collision node up by name or type, so new children can't break it.
* `generate_tile_collision()` builds a trimesh from the tile mesh. For tree tiles it would be empty, which is what we want:
  no per-leaf collision. If tree collision is ever needed, add one capsule per instance from the prototype's trunk size, as a
  separate opt-in.
* Scripts using `for_each_tile` that set `material_override` on the tile (for example the water shader in the tileset repo's
  `water.md`) are unaffected. A script that wants to restyle trees must walk the `MultiMeshInstance3D` children. Document it, or
  expose `Cesium3DTile.get_instanced_batches()`.

### 3.7 Metadata and picking

`add_metadata` reads `EXT_structural_metadata` from the model. Instance-level features (`EXT_instance_features`) are not used
by the tree layer. If they are needed later, write the feature ID into the MultiMesh custom data and resolve picks in a script.
Nothing changes for the existing building and water metadata.

## 4. Optional, on top: LOD chains, impostors, foliage shading

These need the prototype cache above. They give the "dense far forest, no lag" look.

### 4.1 Distance LOD per prototype

* **Tileset contract (spain-tiler will write it):** the instanced mesh carries
  `extras.lod = {"group": "Pine_2", "level": 0, "range_begin_m": 0, "range_end_m": 60}`. Level 1 and later meshes reference
  external `.bin` files the same way (`Pine_2_lod1.bin`, ...). All levels of a group share the **same** instance buffer in the
  tile: one `EXT_mesh_gpu_instancing` node per level with identical attributes, or one node whose mesh lists the levels in
  `extras.lod_levels`.
* **Godot side:** for each cell, one `MultiMeshInstance3D` per LOD level, all sharing one `MultiMesh` *buffer* (set the same
  `PackedFloat32Array` on each `MultiMesh`):
  * `visibility_range_begin` / `visibility_range_end` from the extras
  * `visibility_range_begin_margin` / `visibility_range_end_margin` of about 10 % of the range
  * `visibility_range_fade_mode = VISIBILITY_RANGE_FADE_SELF` (dithered crossfade, no popping)
* Godot's automatic mesh LOD (`ImporterMesh::generate_lods`) is **not** recommended for trees: it collapses alpha-masked leaf
  cards. Use authored LODs.

### 4.2 Impostors (far trees)

* The last LOD level of a prototype is an impostor: one quad per instance, with an atlas of pre-rendered views (octahedral
  impostor, for example 12×12 views of albedo + normal + depth) and a `ShaderMaterial` that picks the view from the camera
  direction and lights it with the normal map.
* The tileset marks it with `extras.lod.impostor = {"atlas": "...png", "frames": 12, "octahedral": true}`. The extension maps
  it to a bundled impostor shader (`res://addons/cesium/shaders/impostor.gdshader`). The `godot-octahedral-impostors` addon is
  a reference implementation of the shader.
* Impostors are 2 triangles per tree, so tens of thousands of far trees cost less than one near tree tile today.

### 4.3 Shadows and shading

* `cast_shadow = SHADOW_CASTING_SETTING_ON` only for LOD 0 and 1. LOD 2 and impostors: `OFF`. Directional shadow distance
  stays the main cost control, so expose it in the test scene.
* Leaves (`alphaMode: MASK`, `doubleSided`) currently go almost black when back-lit. For MASK materials on instanced prototypes
  (or materials with `extras.foliage = true`, which the tiler can write):
  * `diffuse_mode = DIFFUSE_LAMBERT_WRAP`
  * `backlight_enabled = true` with a dark green backlight, or `subsurf_scatter`
  * `alpha_antialiasing_mode = ALPHA_ANTIALIASING_ALPHA_TO_COVERAGE` with MSAA, to avoid shimmering leaf edges
* Wind (later): a `ShaderMaterial` variant with vertex sway driven by height in the model (`VERTEX.y`) and
  `INSTANCE_CUSTOM.x` as a per-instance phase.

## 5. What the tileset side (spain-tiler) will change to match

Listed here so both sides agree; these are not extension changes.

1. Mesh `extras.prototype` (+ version) on every instanced mesh, in both the textured tiles and the proxy tiles.
2. `extras.foliage = true` on leaf materials.
3. Later: LOD chains and impostor atlases per model, with `extras.lod` as in §4.1, produced by the asset importer.
4. Possibly larger tree tiles (level 16 instead of 17), because per-tile cost drops to a few KB and fewer, bigger tiles mean fewer
   cesium-native requests.

## 6. How to measure

Use the Godot profiler and Monitors (Rendering → Total Objects / Primitives / Draw Calls, Video RAM), plus a timer around
`prepareInMainThread`. Test views (`test_project`, Manzanares tileset):

| view | command-line args |
|---|---|
| forest edge, ground level | `--lat=40.7122 --lon=-3.8695 --height=1012 --pitch=-8 --heading=55` |
| inside forest | `--lat=40.7135 --lon=-3.866 --height=990 --pitch=-6 --heading=45` |
| overview, all levels | `--lat=40.712 --lon=-3.872 --height=1030 --pitch=-12 --heading=60` |
| fly-through (hitches) | the same, moving at Shift speed through the forest |

Expected, before → after (estimates): main-thread time per tree tile from tens of ms to under 1 ms; Video RAM for the near
trees from hundreds of MB to a few MB; primitives drawn up close unchanged until LODs (§4) exist, then about 5–10× fewer.

## 7. Suggested order

| step | what | files | effort |
|---|---|---|---|
| 1 | Shared textures and materials across tiles (§3.3) | `CesiumGDModelLoader.*`, `GodotPrepareRenderResources.cpp`, `CesiumGDTileset.*` | small |
| 2 | Keep instances on the worker, prototype baking (§3.1) | `CesiumGDModelLoader.*` | medium |
| 3 | Prototype cache + MultiMesh nodes + cells (§3.2, §3.4, §3.5) | `GodotPrepareRenderResources.cpp`, `CesiumGDTileset.*`, `Cesium3DTile.*` | medium |
| 4 | Collision lookup by name, `instancing_mode` / `instancing_cell_size` properties (§3.6) | `CesiumGDTileset.*` | small |
| 5 | Foliage material settings, shadow settings per level (§4.3) | `CesiumGDModelLoader.cpp` | small |
| 6 | LOD chains with visibility ranges (§4.1), with the tiler writing `extras.lod` | both | medium |
| 7 | Impostor shader (§4.2), with the tiler baking atlases | both | medium to large |

Steps 1–4 remove the lag with the current models. Steps 6 and 7 are what make heavier models (for example Poly Haven trees
reduced to game-ready LODs) affordable at forest scale.
