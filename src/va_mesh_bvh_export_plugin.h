// AI-created

#pragma once

#include <godot_cpp/classes/editor_export_plugin.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/templates/hash_set.hpp>

extern "C"
{
#include <vaudio.h>
}

using namespace godot;

namespace va_godot
{

enum class PropagateMode;

// Exports the BVH data of every raytraced mesh in the exported scenes, so the exported game doesn't have to build it
class VAMeshBVHExportPlugin : public EditorExportPlugin
{
    GDCLASS(VAMeshBVHExportPlugin, EditorExportPlugin);

private:
    // Each file is only added once per export
    HashSet<String> exported_paths;

    // Instance ids of the meshes and shapes already read in the current scene
    HashSet<uint64_t> visited_resources;

    void add_node(Node *node, const String &scene_path, VAMaterialType material, bool use_flat_transmission, PropagateMode propagate_mode);
    void add_mesh(Node *node, const String &scene_path);

protected:
    static void _bind_methods() {}

public:
    String _get_name() const override
    {
        return "VAMeshBVHExportPlugin";
    }

    void _export_begin(const PackedStringArray &features, bool is_debug, const String &path, uint32_t flags) override;
    void _export_file(const String &path, const String &type, const PackedStringArray &features) override;
};

} // namespace va_godot
