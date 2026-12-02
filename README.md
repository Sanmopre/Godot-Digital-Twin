
# 3D Tiles for Godot

A Godot 4 extension that integrates Cesium 3D Tiles capabilities into Godot Engine through GDExtension.

## 3D Tiles and the 3D Geospatial Ecosystem
3D Tiles for Godot streams real-world 3D content such as high-resolution photogrammetry, terrain, imagery, and 3D buildings from Cesium Ion and other sources available as optional commercial subscriptions. The plugin includes Cesium Ion integration for instant access to global high-resolution 3D content ready for runtime streaming. Cesium ion users can also leverage cloud-based 3D tiling pipelines to create end-to-end workflows to transform massive heterogenous content into semantically-rich 3D Tiles, ready for streaming to the Godot Engine.

3D Tiles for Godot supports cloud and private network content and services based on open standards and APIs. You are free to use any combination of supported content sources, standards, APIs with 3D Tiles for Godot.

## Godot Engine Integration
3D Tiles for Godot is tightly integrated with the Godot Engine making it possible to visualize and interact with real-world content in editor and at runtime. The plugin also has support for Godot physics, collisions, and character interaction. 

Leverage decades worth of cutting-edge advancements from the 3D Tiles standard to create cohesive, interactive, and realistic simulations and applications.

## Supported Platforms
As of now the plugin is available for Windows, Linux, and **macOS (Apple Silicon)** as development platforms, with support for Web and Android coming in the future. See [`docs/BUILD_MACOS.md`](docs/BUILD_MACOS.md) for macOS build instructions.

![Godot Cesium Plugin](readme_resources/NYC_Screenshot.png)

## Prerequisites

- **Godot 4.7+** (the extension is built against the Godot 4.7 API)
- **C++ 20** compiler
  - **Windows:** Visual Studio 2022 or 2026 with the "Desktop development with C++" workload, Windows 10/11 64-bit
  - **Linux:** GCC/Clang, `libcurl4-openssl-dev`, x86_64
- **Python 3.8+**
- **Git**
- **SCons, CMake and pkgconf.** The simplest way to get matching versions is a local virtual environment:
  ```bash
  python -m venv .venv
  .venv/Scripts/pip install scons cmake ninja pkgconf    # Windows
  .venv/bin/pip install scons cmake ninja pkgconf        # Linux / macOS
  ```
  CMake 4.2+ is required to build with Visual Studio 2026. `pkgconf` works around vcpkg trying to download `pkg-config` from MSYS2 mirrors that no longer host it.

## Installation (as GDExtension)

### 1. Clone the Repository
```bash
git clone https://github.com/Battle-Road/3D-Tiles-For-Godot.git
cd 3D-Tiles-For-Godot
```

### 2. Build
Run SCons from the virtual environment. The first build clones godot-cpp and cesium-native and builds cesium-native together with all of its vcpkg dependencies, which takes a while. Later builds skip that step automatically; pass `buildCesium=yes` to force a rebuild.

```bash
# Debug build (used by the editor and by debug exports)
.venv/Scripts/scons arch=x86_64 target=template_debug
# Release build (used by release exports)
.venv/Scripts/scons arch=x86_64 target=template_release production=yes
```

Add `compiledb=yes` to generate a `compile_commands.json` for your IDE.

#### Build Flags Explained:

* `target=template_debug|template_release`: which Godot build the library is for. Build both if you export release builds.
* `api_version=4.7`: the Godot API to compile against (default `4.7`). The library loads in that version and newer.
* `buildCesium=yes|no`: force or skip the cesium-native build (default: build only if it is missing).
* `precision=double`: double precision build (see below).
* `compiledb=yes`: generate an IDE-friendly compilation database.

**The binaries are written to `godot3dtiles/addons/cesium_godot/lib/`**, for example `Godot3DTiles.windows.template_debug.x86_64.dll`.

### 3. Run the test project
`test_project/` is a ready-to-run Godot 4.7 project that loads a small **local** tileset from `res://`:

```bash
cd test_project
python link_addon.py      # links ../godot3dtiles/addons/cesium_godot into the project (once)
godot --path .            # or open test_project/project.godot in the editor
# Headless smoke test (exit code 0 = tiles loaded and visible):
godot --headless --path . --script res://tests/smoke_local_tileset.gd
```

See [`test_project/README.md`](test_project/README.md) for details.

## Double precision builds
The plugin supports double precision mode for more accurate true origin navigation.

### Steps to build with doubles

* Add `precision=double` to the build flags on the plugin
* Download [Godot's source code on github](https://github.com/godotengine/godot)
* Build Godot with `scons platform=windows arch=x64 precision=double`
* Modify the `Godot3DTiles.gdextension` file to point to your double precision dll


## Setting Up a Project
### Create New Godot Project

* Use Godot 4.7 or newer

* Choose "Forward+" renderer in project settings

### Copy Plugin Files

* From the repository:

  * Copy `godot3dtiles/addons/` folder to your project root

Your project structure should look like:

```
my_project/
├── addons/
│   └── cesium_godot/
│       ├── lib/
│       ├── panels/
│       ├── resources/
│       ├── scripts/
│       ├── visuals/
│       ├── plugin.cfg
│       └── Godot3DTiles.gdextension
└── project.godot
```

Alternatively, you can choose to create a new project using the `godot3dtiles/` folder as the project's root

### Enable the plugin

* Open your project in Godot

* Go to Project → Project Settings → Plugins

* Enable "cesium_godot"

## Getting Started

### Using the Cesium Ion Panel

![PanelDemo1](readme_resources/panel_default.png)

The Cesium Ion Panel provides essential tools for managing geospatial content and configuring plugin integration with Cesium services.

**Connect to Cesium ION**


* Select Connect to Cesium ION to connect the plugin to your Cesium account.

* Requires valid Cesium ION credentials

* Grants access to your private assets and token-protected resources

* Maintains session security through OAuth2 authorization flow.

Once you've connected and authorized the application, you should see your Cesium Assets populate in the docked panel.

![PanelDemo2](readme_resources/panel_populated.png)

### Setting up your first scene

![CreateScene](readme_resources/create_scene.png)

**Create a new 3D scene**

**Add a new tileset**
You can choose between the different pre-defined tilesets provided to you on the Cesium Ion Panel, or create a new blank tileset to customize it with your desired asset id and data source URL.

You should now see multiple nodes were added to your scene, depending on the option you picked.

*Example with pre-defined tileset Cesium World Terrain + Bing Maps Aerial Imagery*
![AddTileset](readme_resources/add_tileset.png)

**Add a dynamic camera**

Back to the Cesium Panel, you should now be able to click on the dynamic camera button and see it get added to your scene.

![DynamicCamera](readme_resources/dynamic_camera.png)

You should also see the tilesets and CesiumGeoreference have been added automatically to the camera's properties in the inspector.

![CameraProperties](readme_resources/camera_properties.png)

**Hit the Play button**
Tiles should start loading in now!


### Loading a local tileset

Tilesets are read from disk. Point the `Cesium3DTileset`'s **Url** at a `tileset.json`:

| Url | Notes |
|---|---|
| `res://tilesets/my_city/tileset.json` | Shipped with the project; also works in exported games (read from the `.pck`) |
| `user://my_city/tileset.json` | Downloaded or generated at runtime |
| `C:/data/my_city/tileset.json`, `/home/me/my_city/tileset.json` | Absolute paths |
| `file:///C:/data/my_city/tileset.json` | `file://` URLs |

Relative URIs inside the tileset are resolved against the `tileset.json` location, and local reads bypass the network cache. See [`test_project/`](test_project/README.md) for a working example.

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

Writing your own camera instead? It must do what `GeoCamera` does every frame:

```gdscript
georeference.set_origin_lla(latitude, longitude, height)  # move the origin, not the camera
camera.global_position = Vector3.ZERO                     # only rotate the camera
for tileset in tilesets:
    tileset.update_tileset(georeference.get_tx_engine_to_ecef() * camera.global_transform)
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

### Limitations

- **Camera above the atmosphere (more than about 100 km):** the space view (glow along the Earth's edge) is not done yet. See `atmosphere.md`, phase F.
- **Transparent materials** are drawn after the haze effect, so they don't get haze.
- **No clouds**, no terrain shadows in the haze (light shafts), and no ocean material yet.
