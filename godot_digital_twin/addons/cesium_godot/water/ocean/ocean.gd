class_name Ocean
extends Node
## The sea: FFT waves (fft/, from GodotOceanWaves) and shore waves on the tileset's sea tiles.
##
## - Sea tiles (water tiles whose bodies come from the OSM coastline: metadata osm_id "coastline") get `material`
##   (ocean.gdshader) as they load; rivers, lakes and reservoirs keep the tileset's water material.
## - A WaveGenerator computes the wave cascades on the GPU, `updates_per_second` times per second, and the
##   material samples them by the tile UV (metres east/north).
## - The sea state is set by `sea_wind` (m/s, the wind the waves were raised by: 5 slight, 10 moderate, 15 rough,
##   20+ very rough). A stronger Atmosphere wind takes over; its direction (where it blows from) steers the waves.
##   `sea_state` (0..1, in the material) scales the shore waves.
## - A ShoreField child keeps the distance to the coast around the camera, for the shore waves.
##
## Needs the Forward+ or Mobile renderer (compute shaders), a water layer whose UV is metres east/north (spain-tiler)
## and, for the shore waves, the tileset's ray data (`build_ray_data`) or physics meshes (`create_physics_meshes`).

@export var tileset: Cesium3DTileset
## A water tile is sea when its metadata `osm_id` is this (spain-tiler: sea bodies come from the OSM coastline).
@export var sea_osm_id := "coastline"
@export var georeference: CesiumGeoreference
## Wind direction source (where it blows from) and extra wind: a stronger Atmosphere wind raises the sea.
@export var atmosphere: Atmosphere
@export var material: ShaderMaterial = preload("ocean_material.tres")

@export_group("Waves")
## Wind (m/s) that raised the sea: the waves see max(this, the Atmosphere's wind).
@export_range(0.0, 30.0) var sea_wind := 12.0:
	set(v):
		sea_wind = v
		_applied_wind = Vector2(-1.0, -1.0)
## Direction the wind blows from (degrees) without an Atmosphere.
@export var wind_from := 250.0
## Texture size of each cascade.
@export_enum("128:128", "256:256", "512:512") var map_size := 256
@export_range(1, 60) var updates_per_second := 30.0
## Added to the wave direction (degrees), to line the generated field up with the wind.
@export var direction_offset := 0.0
## Tile length (m) of each cascade, large swell to small ripples, and their wind multipliers. The first one, with
## the wind-sea's peak waves (~100-150 m at 12 m/s), is the one still seen from altitude; the shader fades each
## cascade out where its texels get smaller than a pixel.
@export var cascade_lengths := PackedFloat32Array([1500.0, 250.0, 67.0, 17.0])
@export var cascade_wind := PackedFloat32Array([1.0, 1.0, 0.6, 1.4])
@export var cascade_displacement := PackedFloat32Array([1.0, 1.0, 0.75, 0.0])
@export var cascade_normal := PackedFloat32Array([1.0, 1.0, 0.8, 0.3])
## Whitecap foam per cascade (0 = none), and the Jacobian below which waves break (higher = more foam).
@export var cascade_foam := PackedFloat32Array([2.0, 2.5, 1.0, 0.0])
@export_range(0.0, 2.0) var whitecap := 0.35

@export_group("Shore")
@export var shore_waves := true

var cascades: Array[WaveCascadeParameters] = []
var generator: WaveGenerator
var shore: ShoreField

var _displacements := Texture2DArrayRD.new()
var _normals := Texture2DArrayRD.new()
var _time := 0.0
var _next_update := 0.0
var _applied_wind := Vector2(-1.0, -1.0)
var _sea_tiles := {}  # instance id -> tile


func _enter_tree() -> void:
	get_tree().node_added.connect(_on_node_added)


func _exit_tree() -> void:
	get_tree().node_added.disconnect(_on_node_added)
	# the generator frees its textures when it leaves: let go of them first
	material.set_shader_parameter(&"displacements", null)
	material.set_shader_parameter(&"normals", null)
	_displacements.texture_rd_rid = RID()
	_normals.texture_rd_rid = RID()


func _ready() -> void:
	add_to_group(&"ocean")
	if RenderingServer.get_rendering_device() == null:
		push_warning("Ocean: no RenderingDevice (Compatibility renderer?): no FFT waves")
		return
	material.set_meta(&"water", true)  # for tools that classify surfaces (terrain queries): this is water
	_make_cascades()
	_setup_generator()
	if shore_waves:
		shore = ShoreField.new()
		shore.name = "ShoreField"
		shore.georeference = georeference
		shore.tileset = tileset
		shore.material = material
		add_child(shore)
	if tileset:
		for tile in tileset.get_children():
			_check_tile(tile)


func _process(delta: float) -> void:
	if generator == null:
		return
	_apply_wind()
	if _time >= _next_update:
		var step := 1.0 / updates_per_second
		# clamped: after a hitch (tiles loading) a long step would grow the foam all at once
		var update_delta := minf(step + (_time - _next_update), 2.0 * step)
		_next_update = _time + step
		generator.update(update_delta, cascades)
	_time += delta


## Sea tiles currently shown with the ocean material.
func get_sea_tiles() -> Array[MeshInstance3D]:
	var out: Array[MeshInstance3D] = []
	for id in _sea_tiles:
		var t = _sea_tiles[id]
		if is_instance_valid(t):
			out.append(t)
	return out


## True for a tile whose water bodies come from the OSM coastline (the sea).
static func is_sea_tile(tile: Node, sea_id := "coastline") -> bool:
	if not tile is MeshInstance3D or not tile.has_method(&"get_structural_metadata") or tile.get_table_count() == 0:
		return false
	var md: Dictionary = tile.get_structural_metadata()
	if not md.has("osm_id"):
		return false
	var ids = md["osm_id"].get_value()
	if ids is String:
		return ids == sea_id
	for id in ids:
		if str(id) == sea_id:
			return true
	return false


# -------------------------------------------------------------------------------------------------

func _on_node_added(node: Node) -> void:
	if tileset and node.get_parent() == tileset:
		_check_tile.call_deferred(node)  # metadata and mesh are set by then


func _check_tile(tile: Node) -> void:
	if not is_instance_valid(tile) or not tile.is_inside_tree() or not is_sea_tile(tile, sea_osm_id):
		return
	var mi := tile as MeshInstance3D
	mi.material_override = material
	var id := mi.get_instance_id()
	if _sea_tiles.has(id):
		return
	_sea_tiles[id] = mi
	mi.tree_exiting.connect(_on_sea_tile_gone.bind(id), CONNECT_ONE_SHOT)
	if shore:
		shore.sea_tiles = get_sea_tiles()
		shore.mark_dirty()


func _on_sea_tile_gone(id: int) -> void:
	_sea_tiles.erase(id)
	if shore:
		shore.sea_tiles = get_sea_tiles()
		shore.mark_dirty()


func _make_cascades() -> void:
	cascades.clear()
	var rng := RandomNumberGenerator.new()
	rng.seed = 1234
	for i in cascade_lengths.size():
		var c := WaveCascadeParameters.new()
		c.tile_length = Vector2(cascade_lengths[i], cascade_lengths[i])
		c.displacement_scale = cascade_displacement[i] if i < cascade_displacement.size() else 0.5
		c.normal_scale = cascade_normal[i] if i < cascade_normal.size() else 0.5
		c.fetch_length = 150.0
		c.swell = 0.8
		c.spread = 0.25
		c.detail = 1.0
		c.whitecap = whitecap
		c.foam_amount = cascade_foam[i] if i < cascade_foam.size() else 0.0
		c.spectrum_seed = Vector2i(rng.randi_range(-10000, 10000), rng.randi_range(-10000, 10000))
		c.time = 120.0 + PI * i  # cascades out of phase
		cascades.append(c)


func _setup_generator() -> void:
	generator = WaveGenerator.new()
	generator.map_size = map_size
	generator.init_gpu(maxi(2, cascades.size()))
	add_child(generator)
	_displacements.texture_rd_rid = generator.descriptors[&"displacement_map"].rid
	_normals.texture_rd_rid = generator.descriptors[&"normal_map"].rid
	material.set_shader_parameter(&"displacements", _displacements)
	material.set_shader_parameter(&"normals", _normals)
	material.set_shader_parameter(&"num_cascades", cascades.size())
	var scales := PackedVector4Array()
	for c in cascades:
		scales.append(Vector4(1.0 / c.tile_length.x, 1.0 / c.tile_length.y, c.displacement_scale, c.normal_scale))
	material.set_shader_parameter(&"map_scales", scales)


func _apply_wind() -> void:
	var speed := sea_wind
	var from := wind_from
	if atmosphere:
		speed = maxf(speed, atmosphere.wind_speed)
		from = atmosphere.wind_direction
	var wind := Vector2(maxf(speed, 0.5), fposmod(from, 360.0))
	if absf(wind.x - _applied_wind.x) < 0.25 and absf(angle_difference(deg_to_rad(wind.y), deg_to_rad(_applied_wind.y))) < deg_to_rad(2.0):
		return
	_applied_wind = wind
	# waves travel downwind: bearing from + 180 (the spectrum's angle is a bearing in the UV east/north frame)
	var toward := fposmod(wind.y + 180.0 + direction_offset, 360.0)
	for i in cascades.size():
		cascades[i].wind_speed = wind.x * (cascade_wind[i] if i < cascade_wind.size() else 1.0)
		cascades[i].wind_direction = toward
	material.set_shader_parameter(&"sea_state", clampf((wind.x - 2.0) / 18.0, 0.0, 1.0))

