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


func _initialize() -> void:
	var ok := _build_local_tileset_scene("res://scenes/local_tileset.tscn")
	quit(0 if ok else 1)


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
	georef.rotation_degrees = Vector3(-90.0, 0.0, 0.0)
	georef.origin_type = 0 # Cartographic origin
	# The georeference origin is where the camera sits: 60 m above the sample plate
	georef.latitude = SAMPLE_LAT
	georef.longitude = SAMPLE_LON
	georef.altitude = SAMPLE_GROUND_HEIGHT + 60.0
	_add(root, georef, root)

	var tileset = ClassDB.instantiate("Cesium3DTileset")
	tileset.name = "SampleCityTileset"
	tileset.rotation_degrees = Vector3(90.0, 0.0, 0.0)
	tileset.data_source = 1 # From Url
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
