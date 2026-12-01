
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

Tilesets don't have to come from Cesium ion or a web server. Set the `Cesium3DTileset`'s **Data Source** to *From Url* and point **Url** at a `tileset.json` on disk:

| Url | Notes |
|---|---|
| `res://tilesets/my_city/tileset.json` | Shipped with the project; also works in exported games (read from the `.pck`) |
| `user://my_city/tileset.json` | Downloaded or generated at runtime |
| `C:/data/my_city/tileset.json`, `/home/me/my_city/tileset.json` | Absolute paths |
| `file:///C:/data/my_city/tileset.json` | `file://` URLs |

Relative URIs inside the tileset are resolved against the `tileset.json` location, and local reads bypass the network cache. See [`test_project/`](test_project/README.md) for a working example.
