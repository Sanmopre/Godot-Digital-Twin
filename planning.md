# 3D Tiles for Godot: Improvement Plan

> Target engine: **Godot 4.7.2-stable** (`4.7.2.stable.official.ed1daf0bf`) and newer.
> Review date: 2026-12-01, against `master` @ `a9c4c0b`.
> Scope: the C++ GDExtension (`cesium_godot/`), the GDScript addon (`godot3dtiles/addons/cesium_godot/`), and the build (`SConstruct.py`, `CesiumBuildUtils.py`, CI).

---

## 0. TL;DR

The plugin has a good base: cesium-native `v0.52.1`, Cesium ion OAuth, raster overlays, metadata, credits, and two camera controllers. Before adding features, three things need attention:

1. **Toolchain.** godot-cpp is pinned to `godot-4.1.4-stable`. The `.gdextension` says `compatibility_minimum = 4.2`, but the GDScript already uses 4.4+ syntax. There is no `project.godot`, so you can't open the repo in 4.7.2 and test it.
2. **Correctness and safety bugs.** TLS verification is turned off. The HTTP client has several memory-safety bugs. glTF loading has out-of-bounds reads and wrong surface/material mapping. A float (not double) matrix conversion causes jitter. Some bounding volumes crash the debug draw.
3. **Architecture.** Each tileset owns its own HTTP stack, SQLite cache and ~25 threads. The "worker thread" task processor actually runs tasks inline. Tiles are driven by the camera script instead of by the tileset. The engine frame is rotated ECEF, not a local East-North-Up frame, which makes the cameras, physics and gravity awkward.

The roadmap is in §9.

---

## 1. Current architecture

```
Camera (GDScript: AbstractCesiumCamera._process)
  └─ for each tileset in camera.tilesets: tileset.update_tileset(engine_to_ecef * cam_xform)

CesiumGeoreference (Node3D, rotated -90° X; holds ECEF origin as dvec3)
  └─ Cesium3DTileset (Node3D)
        ├─ owns Cesium3DTilesSelection::Tileset
        ├─ owns its own TilesetExternals:
        │     NetworkAssetAccessor (CurlHttpClient<100>, 16 threads)
        │       → CachingAssetAccessor(SqliteCache user://cache/…sqlite)
        │       → GunzipAssetAccessor
        │     SimpleTaskProcessor (runs tasks inline!)
        │     GodotPrepareRenderResources (+4 unused threads)
        │     CreditSystem (registered into CesiumGDCreditSystem singleton)
        ├─ BRThreadPool m_signalingThreadPool (5 threads, unused)
        ├─ CesiumIonRasterOverlay children
        └─ Cesium3DTile (GeoreferencedMesh : MeshInstance3D) children, one per tile
              └─ StaticBody3D → CollisionShape3D (ConcavePolygonShape3D)

Singletons via static pointers: CesiumGDConfig (access token), CesiumGDCreditSystem (litehtml)
Editor: EditorPlugin (cesium_godot.gd) + OAuthController (local TCP redirect server)
```

---

## 2. Godot 4.7.2+ compatibility (do this first)

| # | Issue | Where | Action |
|---|---|---|---|
| 2.1 | godot-cpp pinned to **4.1.4** | `CesiumBuildUtils.py:141-148` | Move to a current godot-cpp release. Generate the bindings from your own executable so they match exactly:<br>`Godot_v4.7.2-stable_win64.exe --headless --dump-extension-api --dump-gdextension-interface`<br>then build with `scons custom_api_file=extension_api.json …`. Expect small godot-cpp API breaks (virtual-method signatures, `List<PropertyInfo>` usage, `Ref<>` helpers). |
| 2.2 | `compatibility_minimum = 4.2`, but `cesium_godot.gd:170` uses typed dictionaries (`Dictionary[String, Array]`), which need 4.4+ | `Godot3DTiles.gdextension` | Set `compatibility_minimum = "4.7"` once you build against the 4.7 API. A GDExtension built against a newer API won't load in an older editor, so declare that honestly. |
| 2.3 | No `reloadable = true` | `.gdextension` | Add it (hot reload exists since 4.2). It makes iterating on C++ much faster. |
| 2.4 | `windows.debug` points at the **release** DLL. No editor or debug build mapping. | `.gdextension` | Add `windows.debug.x86_64 = …template_debug…` and build both targets. Debug builds get Godot's `ERR_*` checks and symbols. |
| 2.5 | No `project.godot` in `godot3dtiles/`, although the README says to use it as a project root | repo | Commit a minimal sample project (Forward+). Include a demo scene for ion terrain + imagery, a URL tileset (for example a local `file://` sample), and an OSM Buildings scene. It doubles as the smoke test (§8). |
| 2.6 | `.uid` sidecar files (Godot 4.4+) | addon | Open the addon once in 4.7.2, then commit every generated `*.gd.uid` / `*.gdshader.uid` so references stay stable. |
| 2.7 | Editor API drift | `cesium_godot.gd`, `tooltips.gd`, `token_panel.gd` | Open in 4.7.2 and fix every deprecation warning. Check especially the dock APIs (`add_control_to_dock` / `remove_control_from_docks`, which newer releases may deprecate in favour of a dedicated dock class) and inspector-plugin signatures. |
| 2.8 | `get_viewport().get_camera_3d()` assumed non-null; `Viewport::get_visible_rect()` used for the SSE viewport size | `CesiumGDTileset.cpp:361-381` | Use the **camera's** viewport size (sub-viewports, split screen, render scale), and handle a null camera. |
| 2.9 | Physics | — | Godot now ships Jolt as a built-in 3D physics engine. Trimesh-heavy tile collision benefits from it. Document it as the recommended engine and test both. |
| 2.10 | Double precision | README | Official 4.7 editors are single precision. Treat origin shifting (§4.4) as the main path and `precision=double` as optional. CI already builds both. Keep that, but also publish a matching `.gdextension` for each. |

---

## 3. Critical bugs (crash, security, correctness)

Ordered by severity. Line numbers refer to `a9c4c0b`.

### 3.1 Security
- **TLS verification disabled**: `CURLOPT_SSL_VERIFYPEER 0` / `VERIFYHOST 0` (`Utils/CurlHttpClient.h:54-55`). Every request, including the ion bearer token, can be intercepted (MITM). The addon already ships `resources/cacert.pem`, but nothing uses it. Fix: enable verification and set `CURLOPT_CAINFO` (or `CURLOPT_CAINFO_BLOB`) to the bundled PEM.
- **The access token is serialized into scenes**. `CesiumGDConfig` is a node with an exported `accessToken` property, and `find_or_create_config_node` adds it to the scene root with an owner set, so the token lands in `.tscn` files and from there in version control. It is also stored in plain text at `user://cache/ion_session.dat`. Fix:
  - Make the config an `EditorSettings` / `ProjectSettings` entry or a non-serialized autoload.
  - Keep the **editor OAuth token** separate from the **runtime/shipping token**. The runtime token should be a restricted ion token set per project.
  - Mark the property `PROPERTY_USAGE_NO_EDITOR | ~STORAGE`.
- OAuth redirect parsing (`oauth_controller.gd`) splits raw HTTP text with `split("code=")[1]`. Malformed requests crash it, and it never checks the `state` parameter. Add PKCE + `state`, and parse the request line properly. Remove the `#TODO: move to C++` once it's hardened.

### 3.2 Memory safety and undefined behaviour in the HTTP layer
`Utils/CurlHttpClient.h`:
- `send_request` lambda captures **`[&, …]`**. `method` is a function parameter captured by reference and used later on a pool thread, which is a dangling reference (`:139`).
- `get_available_handle_index()` isn't thread-safe: `available` is a plain `bool`. It can also `push_back` into `m_activeHandles` while pool threads hold `RequestHandle_t&` references into that vector, so a reallocation leaves them dangling.
- `long responseCode;` isn't initialised. When `curl_easy_perform` fails, the code returns before `getinfo`, so garbage reaches the callback (`:142`, `:157`, `:197-200`). The `curl_slist` also leaks on that path.
- Request headers are appended **twice** (`:181-192`) and `m_defaultHeaders` is **never sent**, so `User-Agent` and `x-cesium-client*` never go out.
- `CURLOPT_POST` / `CURLOPT_UPLOAD` stay set on a **reused** handle. After one POST, every later GET on that handle is a POST. The request body (`contentPayload`) is ignored entirely.
- There are no `CURLOPT_CONNECTTIMEOUT` / `CURLOPT_TIMEOUT` / `CURLOPT_NOSIGNAL` options, so a stalled server pins a pool thread forever.
- `write_callback` does `push_back` one byte at a time. Append in bulk instead (`resize` + `memcpy`).

`Implementations/NetworkAssetAccessor.cpp`:
- **Off-by-one in the verb lookup** (`:72-78`): `"GET"` resolves to "not found", `"POST"` maps to GET, and an unknown verb maps to PATCH.
- Responses are always built with a fake `content-type: application/octet-stream` and **no real response headers**. `CachingAssetAccessor` relies on `Cache-Control` / `Expires` / `ETag`, so caching is probably not working as intended. Verify it by inspecting the SQLite file, and pass the real headers through.

**Recommendation:** replace the custom curl wrapper with **one shared `curl_multi`-based accessor** (or reuse the approach from Cesium for Unreal/Unity) that runs on a single I/O thread with a request cap. Keep `GodotHttpClient` only for platforms that need it (macOS, Web).

### 3.3 glTF to Godot conversion (`CesiumGDModelLoader.cpp`)
- `model.accessors[primitive.indices]` when `indices == -1`, i.e. non-indexed geometry, is an out-of-bounds read (`:330`). The "default index buffer" fallback comes *after* this call.
- `materials.at(primitive.material)` when `material == -1` throws `std::out_of_range` on a worker thread (`:95`, and also in `GodotPrepareRenderResources.cpp:212`). Use a default material instead.
- `surfaceIndex` resets **per mesh**, but every mesh is added into one `ArrayMesh` (`:88`). With more than one glTF mesh, materials land on the wrong surfaces.
- The **node hierarchy is ignored**. Only `nodes[0]`'s matrix is used (`GodotPrepareRenderResources.cpp:75`), and every mesh is merged with no per-node transform. Multi-node tiles (common in i3dm/b3dm conversions and photogrammetry) render wrong. Walk `scene.nodes` recursively, apply TRS or matrix, and support `EXT_mesh_gpu_instancing`.
- When `rootNode.matrix` is empty (TRS form), `array_to_dmat4` prints an error and then **reads 16 elements from an empty vector** (`CesiumMathUtils.h:155-166`).
- `get_attribute_from_primitive` does a raw `memcpy` with a size check. Normalized or quantized attributes (`KHR_mesh_quantization`, `UNSIGNED_SHORT` UVs, `BYTE` normals), sparse accessors and accessors without a `bufferView` all fail or misread. Use `CesiumGltf::AccessorView<T>`, which handles these cases.
- The "pad to a multiple of 3" hacks on indices and attributes corrupt strips, lines and points.
- UVs are **clamped to [0,1]** (`:114`, `:121`), which breaks every tiled or repeating texture.
- Handedness is "fixed" with `CULL_FRONT` and by flipping normals on double-sided materials (`:109`, `:429`). Fix it properly by converting ECEF/Z-up to Godot's Y-up with the correct basis and reversing index winding **once**. Then use `CULL_BACK` and keep the normals.
- `KHR_materials_unlit` and `KHR_texture_transform` are checked with `model.hasExtension<>` (`:170`, `:174`). They are **per-material and per-textureInfo** extensions, so model-level checks never fire correctly.
- The texture-transform shader bug: the code loads `res://Shaders/…` (that path doesn't exist in the addon), then **unconditionally calls `instantiate()`**, replacing the shader with an empty one (`:52-55`). The fallback code is never set, so materials get an empty shader. It also calls `ResourceLoader::load` per tile on worker threads. Build the shader once, statically.
- `set_specular(metallicFactor)` is wrong (`:468`). Use `set_metallic` and `set_roughness`. Also missing: `metallicRoughnessTexture`, `normalTexture`, `occlusionTexture`, `emissive*`, `COLOR_0` vertex colours and `alphaCutoff`.
- **KTX2/Basis**: the tileset asks cesium-native to transcode to BC1/3/7, ETC1/2 and ASTC (`CesiumGDTileset.cpp:207-217`), but `CesiumGDTextureLoader` ignores `compressedPixelFormat` and treats the data as RGBA8. Compressed textures render as garbage or overflow. Map them to `Image::FORMAT_BPTC_RGBA`, `FORMAT_DXT1/5`, `FORMAT_ETC2_*` and `FORMAT_ASTC_4x4`, and only advertise formats the current `RenderingDevice` supports.
- `CesiumGDTextureLoader` copies pixels one byte at a time with `push_back` (`:18`). Use `resize` + `memcpy`. Also respect the mip offsets in `ImageAsset::mipPositions` instead of letting Godot regenerate mips.

### 3.4 Math and precision
- `CesiumMathUtils::array_to_dmat4` builds a **`glm::mat4` (float)** and returns it as `dmat4` (`:161`). ECEF translations around 6.4e6 m lose all sub-metre precision, which shows up as tile jitter and cracks. Use `glm::dmat4`.
- `to_glm_dquat` passes `(x, y, z, w)`, but the `glm::dquat` constructor takes `(w, x, y, z)` (`:186`).
- `CesiumGeoreference` duplicates hand-written WGS84 conversions three times (`CesiumGlobe.cpp`). It takes ECEF as `Vector3` (float in single-precision builds, roughly 0.5 m error), and `trace_ray_to_ellipsoid` intersects a **sphere** and assumes a normalized direction. Replace these with `CesiumGeospatial::Ellipsoid::WGS84` (`cartographicToCartesian`, `cartesianToCartographic`, `scaleToGeodeticSurface`) and `IntersectionTests::rayEllipsoid`. Expose double-precision APIs to GDScript, as `PackedFloat64Array` or three separate doubles.
- `engine_to_ecef` is `NYI` (`CesiumMathUtils.h`) and `get_global_surface_position` is `NYI` (`CesiumGlobe.cpp`).

### 3.5 Tileset lifecycle
- `draw_debug_volume_from_variant` has a **fall-through** from `RegionWithLooseFittingHeights` into `Region`, where `std::get<BoundingRegion>` throws `bad_variant_access` (`CesiumGDTileset.cpp:169-181`). It also maps `variant.index() + 1` to an enum, which silently breaks if cesium-native reorders the variant.
- `is_georeferenced()` dereferences `*outRef` without a null check when the parent isn't a georeference (`:441`).
- `add_overlay()` dereferences `m_activeTileset` before it has loaded (`:421`).
- `m_tilesetConfig` is created with a raw `new` and never deleted (`:202`). Use `std::unique_ptr`. `m_showHierarchy` and `m_originalPosition` are uninitialised.
- Changing properties (URL, asset ID, SSE, and so on) after the first load has **no effect**: `recreate_tileset()` is empty (`:468`) and the options are copied at construction. Add a proper `refresh_tileset()` that destroys and rebuilds the native tileset, and apply `TilesetOptions` live where cesium-native allows it.
- `register_tile` calls `set_owner(this)` on runtime tiles (`:635`). If this ever runs in the editor, thousands of tiles get saved into the `.tscn`. Never set an owner on streamed content.
- `free()` uses `call_deferred("free_tile", rawPtr)`. If the tileset itself is freed first, this is a use-after-free. Load-thread results that never reach the main thread (`pMainThreadResult == nullptr` but `pLoadThreadResult != nullptr`) leak the `Cesium3DTile` node.
- Raster overlays:
  - `detachRasterInMainThread` is empty, so stale imagery stays attached.
  - Every attach builds a new `StandardMaterial3D` that replaces the original PBR material.
  - Multiple overlays overwrite each other, since only one albedo slot is used.
  - `primitiveIndex` only advances when a primitive has overlay UVs (`:231`), so surfaces get mismatched.
  - Use a single overlay-aware `ShaderMaterial` with N overlay texture slots plus translation/scale uniforms, as Cesium for Unity does.
- `#define NDEBUG` at the top of a header (`CesiumGDRasterOverlay.h:5`) changes `assert` behaviour for every translation unit that includes it, which is an ODR hazard. Remove it.
- `registerAllTileContentTypes()` runs in every tileset constructor (`:225`). Call it once, in `initialize_cesium_godot_module`.

### 3.6 Threading
- `SimpleTaskProcessor::startTask` calls `f()` **inline** (`SimpleTaskProcessor.h:7`). cesium-native's "worker thread" work (glTF decode, Draco, image decode, mesh building, `prepareInLoadThread`) therefore runs on whichever thread resolved the future: curl threads or the **main thread**. That causes frame hitches. Use a real pool, for example Godot's `WorkerThreadPool::add_task`.
- `prepareInLoadThread` creates **Nodes** (`memnew(Cesium3DTile)`), `ConcavePolygonShape3D` and `ArrayMesh` objects on worker threads (`GodotPrepareRenderResources.cpp:64`, `:127`). Creating resources off the main thread is allowed in Godot, but anything that touches the PhysicsServer or SceneTree isn't safe there. Build **plain data** (vertex/index arrays, image bytes) in the load thread. Create the `ArrayMesh`, material, node and collision shape in `prepareInMainThread`, and time-slice that work (see §4.3).
- `BRThreadPool m_signalingThreadPool` (5 threads) and `m_physicsMeshThread` (4 threads) are **created and never used**. With the 16 curl threads, each tileset spawns about 25 OS threads.

---

## 4. Architecture improvements

### 4.1 Shared runtime services (one per process, not one per tileset)
Create a `CesiumRuntime` singleton, registered with `Engine::register_singleton` in `initialize_cesium_godot_module` (Godot has no static `get_singleton` pattern for GDExtension classes). It owns:
- one `IAssetAccessor` chain: HTTP → `CachingAssetAccessor` (a single `SqliteCache`) → `GunzipAssetAccessor`;
- one `ITaskProcessor` backed by `WorkerThreadPool`;
- one `AsyncSystem`;
- one `CreditSystem`;
- one `CesiumIonClient::Connection` for editor features (asset list, token management, geocoding).

Today several `SqliteCache` instances open the **same file** (`CesiumGDTileset.cpp:518`), which causes SQLite lock contention. A single shared cache removes that.

Replace the static `s_instance` pointers in `CesiumGDConfig` and `CesiumGDCreditSystem`. They dangle after a scene change and leak state between editor scene tabs.

### 4.2 The tileset drives itself
- `Cesium3DTileset` should update itself in `_process` (or `NOTIFICATION_INTERNAL_PROCESS`). It would gather **all active `Camera3D`s** (main viewport, sub-viewports, the editor viewport camera in `@tool` mode) and pass them as multiple `ViewState`s to `updateViewGroup`. Cameras would no longer need a `tilesets` array, and any camera works, not just the Cesium camera scripts.
- Add `suspend_update`, `update_in_editor`, `enable_frustum_culling`, `enable_fog_culling`, `culled_screen_space_error`, `enforce_culled_screen_space_error`, `maximum_cached_bytes` and `show_credits_on_screen`, matching Cesium for Unity/Unreal options.
- Add **signals**: `tileset_loaded`, `load_progress(float)` (from `computeLoadProgress()`), `tile_failed(String url, String msg)`, `tile_loaded(Cesium3DTile)` and `tile_unloaded`. These replace the `set_for_each_tile_func` / `set_debug_bounding_volumes_func` callables.

### 4.3 Main-thread budget
- Cap main-thread work per frame: `mainThreadLoadingTimeLimit` exists, but the Godot-side node creation isn't budgeted. Queue the `prepareInMainThread` work and drain it with a ms budget.
- Collision generation should be **lazy or optional**. Only create collision for tiles within N metres of a physics body or the camera, or for tiles at the highest LOD. Run trimesh building on workers and create the shape on the main thread.
- Consider `RenderingServer` instances instead of a `MeshInstance3D` node per tile. A big tileset with thousands of nodes slows down the SceneTree and the editor. A hybrid approach could keep nodes only when `show_hierarchy` is on or when metadata/picking needs a node.

### 4.4 Coordinate system: move to a local ENU frame
Right now the `CesiumGeoreference` node is simply rotated -90° about X, so engine space is **ECEF axes rotated**, not East-North-Up at the origin. As a result:
- "up" isn't +Y except at the pole. Gravity, `CharacterBody3D`, NavigationServer, sky and lights all need workarounds (`calculate_surface_basis` in the camera, for example);
- origin shifting moves **each tile node** (`CesiumGeoreference::move_origin` → `Cesium3DTileset::move_origin` loops over children).

Proposed:
- Use `CesiumGeospatial::LocalHorizontalCoordinateSystem` (or `GlobeTransforms::eastNorthUpToFixedFrame`) to define engine space as **ENU at the georeference origin, Y-up, metres**. Apply the full ECEF→engine `dmat4` to each tile's transform (in doubles), then convert to `Transform3D` at the end.
- Origin rebasing then **changes one transform** (the tileset root or the georeference) instead of touching every tile.
- Add a **`CesiumGlobeAnchor`** node: it keeps a child's lat/lon/height (doubles) and updates its engine transform when the origin moves. It replaces `GeoreferencedMesh` for user content, works for any `Node3D`, and is what Unity and Unreal provide.
- Add a **`CesiumOriginShift`** node: it re-centres the georeference on the camera once it moves more than N metres. This is what keeps single-precision 4.7 builds usable at a global scale.

### 4.5 Separate data from nodes
- `CesiumIonRasterOverlay` is a `Node3D` but has no spatial meaning. Make overlays `Resource`s on the tileset (`Array[CesiumRasterOverlay]`), with subclasses for Ion, TMS, WMS, WMTS, Bing, URL template and Google Map Tiles. This also fixes the property ordering and `_get_property_list` hacks.
- Merge the `_set`/`_get` overrides that duplicate bound properties (`url`, `ion_asset_id`) into `_validate_property`, which is the idiomatic Godot 4 way to make a property read-only or hidden.
- Drop the `CESIUM_GD_MODULE` dual path unless you actively plan to ship as an engine module. It doubles the `#ifdef` noise, and the module path doesn't look maintained or tested.

### 4.6 Code health
- Delete dead code: `LocalAssetAccesor.h`, `LocalCacheManager`, `CesiumHTTPRequestNode`, `despawn_tile_deferred`, `process_tile_chunk`, `find_first_tileset`, `tileCount`, `free_tile`'s unused hash, and the commented-out `Ellipsoid` paths.
- Remove the `printf` in the entry point. Rename `test_cesium_init` to `cesium_godot_library_init`.
- Fix typos that are part of the public API now (`set_debug_boundig_volumes_func`, `LocalAssetAccesor`), with aliases for one release.
- Add `.clang-format` and `.editorconfig`, and use `gdformat`/`gdlint` for GDScript. Mixed tabs and spaces and a UTF-8 BOM appear in several files.
- Split up `CesiumGDModelLoader` into `GltfMeshBuilder`, `GltfMaterialBuilder` and `GltfTextureBuilder`.
- Add **class reference docs** (`doc_classes/*.xml`, supported for GDExtension since 4.3) so users get built-in help in the editor.

---

## 5. Rendering fidelity

- Full metallic-roughness PBR, normal maps, occlusion, emissive, alpha cutoff and vertex colours (§3.3).
- Correct colour spaces: textures sampled as sRGB for base colour and linear for the others.
- Overlay shader (§3.5), with support for several overlays plus per-overlay alpha and ordering.
- **Fade / dither LOD transitions**: cesium-native already reports `tilesFadingOut`. Use a dithered `ShaderMaterial` uniform to avoid popping.
- **Point clouds** (`pnts` → glTF `POINTS`): render with point size and attenuation. They currently fall through to triangles.
- **Draco / meshopt / KTX2**: decoding is already handled by cesium-native. Make sure `TilesetContentOptions` enables it and that the textures map correctly (§3.3).
- **Atmosphere**: the current post-process mesh sits at `last_hit_distance` and uses layer-mask hacks. Consider porting it into a `WorldEnvironment` sky shader, or a `CompositorEffect` (Godot 4.3+), so it doesn't depend on the camera script.
- **Shadows on terrain**: test with `DirectionalLight3D` PSSM at planetary scale; this probably needs auto-tuned `directional_shadow_max_distance` based on altitude.
- **Logarithmic depth / reversed-Z**: Godot 4.3+ uses reversed-Z. Check whether the hardcoded `near = 9` and `far = 35,358,652` in `AbstractCesiumCamera.gd` can be relaxed, and compute near/far dynamically from altitude.

---

## 6. Missing features (compared with Cesium for Unity/Unreal)

High value:
1. **Rendering in the editor** (`@tool`): see tiles in the 3D viewport while building the scene. Requires §4.2 plus the editor viewport camera via `EditorInterface.get_editor_viewport_3d(0).get_camera_3d()`.
2. **Globe anchor + origin shifting** (§4.4).
3. **Picking and feature metadata**:
   - read `EXT_mesh_features` feature IDs into a custom vertex attribute (`ARRAY_CUSTOM0`);
   - expose `Cesium3DTile.get_feature_id_at(face_index)` / `get_metadata_for_feature(id)`;
   - plus a `CesiumMetadataPicker` helper that uses `PhysicsRayQueryParameters3D` + `face_index`.

   Today whole property tables are copied into a `Dictionary` for **every** tile, which is memory-heavy. Instead, keep `PropertyTableView`-backed lazy accessors.
4. **Google Photorealistic 3D Tiles** as a first-class data source (API key + session handling, attribution rules).
5. **More raster overlay types**: WMS, WMTS, Bing Maps, URL template (XYZ), Google Map Tiles, and a tile-map-service overlay with headers.
6. **Clipping / cartographic polygons**: cut holes in photogrammetry to place your own models (`RasterizedPolygonsOverlay` in cesium-native). Godot's spatial-shader stencil support can help with visualisation.
7. **Height queries**: `Tileset::sampleHeightMostDetailed`, to place objects on terrain without physics.
8. **Geocoder / fly-to**: `CesiumIonClient::Connection::geocode`, plus a `fly_to(lat, lon, height, heading, pitch)` on the camera with a smooth curve.
9. **Sub-scenes**: several georeferenced locations in one world, each with its own ENU origin; the active one switches by camera proximity.
10. **Tile styling**: colour or hide tiles and features via a callback or a material override per tileset (`override_material`, `override_material_for_feature`).

Medium:
- `Cesium3DTileset.ion_server` (self-hosted Cesium ion), custom request headers per tileset, and a `request_headers` dictionary for authenticated URLs.
- Run-time tileset swapping and re-initialisation (§3.5).
- `maximum_cached_bytes` plus a settings panel showing memory, tiles loaded and requests in flight. Expose these as Godot `Performance` custom monitors (`Performance.add_custom_monitor`) so they show up in the editor profiler.
- Disk-cache controls: size limit, a clear-cache button in the panel, and a per-project cache path.
- Credits: the litehtml dependency (prebuilt `.lib` and `.a` files committed to git) is heavy. Godot's `RichTextLabel` with BBCode, plus `TextureRect`s for logos, covers Cesium's credit HTML (links + images) with no native dependency. Credits on screen should be on by default, which ion's terms of service require.
- `CharacterBody3D` demo: walking on photogrammetry with ENU gravity.

Platform:
- **Linux** (CI is missing), **macOS** (CI is missing).
- **Android**: arm64 build, a Vulkan Mobile renderer test, and ASTC/ETC2 texture targets.
- **Web**: needs a `GodotHttpClient`/`fetch` path, a threads/no-threads build, and cesium-native compiled with Emscripten. Large effort; keep for later.

---

## 7. Editor and UX

- The panel fetches the ion asset list **once in `_enter_tree`**, before sign-in, so it fails, and there's no refresh button. Add refresh, search, and pagination (`assets?limit=&page=`). Group by type with a real foldable container (`FoldableContainer` exists in recent Godot versions). `make_button_container` has a commented-out `foldable.title`.
- `_process` in the EditorPlugin polls the sign-in state every frame. Use a signal from `OAuthController` instead.
- The token panel should follow ion's model: pick an existing token or create a project token, rather than saving the OAuth token as the runtime token.
- "Add tileset" should drop the tileset under the existing georeference and auto-wire it without the `_ready()` → `find_georef_cam` → `update_camera_tilesets` side effect in `Cesium3DTileset::_ready`. That side effect also rewrites the camera's exported array every time the scene opens, which dirties the scene.
- `Cesium3DTileset::_enter_tree` **reparents itself** to the globe and forces `rotation_degrees = (90,0,0)` every time it enters the tree in the editor. That's surprising for users and fights undo/redo. Use `EditorUndoRedoManager` in the plugin instead, and validate with `_get_configuration_warnings()` ("Cesium3DTileset must be a child of CesiumGeoreference").
- Add `_get_configuration_warnings()` to every node: missing token, missing camera, wrong parent, `data_source == FromUrl` with an empty URL, and so on.
- Add custom icons for `Cesium3DTile` and `CesiumGlobeAnchor`, and debug-draw toggles in the 3D viewport menu (bounding volumes, tile LOD colouring).

---

## 8. Build, CI, testing

- **Build reproducibility**:
  - `clone_repo_if_needed` passes a commit SHA, but `git reset --hard <sha>` is commented out (`CesiumBuildUtils.py:231-234`), so builds are pinned to a **tag** only. Use git submodules for `godot-cpp` and `cesium-native` instead.
  - `compile_native` calls `input()` for an interactive prompt unless you pass `buildCesium=`. Default it to "build only if not already built".
  - Avoid `os.chdir` inside SCons.
  - README says "CMake < 4.0"; cesium-native v0.52 and later accept CMake 4 with `CMAKE_POLICY_VERSION_MINIMUM`, which the build already passes. Verify and update the README.
- **Hardcoded library lists**: ~90 abseil libs listed by hand per platform. Use cesium-native's CMake export (`find_package(cesium-native)` or the generated link list) or glob `vcpkg_installed/<triplet>/lib/*.lib`.
- **Upgrade cesium-native** periodically (currently `v0.52.1`). Read the CHANGES.md between releases, because the `IPrepareRendererResources` and `TilesetExternals` signatures change.
- **CI**:
  - add Linux and macOS jobs;
  - cache the vcpkg and cesium-native build (it's minutes to hours per run);
  - build `template_debug` + `template_release`;
  - package a release zip (`addons/cesium_godot` + libs for every platform) attached to GitHub Releases;
  - consider publishing to the Godot Asset Library.

  The Windows workflow uses `microsoft/setup-msbuild@v1.3` with `vs-version: 17.7` and Python 3.8 (end of life); update both.
- **Tests**:
  - C++ unit tests for the math (ECEF↔LLA round-trip, ENU transforms), the glTF→ArrayMesh conversion (use cesium-native's test glTFs: non-indexed, multi-node, quantized, KTX2), and the HTTP accessor (local server).
  - A **headless smoke test** against your executable:
    ```
    Godot_v4.7.2-stable_win64.exe --headless --path godot3dtiles --script res://tests/smoke.gd
    ```
    It loads a local `file://` tileset, runs N frames, asserts `tileset_loaded` fired and that there were no `ERR_PRINT`s, then quits. Run it in CI with the Linux and Windows headless builds.
  - GDScript tests with GUT or gdUnit4 for the editor helpers.

---

## 9. Roadmap

### Phase 0: build and run on 4.7.2 (≈1 week)
- [ ] Update godot-cpp; build against `extension_api.json` dumped from 4.7.2 (§2.1)
- [ ] Fix `.gdextension` (`compatibility_minimum`, `reloadable`, debug libs) (§2.2–2.4)
- [ ] Add a `project.godot` sample project and demo scenes; commit the `.uid` files (§2.5–2.6)
- [ ] Clear the 4.7 deprecation warnings in the editor scripts (§2.7)
- [ ] Headless smoke test (§8)

### Phase 1: stop the bleeding (≈1–2 weeks)
- [ ] TLS verification on, using the bundled `cacert.pem` (§3.1)
- [ ] Keep the token out of scenes; split the editor and runtime tokens (§3.1)
- [ ] Fix the curl client: captures, handle pool, response code, headers, method reset, timeouts (§3.2)
- [ ] Fix the verb lookup and pass through real response headers (§3.2)
- [ ] glTF loader: indices == -1, material == -1, surface index, `dmat4`, quaternion order, the texture-transform shader, per-material extensions (§3.3–3.4)
- [ ] Bounding-volume fall-through, null derefs, leaks, `NDEBUG` (§3.5)

### Phase 2: core architecture (≈3–5 weeks)
- [ ] `CesiumRuntime` singleton: shared accessor, cache, task processor (`WorkerThreadPool`), credits (§4.1)
- [ ] Load-thread builds data only; main thread builds nodes, with a time budget (§3.6, §4.3)
- [ ] The tileset updates itself from all cameras; signals and load progress (§4.2)
- [ ] ENU engine frame, `CesiumGlobeAnchor`, `CesiumOriginShift` (§4.4)
- [ ] `refresh_tileset()` when properties change (§3.5)
- [ ] Overlays as Resources and an overlay shader material (§3.5, §4.5)

### Phase 3: fidelity and editor (≈3–4 weeks)
- [ ] Full PBR, KTX2 compressed formats, node hierarchy, instancing, points (§3.3, §5)
- [ ] Rendering in the editor (§6.1)
- [ ] Panel: refresh/search, token workflow, configuration warnings, undo/redo (§7)
- [ ] Class reference docs (§4.6)

### Phase 4: features (ongoing)
- [ ] Feature-ID picking + lazy metadata (§6.3)
- [ ] Google Photorealistic 3D Tiles, WMS/WMTS/XYZ overlays (§6.4–6.5)
- [ ] Height sampling, fly-to, geocoder (§6.7–6.8)
- [ ] Clipping polygons, sub-scenes, styling (§6.6, §6.9–6.10)
- [ ] Linux and macOS CI, release packaging; then Android; Web last (§6, §8)

---

## 10. Open questions

1. **Single or double precision as the primary target?** Official 4.7.2 editors are single precision. With ENU + origin shifting (§4.4), single precision is fine for most uses, and you avoid shipping a custom engine. Recommendation: support single precision first; keep double precision as an optional CI artifact.
2. **Nodes or RenderingServer for tiles?** Nodes are easier to script and inspect; RS instances scale much better. A hybrid (§4.3) is probably right, but measure first with OSM Buildings and Google Photorealistic tiles.
3. **Keep the engine-module (`CESIUM_GD_MODULE`) path?** If nobody uses it, removing it simplifies the code a lot.
4. **Upstream or fork?** Several of the Phase 1 fixes are small, self-contained PRs that the upstream (Battle-Road-Labs) would probably accept. Upstreaming them reduces your merge burden later.

---

## 11. Work journal

### 2026-12-01: Phase 0 in progress (stopped overnight)

**User priorities:** functionality first. Security fixes (§3.1) are *not* a priority for now. Loading **local tilesets** is a key goal. The target engine is `C:\Users\molin\OneDrive\Desktop\Godot_v4.7.2-stable_win64.exe` (4.7.2.stable.official).

**Current state (at shutdown):**
- **All vcpkg dependencies built and cached** in `~/.ezvcpkg`. cesium-native configured fine (`Configuring done`).
- cesium-native compile was **15/22 libraries done, 0 errors**. Still missing: CesiumGltfReader, CesiumGltfContent, CesiumRasterOverlays, CesiumQuantizedMeshTerrain, Cesium3DTilesContent, Cesium3DTilesSelection, CesiumITwinClient. Rerunning step 1 below resumes incrementally; the configure step is fast now that the dependencies are cached.
- The extension itself (`scons`) hasn't been compiled yet, so godot-cpp 10 compile errors are still unknown. Nothing has run in Godot yet.
- Changes committed on branch `phase0/godot-4.7-local-tilesets`.

#### Done
- **Toolchain**
  - `.venv/` (gitignored) holds scons, cmake 4.5.1 (needed for the VS 2026 generator; the system CMake 4.0 doesn't know VS 18), ninja and pkgconf. The machine has VS 2026 Community (MSVC 14.44 + 14.50); there is no VS 2022 install.
  - godot-cpp updated to **10.0.0-stable** (cloned into `godot-cpp/`). `SConstruct.py` passes `api_version` (default `4.7`, `CesiumBuildUtils.DEFAULT_GODOT_API_VERSION`). godot-cpp's bundled `extension_api-4-7.json` was checked against a dump from the 4.7.2 exe: same classes and methods.
  - `CesiumBuildUtils.py`:
    - non-interactive "build cesium-native only if missing" (`buildCesium=yes` forces a rebuild);
    - `cmake --build` on every platform (MSBuild lookup no longer used);
    - tests and clang-tidy off;
    - `PKG_CONFIG` set to the pip `pkgconf` binary, plus `VCPKG_KEEP_ENV_VARS=PKG_CONFIG`;
    - `-DVCPKG_OVERLAY_PORTS=cesium_godot/vcpkg-overlays/ports`.
  - vcpkg workarounds: the vcpkg revision pinned by cesium-native downloads MSYS2 packages that were deleted from the mirrors (HTTP 404).
    - `fmt` and other ports need pkg-config: fixed with `PKG_CONFIG` + pip `pkgconf`.
    - `ktx` needs bash/getopt/dos2unix: fixed with the overlay port `cesium_godot/vcpkg-overlays/ports/ktx` that uses Git for Windows' bash. See `cesium_godot/vcpkg-overlays/README.md`.
    - Overwriting vcpkg's own `vcpkg_acquire_msys.cmake` in `~/.ezvcpkg` was considered and rejected; don't touch the vcpkg cache, use overlays instead.
- **`.gdextension`:** `compatibility_minimum = "4.7"`, debug libraries now point at `template_debug`, and `reloadable = false` (static singletons don't survive a reload yet).
- **Local tilesets:**
  - new `cesium_godot/Implementations/GodotFileAssetAccessor.{h,cpp}` serves `res://`, `user://` and `file://` URLs plus absolute paths via `FileAccess`. Everything else goes to network → cache. It sits in front of the SQLite cache.
  - URLs are normalized to `res:///…` (three slashes) so cesium-native's WHATWG URI resolution of relative content URIs works.
  - The old dead `LocalAssetAccesor.h` was deleted.
- **Tile placement fix:** `GodotPrepareRenderResources::prepareInMainThread` now applies the full `ecef_to_engine * tile.getTransform() * RTC * upAxis * glTF root node` matrix, rotation included. Before, only the translation was used, so tilesets with an ENU root `transform` were tilted.
  - `CesiumMathUtils`: `array_to_dmat4` builds a **dmat4** (it was float) and returns identity on a bad size; `to_glm_dquat` uses the right argument order; new `ecef_to_engine_matrix()` and `gltf_root_node_transform()`.
- **`test_project/`** (Godot 4.7, Forward+):
  - `link_addon.py`: junction to `godot3dtiles/addons/cesium_godot`; `addons/` is gitignored.
  - `tilesets/sample_city/`: generated by `tools/make_sample_tileset.py`. A 3D Tiles 1.1 tileset with one `.glb`: a ground plate and 8 towers at lat 39.7392, lon -104.9903, h 1600, with an ENU root transform.
  - `tools/build_test_scenes.gd`: generates `scenes/local_tileset.tscn` from code. **Not run yet**, because it needs the built extension.
  - `tests/smoke_local_tileset.gd`: headless test, exit code 0 when at least one visible tile appears.
- README build instructions rewritten for 4.7; local-tileset docs added to the README and `test_project/README.md`.

#### Resume tomorrow
1. Restart the cesium-native build. vcpkg resumes: finished packages are cached in `~/.ezvcpkg`, and only the interrupted one rebuilds. From `cesium_godot/native` in Git Bash:
   ```bash
   export PKG_CONFIG='C:\Repos\3D-Tiles-For-Godot\.venv\Lib\site-packages\pkgconf\.bin\pkgconf.exe'
   export VCPKG_KEEP_ENV_VARS=PKG_CONFIG VCPKG_TRIPLET=x64-windows-static
   ../../.venv/Scripts/cmake -G "Visual Studio 18 2026" -A x64 -DCMAKE_BUILD_TYPE=Release \
     -DCESIUM_MSVC_STATIC_RUNTIME_ENABLED=ON -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
     -DVCPKG_TRIPLET=x64-windows-static -DCESIUM_TESTS_ENABLED=OFF -DCESIUM_ENABLE_CLANG_TIDY=OFF \
     "-DVCPKG_OVERLAY_PORTS=C:/Repos/3D-Tiles-For-Godot/cesium_godot/vcpkg-overlays/ports" .
   ../../.venv/Scripts/cmake --build . --config Release --parallel 8
   ```
   If another port fails on an MSYS2 404, add an overlay port in the same way as ktx.
2. Then, from the repo root: `.venv/Scripts/scons arch=x86_64 target=template_debug buildCesium=no`. Expect godot-cpp 4.1 → 10 compile breaks; fix them. Also check that `cesium_godot/SCsub`'s library list still matches what got built (abseil names, `libs/` paths).
3. Run `clean_cesium_definitions()` if the build skipped it (adds `#undef OPAQUE` to the generated `CesiumGltf/Material.h`). Calling scons with `buildCesium=yes` does it, but rebuilds.
4. `cd test_project && <godot> --headless --path . --script res://tools/build_test_scenes.gd` to generate the scene. Then `<godot> --headless --path . --script res://tests/smoke_local_tileset.gd`. **Goal: smoke test passes; tell the user.**
5. Open the test project in the 4.7.2 editor and check that the towers stand upright on the plate (this verifies the rotation fix) and that the camera controls work. Fix 4.7 GDScript warnings in the addon (§2.7).
6. Commit Phase 0 on a branch (not `master`). Then continue with the functionality items: glTF loader bugs (§3.3), the tileset lifecycle (§3.5), and the threading fix (§3.6).

#### Known risks / notes
- Tiles are positioned in single precision relative to the georeference origin. Fine near the origin.
- The Cesium editor plugin is disabled in `test_project` because its panel fetches ion assets on startup. Enable it manually if needed.
- Copying big tilesets into `res://` triggers Godot's glb importer. Use `.gdignore` and the export-filter tip in `test_project/README.md`.
