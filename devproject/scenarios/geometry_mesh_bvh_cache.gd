# AI-created

extends "res://scenarios/lib/scenario.gd"

# When a game played from the editor loads a mesh for the first time, the plugin saves its BVH data to .godot in the background, and later loads of the same mesh use the saved file. Checks that for each kind of mesh, and that edited, damaged and runtime-made meshes never use or save the wrong data

const CACHE_DIR := "res://.godot/vaudio/bvh"

var partition: Node3D

# Makes this run's vertices unique, so files left behind by an interrupted run can't turn a miss into a hit
var salt := 0.0

var existing_files: PackedStringArray

func _init() -> void:
	scene = REVERB_ROOM
	timeout_seconds = 300.0

func setup() -> void:
	salt = randf_range(0.001, 0.02)
	await wait_raytraced_by_listener(root.source)
	# The room's own meshes are cached too, so let them finish first
	await wait_saved()
	existing_files = cache_files()

func run() -> void:
	if not OS.has_feature("editor"):
		skip("exported games can't write to the cache")
		return

	await check_kind("box mesh", make_box, add_mesh_instance)
	await check_kind("csg mesh", make_box, add_csg_mesh)
	await check_kind("convex polygon", make_convex, add_collider)
	await check_kind("concave polygon", make_concave, add_collider)
	await check_kind("height map", make_height_map, add_collider)
	await check_shared_mesh()
	await check_runtime_mesh()
	await check_tiny_mesh()

# make(sealed) returns a new resource that either seals the room or leaves a narrow column, and add(resource) puts it in the scene
func check_kind(kind: String, make: Callable, add: Callable) -> void:
	var path := "res://bvh_cache_test_%s.res" % kind.replace(" ", "_")

	var before := counts()
	var files_before := cache_files()
	var first := await load_partition(kind, "first load", path, make.call(true), add)
	check_counts(kind, "first load", before, 0, 1)
	var file := new_file(kind, files_before)
	if file.is_empty():
		remove_partition()
		return
	var data := FileAccess.get_file_as_bytes(file)
	remove_partition()

	# A new resource with the same path and vertices, like loading the level again
	before = counts()
	var second := await load_partition(kind, "second load", path, make.call(true), add)
	check_counts(kind, "second load", before, 1, 0)
	check_same_muffling(kind, "second load", first, second)
	remove_partition()

	# Cut short, like a disk that filled up
	write_file(file, data.slice(0, data.size() - 4))
	before = counts()
	var damaged := await load_partition(kind, "damaged file", path, make.call(true), add)
	check_counts(kind, "damaged file", before, 0, 1)
	check_same_muffling(kind, "damaged file", first, damaged)
	check(FileAccess.get_file_as_bytes(file) == data, "%s: the damaged file wasn't replaced" % kind)
	remove_partition()

	# Edited while the game is running, then removed and added again. Neither can touch the cache, or a mesh that's edited every frame would fill the disk
	var edited: Resource = make.call(true)
	await load_partition(kind, "before the edit", path, edited, add)
	before = counts()
	files_before = cache_files()
	narrow(edited)
	var narrowed := await measure_muffling("%s edited" % kind, "%s narrowed to a column - expect clear speech" % kind)
	remove_partition()
	add.call(edited)
	await wait_saved()
	check_counts(kind, "edited in game", before, 0, 0)
	check(narrowed.x > first.x + 0.1, "%s: muffling LF %.4f after the edit isn't clearly above the sealed %.4f" % [kind, narrowed.x, first.x])
	remove_partition()

	# Edited between runs, so the path is the same but the vertices aren't
	before = counts()
	var changed := await load_partition(kind, "edited between runs", path, make.call(false), add)
	check_counts(kind, "edited between runs", before, 0, 1)
	check_same_muffling(kind, "edited between runs", narrowed, changed)
	new_file(kind, files_before)
	remove_partition()
	delete_new_files()

# Every node using the same resource shares one mesh, so it's only looked up once
func check_shared_mesh() -> void:
	var before := counts()
	var mesh := make_box(true)
	mesh.take_over_path("res://bvh_cache_test_shared.res")
	add_mesh_instance(mesh)
	var mesh_instance := partition
	add_csg_mesh(mesh)
	await wait_saved()
	check_counts("shared mesh", "CSGMesh3D and MeshInstance3D", before, 0, 1)
	mesh_instance.free()
	remove_partition()
	delete_new_files()

func check_runtime_mesh() -> void:
	var before := counts()
	await load_partition("runtime mesh", "first load", "", make_box(true), add_mesh_instance)
	remove_partition()
	await load_partition("runtime mesh", "second load", "", make_box(true), add_mesh_instance)
	check_counts("runtime mesh", "both loads", before, 0, 0)
	remove_partition()

func check_tiny_mesh() -> void:
	var before := counts()
	var files_before := cache_files()
	var triangle := ConcavePolygonShape3D.new()
	triangle.set_faces([Vector3.ZERO, Vector3(salt, 0, 0), Vector3(0, salt, 0)])
	triangle.take_over_path("res://bvh_cache_test_tiny.res")
	add_collider(triangle)
	await wait_saved()
	check_counts("tiny mesh", "first load", before, 0, 1)
	new_file("tiny mesh", files_before)
	remove_partition()

func load_partition(kind: String, label: String, path: String, resource: Resource, add: Callable) -> Vector2:
	if not path.is_empty():
		resource.take_over_path(path)
	add.call(resource)
	var muffling := await measure_muffling("%s %s" % [kind, label], "%s sealing the room, unless edited - %s" % [kind, label])
	await wait_saved()
	return muffling

func remove_partition() -> void:
	partition.free()
	partition = null

func box_size(sealed: bool) -> Vector3:
	return (DIM.SEALING_SIZE if sealed else DIM.NARROW_SIZE) + Vector3(salt, 0, 0)

func make_box(sealed: bool) -> BoxMesh:
	var mesh := BoxMesh.new()
	mesh.size = box_size(sealed)
	return mesh

func make_convex(sealed: bool) -> ConvexPolygonShape3D:
	var shape := ConvexPolygonShape3D.new()
	shape.points = DIM.box_points(box_size(sealed))
	return shape

func make_concave(sealed: bool) -> ConcavePolygonShape3D:
	var shape := ConcavePolygonShape3D.new()
	shape.set_faces(DIM.box_faces(box_size(sealed)))
	return shape

# Two 7 m tall ridges with a valley between them, 9 m or 1 m long. Points are 1 m apart
func make_height_map(sealed: bool) -> HeightMapShape3D:
	var shape := HeightMapShape3D.new()
	shape.map_width = 5
	shape.map_depth = 10 if sealed else 2
	var heights := PackedFloat32Array()
	for z in shape.map_depth:
		heights.append_array([-3.5, 3.5 + salt, -3.5, 3.5 + salt, -3.5])
	shape.map_data = heights
	return shape

func narrow(resource: Resource) -> void:
	if resource is BoxMesh:
		resource.size = box_size(false)
	elif resource is ConvexPolygonShape3D:
		resource.points = DIM.box_points(box_size(false))
	elif resource is ConcavePolygonShape3D:
		resource.set_faces(DIM.box_faces(box_size(false)))
	elif resource is HeightMapShape3D:
		resource.map_depth = 2

func add_mesh_instance(mesh: Mesh) -> void:
	partition = DIM.add_reverb_room_mesh_partition(root, mesh, "brick")

func add_csg_mesh(mesh: Mesh) -> void:
	partition = DIM.add_reverb_room_csg_mesh_partition(root, mesh, "brick")

func add_collider(shape: Shape3D) -> void:
	partition = DIM.add_reverb_room_shape_partition(root, shape, "brick")

func counts() -> Vector2i:
	return Vector2i(VA.mesh_bvh_cache_hits(root.world), VA.mesh_bvh_cache_builds(root.world))

func check_counts(kind: String, label: String, before: Vector2i, hits: int, builds: int) -> void:
	var change := counts() - before
	check(change == Vector2i(hits, builds), "%s, %s: %d cache hit(s) and %d build(s), expected %d and %d" % [kind, label, change.x, change.y, hits, builds])

func check_same_muffling(kind: String, label: String, expected: Vector2, actual: Vector2) -> void:
	check(absf(actual.x - expected.x) < 0.02 and absf(actual.y - expected.y) < 0.02, "%s, %s: muffling %s, expected %s" % [kind, label, actual, expected])

func wait_saved() -> void:
	check(await wait_until(func(): return VA.mesh_bvh_cache_pending(root.world) == 0, 10000), "the cache didn't finish saving")

# The one file added since files_before, or empty
func new_file(kind: String, files_before: PackedStringArray) -> String:
	var added := Array(cache_files()).filter(func(file): return not files_before.has(file))
	check(added.size() == 1, "%s: %d new cache file(s), expected 1: %s" % [kind, added.size(), added])
	return "" if added.is_empty() else added[0]

# Also keeps kinds with the same vertices (box mesh and csg mesh) from using each other's files
func delete_new_files() -> void:
	for file in cache_files():
		if not existing_files.has(file):
			DirAccess.remove_absolute(file)

func write_file(path: String, data: PackedByteArray) -> void:
	var file := FileAccess.open(path, FileAccess.WRITE)
	file.store_buffer(data)
	file.close()

# Every file in the cache, in a folder per SDK version
func cache_files() -> PackedStringArray:
	var files := PackedStringArray()
	if not DirAccess.dir_exists_absolute(CACHE_DIR):
		return files
	for version in DirAccess.get_directories_at(CACHE_DIR):
		for file in DirAccess.get_files_at("%s/%s" % [CACHE_DIR, version]):
			files.append("%s/%s/%s" % [CACHE_DIR, version, file])
	return files

func teardown() -> void:
	if partition != null:
		remove_partition()
	await wait_saved()
	delete_new_files()
	await wait_raytraced()
