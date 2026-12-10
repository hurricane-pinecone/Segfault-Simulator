import io
import os

from conan import ConanFile
from conan.tools.files import copy
from conan.tools.cmake import CMake, CMakeToolchain, CMakeDeps, cmake_layout


def deploy_runtime_libraries(conanfile):
    """Copy the shared dependencies' DLLs next to the executables
    (<build>/bin), where Windows looks for them. Linux finds .so files through
    the rpath CMake sets, so there is nothing to copy there."""
    if conanfile.settings.os != "Windows":
        return
    destination = os.path.join(conanfile.build_folder, "bin")
    for dependency in conanfile.dependencies.host.values():
        for bindir in dependency.cpp_info.bindirs:
            copy(conanfile, "*.dll", bindir, destination)


def write_dependency_licenses(conanfile):
    """Write every library the build ships from Conan, with its licence texts
    (its package's licenses folder), to <generators>/third-party-licenses.txt.
    The build joins it with the vendored libraries' into the third-party
    notices shipped beside the editor, the player and every export
    (engine/cmake/thirdPartyNotices.cmake). That includes the static libraries
    linked into a shared one (libjpeg in SDL_image), whose binaries Conan skips
    installing; their texts come from the local cache. Tools that only run
    while building (applications: autoconf, m4, ...) and the system's own
    libraries (opengl/system, ...) aren't shipped, so they're left out."""
    found = {}
    pending = list(conanfile.dependencies.host.values())
    while pending:
        dependency = pending.pop()
        if dependency.ref.name in found:
            continue
        found[dependency.ref.name] = dependency
        pending.extend(dependency.dependencies.host.values())

    sections = []
    for name in sorted(found):
        dependency = found[name]
        if str(dependency.package_type) in ("application", "build-scripts") or str(dependency.ref.version) == "system":
            continue
        heading = f"{name} {dependency.ref.version}"
        if dependency.license:
            licenses = dependency.license if isinstance(dependency.license, str) else ", ".join(dependency.license)
            heading += f" ({licenses})"
        texts = []
        folder = os.path.join(cached_package_folder(conanfile, dependency), "licenses")
        for root, _, files in sorted(os.walk(folder)):
            for file in sorted(files):
                with open(os.path.join(root, file), encoding="utf-8", errors="replace") as text:
                    texts.append(text.read().rstrip() + "\n")
        if not texts:
            texts.append("(its package has no licence files)\n")
        sections.append(heading + "\n" + "-" * len(heading) + "\n\n" + "\n".join(texts))
    with open(os.path.join(conanfile.generators_folder, "third-party-licenses.txt"), "w", encoding="utf-8") as out:
        out.write("\n\n".join(sections))


def cached_package_folder(conanfile, dependency):
    """A dependency's package folder: the installed one, or for a binary Conan
    skipped installing, its folder in the local cache (empty when it isn't
    there)."""
    if dependency.package_folder:
        return dependency.package_folder
    answer = io.StringIO()
    try:
        conanfile.run(f"conan cache path {dependency.pref}", stdout=answer, stderr=io.StringIO(), quiet=True)
    except Exception:
        conanfile.output.warning(f"No licence texts for {dependency.ref}: its package isn't in the cache")
        return ""
    return answer.getvalue().strip()


class SfsEngineConan(ConanFile):
    """Conan recipe for the SegFaultSimulator engine.

    Serves two roles:
      * `conan create .`  -> builds and packages the engine so another project
        can `requires = "sfs-engine/<version>"` and link sfs::engine /
        sfs::engine-core, with the SDL/imgui closure resolved for them.
      * `conan install .` -> installs the same dependency closure for an in-tree
        workspace build (the existing dev flow; replaces the old conanfile.txt).
    """

    name = "sfs-engine"
    version = "0.1.0"
    description = (
        "SegFaultSimulator: a game engine for flat 2D, isometric and 3D games "
        "(dependency-free ECS/scripting core + SDL/WebGPU render runtime)."
    )
    license = "PolyForm-Shield-1.0.0"
    settings = "os", "compiler", "build_type", "arch"

    # core_only packages just engine-core (ECS/scripting/particles), without the
    # render runtime or any of its third-party dependencies.
    options = {"core_only": [True, False]}
    default_options = {
        "core_only": False,
        # imgui with the SDL2 platform backend the runtime uses (its WebGPU
        # renderer backend compiles into engine-webgpu).
        "imgui/*:with_sdl2": True,
        "imgui/*:with_opengl3": False,
        "imgui/*:with_sdlrenderer2": False,
        # Shared, so each exists exactly once at runtime: the engine is itself
        # a set of shared libraries (and a game module loads beside them), and
        # a static copy linked into each would give every module its own SDL
        # state and ImGui context.
        "sdl/*:shared": True,
        "sdl_image/*:shared": True,
        "sdl_ttf/*:shared": True,
        "sdl_mixer/*:shared": True,
        "imgui/*:shared": True,
    }

    # Everything the package build needs; the samples and their assets are not
    # part of the engine package (the recipe configures with ENGINE_BUILD_SAMPLE
    # OFF, so they're never added).
    exports_sources = (
        "CMakeLists.txt",
        "engine/CMakeLists.txt",
        "engine/cmake/*",
        "engine/include/*",
        "engine/src/*",
        "engine/lib/*",
        "engine/tests/*",
    )

    def requirements(self):
        # engine-core links nothing third-party; only the render runtime needs
        # the desktop stack.
        if not self.options.core_only:
            self.requires("sdl/2.28.3")
            self.requires("sdl_image/2.8.2")
            self.requires("sdl_ttf/2.22.0")
            self.requires("sdl_mixer/2.8.0")
            self.requires("imgui/1.92.7-docking")
            # 3D physics (rigid bodies, colliders, raycasts) behind PhysicsSystem3D.
            # Static and private to the engine library: no game module sees it.
            self.requires("joltphysics/5.2.0")
            # glTF model import (AssetStore::model). Private to the engine library.
            self.requires("cgltf/1.15")
            # sfs-codegen parses game/engine headers to generate reflection.
            self.requires("tree-sitter/0.24.3")
            self.requires("tree-sitter-cpp/0.23.4")

    def layout(self):
        cmake_layout(self)

    def generate(self):
        # generate() runs for both `conan install` (in-tree dev) and packaging,
        # so it must stay neutral: no engine-build overrides leak into the dev
        # workspace toolchain. The packaging-only flags are passed in build().
        CMakeDeps(self).generate()
        CMakeToolchain(self).generate()
        deploy_runtime_libraries(self)
        write_dependency_licenses(self)

    def build(self):
        cmake = CMake(self)
        # Package build: engine libs only (no sample), and let Conan own the
        # CMake package config (skip the hand-written one, which targets raw
        # `cmake --install` consumers).
        cmake.configure(variables={
            "ENGINE_CORE_ONLY": self.options.core_only,
            "ENGINE_BUILD_SAMPLE": False,
            "ENGINE_INSTALL_CMAKE_PACKAGE": False,
        })
        cmake.build()

    def package(self):
        cmake = CMake(self)
        cmake.install()

    def package_info(self):
        self.cpp_info.set_property("cmake_file_name", "engine")
        # Auto-included by Conan's generated config; sets ENGINE_ASSET_DIR so
        # consumers can stage the engine's runtime assets (matches the raw-install
        # find_package behaviour).
        self.cpp_info.set_property(
            "cmake_build_modules",
            [os.path.join("share", "sfs-engine", "cmake", "engineAssets.cmake")],
        )

        core = self.cpp_info.components["engine-core"]
        core.set_property("cmake_target_name", "sfs::engine-core")
        core.libs = ["engine-core"]
        # Mirror the install-interface include roots from engine/CMakeLists.txt.
        core.includedirs = ["include", "include/lib", "include/lib/glm"]
        if self.settings.os in ("Linux", "FreeBSD"):
            core.system_libs.append("pthread")

        if not self.options.core_only:
            rt = self.cpp_info.components["engine"]
            rt.set_property("cmake_target_name", "sfs::engine")
            rt.libs = ["engine"]
            rt.includedirs = [
                "include",
                "include/lib",
                "include/lib/imgui",
                "include/lib/tracy/public",
            ]
            # Static-lib link order: engine before engine-core before the deps.
            rt.requires = [
                "engine-core",
                "sdl::sdl",
                "sdl_image::sdl_image",
                "sdl_ttf::sdl_ttf",
                "sdl_mixer::sdl_mixer",
                "imgui::imgui",
                "joltphysics::joltphysics",
                "cgltf::cgltf",
            ]

            # The renderer: engine-webgpu on the prebuilt wgpu-native library
            # it installs beside it.
            gpu = self.cpp_info.components["engine-webgpu"]
            gpu.set_property("cmake_target_name", "sfs::engine-webgpu")
            gpu.libs = ["engine-webgpu", "wgpu_native"]
            gpu.includedirs = ["include", "include/wgpu-native",
                               "include/wgpu-native/webgpu"]
            gpu.requires = ["engine"]
            if self.settings.os == "Macos":
                gpu.frameworks = ["CoreVideo", "IOKit", "QuartzCore", "Cocoa"]
