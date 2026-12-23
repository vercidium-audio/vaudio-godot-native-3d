# AI-created

extends "res://scenarios/lib/scenario.gd"

# A source's velocity shifts its pitch (doppler), both when set before playing and while playing. The pitch shift also changes how fast the sound plays through, so that's what is measured. Velocity is in world units per second, so this also checks the backend converts it using the world's meters_per_unit.

const SEED := 20261223

# As a fraction of the speed of sound
const SPEED := 0.5

const MEASURE_SECONDS := 1.0

# The backends report the playback time at their mixing granularity (~20 ms), and frames can be late
const RATE_TOLERANCE := 0.15

var source: Node
var original_doppler_scale: float

func _init() -> void:
	scene = REVERB_ROOM
	backend_smoke = true

func setup() -> void:
	original_doppler_scale = VA.get_value(root.world, "doppler_scale")
	VA.set_value(root.world, "doppler_scale", 1.0)

func run() -> void:
	source = spawn_source("Velocity", root.source.position, SEED, false, false)
	check(VA.is_in_inspector(source, "velocity"), "velocity isn't shown in the inspector")
	check(VA.get_value(source, "velocity") == DIM.planar(0, 0), "velocity doesn't default to zero")

	# World units per second
	var speed_of_sound: float = VA.get_value(root.world, "speed_of_sound") / VA.get_value(root.world, "meters_per_unit")
	var to_listener = (root.listener.global_position - source.global_position).normalized()

	VA.set_value(source, "velocity", to_listener * speed_of_sound * SPEED)
	check(VA.play(source), "play() returned false")
	check(await wait_playing(source, 15000), "the source never started playing")
	await check_rate(doppler_pitch(SPEED), "moving towards the listener, set before playing")

	VA.set_value(source, "velocity", -to_listener * speed_of_sound * SPEED)
	await check_rate(doppler_pitch(-SPEED), "moving away from the listener, set while playing")

	VA.set_value(root.world, "doppler_scale", 0.0)
	await check_rate(1.0, "moving away with doppler_scale 0")
	VA.set_value(root.world, "doppler_scale", 1.0)

	VA.set_value(source, "velocity", DIM.planar(0, 0))
	await check_rate(1.0, "stationary")

	# The listener moving away from the source. Both backends use the same formula for this
	VA.set_value(root.listener, "velocity", to_listener * speed_of_sound * SPEED)
	await check_rate(1.0 - SPEED, "listener moving away")

# The pitch for a source moving towards the listener at this fraction of the speed of sound. FMOD uses a linear approximation, which is close to the real thing at everyday speeds
func doppler_pitch(speed: float) -> float:
	return 1.0 + speed if VA.backend_name(root.world) == "FMOD" else 1.0 / (1.0 - speed)

func check_rate(expected: float, label: String) -> void:
	# Let the change reach the mixer first
	await step("speech %s" % label, 0.2)
	var start_time := VA.playback_time(source)
	var start_ticks := Time.get_ticks_usec()
	await step("speech %s" % label, MEASURE_SECONDS)
	var elapsed := (Time.get_ticks_usec() - start_ticks) / 1000000.0
	var rate := (VA.playback_time(source) - start_time) / elapsed
	print("[devproject] %s -> playback rate %.3f" % [label, rate])
	check(absf(rate - expected) <= expected * RATE_TOLERANCE, "%s: the playback rate is %.3f, expected %.3f" % [label, rate, expected])

func teardown() -> void:
	VA.set_value(root.listener, "velocity", DIM.planar(0, 0))
	VA.set_value(root.world, "doppler_scale", original_doppler_scale)
	if is_instance_valid(source):
		source.queue_free()
	await wait_raytraced(SETTLE_PASSES)
