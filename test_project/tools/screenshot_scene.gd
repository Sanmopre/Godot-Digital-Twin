extends SceneTree
## Opens any scene, waits, saves a screenshot and quits. Needs a window (no --headless).
##
##   godot --path test_project --script res://tools/screenshot_scene.gd -- --scene=res://scenes/local_tileset.tscn --out=user://shot.png --after=10

var _scene_path := "res://scenes/local_tileset.tscn"
var _out := "user://scene_shot.png"
var _after := 10.0
var _elapsed := 0.0
var _done := false


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--scene="):
			_scene_path = arg.trim_prefix("--scene=")
		elif arg.begins_with("--out="):
			_out = arg.trim_prefix("--out=")
		elif arg.begins_with("--after="):
			_after = arg.trim_prefix("--after=").to_float()
	var packed: PackedScene = load(_scene_path)
	if packed == null:
		push_error("Cannot load " + _scene_path)
		quit(1)
		return
	root.add_child(packed.instantiate())


func _process(delta: float) -> bool:
	_elapsed += delta
	if not _done and _elapsed >= _after:
		_done = true
		_save()
	return false


func _save() -> void:
	await RenderingServer.frame_post_draw
	var path := ProjectSettings.globalize_path(_out)
	var err := root.get_texture().get_image().save_png(path)
	print("[screenshot] ", path, " -> ", error_string(err))
	quit(0 if err == OK else 1)
