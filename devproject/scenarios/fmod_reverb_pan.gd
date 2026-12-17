# AI-created

extends "res://scenarios/lib/scenario.gd"

# A grouped reverb's FMOD PAN DSP must be in surround mode with the DISTRIBUTED 2D stereo mode, since the reverb's output is stereo on a stereo device and the default DISCRETE mode ignores the direction and extent. Turning the listener around swings the pan's direction by 180 degrees

# FMOD_DSP_PAN_MODE_TYPE and FMOD_DSP_PAN_2D_STEREO_MODE_TYPE values
const PAN_MODE_SURROUND := 2
const STEREO_MODE_DISTRIBUTED := 0

# The listener is inside the room the reverb comes from, so the hits surround it and the default thresholds give no pan. With these, the slight bias towards the source's side of the room gives full pan, like the Unreal reverb_pan test
const INNER_THRESHOLD := 0.0
const OUTER_THRESHOLD := 0.05

# Below this focus (1 - extent / 360) the direction barely matters
const MIN_FOCUS := 0.5

# Scattering differs between passes, so the turned direction is only roughly opposite
const DIRECTION_TOLERANCE := 30.0

var original := {}

func _init() -> void:
	scene = REVERB_ROOM
	requires_backends = ["fmod"]
	backend_smoke = true

func setup() -> void:
	original["rotation"] = root.listener.rotation
	for property in ["relative_reverb_inner_threshold", "relative_reverb_outer_threshold"]:
		original[property] = VA.get_value(root.listener, property)

	DIM.turn(root.listener, 0)
	VA.set_value(root.listener, "relative_reverb_inner_threshold", INNER_THRESHOLD)
	VA.set_value(root.listener, "relative_reverb_outer_threshold", OUTER_THRESHOLD)

	check(await wait_playing(root.source), "the source never started")
	check(await wait_until(func(): return VA.grouped_reverb_index(root.source) >= 0, 10000), "the source never joined a grouped reverb")
	check(await wait_until(func(): return pan().size() == 4, 10000), "the source's grouped reverb was never panned")

func run() -> void:
	await wait_raytraced(SETTLE_PASSES)
	var facing := pan()
	if facing.size() != 4:
		return

	check(int(facing[0]) == PAN_MODE_SURROUND, "the reverb's PAN DSP mode is %d, expected surround (%d)" % [int(facing[0]), PAN_MODE_SURROUND])
	check(int(facing[1]) == STEREO_MODE_DISTRIBUTED, "the reverb's PAN DSP 2D stereo mode is %d, expected distributed (%d), so the direction is ignored for stereo reverb" % [int(facing[1]), STEREO_MODE_DISTRIBUTED])
	check(focus(facing) >= MIN_FOCUS, "the reverb pan extent %.1f is too wide to point anywhere" % facing[3])
	print("[devproject] facing forward -> reverb pan direction %.1f, extent %.1f" % [facing[2], facing[3]])
	await step("grouped reverb coming from the source's side of the room", 1.0)

	DIM.turn(root.listener, 2)
	await wait_raytraced(SETTLE_PASSES)
	var turned := pan()
	check(turned.size() == 4, "the reverb lost its pan after the listener turned")
	if turned.size() != 4:
		return

	print("[devproject] turned around -> reverb pan direction %.1f, extent %.1f" % [turned[2], turned[3]])
	await step("listener turned around - the reverb should come from the other side", 1.0)

	var swing := rad_to_deg(absf(angle_difference(deg_to_rad(facing[2]), deg_to_rad(turned[2]))))
	check(absf(swing - 180.0) <= DIRECTION_TOLERANCE, "turning the listener around moved the reverb pan from %.1f to %.1f degrees, expected about 180 degrees apart" % [facing[2], turned[2]])

func pan() -> Array:
	return VA.voice_reverb_pan(root.world, root.source)

func focus(params: Array) -> float:
	return 1.0 - params[3] / 360.0

func teardown() -> void:
	root.listener.rotation = original["rotation"]
	for property in ["relative_reverb_inner_threshold", "relative_reverb_outer_threshold"]:
		VA.set_value(root.listener, property, original[property])
	await wait_raytraced()
