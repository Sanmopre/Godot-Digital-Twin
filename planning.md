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

---

### 2026-12-02: continued on a SECOND computer (not the original machine). Goal reached: the local CDB tileset renders

> **Machine note.** This entry was written on a different computer from the 2026-12-01 work above. Paths differ:
> repo at `C:\Users\Unreal\Desktop\3D-Tiles-For-Godot-phase0-godot-4.7-local-tilesets` (not a git checkout, just a copy of the branch),
> Godot at `C:\Users\Unreal\Desktop\Godot\Godot_v4.7.2-stable_win64.exe` (4.7.2.stable.official.ed1daf0bf),
> target tileset `C:\Cesium\output\output\tileset.json` (CDB export of Iberia: Elevation, GSModels, GTModels; 16 GB; b3dm + cmpt/i3dm + external jpeg/png).
> Per the user, Cesium ion is out of scope: the tileset is always consumed locally.

**Result.** `test_project/scenes/cdb_tileset.tscn` (now the main scene) streams the CDB tileset at 60 fps: textured terrain, textured buildings, instanced models. Checked visually with screenshots over Bilbao (street to regional scale), while flying 12 km (origin shifting), and from 900 km up (whole dataset). The headless smoke test passes for both the sample city and the CDB tileset.

#### Environment set-up on this machine
- No Python on PATH; used the Python Manager install (`%LOCALAPPDATA%\Python\pythoncore-3.14-64\python.exe`) to create `.venv/` with scons, cmake 4.5.1, ninja, pkgconf. VS 2026 Community (MSVC 14.51) is installed.
- **Git proxy.** `~/.gitconfig` sets `http.proxy=http://10.128.165.81:3128` (a corporate proxy, unreachable here), so `git clone` fails while direct HTTPS works. The user's config was not changed; instead every build shell exports
  `GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=http.proxy GIT_CONFIG_VALUE_0=` (an empty proxy), which also reaches the git calls vcpkg makes. For the cesium-native configure, these were also added to `VCPKG_KEEP_ENV_VARS`.
- Cloned godot-cpp `10.0.0-stable` and cesium-native `v0.52.1`. The configure step (all vcpkg ports, about 12 min) and the build both succeeded with the `ktx` overlay port and pip `pkgconf`. `#undef OPAQUE` was added to the generated `CesiumGltf/Material.h` by hand (equivalent to `clean_cesium_definitions()`).

#### Build fixes
- `CesiumBuildUtils.py`:
  - the default `compileTarget` was `"CESIUM_GD_EXT"`, which its own check rejects, so `scons` aborted with "Compile target not recognized". Default is now `"extension"`;
  - the pip-pkgconf workaround is now a helper (`use_pip_pkgconf()`) that is also used by `install_additional_libs()`. Before, `vcpkg install uriparser` hit the MSYS2 404.
- `Godot3DTiles.gdextension`: comments used `#`, but Godot's ConfigFile only understands `;`. The `#` lines swallowed `compatibility_minimum` and `reloadable`, so Godot refused to load the extension. They are now `;` comments.
- godot-cpp 10 breaks: `Ref<>` now lives in `godot_cpp/classes/ref.hpp` (included in `TileMetadata.h`), and `memnew` of a RefCounted returns a `Ref` (`make_metadata_value` uses `Ref::instantiate()`).
- Build command (from the repo root, in Git Bash, with the GIT_CONFIG_* exports above):
  `.venv/Scripts/scons arch=x86_64 target=template_debug buildCesium=no -j12`

#### Rendering and loading changes (functionality items from §3.3, §3.5, §3.6)
- **glTF → Godot rewritten** (`CesiumGDModelLoader::build_tile_data` / `create_tile_meshes`). The old loader used only `nodes[0]`, so CDB terrain (whose mesh node carries a 4.6e6 m ECEF translation) and the 110-node building tiles could not work. The new loader:
  - walks the scene with `Model::forEachPrimitiveInScene`, so the full node hierarchy is used, and applies `EXT_mesh_gpu_instancing` (i3dm/cmpt are converted to it by cesium-native), `CESIUM_RTC` and the glTF up axis through `GltfUtilities`;
  - bakes every primitive in **double precision** into float offsets from a per-tile ECEF **anchor**. The tile node gets the ECEF→engine rotation, and its position is the anchor relative to the georeference origin (the existing `GeoreferencedMesh` origin-shift mechanism);
  - reads attributes with cesium-native `AccessorView`s (normalized/quantized UVs, any index type, non-indexed geometry, strips/fans → lists). There's no more raw `memcpy`, UV clamping or "pad to 3";
  - reverses the winding once (glTF CCW → Godot CW, unless the transform mirrors), so materials use `CULL_BACK` and normals are no longer flipped;
  - merges primitives by material/vertex layout into surfaces (and splits into several meshes past Godot's 256-surface limit);
  - materials: base colour factor + texture (sampler wrap → repeat), metallic/roughness factors, emissive, per-material `KHR_materials_unlit`, alpha MASK (cutoff)/BLEND, double-sided, `COLOR_0`, and a default material for `material == -1`. `applyTextureTransform` is now enabled, so `KHR_texture_transform` is baked into the UVs.
- **Threading (§3.6)**:
  - new `Models/ThreadPoolTaskProcessor.h` is a real worker pool shared by all tilesets, replacing `SimpleTaskProcessor`, which ran everything inline;
  - `prepareInLoadThread` now builds **plain data only** (vertex arrays, decoded `Image`s with mipmaps);
  - `prepareInMainThread` creates the ArrayMesh, textures, materials, node, collision and metadata.
- **Tile lifetime**:
  - main-thread render resources are now a `TileRenderResources { ObjectID }` instead of a raw `Cesium3DTile*`, and `GodotPrepareRenderResources::get_tile_node()` looks them up. `free()` can therefore never touch a node that was already freed;
  - unconsumed load-thread data is deleted (it used to leak);
  - streamed tiles no longer get an owner (§3.5).
- **Tileset**:
  - `contentOptions` were built but **never passed** to the tileset; now they are;
  - KTX2 transcode targets reset to RGBA8, because the texture path can't upload compressed formats yet;
  - `registerAllTileContentTypes()` runs once;
  - null checks in `is_georeferenced()` and for the credit-system singleton;
  - the unused `BRThreadPool` instances were removed;
  - new properties `enable_frustum_culling`, `enable_fog_culling` and `maximum_cached_megabytes`.

#### Test project
- `scripts/geo_fly_camera.gd` (`GeoFlyCamera`):
  - keeps the camera at the engine origin and moves the georeference (lat/lon/height in 64-bit floats);
  - ENU-relative look and move, with speed proportional to height;
  - orients the sun to the local horizon and shows a HUD;
  - command-line `--lat/--lon/--height/--heading/--pitch`, `--fly=<m/s>`, and `--screenshot=<path> --screenshot-after=<s>` for automated visual checks.
- `tools/build_test_scenes.gd` also generates `scenes/cdb_tileset.tscn` (`-- --cdb-url=<path>` to point it elsewhere). `project.godot` main scene = `cdb_tileset.tscn`. README updated.
- Smoke tests:
  - `--script res://tests/smoke_local_tileset.gd`: PASS (sample city);
  - `... -- --scene=res://scenes/cdb_tileset.tscn`: PASS (7 tiles after 0.1 s).

#### Known issues / next steps
- Thin cracks are visible between neighbouring terrain tiles of different LOD. The CDB export has no skirts; a fix would be skirts or a small per-tile vertical drop.
- The CDB tileset's region bounding volumes have min/max height 0, so with mountains in view, frustum culling can drop tiles. If holes show up, set `enable_frustum_culling = false` on the tileset, at the cost of loading more tiles.
- Ocean tiles have no material: per glTF they render white. Cosmetic; a material override per tileset (§6.10) would allow tinting.
- Only `template_debug` is built. Run `scons ... target=template_release` before exporting a game.
- Each `ecefX/Y/Z` setter re-places all tiles (3× per camera move). Add a single `set_ecef_position` and/or move to the ENU frame (§4.4).
- Still open from the roadmap: §3.2 HTTP client fixes (irrelevant for local use), compressed textures, normal maps (need tangents), editor rendering.

### 2026-12-02 (later, same SECOND computer): Cesium ion, HTTP and editor panel removed

The user asked to drop everything related to Cesium ion, HTTP requests and the editor panel, because tilesets are always consumed locally. This also removes the editor warning "Could not find a Cesium Dynamic camera, try adding it manually in the Cesium Ion Panel".

**Removed (C++):**
- `CesiumGDConfig` (ion token), `CesiumGDPanel`, `CesiumIonRasterOverlay` (`CesiumGDRasterOverlay`), `CesiumHTTPRequestNode`, `CesiumGDCreditSystem` + `DocumentContainer`/`HtmlRect` (litehtml credits);
- `NetworkAssetAccessor`, `CurlHttpClient`, `GodotHttpClient`, `NetworkUtils`, `TokenTroubleshooting`, `AssetManipulation` (panel helpers), `CesiumGDAssetBuilder`, `LocalCacheManager`, `CesiumDataSource`, `SimpleTaskProcessor`, `BRThreadPool`;
- the prebuilt `third_party/litehtml`.

**Removed (addon):**
- the editor plugin (`plugin.cfg`, `cesium_godot.gd`, `oauth_controller.gd`, `cesium_asset_builder.gd`);
- `panels/`, `token_panel.gd`, `tooltips.gd`, the OAuth HTML pages, `cacert.pem`, `icudt67l.dat`, and icons only the panel used.

**Kept:** `Cesium3DTileset`, `Cesium3DTile`, `CesiumGeoreference`, `GeoreferencedMesh`, `CesiumPropertyInfo` (metadata), `CesiumDebugUtils`, the camera controller scripts and the atmosphere visuals.

**Behaviour changes:**
- `Cesium3DTileset`:
  - `data_source` and `ion_asset_id` are gone; `url` is the only source (file picker hint `*.json`);
  - no SQLite request cache, no credit system;
  - the accessor chain is `GodotFileAssetAccessor` → `GunzipAssetAccessor`;
  - `GodotFileAssetAccessor` has no network fallback any more: http(s) URLs fail with a clear error;
  - the editor-time `_ready`/`_enter_tree` side effects (camera search, auto-creating a georeference, reparenting, forcing rotation) are gone. Instead, `_get_configuration_warnings()` reports a missing `CesiumGeoreference` parent or an empty `url`.
- Raster-overlay hooks in `GodotPrepareRenderResources` are no-ops (overlays only came from ion).

**Build:**
- curl, OpenSSL, SQLite, litehtml and gumbo are no longer linked, and `CesiumIonClient` headers are no longer on the include path;
- `install_additional_libs` no longer installs curl;
- the litehtml clone/build steps were removed from `SConstruct.py` / `CesiumBuildUtils.py`;
- the debug DLL went from 13.7 MB to 9.8 MB.

**Assets:** stale `uid://` references were removed from `visuals/mat_atmosphere.tres` and `visuals/scripts/atmosphere_settings.tres` (they caused "invalid UID" warnings).

**Verified:**
- both headless smoke tests PASS with no warnings or errors;
- the editor opens the CDB scene with no Cesium warnings;
- a rendered screenshot over Bilbao is identical to before.

---

## 12. MIGRATION GUIDE: bring the second-computer work back to the original computer

> **For the Claude that does the migration.** Everything in the two 2026-12-02 journal entries above was done on a **second computer**, in a plain copy of the branch (no git):
> `C:\Users\Unreal\Desktop\3D-Tiles-For-Godot-phase0-godot-4.7-local-tilesets`.
> The original computer has the git repo (`C:\Repos\3D-Tiles-For-Godot`, branch `phase0/godot-4.7-local-tilesets`, last state = the 2026-12-01 journal).
> Your job: make the original repo match this version, rebuild, verify, and commit on the branch (not `master`).
> Paths below are relative to the repo root. "Second computer" = source, "original" = destination.

### 12.1 What changed in this version (summary)
1. **The local tileset renders.**
   - The glTF→Godot loader was rewritten. It covers the full node hierarchy, GPU instancing (i3dm/cmpt) and CESIUM_RTC/up axis, and bakes in double precision relative to a per-tile anchor.
   - Loading runs on a real worker thread pool; the main thread only creates nodes and GPU resources.
   - Tile nodes are referenced by ObjectID, so a freed tile can't cause a crash.
   - The CDB tileset `C:\Cesium\output\output\tileset.json` renders at 60 fps.
2. **Build fixes.**
   - `CesiumBuildUtils.py`: the default `compileTarget` is now accepted, and the pip-pkgconf workaround also covers `install_additional_libs`.
   - `.gdextension`: comments changed from `#` to `;`. With `#`, Godot never loaded the extension.
   - godot-cpp 10 API fixes in `TileMetadata.h`.
3. **All Cesium ion, HTTP, editor-panel and credits code was deleted** (the user's request: tilesets are only consumed locally). The tileset now has only `url`; `data_source` and `ion_asset_id` are gone.
4. **Test project**:
   - new `GeoFlyCamera` script;
   - new main scene `scenes/cdb_tileset.tscn` for the user's CDB tileset;
   - the scene generator was updated.

### 12.2 Recommended method
Copy whole files (the changes are large rewrites, so patching by hand is error-prone).
- If you can reach the second computer's folder (USB, network share, zip from the user), copy each file in 12.3 over the original, delete each path in 12.4, and **don't** copy anything in 12.5.
- If you only have this document, ask the user for the files listed in 12.3. They cannot be reconstructed from this summary.

### 12.3 Files to COPY (new or modified)

**Build**
| File | Status | Change |
|---|---|---|
| `CesiumBuildUtils.py` | modified | default `compileTarget="extension"`; new `use_pip_pkgconf()` used by `configure_native()` and `install_additional_libs()`; curl install, `get_curl_lib_name`, `clone_lite_html_if_needed` and `build_litehtml` removed |
| `SConstruct.py` | modified | litehtml clone/build calls removed |
| `cesium_godot/SCsub` | modified | sources of the deleted classes removed; libs `libcurl`, `sqlite3`, `libssl`, `litehtml`, `gumbo` removed; `third_party/curl`, `third_party/litehtml` and `CesiumIonClient` include paths removed; macOS litehtml `-force_load` removed |
| `.gitignore` | modified | `*.log` added |

**C++ extension**
| File | Status | Change |
|---|---|---|
| `cesium_godot/CesiumGDModelLoader.h` / `.cpp` | modified | new `TileSurfaceData` / `TileMaterialData` / `TileBuildData`; `build_tile_data()` (worker thread) and `create_tile_meshes()` (main thread) replace `generate_meshes_from_model()`; the old helper functions are still there (unused) |
| `cesium_godot/Implementations/GodotPrepareRenderResources.h` / `.cpp` | modified | load thread builds `TileBuildData`; main thread creates the node; `TileRenderResources{ObjectID}` + `get_tile_node()`; `free()` deletes the data and uses `queue_free` through ObjectDB; raster-overlay hooks are no-ops; `BRThreadPool` member removed |
| `cesium_godot/Implementations/GodotFileAssetAccessor.h` / `.cpp` | modified | no fallback accessor; default constructor; non-local URLs → error + 404 |
| `cesium_godot/Models/CesiumGDTileset.h` / `.cpp` | modified | `contentOptions` actually applied; `ThreadPoolTaskProcessor`; accessor chain = file → gunzip (no cache, no credits); ion/data-source/property-list/`_set`/`_get`/`_ready`/`add_overlay` removed; `_enter_tree` only finds the georeference; `_get_configuration_warnings()`; new properties `enable_frustum_culling`, `enable_fog_culling`, `maximum_cached_megabytes`; `url` has a `*.json` file hint; no owner set on streamed tiles; null checks |
| `cesium_godot/Models/ThreadPoolTaskProcessor.h` | **new** | shared worker pool (`ITaskProcessor`) |
| `cesium_godot/Models/TileMetadata.h` | modified | `#include "godot_cpp/classes/ref.hpp"`; `make_metadata_value` uses `Ref<>::instantiate()` (godot-cpp 10) |
| `cesium_godot/Models/CesiumGlobe.cpp` | modified | `#include "Utils/AssetManipulation.h"` removed |
| `cesium_godot/register_types.cpp` | modified (rewritten) | registers only `CesiumGeoreference`, `Cesium3DTileset`, `CesiumDebugUtils`, `GeoreferencedMesh`, `Cesium3DTile`, `CesiumPropertyInfo`; `printf` removed |

**Addon**
| File | Status | Change |
|---|---|---|
| `godot3dtiles/addons/cesium_godot/Godot3DTiles.gdextension` | modified | `#` comments → `;`; `CesiumIonRasterOverlay` icon line removed |
| `godot3dtiles/addons/cesium_godot/visuals/mat_atmosphere.tres` | modified | stale `uid="uid://…"` attributes removed from `ext_resource` lines |
| `godot3dtiles/addons/cesium_godot/visuals/scripts/atmosphere_settings.tres` | modified | same |

**Test project**
| File | Status | Change |
|---|---|---|
| `test_project/scripts/geo_fly_camera.gd` | **new** | `GeoFlyCamera` (camera at the origin, moves the georeference; HUD; `--lat/--lon/--height/--heading/--pitch/--fly/--screenshot/--screenshot-after`) |
| `test_project/tools/build_test_scenes.gd` | modified | also builds `scenes/cdb_tileset.tscn` (`-- --cdb-url=`); `data_source` lines removed |
| `test_project/scenes/cdb_tileset.tscn`, `test_project/scenes/local_tileset.tscn` | **new/generated** | optional to copy: regenerate them with `build_test_scenes.gd` instead (see 12.6) |
| `test_project/project.godot` | modified | `run/main_scene="res://scenes/cdb_tileset.tscn"` |
| `test_project/README.md` | modified | CDB scene, GeoFlyCamera, local-only wording |
| `planning.md` | modified | this journal and guide |

### 12.4 Paths to DELETE on the original
```
cesium_godot/Models/CesiumGDConfig.cpp        cesium_godot/Models/CesiumGDConfig.h
cesium_godot/Models/CesiumGDPanel.cpp         cesium_godot/Models/CesiumGDPanel.h
cesium_godot/Models/CesiumGDRasterOverlay.cpp cesium_godot/Models/CesiumGDRasterOverlay.h
cesium_godot/Models/CesiumHTTPRequestNode.cpp cesium_godot/Models/CesiumHTTPRequestNode.h
cesium_godot/Models/CesiumGDCreditSystem.cpp  cesium_godot/Models/CesiumGDCreditSystem.h
cesium_godot/Models/HtmlRect.h
cesium_godot/Models/CesiumDataSource.h
cesium_godot/Models/SimpleTaskProcessor.h
cesium_godot/Implementations/DocumentContainer.cpp   cesium_godot/Implementations/DocumentContainer.h
cesium_godot/Implementations/NetworkAssetAccessor.cpp cesium_godot/Implementations/NetworkAssetAccessor.h
cesium_godot/Utils/CurlHttpClient.h
cesium_godot/Utils/GodotHttpClient.h
cesium_godot/Utils/NetworkUtils.h
cesium_godot/Utils/TokenTroubleShooting.cpp   cesium_godot/Utils/TokenTroubleShooting.h
cesium_godot/Utils/AssetManipulation.cpp      cesium_godot/Utils/AssetManipulation.h
cesium_godot/Utils/CesiumGDAssetBuilder.cpp   cesium_godot/Utils/CesiumGDAssetBuilder.h
cesium_godot/Utils/LocalCacheManager.cpp      cesium_godot/Utils/LocalCacheManager.h
cesium_godot/Utils/BRThreadPool.h
cesium_godot/third_party/                     (whole folder: prebuilt litehtml)
godot3dtiles/addons/cesium_godot/plugin.cfg
godot3dtiles/addons/cesium_godot/cesium_godot.gd          (+ .uid)
godot3dtiles/addons/cesium_godot/oauth_controller.gd      (+ .uid)
godot3dtiles/addons/cesium_godot/cesium_asset_builder.gd  (+ .uid)
godot3dtiles/addons/cesium_godot/error_page.html
godot3dtiles/addons/cesium_godot/success_page.html
godot3dtiles/addons/cesium_godot/panels/                  (whole folder)
godot3dtiles/addons/cesium_godot/scripts/token_panel.gd   (+ .uid)
godot3dtiles/addons/cesium_godot/scripts/tooltips.gd      (+ .uid)
godot3dtiles/addons/cesium_godot/resources/cacert.pem
godot3dtiles/addons/cesium_godot/resources/icudt67l.dat
godot3dtiles/addons/cesium_godot/resources/icons/*        EXCEPT box.svg, globe.svg, orbit.svg, video.svg (and their .import)
```
Use `git rm` so the deletions are committed. Then grep for leftovers. This must return nothing outside `cesium_godot/native`:
`grep -rnE "CesiumGDConfig|CesiumGDPanel|IonRasterOverlay|HTTPRequestNode|CreditSystem|DocumentContainer|NetworkAssetAccessor|AssetManipulation|TokenTroubleshooting|CesiumDataSource|BRThreadPool|SimpleTaskProcessor|litehtml" cesium_godot godot3dtiles test_project SConstruct.py CesiumBuildUtils.py`

If the user's scenes on the original computer still have `data_source`/`ion_asset_id` set on a `Cesium3DTileset`, Godot will ignore them. Re-save those scenes.

### 12.5 Do NOT copy (machine-specific or build output)
- `.venv/`, `godot-cpp/`, `cesium_godot/native/` (clones and builds; the original already has them);
- `godot3dtiles/addons/cesium_godot/lib/` (binaries; rebuild instead), `*.obj`, `.sconsign*.dblite`;
- `test_project/.godot/` and the `test_project/addons/` junction;
- `*.log` (`configure.log`, `native_build.log`, `scons.log`, `import.log` in the root);
- the `GIT_CONFIG_*` proxy workaround. It's only needed on the second computer, whose `~/.gitconfig` points at an unreachable proxy. Don't add it to any script.

### 12.6 Things to adapt on the original computer
- **The tileset path**:
  - `test_project/tools/build_test_scenes.gd` defaults to `C:/Cesium/output/output/tileset.json`;
  - if the data lives elsewhere on the original computer, regenerate with
    `<godot> --headless --path test_project --script res://tools/build_test_scenes.gd -- --cdb-url=<path to tileset.json>`;
  - copied `.tscn` files contain the second computer's path, so regenerating is preferred.
- **The Godot path**: the original uses `C:\Users\molin\OneDrive\Desktop\Godot_v4.7.2-stable_win64.exe`, the second computer `C:\Users\Unreal\Desktop\Godot\Godot_v4.7.2-stable_win64.exe`. Nothing in the repo hard-codes either.
- **The cesium-native header patch.** `cesium_godot/native/CesiumGltf/generated/include/CesiumGltf/Material.h` needs `#undef OPAQUE` after `#pragma once`. Check it's there on the original. It's in the gitignored native folder, so it isn't part of the copy.
- **cesium-native build.** The original's journal says the build stopped at 15/22 libraries. Finish it first (2026-12-01 "Resume tomorrow" step 1). The configure line there is still valid.

### 12.7 Rebuild and verify (on the original)
1. Make sure `Cesium3DTilesSelection/Release/Cesium3DTilesSelection.lib` exists under `cesium_godot/native`.
2. From the repo root:
   - `.venv/Scripts/scons arch=x86_64 target=template_debug buildCesium=no -j12` (and `target=template_release` if a game export is planned);
   - it must link **without** curl/ssl/sqlite/litehtml;
   - if a cesium-native symbol is unresolved, re-add only the missing vcpkg lib to `SCsub`.
3. `cd test_project && python link_addon.py` (junction to the addon), then `<godot> --headless --path . --import`.
4. `<godot> --headless --path . --script res://tools/build_test_scenes.gd` (add `-- --cdb-url=...` if needed).
5. Smoke tests, both of which must print `PASS` with no `ERROR`/`WARNING` lines:
   - `<godot> --headless --path . --script res://tests/smoke_local_tileset.gd`
   - `<godot> --headless --path . --script res://tests/smoke_local_tileset.gd -- --scene=res://scenes/cdb_tileset.tscn --timeout=60`
6. Visual check:
   - run `<godot> --path . -- --screenshot=user://shot.png --screenshot-after=20`;
   - open the PNG: it should show Bilbao from 1.5 km, with textured terrain, upright textured buildings, the estuary on the left and the sea at the top.
7. Open the project in the editor. There should be no "Cesium Ion Panel" / camera warnings, and no Cesium plugin in *Project Settings → Plugins*.
8. Commit on `phase0/godot-4.7-local-tilesets`. Suggested message: "Local-only 3D Tiles: rewrite glTF loader (hierarchy, instancing, double precision), worker-thread loading, remove ion/HTTP/panel code".

### 2026-12-02 (SECOND computer): atmosphere design written
- Added `atmosphere.md`: the design for the atmosphere, day/night cycle, sun, moon and stars. **Not implemented yet.**
- Key decision: switch the georeference to a local **East-Up-South** frame at the origin, with the rotation re-based as the camera moves, so Godot's Y-up features (sky, fog) stop being tilted by the latitude.
- Then: Hillaire 2020 LUT atmosphere (sky shader + compositor aerial perspective), Meeus/NOAA ephemerides driven by a `CelestialClock`, and physical light units with auto exposure.
- Migration note: copy `atmosphere.md` to the original computer too.

### 2026-12-02 (SECOND computer): atmosphere work, phase A done: local East-Up-South frame
Implements `atmosphere.md` section 1 / phase A.

**Problem:** engine space was ECEF rotated −90° about X (engine +Y = Earth's axis). Every Y-up Godot feature (sky, fog, gravity) was tilted by the latitude, ~47° at Bilbao.

**Changes (C++):**
- `CesiumGeoreference` has a new `frame_type` property:
  - `LocalHorizontal` (default, 0): engine X = East, Y = Up (the geodetic normal), Z = South at the current origin;
  - `EarthFixed` (1): the legacy −90° X;
  - TrueOrigin always uses the legacy frame.
- `update_frame()` computes the rotation in double. It runs on `_enter_tree`, on every origin move, and when `origin_type`, `frame_type` or `scale_factor` change. The transform stored in a scene is ignored.
- New `set_origin_ecef(x, y, z)` and `set_origin_lla(lat, lon, h)` (doubles) move the origin **in one call**. The old `ecefX/Y/Z` setters re-placed all tiles three times.
- `latitude`/`longitude`/`altitude` setters now go through `set_origin_lla`. Before, they changed the origin without re-placing tiles.
- New `get_ecef_to_engine_basis()`.
- `get_normal_at_surface_pos` uses the current frame, not the initial one.
- **Tiles:**
  - `GeoreferencedMesh::m_originalPosition` is now the **ECEF anchor (double)**;
  - `apply_position_on_globe(ecefOrigin)` sets the **local** position = anchor − origin (subtracted in double);
  - the tile basis is identity: tileset space is ECEF-aligned, and the georeference node carries the whole ECEF→engine rotation;
  - so re-orienting the frame is one node transform, and tiles are only re-positioned on origin moves (as before);
  - `set/get_engine_position` and `set/get_ecef_position` were rewritten for the new meaning.
- `Cesium3DTileset::_enter_tree` resets its local transform to identity. Old scenes saved a +90° X rotation there, which is now meaningless.
- **Decision:** re-orient on **every** origin move rather than at a distance threshold. It's exact (no residual tilt) and cheap, because the rotation is one node. It means any world-space direction (sun, moon) must be recomputed every frame; the camera already rebuilds its basis from heading/pitch.

**Test project:**
- `GeoFlyCamera` uses `set_origin_lla` and re-orients the placeholder sun every frame;
- `build_test_scenes.gd` no longer sets the georeference/tileset rotations, and sets `frame_type = 0`;
- new `tools/screenshot_scene.gd` (screenshots any scene: `-- --scene= --out= --after=`).

**Verified:**
- both smoke tests PASS;
- screenshots with the stock `ProceduralSkyMaterial`: the horizon is level over Bilbao (pitch 0), over the Pyrenees ~200 km east, and after flying ~100 km with `--fly=4000`;
- the sample-city scene (legacy `CesiumDynamicCamera`) renders level and upright.

### 2026-12-02 (SECOND computer): atmosphere work, phase B done: clock, sun, moon, day/night lighting
Implements `atmosphere.md` section 4 / phase B.

**New addon folder** `godot3dtiles/addons/cesium_godot/atmosphere/` (GDScript, 64-bit floats):
- `astronomy.gd` (`Astronomy`, static):
  - Julian date ↔ Unix time;
  - GMST (Meeus 12.4);
  - obliquity;
  - sun (Meeus ch. 25);
  - moon (Meeus ch. 47, truncated to the 32 largest longitude/distance and 17 latitude terms, plus the A1/A2/A3 corrections);
  - moon phase (Meeus ch. 48);
  - moon brightness vs phase angle (Allen magnitude law);
  - ECI→ECEF = Rz(−GMST);
  - WGS84 LLA→ECEF;
  - topocentric azimuth/elevation.
  - ΔT = 69.2 s constant; precession/nutation of the axis and polar motion are ignored (< 1′).
- `celestial_clock.gd` (`CelestialClock`):
  - UTC as Unix seconds (double), `start_utc` (ISO; empty = system clock), `time_scale`, `paused`;
  - optional `--time=` / `--time-scale=` command-line options;
  - group `celestial_clock`.
- `celestial_lights.gd` (`CelestialLights`):
  - runs with `process_priority = 100`, i.e. after the camera has moved the origin and re-oriented the frame;
  - computes the sun and moon directions in engine space, the ECI→engine basis (for the future star field), az/el at the origin, and the moon phase;
  - aims a sun and a moon `DirectionalLight3D`;
  - moon parallax is handled: the moon's ECEF position minus the observer, in double;
  - intensities are relative for now (phase E switches to lux): the sun fades out between +2° and −2°; moonlight = `moon_energy` × phase brightness, only once the sun is below −2°;
  - the moon light is `SKY_MODE_LIGHT_ONLY`, so the stock sky doesn't draw a second sun disk;
  - group `celestial_lights`.

**New tileset option `ignore_khr_materials_unlit` (C++):**
- **Found:** the CDB terrain is `KHR_materials_unlit` with no normals, so it stayed fully lit at night while the buildings went black.
- **Decision:** same approach as Cesium for Unreal's "Ignore KHR_materials_unlit". The option is applied on the main thread in `create_tile_meshes(data, ignoreUnlit)`.
- Use it together with `generate_missing_normals_smooth = true` (cesium-native generates normals for unlit primitives too). Both are on in the CDB scene.

**Test project:**
- the CDB scene now has `PhysicalSkyMaterial` (placeholder until phase C), `Sun` and `Moon` lights, `CelestialClock` (reads the command line) and `CelestialLights`;
- `GeoFlyCamera` only places its fixed sun when no `CelestialLights` exists;
- the HUD shows UTC, the time scale, sun/moon az/el and the moon's illuminated %;
- keys: PgUp/PgDn ±1 h, Home toggles ×1 / ×1800.
- New headless test `tests/test_astronomy.gd`: 18 checks, all PASS.
  - Meeus examples 7.a, 12.a, 12.b, 25.a (sun within 1e-5°), 47.a (moon within 0.007°), 48.a (illuminated fraction 0.6785 vs 0.6786);
  - 2026 full moon (03-03 eclipse, 0.99999) and new moon (02-17 eclipse, 0.00007);
  - Bilbao solstice noon elevation 69.98° and azimuth 170.9°;
  - Bilbao winter-solstice sunrise.
- Run with `<godot> --headless --path test_project --script res://tests/test_astronomy.gd`.

**Verified visually** (2026-06-21 over Bilbao):
- 12:00Z: lit terrain;
- 19:40Z: sun at 1.5°, grazing light, sunset glow at azimuth 301°. The real sunset is at ~19:55Z, which `Astronomy` reproduces;
- 23:30Z: dark, with weak light from a half moon low in the west.
- Smoke tests still PASS.

**Deferred:**
- the star texture (catalogue → cubemap) moves to phase C, together with the sky shader that samples it; `CelestialLights.eci_to_engine` is already provided for it;
- the stock `PhysicalSkyMaterial` goes black right after sunset (no twilight, no multiple scattering): expected, fixed by phase C.

### 2026-12-02 (SECOND computer): atmosphere work, phase C done: Hillaire LUT sky, sun disk, moon, stars
Implements `atmosphere.md` section 3 / phase C.

**New files** in `godot3dtiles/addons/cesium_godot/atmosphere/`:
- `atmosphere_parameters.gd` (`AtmosphereParameters` resource):
  - Earth defaults from Hillaire 2020, in km;
  - Rayleigh 8 km, Mie 1.2 km, g = 0.8, ozone tent 25 ± 15 km, ground albedo 0.3;
  - `bottom_radius_km = 0` means "WGS84 geocentric radius under the camera" (6368 km at Bilbao);
  - also has a CPU `transmittance()` (40-step march), used for light colours.
- `atmosphere_lut_shaders.gd`: GLSL compute sources kept as GDScript constants and compiled at runtime with `RenderingDevice.shader_compile_spirv_from_source`.
  - **Decision:** this avoids the `.glsl` import step and `#include` support, and works in exported games.
  - LUTs:
    - transmittance 256×64 (Bruneton parameterisation, 40 steps);
    - multiple scattering 32×32 (8×8 stratified directions, 20 steps, isotropic phase, ground bounce, `L / (1 − f_ms)`);
    - sky-view 192×108 (Hillaire's non-linear zenith/azimuth mapping, 30 steps, Rayleigh + Cornette-Shanks phases + the multiple-scattering LUT, Earth shadow).
- `atmosphere_sky.gdshader` (sky shader):
  - samples the sky-view LUT using `EYEDIR.y` as the zenith cosine (valid because of the phase A frame), with the azimuth taken relative to the sun;
  - sun disk with an approximate per-channel limb darkening × transmittance (`sun_disk_scale` tames its brightness before tonemapping);
  - moon as a lit sphere impostor: the phase comes from the real sun direction, with a few procedural "maria"; albedo 0.12, so its luminance relative to the sky is physical;
  - stars from an equirectangular J2000 map rotated by `engine_to_stars`;
  - the disk, moon and stars are skipped in the radiance-cubemap pass.
- `atmosphere.gd` (`Atmosphere` node):
  - creates the LUT textures, pipelines and parameter buffer on the render thread (`RenderingServer.call_on_render_thread`);
  - exposes the LUTs to the sky shader with `Texture2DRD`;
  - recomputes the transmittance and multiple-scattering LUTs only when the planet radius changes by more than 0.5 km, and the sky-view LUT only when the camera radius or sun zenith changes;
  - replaces the environment's sky (`PROCESS_MODE_INCREMENTAL`, radiance 256) and turns Godot's fog off;
  - builds the star map at start-up from the catalogue (sparse accumulation, ~36k texels; RGBA8 4096×2048 with brightness stored as flux^(1/4));
  - with no `RenderingDevice` (headless, Compatibility renderer) it disables itself quietly.
- `data/bsc5_stars.json`: 9096 stars, ~370 KB.
  - Generated by the new `tools/make_star_catalog.py` from the Yale Bright Star Catalogue (`http://tdc-www.harvard.edu/catalogs/bsc5.dat.gz`, downloaded on this computer and parsed as untrusted data with `python -I`);
  - colours come from B−V → temperature (Ballesteros) → a 3-wavelength Planck sample, desaturated.

**Changes:**
- `Astronomy`: `precess_from_j2000` / `precession_basis` (Meeus 21) and `radec_to_vector`.
- `CelestialLights`:
  - `j2000_to_engine` and `moon_angular_radius` (from the topocentric distance);
  - an optional `atmosphere`. When it is active, sun and moon light colours = the CPU transmittance towards them, which replaces the fixed horizon fade. The sun light always stays visible (stable LIGHT0).
- The CDB scene gets an `Atmosphere` node; the saved `PhysicalSkyMaterial` remains the editor/headless fallback.

**Problems hit:**
- `SHADER ERROR: Redefinition of 'PI'`: Godot's shading language already defines `PI`.
- My first precession test inputs were wrong: Meeus 21.b applies proper motion before precessing.
- A full-resolution float buffer for the star map would have been ~100 MB in GDScript, so it is accumulated sparsely instead.

**Tests:**
- `tests/test_astronomy.gd` now has 24 checks, all PASS, including precession (Meeus 21.b, 2e-6° error), a meridian star (az 180.000°, el 46.737°), and Polaris through the georeference's engine frame (az 0.6°, el 42.8°). That proves the star map orientation from catalogue to screen.
- Smoke tests PASS (the atmosphere is inactive headless).

**Visual results** (2026-06-21, Bilbao, 1.5 km):
- noon: deep-blue-to-pale gradient sky, sky-tinted ambient;
- sun at 13°: forward-scattering halo, golden ground light, warm horizon;
- sunset: red disk at the horizon, orange-to-purple glow;
- night: catalogue stars visible.

**Known (expected until phase E):**
- no exposure adaptation, so civil twilight and moonlit scenes are almost black and the half moon is a faint dot;
- LOD cracks in the terrain now show the blue sky behind (known issue from phase 0, not atmosphere-related).

### 2026-12-02 (SECOND computer): atmosphere work, phase D done: aerial perspective
Implements `atmosphere.md` section 3.2 item 3 / phase D.

- New `atmosphere/aerial_perspective_effect.gd` (`AerialPerspectiveEffect`, a `CompositorEffect`, `PRE_TRANSPARENT`):
  - per pixel it reads depth (reversed Z; sky pixels at depth 0 are skipped) and reconstructs the position with the inverse projection and the camera transform;
  - it marches the camera→surface segment in the atmosphere frame (camera at `(0, r_cam, 0)` km, engine metres × 0.001), with 4–16 steps (~1 per 3 km);
  - it uses the same COMMON/LUT GLSL as the LUTs: Rayleigh and Mie phases, Earth shadow, and the multiple-scattering LUT;
  - output: `color * T + L * luminance_scale`;
  - compiled at runtime, like the LUT shaders.
- **Decision: per-pixel march instead of Hillaire's 32³ froxel volume.** It's simpler and exact at any distance (froxels need a range limit, and the 600 km view would need more slices). Measured cost: **~0.03 ms** at 1280×720 (1414 → 1350 fps with `--no-vsync`). Froxels stay an option for 4K or weak GPUs.
- `Atmosphere`:
  - creates the effect and appends it to `WorldEnvironment.compositor` (created if missing);
  - passes it the LUT RIDs and sampler once, and the sun direction/strength every frame;
  - new exports `aerial_perspective_strength` (0..1) and `aerial_perspective_max_steps`.
- Test camera: new `--no-vsync` and `--ap=0..1` command-line options.
- **Verified:**
  - noon: distant ridges and the sea fade to blue-grey, the foreground is unchanged (side-by-side with `--ap=0`);
  - sun at 3°: the haze glows warm towards the sun and the terrain is side-lit;
  - 600 km altitude: tiles get the bluish haze.
- **Known:**
  - transparent materials are drawn after the effect, so they get no haze (only a few CDB materials blend);
  - shadows of terrain on the haze (light shafts) are not modelled;
  - with separate render-thread mode the effect's fields are written from the main thread without a lock (fine in the default single-threaded mode).
- **Found for phase F:** at 600 km the camera is outside the atmosphere. Sky rays that miss the ground stop at the atmosphere entry point, so the limb glow is thin and the LUT mapping is outside its range.

### 2026-12-02 (SECOND computer): atmosphere work, phase E done: physical light levels, exposure, night
Implements `atmosphere.md` phase E.

- **Units.** Everything is in real units times a pre-exposure (`Atmosphere.exposure`, display units per lux):
  - sun 120 000 lux and full moon 0.3 lux, both outside the atmosphere;
  - stars from V = 0 → 2.54e-6 lux, spread over the star-map texel solid angle;
  - airglow 2e-4 cd/m².
  - `luminance_scale = π · E_sun · exposure` (π because Godot's white Lambertian surface lit by energy E displays as E). At noon this is ≈ π, so daytime looks as before.
  - Light energies = lux × exposure, coloured by the transmittance. The moon light energy follows its phase (Allen law); there's no "night only" hack any more, since by day the moon is physically ~1e-6 of the sun.
  - **Decision: pre-exposure in our own code instead of `CameraAttributesPhysical`.** fp16 colour buffers can't hold raw lux (1e5 by day vs 1e-3 at night, plus the sun disk), and Godot's auto exposure reads the final buffer one frame late with a limited range. Our exposure is known on the CPU before rendering.
- **Exposure model** (`Atmosphere._update_exposure`), a white surface at illuminance E displays as `key · (E / 100 klx)^(1 − adaptation)`:
  - `adaptation` 0.65 (0 = fixed camera, 1 = nights look like days);
  - floor `min_brightness` 0.03 (night-adapted eye / long exposure);
  - smoothed in log space at `adaptation_speed` 1.5/s;
  - `exposure_override` for a fixed exposure.
- **Scene illuminance is measured, not guessed.** The sky part comes from the rendered sky:
  - the sky-view LUTs are read back with `RenderingDevice.texture_get_data_async` (no stall; at most one per LUT in flight, only when the LUT changed);
  - they're integrated cosine-weighted on the CPU (every 3rd texel, ~2300 samples), inverting the LUT's non-linear mapping;
  - plus direct sun/moon × transmittance × sin(elevation), plus the night floor.
  - Measured: noon 107 909 lux (EV 15.4), sun 3° 3793 lux, sun −9.9° 0.080 lux, half moon 15° 0.0064 lux; these match published clear-sky values.
  - A clear-sky table (`TWILIGHT_LOG_LUX`) is only used until the first readback arrives.
- **Moonlit sky.** A second sky-view LUT (`sky_view_moon`) is computed with the moon as the light. The sky shader adds it × `moon_illuminance_ratio`, and the aerial perspective adds a moon term too. Both LUTs only update when their light's zenith angle or the camera height changes.
- **Problems found and fixed:**
  - **contour banding in the night sky:** sky-view radiances relative to the sun go down to ~1e-9 in deep twilight, below fp16's normal range (6e-5). The sky-view LUTs are now `rgba32f` (192×108, tiny); transmittance and multiple-scattering stay fp16;
  - **twilight arch clipping to white** under Filmic: test scene switched to `TONE_MAPPER_AGX`, which handles the 1000:1 twilight range much better (it's a scene choice, Atmosphere doesn't force it);
  - **moonless night was grey:** airglow tinted blue `(0.55, 0.68, 1.0)` (scotopic look);
  - GDScript inference error on untyped array elements: explicit `float` types.
- **Other changes:**
  - `Atmosphere` now sets `ambient_light_energy = 1` and `background_energy_multiplier = 1`, because the exposure is already in the values (the scene file's 0.6 is overridden);
  - HUD shows illuminance and EV100;
  - new `Atmosphere` exports: groups `Light levels` / `Exposure` / `Display` (`star_brightness` replaces `star_intensity`, `luminance_scale` is no longer an export).
- **Verified:**
  - noon, sun 3°, civil (−3.7°: Belt of Venus and Earth shadow visible), nautical with a half moon, astronomical, moonless (Milky-Way-band star density, faint ground), full moon;
  - a 20 h time-lapse at ×3600 with no errors that returns to the same noon EV;
  - smoke tests (sample + CDB) PASS; astronomy test PASS.
- **Known:**
  - the twilight arch towards the sun is still the brightest thing at −10° (physically right, but it rolls off to near-white);
  - the moon disk is the true 0.5° (~9 px at 70° FOV); a "moon_scale" > 1 only brightens it, it doesn't enlarge it;
  - no Purkinje/desaturation post effect at night (could be a later `CompositorEffect`).

#### Migration addendum (applies to everything since section 12: atmosphere phases A–E)
Copy as-is to the other computer (all new):
- `godot3dtiles/addons/cesium_godot/atmosphere/`, the whole folder:
  - `astronomy.gd`, `celestial_clock.gd`, `celestial_lights.gd`;
  - `atmosphere.gd`, `atmosphere_parameters.gd`, `atmosphere_lut_shaders.gd`;
  - `atmosphere_sky.gdshader`, `aerial_perspective_effect.gd`;
  - `data/bsc5_stars.json`.
- `tools/make_star_catalog.py` (repo root; regenerates `bsc5_stars.json` from the Yale BSC5).
- `test_project/tests/test_astronomy.gd`, `test_project/tools/screenshot_scene.gd`.

Modify / overwrite:
- C++ (all under `cesium_godot/`; rebuild needed):
  - `Models/CesiumGlobe.h/.cpp`: `frame_type`, `set_origin_ecef/lla`, `get_ecef_to_engine_basis`, `update_frame`, the local East-Up-South frame;
  - `Models/GeoreferencedNode.h/.cpp`: ECEF anchor, `apply_position_on_globe(ecefOrigin)`;
  - `Models/CesiumGDTileset.h/.cpp`: `move_origin(dvec3)`, identity transform when georeferenced, `ignore_khr_materials_unlit`;
  - `CesiumGDModelLoader.h/.cpp` (`ignoreUnlit` parameter);
  - `Implementations/GodotPrepareRenderResources.cpp` (`set_original_position(anchorEcef)`).
- `test_project/scripts/geo_fly_camera.gd`:
  - `set_origin_lla`;
  - celestial HUD, illuminance/EV HUD;
  - PgUp/PgDn/Home;
  - `--no-vsync`, `--ap=`.
- `test_project/tools/build_test_scenes.gd`:
  - CDB scene: Sun + Moon lights, CelestialClock/Lights, Atmosphere;
  - `frame_type = 0`, unlit off + smooth normals, AgX.
  Then regenerate the scenes with that script.
- Behaviour change to tell users: a CesiumGeoreference now defaults to the **Local Horizontal** frame (+Y = up at the origin). Old scenes that rotated the georeference by hand must set `frame_type = Earth Fixed` or drop the rotation.

### 2026-12-02 (SECOND computer): README, atmosphere setup section
- `README.md`: new section "Sky, sun, moon and stars (atmosphere)":
  - requirements: Forward+/Mobile renderer, camera at the origin with the georeference origin following it;
  - scene tree, which exports to assign, clock usage, AgX, the unlit-tiles option;
  - what Atmosphere changes at runtime, tuning table, limitations.
- The floating-origin camera (`GeoFlyCamera`) lives in `test_project/scripts/`, not in the addon. The README says so and shows the 3 lines a custom camera needs. Possible follow-up: move a minimal camera into the addon.
- Fixed the stale "Data Source → From Url" sentence in "Loading a local tileset" (that property was removed with the ion code).
- Still stale: the README sections "Using the Cesium Ion Panel" and the intro paragraph about Cesium ion. Migration: copy `README.md`.

### 2026-12-02 (SECOND computer): floating-origin camera moved into the addon (`GeoCamera`)
- New `godot3dtiles/addons/cesium_godot/scripts/camera_controllers/geo_camera.gd` (`class_name GeoCamera extends Camera3D`), next to the existing CesiumDynamicCamera/CesiumOrbitCamera. It has the generic part of the old test camera:
  - LLA position in doubles, `set_origin_lla` floating origin, heading/pitch in local ENU, `update_tileset` every frame;
  - free-fly controls (`fly_controls`) and time keys (`time_keys`).
  - New API: `set_lla`, `set_view`, `move_local`, `get_enu_basis`, `apply_now`, and the `moved` signal.
  - `tilesets` empty = every Cesium3DTileset under the georeference.
  - Near/far 1 m / 3000 km are set in `_init`, so values saved in a scene win (they used to be forced in `_ready`).
  - The placeholder sun is now an explicit `fallback_sun_light` export (it used to search the scene for any DirectionalLight3D).
- `test_project/scripts/geo_fly_camera.gd` is now `GeoFlyCamera extends GeoCamera` with only test tooling: command-line options, HUD, screenshots, `--fly`, `--ap`, `--no-vsync`. It fills in `fallback_sun_light` by searching, like before. The scenes are unchanged (same script path and properties) and regenerated.
- README: "GeoCamera" subsection (exports, code API, what a custom camera must do instead).
- Verified: smoke tests (both scenes) PASS, astronomy PASS; `--fly=3000` for 15 s moved 45 km east with a level horizon and tiles streaming.
- Note: the sample scene `local_tileset.tscn` still uses the addon's old `CesiumDynamicCamera` (it doesn't move the origin, so it's not suitable for the atmosphere).
- Migration: copy `scripts/camera_controllers/geo_camera.gd` (new) and overwrite `test_project/scripts/geo_fly_camera.gd` and `README.md`.

### 2026-12-02 (SECOND computer): clouds evaluated, plan written (no code yet)
- Evaluated SunshineClouds v1 (`Bonkahe/SunshineClouds`, quad shader, flat slab, ~10 km range) and v2 (`Bonkahe/SunshineClouds2`, CompositorEffect + compute, temporal accumulation, commit `a73a80b`); both are MIT.
- **Decision:** integrate **v2**, with all the georeferenced-globe fixes, **after phase F**. Full plan: `atmosphere.md` section 11 (phase G, steps G1–G8), covering:
  - an Earth-fixed wrapped cloud space (no clouds sticking to the camera);
  - spherical cloud shells;
  - our lighting, exposure and haze;
  - clouds dimming the scene;
  - the space view;
  - optional ground shadows.
- `atmosphere.md` section 7: phases A–E marked done (with how each was actually implemented); the old "G. Later" became H.

### 2026-12-02 (SECOND computer): atmosphere work, phase F done: space view
Implements `atmosphere.md` phase F (camera outside the atmosphere).

- **Sky shader:** the sky-view LUT is only valid inside the atmosphere. Near and above the top it does a **per-pixel ray march** instead:
  - the march (`march_light`, 32 steps) covers sun and moon, from the atmosphere entry to the exit or the ground;
  - it reuses the transmittance and multiple-scattering LUTs, and draws a **lit planet surface** (albedo × transmittance × cos) with a day/night terminator, so the planet exists beyond the tileset's coverage.
  - It blends from the LUT between top−10 km and top−2 km (no pop).
  - `view_transmittance()` (sun disk, stars, airglow) moves the origin to the atmosphere entry point when above the top.
  - New shader uniforms for the medium (Rayleigh/Mie/ozone/albedo), set from `AtmosphereParameters` every frame, plus `multiscattering_lut`.
- **LUTs:** they use `lut_camera_radius_km()` = camera radius clamped to top − 10 m, which also feeds the sky-irradiance readback. No LUT update spam in space.
- **Aerial perspective:** gets the real camera radius (`settings.w`) instead of the clamped buffer value. When the camera is above the atmosphere, the camera→surface segment starts at the atmosphere entry (no wasted steps in vacuum).
- **CPU transmittance** (`AtmosphereParameters.transmittance`): above the top it returns 1 for rays that miss the atmosphere, and otherwise starts at the entry point. It used to march the whole vacuum length.
- **Lights:** new `Atmosphere.light_transmittance()` evaluates at the **lit surface**, i.e. min(camera height, `lit_surface_max_height_km` = 2 km). Used for the sun/moon light colours and the exposure, so from orbit the terrain still gets reddened terminator light. `transmittance_towards()` stays camera-based (sky shader-equivalent).
- **Exposure from high up:** a local illuminance would be wrong (e.g. sun just set below the camera while half the visible disk is in daylight, which blew everything out to white). New `visible_cap_illuminance()`:
  - the average ground illuminance over the visible planet cap (8×12 area-uniform samples);
  - per sample: direct (luminance transmittance from a 64-entry table rebuilt with the LUTs) plus a clear-sky diffuse estimate, for sun and moon;
  - blended with the local value in log space between 20 and 100 km altitude.
  - Results: 600 km dusk 8397 lux (was 0.015), noon 110 527 lux.
- **GeoCamera:** `auto_clip_planes` (default on):
  - far = distance to the horizon + how far a `max_terrain_height` (9 km) peak still shows above it (×1.05, ≥ 20 km);
  - near = clamp(0.0007 × height, 0.5 m, 200 m);
  - at 1500 m: near 1.05 m, far ≈ 500 km; at 600 km: near 200 m, far ≈ 3.3 Mm.
- **Verified** (screenshots):
  - 60 km and 120 km: curved limb with a blue glow, black sky, hazy planet;
  - 600 km: noon, dusk (terminator across the disk), night (thin sunlit limb arc with a red edge);
  - ground level at 1500 m unchanged (sunset regression shot identical in look and EV);
  - performance at 600 km with the ray-marched sky: 1956 fps (`--no-vsync`, 1280×720);
  - smoke (sample + CDB) PASS, astronomy PASS.
- **Known:**
  - the untextured planet uses `AtmosphereParameters.ground_albedo` (grey 0.3; it also feeds the multiple-scattering LUT), so it looks lavender-grey from orbit;
  - large CDB tiles without imagery show white/blue (data);
  - star brightness against the bright planet is handled by the exposure (stars only show when the visible cap is dark).

### 2026-12-02 (SECOND computer): clouds, phase G started: first selective port of SunshineClouds2
The user's instruction: don't copy the repo's sources; add the necessary bits one at a time and keep this journal updated. `atmosphere.md` 11.2 now records that decision (it replaces the "vendor + CESIUM-PATCH" plan).

**What was ported, and where** (new folder `godot3dtiles/addons/cesium_godot/clouds/`):
- `cloud_shaders.gd`, GLSL compiled at runtime:
  - `MARCH` (compute, reduced resolution):
    - the cloud shape after v2's `sampleScene`: height-gradient weights, coverage map × large cellular noise → smoothstep against the coverage, medium erosion, small detail (`detail_power`), edge fade;
    - the shadow ray after v2's `sampleLighting`, with quadratic step spacing;
    - the adaptive step after v2's `main` (min step inside a cloud, max step outside, plus growth with distance);
    - temporal accumulation.
  - `COMPOSITE` (compute, full resolution): blends the cloud buffer over the scene, cut by scene depth against the first-hit and mean cloud distances.
- `volumetric_clouds_effect.gd` (`VolumetricCloudsEffect`):
  - ping-pong colour (rgba16f) and data (rgba32f: first hit, mean distance) buffers at 1/`resolution_divider`;
  - the reprojection matrix, built on the CPU in double precision.
- `volumetric_clouds.gd` (`VolumetricClouds` node):
  - regenerates the noise with `FastNoiseLite` from v2's settings;
  - every frame: Earth-fixed offsets, wind and the anchor plane, plus light and exposure values from the `Atmosphere`;
  - inserts the effect into the compositor right after `AerialPerspectiveEffect`.
- `LICENSE_SunshineClouds2.txt` (MIT).

**Different from v2** (the "fixes" from `atmosphere.md` 11):
- **Spherical shell (G3):**
  - altitude = |P − planet centre| − R, with the centre at (0, −(R + origin height), 0) in engine space;
  - the ray/shell intersections handle a camera below, inside or above the layer.
- **Earth-fixed noise (G2):**
  - noise position = ECEF axes × engine position + a per-layer offset;
  - offset = (georeference ECEF origin − wind × simulated time) mod tile size, in double precision on the CPU;
  - the 2D coverage map uses the east/north plane of a fixed anchor (the first origin);
  - wind is given in east/north m/s, and its time comes from the `CelestialClock`.
- **Reprojection in ECEF:** engine point → ECEF (origin + rotation) → previous camera (ECEF rotation and position kept in double) → previous clip. Moving the floating origin no longer looks like a camera jump.
- **Lighting from our atmosphere:**
  - sun and moon pass through the transmittance LUT at the sample's altitude, are cut by the Earth's shadow, and multiplied by the cloud shadow ray;
  - a 3-octave multiple-scattering approximation (Wrenninge) with a two-lobe Henyey-Greenstein phase, plus powder;
  - ambient: the sky-view LUTs (sun + moon, 5 directions) at the top and ground bounce (albedo) at the base;
  - everything in physical units × `luminance_scale`, so the exposure works unchanged.
- **Haze in front of the clouds:**
  - `light_scattering` / `integrate_segment` moved from `aerial_perspective_effect.gd` into a new `atmosphere_lut_shaders.gd` constant `AERIAL_SEGMENT`; the AP effect behaves the same;
  - the clouds apply it up to their opacity-weighted mean distance.
  - Order: AP first (it hazes the terrain behind the clouds), then the clouds, which carry their own haze.

**Other changes:**
- `Atmosphere.get_gpu_resources()`, to share the LUTs, the parameter buffer and the sampler.
- `Atmosphere.get_aerial_perspective_effect()`.
- `test_project/tools/build_test_scenes.gd`: adds a `VolumetricClouds` node to the CDB scene; scenes regenerated.

**Encountered:**
- `--screenshot-after` is in **seconds**, not frames: 240 overran the 120 s timeout.
- In `CompositorEffect._notification(PREDELETE)`, calling a method on self fails ("base 'null instance'"), so the RIDs leaked. They are now freed inline.
- Coverage uses v2's scale: 0.55 gave almost no clouds (v2's default is 0.874). The default is now 0.82.
- **Dither stipple** at cloud edges came from history rejection:
  - cause: empty pixels used the march end as their depth, so empty and hit neighbours never matched;
  - fix: empty pixels use the layer entry; faint pixels (alpha < 0.3) always accumulate; rejection only applies between two clearly visible clouds at different depths;
  - some faint stipple remains on clouds close overhead. A bicubic upsample or v2's blur could fix it later.
- **Lattice pattern and smearing while the camera moves** (2026-12-03, fixed):
  - cause: one jittered sample per pixel per frame, with the jitter from interleaved gradient noise (a regular diagonal lattice). The history was reused unclamped (faint pixels always), so the lattice showed and dragged across the screen while turning; the jitter also ignored the step growth, which left fixed bands in the distance;
  - fix: the march writes a raw buffer. A new `RESOLVE` pass averages each pixel's 3×3 neighbourhood (the noise is designed to cancel over 3×3), clips the reprojected history to that neighbourhood's mean ± 1.25σ, then blends. The jitter is scaled by the grown step and rotated by the golden ratio each frame. The old depth-based history rejection is gone;
  - checked with the new `--turn=<deg/s>` option of `GeoFlyCamera`: static, turning at 30 and 120 °/s, flying at 300 m/s, noon and dawn. No lattice, no trails; the clouds are slightly softer.

**Results** (CDB scene, 1280×720, RTX 4090, half resolution):
- noon at 800 m: cumulus with shaded bases and haze towards the horizon, **1135 fps** with `--no-vsync`;
- sunset (19:45): clouds lit orange/pink by the reddened sun, darker away from it;
- smoke (sample + CDB) PASS, astronomy PASS, no leaked RIDs at exit.

**Next:**
- G4 tuning: base darkness, moonlit and night clouds;
- G5: the clouds dim the sun light and the exposure;
- G6: views from above and from space;
- G7: controls, tests, README;
- G8: optional ground shadows.

**Migration:**
- copy the whole new folder `godot3dtiles/addons/cesium_godot/clouds/`;
- overwrite `atmosphere/atmosphere.gd`, `atmosphere/atmosphere_lut_shaders.gd`, `atmosphere/aerial_perspective_effect.gd` and `test_project/tools/build_test_scenes.gd`.
