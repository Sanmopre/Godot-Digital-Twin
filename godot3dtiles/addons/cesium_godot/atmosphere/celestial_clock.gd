@tool
class_name CelestialClock
extends Node
## Simulation time (UTC) for the sun, moon and stars.
##
## The instant is kept as Unix seconds in a 64-bit float (sub-millisecond precision).
## Command-line options (after `--`) when `read_command_line` is on:
##   --time=2026-06-21T20:30:00   (UTC; a trailing Z is accepted)
##   --time-scale=600              (simulated seconds per real second)

signal time_changed(unix_time: float)

## Start time, ISO 8601 in UTC (for example 2026-06-21T12:00:00). Empty = the system clock.
@export var start_utc := "":
	set(value):
		start_utc = value
		_reset_time()
## Simulated seconds per real second (1 = real time, 3600 = one hour per second).
@export var time_scale := 1.0
@export var paused := false
## Parse --time= and --time-scale= from the command line on _ready.
@export var read_command_line := false

## Current instant in Unix seconds (UTC).
var unix_time := 0.0


func _init() -> void:
	_reset_time()


func _ready() -> void:
	add_to_group(&"celestial_clock")
	if read_command_line and not Engine.is_editor_hint():
		for arg in OS.get_cmdline_user_args():
			if arg.begins_with("--time="):
				start_utc = arg.trim_prefix("--time=")
			elif arg.begins_with("--time-scale="):
				time_scale = arg.trim_prefix("--time-scale=").to_float()
	_reset_time()


func _process(delta: float) -> void:
	if paused or Engine.is_editor_hint():
		return
	unix_time += delta * time_scale
	time_changed.emit(unix_time)


func get_julian_date() -> float:
	return Astronomy.julian_date_from_unix(unix_time)


## Sets the time from an ISO 8601 UTC string. Returns false if it can't be parsed.
func set_utc(iso: String) -> bool:
	var text := iso.strip_edges().trim_suffix("Z").trim_suffix("z")
	if text.is_empty():
		return false
	var parsed := Time.get_unix_time_from_datetime_string(text)
	if parsed == 0 and not text.begins_with("1970-01-01"):
		push_error("CelestialClock: cannot parse time '%s' (expected 2026-06-21T12:00:00)" % iso)
		return false
	unix_time = float(parsed)
	time_changed.emit(unix_time)
	return true


func add_hours(hours: float) -> void:
	unix_time += hours * 3600.0
	time_changed.emit(unix_time)


func get_utc_string() -> String:
	return Time.get_datetime_string_from_unix_time(int(floor(unix_time))) + "Z"


func _reset_time() -> void:
	if start_utc.strip_edges().is_empty() or not set_utc(start_utc):
		unix_time = Time.get_unix_time_from_system()
