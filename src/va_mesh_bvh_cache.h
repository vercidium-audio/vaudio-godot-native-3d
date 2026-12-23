// AI-created

#pragma once

#include <string>
#include <vector>

#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/string.hpp>

extern "C"
{
#include <vaudio.h>

// TEMP: vaudio.h 1.12.1 doesn't declare these, but the local 1.12.2 build of the library exports them. Delete this block once thirdparty/vaudio/include has 1.12.2's header
#if VA_VERSION_MAJOR == 1 && (VA_VERSION_MINOR < 12 || (VA_VERSION_MINOR == 12 && VA_VERSION_PATCH < 2))
typedef struct VAMeshBVHData
{
    void *data;
    int size;
} VAMeshBVHData;

EXPORT_API VAResult vaMeshCreateBVHData(const VAVector *vertices, int vertexCount, VAMeshBVHData *outData);
EXPORT_API VAResult vaMeshFreeBVHData(VAMeshBVHData *data);
EXPORT_API VAResult vaMeshSetBVHData(VAMesh *mesh, const void *data, int size);
#endif
}

// Saves each mesh's BVH data in the project's .godot folder, so it's only built the first time a mesh is played from the editor. Only call these from the main thread, unless noted
namespace va_godot::mesh_bvh_cache
{

// The res:// path of the file for these vertices. They're hashed, so an edited mesh can never use its old data
godot::String get_path(const std::vector<VAVector> &vertices);

// Meshes made at runtime have no path, and saving one that's regenerated every frame would fill the disk
bool can_cache(const godot::Ref<godot::Resource> &resource);

// Must be called before the mesh is added to a world
void apply(const godot::Ref<godot::Resource> &resource, ::VAMesh *mesh, std::vector<VAVector> vertices);

// For exports. path is from get_path. Builds and saves the data on this thread if it isn't saved yet
VAResult read_or_build(const godot::String &path, const std::vector<VAVector> &vertices, VAVector min, VAVector max, godot::PackedByteArray &out_data);

// Data saved by other SDK versions is never read again
void delete_other_versions();

// The worker thread can't log, so VAWorld does it on the main thread
void log_save_error();

// Drops the queue and waits for the worker thread to finish its current mesh. Must be called before this library is unloaded
void stop();

int get_hit_count();
int get_build_count();
int get_pending_count();

} // namespace va_godot::mesh_bvh_cache
