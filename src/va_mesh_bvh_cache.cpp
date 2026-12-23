// AI-created

#include "va_mesh_bvh_cache.h"

#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/hashing_context.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>

#include "va_engine_util.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#ifdef __APPLE__
#include <pthread.h>
#else
#include <sys/resource.h>
#endif
#endif

using namespace godot;

namespace va_godot::mesh_bvh_cache
{

static constexpr const char *ROOT_FOLDER = "res://.godot/vaudio/bvh";

struct Job
{
    std::string file_path;
    std::vector<VAVector> vertices;
};

// Only standard types here, as Godot types can't be destroyed after Godot has unloaded this library
static std::mutex worker_mutex;
static std::deque<Job> jobs;
static std::unordered_set<std::string> pending_paths;
static bool worker_running = false;
static std::string save_error;
static int build_count = 0;

// Only used on the main thread
static std::thread worker;
static int hit_count = 0;

// Exported games stream the same meshes in and out, so only warn about each one once
static std::unordered_set<std::string> warned_meshes;

static std::string to_utf8(const String &string)
{
    CharString utf8 = string.utf8();
    return std::string(utf8.get_data(), utf8.length());
}

// Data from another SDK version may be in a different format, so each version has its own folder
static String get_version_folder()
{
    int major, minor, patch;
    vaGetVersion(&major, &minor, &patch);
    return String::num_int64(major) + "." + String::num_int64(minor) + "." + String::num_int64(patch);
}

String get_path(const std::vector<VAVector> &vertices)
{
    PackedByteArray bytes;
    bytes.resize(vertices.size() * sizeof(VAVector));
    std::memcpy(bytes.ptrw(), vertices.data(), bytes.size());

    Ref<HashingContext> hash;
    hash.instantiate();
    hash->start(HashingContext::HASH_MD5);
    hash->update(bytes);

    return String(ROOT_FOLDER) + "/" + get_version_folder() + "/" + hash->finish().hex_encode() + ".bvh";
}

bool can_cache(const Ref<Resource> &resource)
{
    return !resource->get_path().is_empty();
}

static std::string to_file_path(const String &path)
{
    return to_utf8(ProjectSettings::get_singleton()->globalize_path(path));
}

// Gives the mesh its saved data. If this fails the mesh is still valid, and the file is missing or should be replaced
static bool try_read(const String &path, ::VAMesh *mesh, PackedByteArray &out_data)
{
    if (!FileAccess::file_exists(path))
        return false;

    out_data = FileAccess::get_file_as_bytes(path);
    return vaMeshSetBVHData(mesh, out_data.ptr(), (int)out_data.size()) == VA_SUCCESS;
}

// file_path is absolute and UTF-8. Never calls into Godot, so it can be called from any thread. Returns an error message, or empty if it was saved
static std::string write_file(const std::string &file_path, const void *data, int size)
{
    std::filesystem::path path = std::filesystem::u8path(file_path);
    std::string error_prefix = "Failed to save mesh data to " + file_path + ": ";
    std::error_code error;

    std::filesystem::create_directories(path.parent_path(), error);
    if (error)
        return error_prefix + "couldn't create its folder (error " + std::to_string(error.value()) + ")";

    // Renamed into place once it's complete, so quitting halfway can't leave a partial file. The process ID keeps two games from writing to the same temp file
#ifdef _WIN32
    unsigned long process_id = GetCurrentProcessId();
#else
    long process_id = getpid();
#endif
    std::filesystem::path temp_path = path;
    temp_path += "." + std::to_string(process_id) + ".tmp";

    std::ofstream file(temp_path, std::ios::binary | std::ios::trunc);
    file.write(static_cast<const char *>(data), size);
    file.close();

    std::error_code ignored;

    if (!file)
    {
        std::filesystem::remove(temp_path, ignored);
        return error_prefix + "couldn't write the file";
    }

    std::filesystem::rename(temp_path, path, error);
    if (error)
    {
        std::filesystem::remove(temp_path, ignored);
        return error_prefix + "couldn't rename the temp file (error " + std::to_string(error.value()) + ")";
    }

    return "";
}

VAResult read_or_build(const String &path, const std::vector<VAVector> &vertices, VAVector min, VAVector max, PackedByteArray &out_data)
{
    // Only used to check the saved data
    ::VAMesh *mesh = nullptr;
    VAResult mesh_result = vaMeshCreate(vertices.data(), (int)vertices.size(), min, max, &mesh);
    if (mesh_result != VA_SUCCESS)
        return mesh_result;

    bool was_read = try_read(path, mesh, out_data);
    vaMeshDestroy(mesh);

    if (was_read)
        return VA_SUCCESS;

    VAMeshBVHData data = {};
    VAResult build_result = vaMeshCreateBVHData(vertices.data(), (int)vertices.size(), &data);
    if (build_result != VA_SUCCESS)
        return build_result;

    out_data.resize(data.size);
    std::memcpy(out_data.ptrw(), data.data, data.size);
    vaMeshFreeBVHData(&data);

    // It can still be exported if this fails
    std::string error = write_file(to_file_path(path), out_data.ptr(), (int)out_data.size());
    if (!error.empty())
        VA_WARN(String::utf8(error.c_str()));

    return VA_SUCCESS;
}

void delete_other_versions()
{
    if (!DirAccess::dir_exists_absolute(ROOT_FOLDER))
        return;

    for (const String &version : DirAccess::get_directories_at(ROOT_FOLDER))
    {
        if (version == get_version_folder())
            continue;

        std::string folder = to_file_path(String(ROOT_FOLDER) + "/" + version);
        std::error_code error;
        std::filesystem::remove_all(std::filesystem::u8path(folder), error);

        if (error)
            VA_WARN("Failed to delete old mesh data in ", String::utf8(folder.c_str()), " (error ", error.value(), ")");
    }
}

static void lower_thread_priority()
{
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#else
    // On Linux this only affects the calling thread
    setpriority(PRIO_PROCESS, 0, 19);
#endif
}

static std::string build_and_save(const Job &job)
{
    VAMeshBVHData data = {};
    VAResult result = vaMeshCreateBVHData(job.vertices.data(), (int)job.vertices.size(), &data);
    if (result != VA_SUCCESS)
        return "Failed to build mesh data for " + job.file_path + " (error " + std::to_string((int)result) + ")";

    std::string error = write_file(job.file_path, data.data, data.size);
    vaMeshFreeBVHData(&data);
    return error;
}

// Never calls into Godot, which may already be shutting down
static void work()
{
    lower_thread_priority();

    while (true)
    {
        Job job;

        {
            std::lock_guard<std::mutex> lock(worker_mutex);

            if (jobs.empty())
            {
                worker_running = false;
                return;
            }

            job = std::move(jobs.front());
            jobs.pop_front();
        }

        std::string error = build_and_save(job);

        std::lock_guard<std::mutex> lock(worker_mutex);

        if (error.empty())
            build_count++;
        else
            save_error = error;

        pending_paths.erase(job.file_path);
    }
}

static void save(const std::string &file_path, std::vector<VAVector> vertices)
{
    {
        std::lock_guard<std::mutex> lock(worker_mutex);

        if (!pending_paths.insert(file_path).second)
            return;

        jobs.push_back({ file_path, std::move(vertices) });

        if (worker_running)
            return;

        worker_running = true;
    }

    // The last worker has run out of jobs, but it still has to be joined
    if (worker.joinable())
        worker.join();

    worker = std::thread(work);
}

void apply(const Ref<Resource> &resource, ::VAMesh *mesh, std::vector<VAVector> vertices)
{
    if (!can_cache(resource))
        return;

    String path = get_path(vertices);
    PackedByteArray data;

    if (try_read(path, mesh, data))
    {
        hit_count++;
        return;
    }

    if (OS::get_singleton()->has_feature("editor"))
        save(to_file_path(path), std::move(vertices));
    else if (warned_meshes.insert(to_utf8(resource->get_path())).second)
        VA_WARN(resource->get_class(), " ", resource->get_path(), " wasn't prepared for raytracing when this game was exported, so it will take longer to load");
}

void log_save_error()
{
    std::string error;

    {
        std::lock_guard<std::mutex> lock(worker_mutex);
        error.swap(save_error);
    }

    if (!error.empty())
        VA_WARN(String::utf8(error.c_str()));
}

void stop()
{
    {
        std::lock_guard<std::mutex> lock(worker_mutex);
        jobs.clear();
    }

    if (worker.joinable())
        worker.join();

    // The library may be initialised again without being unloaded first
    pending_paths.clear();
}

int get_hit_count()
{
    return hit_count;
}

int get_build_count()
{
    std::lock_guard<std::mutex> lock(worker_mutex);
    return build_count;
}

int get_pending_count()
{
    std::lock_guard<std::mutex> lock(worker_mutex);
    return (int)pending_paths.size();
}

} // namespace va_godot::mesh_bvh_cache
