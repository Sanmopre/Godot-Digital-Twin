# Test project

A minimal Godot **4.7+** project for developing and testing the extension.
It loads **local** tilesets only (the extension has no network, Cesium ion or editor-panel code).

## Setup

1. Build the extension from the repository root (see the main README), for example:
   ```bash
   .venv/Scripts/scons arch=x86_64 target=template_debug
   ```
2. Link the addon into this project (once):
   ```bash
   python link_addon.py
   ```
   This creates `addons/cesium_godot`, a junction on Windows or a symlink elsewhere, pointing at `../godot_digital_twin/addons/cesium_godot`. Every rebuild is picked up without copying.
3. Open `project.godot` in Godot 4.7+ and run it (F5).


## Contents

| Path | What |
|---|---|
| `scenes/local_tileset.tscn` | `CesiumGeoreference` + `Cesium3DTileset` loading `res://tilesets/sample_city/tileset.json` + `CesiumDynamicCamera` |
| `scenes/cdb_tileset.tscn` | **Main scene.** A big georeferenced local tileset (default `C:/Cesium/output/output/tileset.json`, a CDB export of Iberia) with the `GeoFlyCamera`. Regenerate with another path: `godot --headless --path . --script res://tools/build_test_scenes.gd -- --cdb-url=D:/data/tileset.json` |
| `scripts/geo_fly_camera.gd` | Free-fly camera for georeferenced tilesets: the camera stays at the engine origin and moves the georeference, so precision holds anywhere on the globe |
| `tilesets/sample_city/` | A 3D Tiles 1.1 tileset with one glTF tile: a 1.2 km ground plate and a ring of coloured towers near Denver (39.7392, -104.9903). It uses an East-North-Up root `transform`, the way most exported tilesets do. |
| `tools/make_sample_tileset.py` | Regenerates the sample tileset (`--lat/--lon/--height` to move it) |
| `tools/build_test_scenes.gd` | Regenerates the demo scenes from code |
| `tests/smoke_local_tileset.gd` | Headless smoke test |

Camera controls (`CesiumDynamicCamera`): **WASD** move, **Q/E** down/up, **right mouse** look, **+/-** speed.

Camera controls (`GeoFlyCamera`): **right mouse** + move to look, **WASD** move, **Q/E** down/up, **Shift** faster, **mouse wheel** speed. Speed scales with height.
Command-line options (after `--`): `--lat= --lon= --height= --heading= --pitch=` set the start view, `--fly=<m/s>` flies forward, and `--screenshot=user://shot.png --screenshot-after=<s>` saves a frame and quits. Example:

```
Godot_v4.7.2-stable_win64.exe --path test_project -- --lat=43.263 --lon=-2.935 --height=1500 --pitch=-35
```

## Loading your own local tileset

Put the path to the `tileset.json` in the tileset's `url`. Any of these work:

- `res://tilesets/my_city/tileset.json`: inside the project. This also works in exported games, because it's read from the `.pck`.
- `user://downloads/my_city/tileset.json`
- `C:/data/my_city/tileset.json` or `/home/me/my_city/tileset.json`: an absolute path, handy while developing
- `file:///C:/data/my_city/tileset.json`

Relative content URIs inside the tileset (`content.uri`, external tileset JSONs) are resolved against the `tileset.json` location. Other URLs (http/https) are rejected with an error.

When you copy a tileset into `res://`, Godot's importer will try to import its `.glb` files as scenes. That's harmless but slow for big tilesets. Put an empty `.gdignore` file in the tileset folder to stop it. Godot then ignores the folder, and the files are still read through `FileAccess`. For exported games, add the folder to the export preset's *non-resource files* filter (for example `tilesets/*`), because ignored files aren't packed automatically.

## Headless smoke test

```bash
godot --headless --path . --script res://tests/smoke_local_tileset.gd
# options: -- --scene=res://scenes/other.tscn --timeout=30
```

It exits with code 0 once at least one tile has been spawned and made visible, and prints each tile's position, orientation and size.
