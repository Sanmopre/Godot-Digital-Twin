# Godot Digital Twin

A Godot 4.7 GDExtension and addon for building digital twins of real places: streaming large georeferenced terrain, buildings and vegetation from local tilesets, placed on the real globe with double-precision coordinates, under a physically based sky with the real sun, moon, stars and volumetric clouds for any date, time and place.

## What it does

- **Local geospatial tilesets.** Loads `tileset.json` tilesets (CDB exports, photogrammetry, city models) from `res://`, `user://` or any path on disk, with level-of-detail selection, worker-thread loading, vertex colours and per-feature metadata.
- **Globe-accurate placement.** A georeference keeps the world origin at the camera, so content stays precise anywhere on Earth.
- **GeoCamera.** A fly camera that stores its position as latitude / longitude / height.
- **Multi-view.** Any number of `GeoViewCamera`s, each in its own viewport, at different places and angles, with symmetric or off-axis frustums (display channels). Tiles are selected for all of them together.
- **Atmosphere.** Physically based sky, haze over distant terrain, sunsets, twilight and moonlit nights, with automatic exposure.
- **Celestial clock.** Real sun and moon positions (including the moon phase) and ~9000 real stars for any date and time.
- **Volumetric clouds.** A cloud layer lit by the sun, moon and sky, drifting with the wind.
- **Ocean.** FFT wind waves and whitecaps on the sea, waves breaking on the coast, sea state from the wind.
- **Physics.** Tiles get collision shapes for Godot physics and character interaction.

## Supported Platforms
Windows and Linux (x86_64).

## Prerequisites

- **Godot 4.7+** (the extension is built against the Godot 4.7 API)
- **Forward+ or Mobile renderer** (the atmosphere and clouds use compute shaders)
- **C++ 20** compiler
  - **Windows:** Visual Studio 2022 or 2026 with the "Desktop development with C++" workload, Windows 10/11 64-bit
  - **Linux:** GCC/Clang, x86_64
- **Python 3.8+**
- **Git**
- **SCons, CMake and pkgconf.** The simplest way to get matching versions is a local virtual environment:
  ```bash
  python -m venv .venv
  .venv/Scripts/pip install scons cmake ninja pkgconf    # Windows
  .venv/bin/pip install scons cmake ninja pkgconf        # Linux
  ```
  CMake 4.2+ is required to build with Visual Studio 2026. `pkgconf` works around vcpkg trying to download `pkg-config` from MSYS2 mirrors that no longer host it.

## Building

### 1. Clone the repository
```bash
git clone https://github.com/Sanmopre/Godot-Digital-Twin.git
cd Godot-Digital-Twin
```

### 2. Build
Run SCons from the virtual environment. The first build clones godot-cpp and the native geospatial library and builds it together with all of its vcpkg dependencies, which takes a while. Later builds skip that step automatically; pass `buildCesium=yes` to force a rebuild.

```bash
# Debug build (used by the editor and by debug exports)
.venv/Scripts/scons arch=x86_64 target=template_debug
# Release build (used by release exports)
.venv/Scripts/scons arch=x86_64 target=template_release production=yes
```

Build flags:

* `target=template_debug|template_release`: which Godot build the library is for. Build both if you export release builds.
* `api_version=4.7`: the Godot API to compile against (default `4.7`). The library loads in that version and newer.
* `buildCesium=yes|no`: force or skip the native library build (default: build only if it is missing).
* `precision=double`: double precision build (see below).
* `compiledb=yes`: generate a `compile_commands.json` for your IDE.

**The binaries are written to `godot_digital_twin/addons/cesium_godot/lib/`.**

### 3. Run the test project
`test_project/` is a ready-to-run Godot 4.7 project:

```bash
cd test_project
python link_addon.py      # links ../godot_digital_twin/addons/cesium_godot into the project (once)
godot --path .            # or open test_project/project.godot in the editor
# Headless smoke test (exit code 0 = tiles loaded and visible):
godot --headless --path . --script res://tests/smoke_local_tileset.gd
godot --headless --path . --script res://tests/test_multiview.gd   # multi-view cameras
godot --path . res://scenes/multiview_demo.tscn                     # multi-view demo
```

See [`test_project/README.md`](test_project/README.md) for details.

### Double precision builds
For the most accurate placement far from the origin:

* Add `precision=double` to the build flags
* Build Godot from [source](https://github.com/godotengine/godot) with `scons platform=windows arch=x64 precision=double`
* Point the `.gdextension` file in the addon at your double precision library

## Using it in your own project

1. Create a Godot 4.7+ project with the **Forward+** renderer.
2. Copy `godot_digital_twin/addons/` into the project root:
   ```
   my_project/
   ├── addons/
   │   └── cesium_godot/
   │       ├── atmosphere/
   │       ├── clouds/
   │       ├── lib/
   │       ├── resources/
   │       ├── scripts/
   │       ├── visuals/
   │       └── GodotDigitalTwin.gdextension
   └── project.godot
   ```
3. Build a scene as in [Scene setup](#scene-setup) below.

## Loading a tileset

Add a `CesiumGeoreference` with a `Cesium3DTileset` child, and point the tileset's **Url** at a `tileset.json`:

| Url | Notes |
|---|---|
| `res://tilesets/my_city/tileset.json` | Shipped with the project; also works in exported games (read from the `.pck`) |
| `user://my_city/tileset.json` | Downloaded or generated at runtime |
| `C:/data/my_city/tileset.json`, `/home/me/my_city/tileset.json` | Absolute paths |
| `file:///C:/data/my_city/tileset.json` | `file://` URLs |

Relative URIs inside the tileset are resolved against the `tileset.json` location. See [`test_project/`](test_project/README.md) for a working example.

Instanced content (`EXT_mesh_gpu_instancing`, e.g. trees) is drawn with one shared mesh per model and a `MultiMeshInstance3D` per square cell of each tile. `instancing_mode` switches back to baking every instance into the tile mesh (`Flatten`), and `instancing_cell_size` sets the cell size (0 = one cell per model and tile). To restyle instanced content from a `set_for_each_tile_func` callback, use `tile.get_instanced_batches()`: a `material_override` on the tile does not reach it.

Surfaces whose glTF material has `extras.water = true` (the water layer) take the tileset's **`water_material`** instead of the glTF material. The addon ships `addons/cesium_godot/water/realistic_water_material.tres`: smallcableboi's [realistic water shader](https://godotshaders.com/shader/realistic-water-with-traced-and-simple-reflection-and-refraction-v2/) (CC0), with screen-space reflection and refraction, adapted to the tile UVs (metres east/north) and to the river flow in `UV2`. The tiles have no depth under the water, so the colour comes from `water_colour` / `water_colour_mix` rather than from depth, and the shore foam (`edge_effect`) is off.

## Sky, sun, moon and stars (atmosphere)

The addon includes a physically based atmosphere in `addons/cesium_godot/atmosphere/`:
- the sky (Hillaire 2020): blue by day, sunsets, twilight, and a moonlit sky at night;
- haze over distant terrain (aerial perspective);
- the real sun and moon positions for any date, time and place, including the moon's phase;
- about 9000 real stars (Yale Bright Star Catalogue);
- automatic exposure, so day, twilight and night all look right.

### Requirements

- **Forward+ or Mobile renderer.** The sky uses compute shaders. With the Compatibility renderer, or `--headless`, the `Atmosphere` node turns itself off and the scene keeps its normal sky.
- **The camera stays at the engine origin, and the georeference origin follows it.** All the sky maths assumes that the camera is at `(0, 0, 0)` and that +Y is "up" at the camera. The addon's **`GeoCamera`** does this for you:
  - add a `Camera3D`, attach `addons/cesium_godot/scripts/camera_controllers/geo_camera.gd` (or add a **GeoCamera** node), and set its **Georeference**;
  - keep the `CesiumGeoreference`'s **Frame Type** on *Local Horizontal (East-Up-South)*, the default.

### GeoCamera

`GeoCamera` keeps its position as latitude / longitude / height (64-bit floats). The camera node itself never moves: moving it moves the georeference origin, so tiles near the camera always have small, precise coordinates. Every frame it also passes the camera to the tilesets.

| Export | Default | Meaning |
|---|---|---|
| `georeference` | | The `CesiumGeoreference` to move (required) |
| `tilesets` | empty | Tilesets to update; empty = every `Cesium3DTileset` under the georeference |
| `latitude`, `longitude`, `height` | 43.263, -2.935, 1500 | Start position (degrees, metres above the WGS84 ellipsoid) |
| `heading`, `pitch` | 0, -35 | Degrees clockwise from north; degrees, negative looks down |
| `fly_controls` | on | Right mouse + mouse = look, WASD = move, Q/E = down/up, Shift = faster, wheel = speed |
| `time_keys` | on | With a `CelestialClock`: PgUp/PgDn = ±1 hour, Home = time-lapse on/off |
| `fallback_sun_light` | | Without `CelestialLights`: this light is kept at a fixed south-west, 50° sun |

From code:

```gdscript
camera.set_lla(43.263, -2.935, 1500.0)  # jump somewhere
camera.set_view(90.0, -10.0)            # heading, pitch
camera.move_local(Vector3(0, 0, 100))   # metres: x right, y up, z forward
var enu := camera.get_enu_basis()       # [east, north, up] in engine space
```

Turn `fly_controls` off to drive it entirely from your own code. Its `moved` signal fires when the position changes. Near/far default to 1 m / 3000 km.

### Multi-view: GeoViewCamera

`GeoViewCamera` (`scripts/camera_controllers/geo_view_camera.gd`) is a camera for extra viewports: put each one in a `SubViewport` (it shares the main `World3D`) and show it with a `SubViewportContainer` or a `ViewportTexture`. Add as many as you need.

- **Placement.** Either geodetic (`latitude`, `longitude`, `height`, `heading`, `pitch`, `roll`), or attached: set `anchor` to a `GeoCamera`, another `GeoViewCamera` or any `Node3D` (a vehicle), and `anchor_offset` (metres: x right, y up, z forward) and `heading` / `pitch` / `roll` become relative to it. Display channels of one eyepoint are attached cameras with different headings or frustums.
- **Frustum.** `SYMMETRIC` uses the camera's own `fov` / `keep_aspect`. `ASYMMETRIC` takes `left_angle`, `right_angle`, `bottom_angle` and `top_angle` (degrees from the view axis, negative for an edge on the other side of it), or `set_frustum_angles()`. Size the viewport with `get_frustum_aspect()` to honour all four angles.
- **Floating origin.** There is one origin per scene. A `GeoCamera` drives it if there is one; otherwise set `drive_origin` on one geodetic `GeoViewCamera`, or keep the georeference origin fixed. Other cameras are placed relative to it in double precision: keep them within a few tens of kilometres of it.
- **Tiles.** A `GeoViews` node (added automatically) updates each tileset once per frame with every camera that renders (current camera of an updating viewport, `select_tiles` on), through `Cesium3DTileset.update_tileset_views(cameras)`.
- **Atmosphere.** Haze and volumetric clouds are computed per camera (the clouds keep their temporal history per viewport). The sky dome and the exposure are computed at the origin.

```gdscript
var cam := GeoViewCamera.new()
cam.anchor = $GeoCamera                          # follow the main eyepoint
cam.set_frustum_angles(60.0, -20.0, 15.0, 15.0)  # left channel: -60..-20 degrees
var viewport := SubViewport.new()
viewport.size = Vector2i(roundi(300 * cam.get_frustum_aspect()), 300)
viewport.add_child(cam)
$Views.add_child(viewport)                       # e.g. inside a SubViewportContainer
```

Each extra viewport is a full render (shadows, haze, clouds), so the cost grows with the number and size of the views. `test_project/scenes/multiview_demo.tscn` shows three channels and a fixed camera.

Writing your own camera instead? It must do what `GeoCamera` does every frame:

```gdscript
georeference.set_origin_lla(latitude, longitude, height)  # move the origin, not the camera
camera.global_position = Vector3.ZERO                     # only rotate the camera
tileset.update_tileset_views([camera])                    # once per frame, all cameras
```

### Scene setup

```
Main (Node3D)
├─ WorldEnvironment          any Environment; the Atmosphere replaces its sky at runtime
├─ Sun   (DirectionalLight3D)
├─ Moon  (DirectionalLight3D)  Sky Mode = Light Only (the sky draws its own moon disk)
├─ CelestialClock            the simulated date/time (UTC)
├─ CesiumGeoreference        Frame Type = Local Horizontal
│  └─ Cesium3DTileset
├─ CelestialLights           clock, georeference, sun_light, moon_light, atmosphere
├─ Atmosphere                celestial_lights, world_environment (parameters optional)
└─ GeoCamera                 georeference (keeps the origin at the camera, see above)
```

1. Add the nodes above.
2. Assign the exports on **CelestialLights** (`clock`, `georeference`, `sun_light`, `moon_light`, `atmosphere`) and on **Atmosphere** (`celestial_lights`, `world_environment`).
   - Some of these are also found automatically through node groups, but that depends on the order in which the nodes become ready, so assign them explicitly.
   - `Atmosphere.parameters` can stay empty: an `AtmosphereParameters` resource with Earth's defaults is created.
3. Set the time on **CelestialClock**:
   - `start_utc`, e.g. `2026-06-21T19:30:00`; empty = the computer's clock;
   - `time_scale`: 1 = real time, 3600 = one hour per second;
   - `paused`.
   - From code: `clock.set_utc("2026-06-21T19:30:00")`, `clock.add_hours(1.0)`.
   - With `read_command_line` on, `-- --time=... --time-scale=...` on the command line overrides them.
4. On the **WorldEnvironment**, a tonemapper of **AgX** is recommended: it handles the bright sun, sky and twilight glow best. Filmic clips the twilight glow to white.
5. If your tiles use `KHR_materials_unlit` (CDB and many photogrammetry exports), turn on `ignore_khr_materials_unlit` and `generate_missing_normals_smooth` on the `Cesium3DTileset`. Unlit tiles ignore the sun, so they would stay bright at night.

At runtime the `Atmosphere` node:
- replaces the environment's sky with its sky shader;
- sets ambient light and reflections to come from the sky;
- turns off Godot's fog and volumetric fog, which would count the atmosphere twice;
- adds the haze effect to the WorldEnvironment's **Compositor** (creating one if there is none).

`CelestialLights` aims the two lights every frame, and sets their colour and energy from the sunlight or moonlight that gets through the air. Don't animate those lights yourself.

`test_project/tools/build_test_scenes.gd` (`_build_cdb_scene`) builds exactly this scene from code.

### Tuning (Atmosphere exports)

| Group | Export | Default | Meaning |
|---|---|---|---|
| Light levels | `sun_illuminance_lux` | 120000 | Sunlight above the atmosphere |
| | `full_moon_illuminance_lux` | 0.3 | Full-moon light above the atmosphere (scaled by phase) |
| | `airglow_luminance` | 0.0002 | Faint glow of the moonless sky; raise it for brighter nights |
| Exposure | `exposure_key` | 0.85 | Brightness of a white surface at noon |
| | `adaptation` | 0.65 | 0 = fixed exposure (black nights), 1 = nights as bright as day |
| | `min_brightness` | 0.03 | Lowest brightness of a white surface at night; 0 = physically dark |
| | `adaptation_speed` | 1.5 | Eye adaptation speed (1/s); 0 = instant |
| | `exposure_override` | 0 | If > 0, fixed exposure in display units per lux |
| Display | `sun_disk_scale` | 0.02 | Brightness of the sun disk (1 = physical, blinding) |
| | `star_brightness` | 1 | Star brightness multiplier |
| | `moon_scale` | 1 | Moon disk brightness multiplier |
| Aerial perspective | `aerial_perspective_strength` | 1 | Haze over terrain: 0 = off, 1 = physical |
| | `aerial_perspective_max_steps` | 16 | Haze ray-march quality |

The air itself (Rayleigh, Mie, ozone, ground albedo, thickness) is in the `AtmosphereParameters` resource.

From scripts:
- `Atmosphere.scene_illuminance_lux` and `Atmosphere.exposure` give the current light level;
- `CelestialLights` gives:
  - `sun_direction` / `moon_direction` (engine space);
  - `sun_azimuth_elevation` / `moon_azimuth_elevation` (degrees);
  - `moon_phase`.

## Volumetric clouds

`addons/cesium_godot/clouds/` adds a volumetric cloud layer around the globe, lit by the atmosphere (sun, moon and sky) and hazed like the terrain. The cloud shape and ray march follow SunshineClouds2 (MIT, see `LICENSE_SunshineClouds2.txt`). The noise lives in Earth-fixed space, so the clouds stay put while the floating origin moves, and drift with the wind in simulated time.

Add a **VolumetricClouds** node next to the `Atmosphere` node and set its `atmosphere`, `georeference` and `clock`. It adds its compositor effect to the same WorldEnvironment, after the haze.

| Group | Export | Default | Meaning |
|---|---|---|---|
| Layer | `cloud_floor`, `cloud_ceiling` | 1500, 6000 | Cloud base and top, metres above the ellipsoid |
| | `coverage` | 0.82 | ~0.7 scattered, ~0.85 broken, 1 overcast |
| | `density`, `extinction`, `sharpness` | 1, 0.04, 1 | Cloud density and edge softness |
| | `wind` | (8, 2) | m/s towards east (x) and north (y) |
| Lighting | `anisotropy`, `powder`, `ambient_strength` | 0.6, 0.5, 1 | Silver lining, dark edges, sky light |
| Quality | `resolution_divider` | 2 | Cloud buffer resolution: 1 full, 2 half, 4 quarter |
| | `max_distance` | 150000 | Clouds further than this (m) are not drawn |
| | `accumulation` | 0.8 | Temporal smoothing; 0 = off |

After a camera jump, call `reset_history()` on the node to discard the temporal history.

## Ocean (sea and shore waves)

`addons/cesium_godot/water/ocean/` draws the sea of a [spain-tiler](https://github.com/Sanmopre/spain_tileset_generator) water layer (sea bodies tagged `osm_id = "coastline"` in the tile metadata) with FFT ocean waves and shore waves; rivers and lakes keep the tileset's `water_material`. Needs the Forward+ or Mobile renderer.

Add an **Ocean** node and set its `tileset`, `georeference` and (optionally) `atmosphere`. It:

- gives each sea tile `ocean_material.tres` as it loads;
- runs a GPU wave generator (`fft/`, from [GodotOceanWaves](https://github.com/2Retr0/GodotOceanWaves) by 2Retr0, MIT, see `fft/LICENSE`): four cascades (1500, 250, 67 and 17 m) of a JONSWAP/TMA spectrum, sampled by the tile UV (metres east/north). The sea triangles are coarse, so the waves shade the surface (normals, foam) instead of moving it. Each cascade fades out where it gets finer than a pixel and becomes surface roughness, so the sea does not sparkle from altitude;
- sets the sea state from `sea_wind` (m/s: 5 slight, 10 moderate, 15 rough, 20+ very rough; default 12), or the Atmosphere's wind when stronger, which also gives the direction;
- adds a **ShoreField** that finds the coastline (open edges of the sea tiles; a ray through the terrain just outside tells the coast from a cut between tiles, so it needs `create_physics_meshes`) and turns it, by jump flooding, into the distance to the coast in an 8 km square around the camera. The shader rolls wave fronts towards the coast there, breaks them into foam and ends them in a swash line. Coast next to land that is not loaded yet (out of view) gets its shore waves once it loads.

The ocean material carries the meta `water = true`, for tools that classify surfaces (e.g. terrain height queries).

## Limitations

- **Camera above the atmosphere (more than about 100 km):** the space view (glow along the Earth's edge) is not done yet.
- **Transparent materials** are drawn after the haze effect, so they don't get haze.
- No terrain shadows in the haze (light shafts) and no ocean material yet.
