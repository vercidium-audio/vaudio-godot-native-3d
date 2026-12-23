# AI-created

extends "res://scenarios/lib/scenario.gd"

# Exporting saves the BVH data of every raytraced mesh in the exported scenes, so exported games never build it. Adds each kind of mesh from a saved scene and checks that it used the saved data. When played from the editor, the scene is loaded once beforehand to save the data

const SCENE := "res://scenarios/scenes/mesh_bvh_export.tscn"

# Its mesh has no material in the saved scene, so the export leaves it out
const NO_MATERIAL_SCENE := "res://scenarios/scenes/mesh_bvh_export_no_material.tscn"

func _init() -> void:
	scene = REVERB_ROOM

func setup() -> void:
	await wait_raytraced_by_listener(root.source)

func run() -> void:
	var exported := not OS.has_feature("editor")

	if not exported:
		await load_scene()
		check(await wait_until(func(): return VA.mesh_bvh_cache_pending(root.world) == 0, 10000), "the cache didn't finish saving")

	var missed := await load_scene()
	check(missed.is_empty(), "these meshes didn't use saved BVH data: %s" % ", ".join(missed))

	if exported:
		await check_left_out_mesh()

# Adds the scene's children one at a time, so a mesh without saved data can be named. Each child has one raytraced mesh. Returns the names of those that missed
func load_scene() -> PackedStringArray:
	var missed := PackedStringArray()
	var parent: Node3D = load(SCENE).instantiate()
	var children := parent.get_children()
	for child in children:
		child.owner = null
		parent.remove_child(child)
	root.add_child(parent)

	for child in children:
		if child is CSGMesh3D and not VA.SUPPORTS_CSG_MESH:
			child.free()
			continue

		var before := VA.mesh_bvh_cache_hits(root.world)
		parent.add_child(child)
		var hits := VA.mesh_bvh_cache_hits(root.world) - before
		if hits != 1:
			missed.append("%s (%d hits)" % [child.name, hits])

	await wait_raytraced()
	parent.free()
	await wait_raytraced()
	return missed

# The one warning must be for this mesh, so this also checks that nothing in the exported scene logged it
func check_left_out_mesh() -> void:
	expect_warning("wasn't prepared for raytracing", 1)
	expect_warning(NO_MATERIAL_SCENE, 1)

	var before := VA.mesh_bvh_cache_hits(root.world)
	var mesh_instance: Node3D = load(NO_MATERIAL_SCENE).instantiate()
	mesh_instance.set_meta(DIM.MATERIAL_META, "brick")
	root.add_child(mesh_instance)
	await wait_raytraced()
	check(VA.mesh_bvh_cache_hits(root.world) == before, "a mesh with no material in its saved scene used saved BVH data, expected the export to leave it out")
	mesh_instance.free()
