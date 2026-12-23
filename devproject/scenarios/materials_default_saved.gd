# AI-created

extends "res://scenarios/lib/scenario.gd"

# A VADefaultMaterial must keep its values when its scene is saved and loaded. Godot doesn't save properties that equal the class default, and loading material_type resets the rest to that material's built-in values, so any dropped property is lost

const AIR := 0
const BRICK := 1

const PROPERTIES := ["absorption_lf", "absorption_hf", "scattering", "transmission_lf", "transmission_hf", "flat_transmission_lf", "flat_transmission_hf", "color"]

func run() -> void:
	# A new node's values are the most likely to match the class defaults
	var fresh := VA.create_node(root.world, "VADefaultMaterial")
	var fresh_values := values(fresh)
	fresh.free()

	check(fresh_values.absorption_lf >= 0.0 and fresh_values.transmission_lf > 0.0, "a new node has invalid values: %s" % fresh_values)

	for type in [AIR, BRICK]:
		var built_in := VA.create_node(root.world, "VADefaultMaterial")
		VA.set_value(built_in, "material_type", type)
		check_saved("material %d with built-in values" % type, built_in)

		var edited := VA.create_node(root.world, "VADefaultMaterial")
		VA.set_value(edited, "material_type", type)
		var built_in_values := values(edited)
		for property in PROPERTIES:
			VA.set_value(edited, property, fresh_values[property])

		# The inspector's revert button goes back to this material's values
		for property in PROPERTIES:
			var reverted: Variant = VA.revert_value(edited, property)
			check(reverted == built_in_values[property], "material %d's %s reverts to %s instead of %s" % [type, property, reverted, built_in_values[property]])

		check_saved("material %d with a new node's values" % type, edited)

# Saves and loads the node, then frees it
func check_saved(label: String, node: Node) -> void:
	var expected := values(node)
	var packed := PackedScene.new()
	packed.pack(node)
	node.free()

	var loaded := packed.instantiate()
	var actual := values(loaded)
	loaded.free()

	print("[devproject] %s -> saved %s, loaded %s" % [label, expected, actual])

	for property in expected:
		check(actual[property] == expected[property], "%s: %s was saved as %s but loaded as %s" % [label, property, expected[property], actual[property]])

func values(node: Node) -> Dictionary:
	var result := {"material_type": VA.get_value(node, "material_type")}
	for property in PROPERTIES:
		result[property] = VA.get_value(node, property)
	return result
