// AI-created

#include "va_mesh_bvh_export_plugin.h"

#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "va_engine_util.h"
#include "va_mesh_bvh_cache.h"
#include "va_world.h"

using namespace godot;

namespace va_godot
{

// Custom materials may be in another scene, so every name except air counts as a material. Which one doesn't matter here
static std::optional<VAMaterialType> get_export_material(Node *node)
{
    if (!node->has_meta(MaterialMetaKey()))
        return std::nullopt;

    String name = node->get_meta(MaterialMetaKey());
    return name.to_lower() == "air" ? VAMaterialAir : VAMaterialBrick;
}

void VAMeshBVHExportPlugin::_export_begin(const PackedStringArray &features, bool is_debug, const String &path, uint32_t flags)
{
    exported_paths.clear();
    mesh_bvh_cache::delete_other_versions();
}

// Called for every scene on every export, including imported ones like .glb files
void VAMeshBVHExportPlugin::_export_file(const String &path, const String &type, const PackedStringArray &features)
{
    if (type != "PackedScene")
        return;

    // Skips the editor's cached copy, which may have unsaved changes
    Ref<PackedScene> scene = ResourceLoader::get_singleton()->load(path, "PackedScene", ResourceLoader::CACHE_MODE_IGNORE);
    if (scene.is_null())
    {
        VA_WARN(path, " couldn't be loaded, so its meshes will take longer to load in the exported game");
        return;
    }

    // Never added to the tree, so nothing in it starts running
    Node *root = scene->can_instantiate() ? scene->instantiate() : nullptr;
    if (!root)
    {
        VA_WARN(path, " couldn't be instantiated, so its meshes will take longer to load in the exported game");
        return;
    }

    visited_resources.clear();
    add_node(root, path, VAMaterialAir, false, PropagateMode::All);
    memdelete(root);
}

// Follows the same rules as VAWorld::add_primitive, except for the layer masks, as the VAWorld may be in another scene. Disabled collision shapes are included, since the game may enable them
void VAMeshBVHExportPlugin::add_node(Node *node, const String &scene_path, VAMaterialType material, bool use_flat_transmission, PropagateMode propagate_mode)
{
    if (VAWorld::resolve_material(node, get_export_material(node), material, use_flat_transmission, propagate_mode))
        add_mesh(node, scene_path);

    TypedArray<Node> children = node->get_children();
    for (int i = 0; i < children.size(); i++)
        add_node(Object::cast_to<Node>(children[i]), scene_path, material, use_flat_transmission, propagate_mode);
}

void VAMeshBVHExportPlugin::add_mesh(Node *node, const String &scene_path)
{
    VAWorld::TriangleReader reader = VAWorld::get_triangle_reader(node);

    if (!reader.read || !mesh_bvh_cache::can_cache(reader.resource) || visited_resources.has(reader.resource->get_instance_id()))
        return;

    visited_resources.insert(reader.resource->get_instance_id());

    VAVector min, max;
    std::vector<VAVector> vertices = reader.read(min, max);

    if (vertices.empty())
        return;

    String path = mesh_bvh_cache::get_path(vertices);

    if (exported_paths.has(path))
        return;

    PackedByteArray data;
    VAResult result = mesh_bvh_cache::read_or_build(path, vertices, min, max, data);
    if (result != VA_SUCCESS)
    {
        VA_WARN("Failed to prepare ", node->get_name(), " in ", scene_path, " for raytracing (VAResult=", VAResultToString(result), ")");
        return;
    }

    add_file(path, data, false);
    exported_paths.insert(path);
}

} // namespace va_godot
