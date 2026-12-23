# AI-created

extends "res://scenarios/lib/scenario.gd"

# Hiding a node or disabling its processing leaves its primitive in place, since invisible occluders are common. A disabled collision shape is left out of the simulation, but Godot has no signal for it changing, so toggling it at runtime only applies once the shape is re-added or sync_primitive is called

var partition: Node

func _init() -> void:
	scene = REVERB_ROOM

func setup() -> void:
	await wait_raytraced_by_listener(root.source)

func set_colliders(property: String, value: bool) -> void:
	for collider in DIM.colliders(partition):
		collider.set(property, value)

func run() -> void:
	partition = DIM.add_reverb_room_partition(root, "brick")
	var shown := await measure_muffling("visual wall", "brick wall - expect muffled speech")
	partition.visible = false
	var hidden := await measure_muffling("visual wall hidden", "wall hidden - expect it to stay muffled")
	partition.visible = true
	partition.process_mode = Node.PROCESS_MODE_DISABLED
	var unprocessed := await measure_muffling("visual wall process_mode disabled", "wall's processing disabled - expect it to stay muffled")
	partition.queue_free()

	partition = DIM.add_reverb_room_body_partition(root, "brick", 1)
	var enabled := await measure_muffling("body wall", "static body wall - expect muffled speech")
	set_colliders("visible", false)
	VA.sync_primitive(root.world, partition)
	var collider_hidden := await measure_muffling("body wall collider hidden", "wall's collision shape hidden - expect it to stay muffled")
	set_colliders("visible", true)
	set_colliders("disabled", true)
	var unsynced := await measure_muffling("body wall collider disabled", "wall's collision shape disabled without a sync - expect it to stay muffled")
	VA.sync_primitive(root.world, partition)
	var disabled := await measure_muffling("body wall collider disabled and synced", "disabled collision shape synced - expect clear speech")
	set_colliders("disabled", false)
	VA.sync_primitive(root.world, partition)
	var reenabled := await measure_muffling("body wall collider enabled and synced", "collision shape enabled again - expect muffled speech")
	root.remove_child(partition)
	set_colliders("disabled", true)
	root.add_child(partition)
	var added_disabled := await measure_muffling("body wall added disabled", "wall added with its collision shape already disabled - expect clear speech")
	partition.queue_free()
	partition = null
	var open := await measure_muffling("no wall", "no wall - expect clear speech")

	check(shown.y < open.y * 0.5, "muffling HF %.4f with the brick wall isn't below half the open room's %.4f, so the hide/process checks prove nothing" % [shown.y, open.y])
	check(enabled.y < open.y * 0.5, "muffling HF %.4f with the static body wall isn't below half the open room's %.4f, so the disabled checks prove nothing" % [enabled.y, open.y])
	check(absf(hidden.y - shown.y) < 0.02, "hiding the wall changed muffling HF from %.4f to %.4f" % [shown.y, hidden.y])
	check(absf(unprocessed.y - shown.y) < 0.02, "disabling the wall's processing changed muffling HF from %.4f to %.4f" % [shown.y, unprocessed.y])
	check(absf(collider_hidden.y - enabled.y) < 0.02, "hiding the wall's collision shape changed muffling HF from %.4f to %.4f" % [enabled.y, collider_hidden.y])
	check(absf(unsynced.y - enabled.y) < 0.02, "disabling the wall's collision shape without a sync changed muffling HF from %.4f to %.4f" % [enabled.y, unsynced.y])
	check(absf(disabled.y - open.y) < 0.02, "muffling HF %.4f after syncing the disabled collision shape doesn't match the open room's %.4f" % [disabled.y, open.y])
	check(absf(reenabled.y - enabled.y) < 0.02, "muffling HF %.4f after enabling the collision shape again doesn't match the original %.4f" % [reenabled.y, enabled.y])
	check(absf(added_disabled.y - open.y) < 0.02, "muffling HF %.4f with a wall added disabled doesn't match the open room's %.4f" % [added_disabled.y, open.y])

func teardown() -> void:
	if partition:
		partition.queue_free()
	await wait_raytraced()
