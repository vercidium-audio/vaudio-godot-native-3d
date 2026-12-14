# AI-created

# Optional linux_toolchain=<dir> option: builds the Linux plugin with a clang + old-glibc sysroot toolchain instead of the host compiler, so the plugin loads on older distros, and lets an x86_64 host cross-build arm64.
# <dir> holds a sysroot per target triple (x86_64-*-linux-*, aarch64-*-linux-*), and the x86_64 one's bin/ has clang, clang++, ld.lld and llvm-ar (e.g. Unreal Engine's rockylinux8 toolchain).
# Called before godot-cpp's SConstruct, since godot-cpp imports the env it should use. Returns a function to call on godot-cpp's env afterwards.
import os
import platform as host
import sys
import SCons.Errors

toolchain = ARGUMENTS.pop("linux_toolchain", "")


def use_host_compilers(env):
    pass


def find_triple_dir(root, cpu):
    dirs = [d for d in sorted(os.listdir(root)) if d.startswith(cpu + "-") and "-linux-" in d and os.path.isdir(os.path.join(root, d))]
    if len(dirs) != 1:
        raise SCons.Errors.UserError("linux_toolchain: expected one {}-*-linux-* folder in {}, found {}".format(cpu, root, dirs or "none"))
    return dirs[0]


if not toolchain:
    Return("use_host_compilers")

target_platform = ARGUMENTS.get("platform", "linux" if sys.platform.startswith("linux") else sys.platform)
if target_platform != "linux":
    raise SCons.Errors.UserError("linux_toolchain only applies to platform=linux, not " + target_platform)

host_arch = {"x86_64": "x86_64", "amd64": "x86_64", "aarch64": "arm64", "arm64": "arm64"}.get(host.machine().lower(), host.machine())
arch = ARGUMENTS.get("arch", host_arch)
cpu = {"x86_64": "x86_64", "arm64": "aarch64"}.get(arch)
if cpu is None:
    raise SCons.Errors.UserError("linux_toolchain supports arch=x86_64 and arch=arm64, not " + arch)

root = os.path.join(GetLaunchDir(), os.path.expanduser(toolchain))
triple = find_triple_dir(root, cpu)
sysroot = os.path.join(root, triple)
bin_dir = os.path.join(root, find_triple_dir(root, "x86_64"), "bin")
for tool in ["clang", "clang++", "ld.lld", "llvm-ar"]:
    if not os.path.isfile(os.path.join(bin_dir, tool)):
        raise SCons.Errors.UserError("linux_toolchain: " + os.path.join(bin_dir, tool) + " not found")

print("Using Linux toolchain " + sysroot)

target_flags = ["--target=" + triple, "--sysroot=" + sysroot, "--gcc-toolchain=" + sysroot]
env = Environment(tools=["default"], PLATFORM="")
env.Append(CCFLAGS=target_flags)
env.Append(LINKFLAGS=target_flags + ["-fuse-ld=lld", "--ld-path=" + os.path.join(bin_dir, "ld.lld")])
env["AR"] = os.path.join(bin_dir, "llvm-ar")
env["RANLIB"] = env["AR"]
env["RANLIBFLAGS"] = "s"
Export("env")

# godot-cpp picks a bare clang/clang++ with use_llvm and checks its version through the shell PATH, so put the toolchain first there too
ARGUMENTS["use_llvm"] = "yes"
os.environ["PATH"] = bin_dir + os.pathsep + os.environ.get("PATH", "")


def use_toolchain_compilers(env):
    env["CC"] = os.path.join(bin_dir, "clang")
    env["CXX"] = os.path.join(bin_dir, "clang++")


Return("use_toolchain_compilers")
