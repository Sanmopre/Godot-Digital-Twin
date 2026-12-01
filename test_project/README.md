# Test project

A minimal Godot **4.7+** project for developing and testing the extension.
It loads a small **local** tileset from `res://`, so no Cesium ion account or network is needed.

## Setup

1. Build the extension from the repository root (see the main README), for example:
   ```bash
   .venv/Scripts/scons arch=x86_64 target=template_debug
   ```
2. Link the addon into this project (once):
   ```bash
   python link_addon.py
   ```
   This creates `addons/cesium_godot`, a junction on Windows or a symlink elsewhere, pointing at `../godot3dtiles/addons/cesium_godot`. Every rebuild is picked up without copying.
3. Open `project.godot` in Godot 4.7+ and run it (F5).

The Cesium **editor plugin** (the ion panel) is not enabled by default because the test scenes don't need it. Enable it under *Project → Project Settings → Plugins* if you want the panel.

## Contents

| Path | What |
|---|---|
| `scenes/local_tileset.tscn` | `CesiumGeoreference` + `Cesium3DTileset` loading `res://tilesets/sample_city/tileset.json` + `CesiumDynamicCamera` |
| `tilesets/sample_city/` | A 3D Tiles 1.1 tileset with one glTF tile: a 1.2 km ground plate and a ring of coloured towers near Denver (39.7392, -104.9903). It uses an East-North-Up root `transform`, the way most exported tilesets do. |
| `tools/make_sample_tileset.py` | Regenerates the sample tileset (`--lat/--lon/--height` to move it) |
| `tools/build_test_scenes.gd` | Regenerates the demo scenes from code |
| `tests/smoke_local_tileset.gd` | Headless smoke test |

Camera controls (`CesiumDynamicCamera`): **WASD** move, **Q/E** down/up, **right mouse** look, **+/-** speed.

## Loading your own local tileset

Set the tileset's `data_source` to **From Url** and put the path to the `tileset.json` in `url`. Any of these work:

- `res://tilesets/my_city/tileset.json`: inside the project. This also works in exported games, because it's read from the `.pck`.
- `user://downloads/my_city/tileset.json`
- `C:/data/my_city/tileset.json` or `/home/me/my_city/tileset.json`: an absolute path, handy while developing
- `file:///C:/data/my_city/tileset.json`

Relative content URIs inside the tileset (`content.uri`, external tileset JSONs) are resolved against the `tileset.json` location. Local files skip the HTTP stack and the SQLite request cache.

When you copy a tileset into `res://`, Godot's importer will try to import its `.glb` files as scenes. That's harmless but slow for big tilesets. Put an empty `.gdignore` file in the tileset folder to stop it. Godot then ignores the folder, and the files are still read through `FileAccess`. For exported games, add the folder to the export preset's *non-resource files* filter (for example `tilesets/*`), because ignored files aren't packed automatically.

## Headless smoke test

```bash
godot --headless --path . --script res://tests/smoke_local_tileset.gd
# options: -- --scene=res://scenes/other.tscn --timeout=30
```

It exits with code 0 once at least one tile has been spawned and made visible, and prints each tile's position, orientation and size.
