extends SceneTree
## Regenerates the demo scenes of the test project from code, so they always
## match the current API of the extension.
##
##   godot --headless --path test_project --script res://tools/build_test_scenes.gd

const DYNAMIC_CAM_SCRIPT := "res://addons/cesium_godot/scripts/camera_controllers/CesiumDynamicCamera.gd"

# Must match tools/make_sample_tileset.py
const SAMPLE_LAT := 39.7392
const SAMPLE_LON := -104.9903
const SAMPLE_GROUND_HEIGHT := 1600.0


const GEO_FLY_CAM_SCRIPT := "res://scripts/geo_fly_camera.gd"

# Large local tileset (CDB export) viewed with the geo fly camera.
# Override with: -- --cdb-url=D:/data/tileset.json
const DEFAULT_CDB_URL := "C:/Cesium/output/output/tileset.json"


func _initialize() -> void:
	var cdb_url := DEFAULT_CDB_URL
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--cdb-url="):
			cdb_url = arg.trim_prefix("--cdb-url=")
	DirAccess.make_dir_recursive_absolute(ProjectSettings.globalize_path("res://scenes"))
	var ok := _build_local_tileset_scene("res://scenes/local_tileset.tscn")
	ok = _build_geo_scene("res://scenes/cdb_tileset.tscn", cdb_url) and ok
	quit(0 if ok else 1)


## Scene for a big georeferenced local tileset: sky, sun, georeference,
## tileset and a GeoFlyCamera (camera at the origin, the georeference moves).
func _build_geo_scene(path: String, url: String) -> bool:
	var root := Node3D.new()
	root.name = "LocalGeoTileset"

	var env := WorldEnvironment.new()
	env.name = "WorldEnvironment"
	var environment := Environment.new()
	environment.background_mode = Environment.BG_SKY
	var sky := Sky.new()
	# Placeholder until the atmosphere sky shader (atmosphere.md phase C). The engine
	# frame is local East-Up-South, so Godot's Y-up skies are level.
	sky.sky_material = PhysicalSkyMaterial.new()
	environment.sky = sky
	environment.ambient_light_source = Environment.AMBIENT_SOURCE_SKY
	environment.ambient_light_energy = 0.6
	environment.tonemap_mode = Environment.TONE_MAPPER_AGX
	env.environment = environment
	_add(root, env, root)

	var sun := DirectionalLight3D.new()
	sun.name = "Sun"
	sun.shadow_enabled = false
	_add(root, sun, root)

	var moon := DirectionalLight3D.new()
	moon.name = "Moon"
	moon.shadow_enabled = false
	moon.light_color = Color(0.75, 0.82, 1.0)
	# The sky draws its own moon; the light only lights the ground
	moon.sky_mode = DirectionalLight3D.SKY_MODE_LIGHT_ONLY
	_add(root, moon, root)

	var clock := CelestialClock.new()
	clock.name = "CelestialClock"
	clock.read_command_line = true
	_add(root, clock, root)

	var georef = ClassDB.instantiate("CesiumGeoreference")
	georef.name = "CesiumGeoreference"
	georef.origin_type = 0 # Cartographic origin; the camera script moves it
	georef.frame_type = 0 # Local horizontal: engine X = East, Y = Up, Z = South at the origin
	_add(root, georef, root)

	var tileset = ClassDB.instantiate("Cesium3DTileset")
	tileset.name = "LocalTileset"
	tileset.url = url
	tileset.maximum_screen_space_error = 16.0
	tileset.create_physics_meshes = false
	# CDB terrain is KHR_materials_unlit without normals: light it for the day/night cycle
	tileset.ignore_khr_materials_unlit = true
	tileset.generate_missing_normals_smooth = true
	# Surfaces whose glTF material has extras.water (the water layer) get the water shader
	tileset.water_material = load("res://addons/cesium_godot/water/realistic_water_material.tres")
	_add(georef, tileset, root)

	var lights := CelestialLights.new()
	lights.name = "CelestialLights"
	lights.clock = clock
	lights.georeference = georef
	lights.sun_light = sun
	lights.moon_light = moon
	_add(root, lights, root)

	# Physically based sky (replaces the PhysicalSkyMaterial at runtime; needs Forward+/Mobile)
	var atmosphere := Atmosphere.new()
	atmosphere.name = "Atmosphere"
	atmosphere.parameters = AtmosphereParameters.new()
	atmosphere.celestial_lights = lights
	atmosphere.world_environment = env
	_add(root, atmosphere, root)
	lights.atmosphere = atmosphere

	# Volumetric clouds (atmosphere.md phase G), composited after the aerial perspective
	var clouds := VolumetricClouds.new()
	clouds.name = "VolumetricClouds"
	clouds.atmosphere = atmosphere
	clouds.georeference = georef
	clouds.clock = clock
	_add(root, clouds, root)

	var cam := Camera3D.new()
	cam.name = "GeoFlyCamera"
	cam.set_script(load(GEO_FLY_CAM_SCRIPT))
	_add(root, cam, root)
	cam.set("georeference", georef)
	var tilesets: Array[Cesium3DTileset] = [tileset]
	cam.set("tilesets", tilesets)
	return _save(root, path)


func _save(root: Node, path: String) -> bool:
	var packed := PackedScene.new()
	var err := packed.pack(root)
	if err != OK:
		push_error("Failed to pack %s: %s" % [path, error_string(err)])
		return false
	err = ResourceSaver.save(packed, path)
	if err != OK:
		push_error("Failed to save %s: %s" % [path, error_string(err)])
		return false
	print("Saved ", path)
	root.free()
	return true


func _build_local_tileset_scene(path: String) -> bool:
	var root := Node3D.new()
	root.name = "LocalTilesetDemo"

	var env := WorldEnvironment.new()
	env.name = "WorldEnvironment"
	var environment := Environment.new()
	environment.background_mode = Environment.BG_SKY
	var sky := Sky.new()
	sky.sky_material = ProceduralSkyMaterial.new()
	environment.sky = sky
	environment.ambient_light_source = Environment.AMBIENT_SOURCE_SKY
	environment.tonemap_mode = Environment.TONE_MAPPER_FILMIC
	env.environment = environment
	_add(root, env, root)

	var sun := DirectionalLight3D.new()
	sun.name = "Sun"
	sun.rotation_degrees = Vector3(-55.0, 35.0, 0.0)
	sun.shadow_enabled = true
	_add(root, sun, root)

	var georef = ClassDB.instantiate("CesiumGeoreference")
	georef.name = "CesiumGeoreference"
	georef.origin_type = 0 # Cartographic origin
	# The georeference origin is where the camera sits: 60 m above the sample plate
	georef.latitude = SAMPLE_LAT
	georef.longitude = SAMPLE_LON
	georef.altitude = SAMPLE_GROUND_HEIGHT + 60.0
	_add(root, georef, root)

	var tileset = ClassDB.instantiate("Cesium3DTileset")
	tileset.name = "SampleCityTileset"
	# Local tilesets: res://, user://, file:///C:/..., or an absolute path all work
	tileset.url = "res://tilesets/sample_city/tileset.json"
	tileset.create_physics_meshes = true
	_add(georef, tileset, root)

	var cam := Camera3D.new()
	cam.name = "CesiumDynamicCam"
	cam.set_script(load(DYNAMIC_CAM_SCRIPT))
	_add(root, cam, root)
	cam.set("globe_node", georef)
	var tilesets: Array[Cesium3DTileset] = [tileset]
	cam.set("tilesets", tilesets)
	cam.set("render_atmosphere", false)

	var packed := PackedScene.new()
	var err := packed.pack(root)
	if err != OK:
		push_error("Failed to pack %s: %s" % [path, error_string(err)])
		return false
	err = ResourceSaver.save(packed, path)
	if err != OK:
		push_error("Failed to save %s: %s" % [path, error_string(err)])
		return false
	print("Saved ", path)
	root.free()
	return true


func _add(parent: Node, child: Node, owner_node: Node) -> void:
	parent.add_child(child)
	child.owner = owner_node
