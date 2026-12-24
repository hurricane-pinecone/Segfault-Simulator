# The engine's version: its CMake package's, and what its tools report.
set(ENGINE_VERSION 0.1.0)

set(ENGINE_WEB_BUILD FALSE)

if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten" OR EMSCRIPTEN)
    set(ENGINE_WEB_BUILD TRUE)
endif()

message(STATUS "ENGINE_WEB_BUILD=${ENGINE_WEB_BUILD}")
message(STATUS "ENGINE_CORE_ONLY=${ENGINE_CORE_ONLY}")

# Shared engine libraries, so an editor and a game module it loads at runtime
# share one copy of the engine's state (component ids, logger, the active Lua
# VM, and the SDL / ImGui instances linked into it). The web build links one
# wasm module and stays static.
#
# Not with MSVC by default: a DLL there exports only what's marked
# __declspec(dllexport), and the engine marks nothing (GCC/Clang and MinGW
# export everything), so an MSVC DLL build has no import libraries to link.
# MSVC builds are static; the editor's Windows build uses MinGW.
if(MSVC)
    set(ENGINE_SHARED_DEFAULT OFF)
else()
    set(ENGINE_SHARED_DEFAULT ON)
endif()
option(ENGINE_SHARED "Build the engine libraries as shared libraries" ${ENGINE_SHARED_DEFAULT})
if(ENGINE_SHARED AND NOT ENGINE_WEB_BUILD)
    set(ENGINE_LIBRARY_TYPE SHARED)
else()
    set(ENGINE_LIBRARY_TYPE STATIC)
endif()
message(STATUS "ENGINE_LIBRARY_TYPE=${ENGINE_LIBRARY_TYPE}")

# sfs-codegen generates reflection from headers. It must run on the build
# machine, so a native build builds it, while a cross-build (Windows from WSL,
# or the web) uses a host copy given in SFS_CODEGEN_EXECUTABLE. Core-only builds
# have no codegen (no tree-sitter), and register no engine types; nor does a
# web build without a host codegen (it can't load scene files). Given a host
# codegen, a core-only build still uses it for event traits (its event tests
# need them). A Windows cross build still builds codegen's library, for its
# sfs-lsp.
set(SFS_CODEGEN_EXECUTABLE "" CACHE FILEPATH
    "Host sfs-codegen to use when cross-compiling (e.g. from a native build's bin/)")
if(ENGINE_CORE_ONLY)
    set(SFS_CODEGEN_AVAILABLE FALSE)
    # Event types still need their traits: a host codegen writes them.
    if(SFS_CODEGEN_EXECUTABLE)
        set(SFS_CODEGEN_COMMAND "${SFS_CODEGEN_EXECUTABLE}")
        set(SFS_CODEGEN_DEPENDS "${SFS_CODEGEN_EXECUTABLE}")
    endif()
elseif(ENGINE_WEB_BUILD AND NOT SFS_CODEGEN_EXECUTABLE)
    message(STATUS "Web build without SFS_CODEGEN_EXECUTABLE: no reflection, "
                   "so scene files and editor projects can't be built")
    set(SFS_CODEGEN_AVAILABLE FALSE)
elseif(CMAKE_CROSSCOMPILING)
    if(NOT SFS_CODEGEN_EXECUTABLE)
        message(FATAL_ERROR
            "Cross-compiling needs a host sfs-codegen: build the engine natively "
            "once, then pass -DSFS_CODEGEN_EXECUTABLE=<native-build>/bin/sfs-codegen")
    endif()
    set(SFS_CODEGEN_COMMAND "${SFS_CODEGEN_EXECUTABLE}")
    set(SFS_CODEGEN_DEPENDS "${SFS_CODEGEN_EXECUTABLE}")
    set(SFS_CODEGEN_AVAILABLE TRUE)
    if(NOT ENGINE_WEB_BUILD)
        add_subdirectory(tools/codegen)
    endif()
else()
    add_subdirectory(tools/codegen)
    set(SFS_CODEGEN_COMMAND sfs-codegen)
    set(SFS_CODEGEN_DEPENDS sfs-codegen)
    set(SFS_CODEGEN_AVAILABLE TRUE)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/sfsCodegen.cmake")
# sfs-lsp, the language server editors run beside clangd: wherever codegen's
# library is built (every build but core-only and web ones).
if(TARGET sfs-codegen-lib)
    add_subdirectory(tools/lsp)
endif()
if(ENGINE_WEB_BUILD)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/sfsWebGame.cmake")
endif()

# Engine DLLs go next to the executables (Windows finds DLLs beside the exe,
# not via an rpath).
function(sfs_engine_library_output target)
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    target_compile_options(${target} PRIVATE ${ENGINE_FILE_PREFIX_MAP}) # see below
endfunction()

# AddressSanitizer + UndefinedBehaviorSanitizer build, used by the sanitize CI
# job. The flags apply to the engine libraries and the tests defined under this
# directory; the workspace applies the same ones to the editor and the player
# (ENGINE_SANITIZE_COMPILE_OPTIONS and _LINK_OPTIONS, handed up to it). Conan
# dependencies are prebuilt and stay uninstrumented.
option(ENGINE_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
if(ENGINE_SANITIZE)
    set(ENGINE_SANITIZE_COMPILE_OPTIONS
        -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
    set(ENGINE_SANITIZE_LINK_OPTIONS -fsanitize=address,undefined)
    add_compile_options(${ENGINE_SANITIZE_COMPILE_OPTIONS})
    add_link_options(${ENGINE_SANITIZE_LINK_OPTIONS})
    set(ENGINE_SANITIZE_COMPILE_OPTIONS ${ENGINE_SANITIZE_COMPILE_OPTIONS} PARENT_SCOPE)
    set(ENGINE_SANITIZE_LINK_OPTIONS ${ENGINE_SANITIZE_LINK_OPTIONS} PARENT_SCOPE)
    # The tools' libraries are added above, before these flags: instrument
    # them too, so their tests and sfs-lsp run checked.
    foreach(tool sfs-codegen-lib sfs-lsp-lib)
        if(TARGET ${tool})
            target_compile_options(${tool} PRIVATE ${ENGINE_SANITIZE_COMPILE_OPTIONS})
            target_link_options(${tool} INTERFACE ${ENGINE_SANITIZE_LINK_OPTIONS})
        endif()
    endforeach()
endif()

# ThreadSanitizer build, for the tests that run threads: events, the job
# system and worker pool in engine-core, and navigation, planning and headless
# runs in the runtime. Conan's prebuilt libraries aren't instrumented, and TSan
# can't see the synchronisation in code it doesn't instrument, so only tests
# whose threads are all the engine's own say anything (Jolt runs
# single-threaded here; a GPU backend's threads aren't the engine's). The
# editor and player are left out: they'd need the flags too, and their tests
# are the GPU's. It can't be combined with ENGINE_SANITIZE (AddressSanitizer).
option(ENGINE_TSAN "Build the engine and its tests with ThreadSanitizer" OFF)
if(ENGINE_TSAN)
    if(ENGINE_SANITIZE)
        message(FATAL_ERROR "ENGINE_TSAN and ENGINE_SANITIZE can't be combined: configure one or the other")
    endif()
    if(ENGINE_BUILD_EDITOR AND NOT ENGINE_CORE_ONLY)
        message(FATAL_ERROR "ENGINE_TSAN builds the engine and its tests only: configure with -DENGINE_BUILD_EDITOR=OFF")
    endif()
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
endif()

# __FILE__ (in log lines, asserts, profiler zones) relative to the engine's
# folder, not the build machine's full path, which a shipped binary would
# otherwise carry. (The logger prints only the file name anyway.) For the
# engine libraries only: tests find their data files from __FILE__.
set(ENGINE_FILE_PREFIX_MAP
    "$<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-fmacro-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}/=engine/>"
    "$<$<COMPILE_LANG_AND_ID:C,GNU,Clang,AppleClang>:-fmacro-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}/=engine/>"
)

# Standard install layout (CMAKE_INSTALL_INCLUDEDIR / LIBDIR), used both by the
# INSTALL_INTERFACE include paths below and by the install/export section.
include(GNUInstallDirs)

# ----------------------------------------------------------------------------
# engine-core: ECS, scripting, and plain-data subsystems. No SDL/GL/imgui and no
# Conan dependencies -- it builds against vendored Lua + glm alone, so a consumer
# (e.g. the test suite) can link it without the desktop/render stack.
# ----------------------------------------------------------------------------

file(GLOB_RECURSE ENGINE_CORE_SRC CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.cpp"
)

# Vendored Lua 5.4 (minus the standalone interpreter/compiler mains), compiled
# into core on every platform so scripting needs no external Lua.
file(GLOB LUA_SRC "${CMAKE_CURRENT_SOURCE_DIR}/lib/lua/*.c")
list(FILTER LUA_SRC EXCLUDE REGEX ".*/lua\\.c$")
list(FILTER LUA_SRC EXCLUDE REGEX ".*/luac\\.c$")

add_library(engine-core ${ENGINE_LIBRARY_TYPE} ${ENGINE_CORE_SRC} ${LUA_SRC})
sfs_engine_library_output(engine-core)

# [[sfs::...]] attributes are editor annotations read by sfs-codegen; compilers
# should ignore them, for engine and game code alike (hence PUBLIC).
target_compile_options(engine-core PUBLIC
    $<$<CXX_COMPILER_ID:GNU>:-Wno-attributes=sfs::>
    $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-unknown-attributes>
)

# Reflection for the engine's own components and scene data, generated the
# same way a game's is. Without codegen a stub registers nothing.
if(SFS_CODEGEN_AVAILABLE)
    set(ENGINE_COMPONENT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include/engine/core/components")
    set(ENGINE_SCENE_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include/engine/core/sceneData")
    # The engine's own event and scene data types' traits go where
    # eventTraits.h and sceneData.h include them, for the engine and the games
    # built on it alike.
    set(ENGINE_GENERATED_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/generated/include")
    set(ENGINE_COMPONENT_HEADERS
            "${ENGINE_COMPONENT_DIR}/nameComponent.h"
            "${ENGINE_COMPONENT_DIR}/transformComponent.h"
            "${ENGINE_COMPONENT_DIR}/meshRendererComponent.h"
            "${ENGINE_COMPONENT_DIR}/meshLodComponent.h"
            "${ENGINE_COMPONENT_DIR}/pointLightComponent.h"
            "${ENGINE_COMPONENT_DIR}/cameraComponent.h"
            "${ENGINE_COMPONENT_DIR}/cameraFeedComponent.h"
            "${ENGINE_COMPONENT_DIR}/rigidBody3DComponent.h"
            "${ENGINE_COMPONENT_DIR}/boxCollider3DComponent.h"
            "${ENGINE_COMPONENT_DIR}/sphereCollider3DComponent.h"
            "${ENGINE_COMPONENT_DIR}/capsuleCollider3DComponent.h"
            "${ENGINE_COMPONENT_DIR}/characterController3DComponent.h"
            "${ENGINE_COMPONENT_DIR}/characterJoint3DComponent.h"
            "${ENGINE_COMPONENT_DIR}/ragdollComponent.h"
            "${ENGINE_COMPONENT_DIR}/audioSourceComponent.h"
            "${ENGINE_COMPONENT_DIR}/audioListenerComponent.h"
            "${ENGINE_COMPONENT_DIR}/navAgentComponent.h"
            "${ENGINE_COMPONENT_DIR}/vehicleComponent.h"
            "${ENGINE_COMPONENT_DIR}/grassComponent.h"
            "${ENGINE_COMPONENT_DIR}/grassBenderComponent.h"
            "${ENGINE_COMPONENT_DIR}/deformerComponent.h"
            "${ENGINE_COMPONENT_DIR}/groundComponent.h"
            "${ENGINE_COMPONENT_DIR}/wheelComponent.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/include/engine/core/ground/groundMaterial.h"
            "${ENGINE_COMPONENT_DIR}/animatorComponent.h"
            "${ENGINE_COMPONENT_DIR}/scriptComponent.h"
            "${ENGINE_COMPONENT_DIR}/cameraFollowComponent.h"
            "${ENGINE_COMPONENT_DIR}/rigidBody2DComponent.h"
            "${ENGINE_COMPONENT_DIR}/boxCollider2D.h"
            "${ENGINE_COMPONENT_DIR}/particleEmitterComponent.h"
            "${ENGINE_COMPONENT_DIR}/decalProjectorComponent.h"
            "${ENGINE_COMPONENT_DIR}/lifespanComponent.h"
            "${ENGINE_COMPONENT_DIR}/renderLayerComponent.h"
            "${ENGINE_COMPONENT_DIR}/spriteComponent.h"
            "${ENGINE_COMPONENT_DIR}/tags/solidObject.h"
            "${ENGINE_COMPONENT_DIR}/pickableComponent.h"
            "${ENGINE_COMPONENT_DIR}/cursorPickComponent.h"
            "${ENGINE_COMPONENT_DIR}/windZoneComponent.h"
            "${ENGINE_COMPONENT_DIR}/inputContextComponent.h"
            "${ENGINE_COMPONENT_DIR}/cameraCollisionComponent.h"
            "${ENGINE_COMPONENT_DIR}/lightningComponent.h"
            "${ENGINE_SCENE_DATA_DIR}/wind.h"
            "${ENGINE_SCENE_DATA_DIR}/gravity.h"
            "${ENGINE_SCENE_DATA_DIR}/physicsLayers3D.h"
            "${ENGINE_SCENE_DATA_DIR}/directionalLighting.h"
            "${ENGINE_SCENE_DATA_DIR}/ambientLighting.h"
            "${ENGINE_SCENE_DATA_DIR}/celestialBodies.h"
            "${ENGINE_SCENE_DATA_DIR}/clouds.h"
            "${ENGINE_SCENE_DATA_DIR}/fog.h"
            "${ENGINE_SCENE_DATA_DIR}/rain.h"
            "${ENGINE_SCENE_DATA_DIR}/shaderGlobals.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/include/engine/core/types/blendMode.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/include/engine/core/particles/particleCurves.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/include/engine/core/particles/particleEffect.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/include/engine/core/particles/particleEffectAsset.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/include/engine/core/animation/animatorController.h")
    # Every other engine header is scanned for event types alone, so an event
    # type is seen wherever in the engine it's declared. Codegen rewrites the
    # traits header only when it changes: a header edited without changing
    # an event recompiles nothing.
    file(GLOB_RECURSE ENGINE_EVENT_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/include/engine/*.h")
    list(REMOVE_ITEM ENGINE_EVENT_SOURCES ${ENGINE_COMPONENT_HEADERS})
    sfs_generate_reflection(engine-core
        MODULE engine
        FUNCTION sfs::reflect::registerEngineTypes
        INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/include"
        EVENT_TRAITS "${ENGINE_GENERATED_INCLUDE}/engine/generated/engineEventTraits.gen.h"
        HEADERS ${ENGINE_COMPONENT_HEADERS}
        EVENT_SOURCES ${ENGINE_EVENT_SOURCES})
else()
    target_sources(engine-core PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/stubs/noEngineReflection.cpp")
endif()

# Allocation tracking replaces the global operator new, which is only sound when
# the engine and the executable are one binary (see allocationMetrics.cpp).
if(ENGINE_LIBRARY_TYPE STREQUAL "STATIC")
    target_compile_definitions(engine-core PRIVATE SFS_TRACK_ALLOCATIONS=1)
else()
    target_compile_definitions(engine-core PRIVATE SFS_TRACK_ALLOCATIONS=0)
endif()

# Debug features (drawing colliders, ...; see debugFeatures.h). On, they're
# compiled in and still need allowing at run time (the editor, a Debug build,
# a development export); off, they're compiled out of the engine and every
# game built on it.
option(SFS_DEBUG_FEATURES "Compile in the engine's debug features (collider drawing, ...)" ON)
if(SFS_DEBUG_FEATURES)
    target_compile_definitions(engine-core PUBLIC SFS_DEBUG_FEATURES=1)
else()
    target_compile_definitions(engine-core PUBLIC SFS_DEBUG_FEATURES=0)
endif()

# Tracy, in RelWithDebInfo builds only: the profiler (profiling.h) sends its
# scopes to it while it's connected. Only profiling.cpp includes it, so it's
# the core library's own: neither the engine's headers nor a game see it.
if(NOT ENGINE_WEB_BUILD AND CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
    target_include_directories(engine-core PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/lib/tracy/public"
    )

    target_sources(engine-core PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/lib/tracy/public/TracyClient.cpp"
    )

    # On demand: a game built this way (an export inherits the editor's build
    # type) only profiles while the Tracy profiler is connected; without it, it
    # would record from startup, its memory growing until one connects, and
    # listen on the network for anyone to. Never TRACY_ENABLE without it.
    # Tracy times with the CPU's timestamp counter, and without the fallback it
    # stops the program at startup on a CPU (or virtual machine, WSL among
    # them) whose counter doesn't run at a constant rate; with it, it reads
    # the system's monotonic clock there instead.
    target_compile_definitions(engine-core PRIVATE
        TRACY_ENABLE
        TRACY_ON_DEMAND
        TRACY_TIMER_FALLBACK
    )

    target_link_libraries(engine-core PRIVATE ${CMAKE_DL_LIBS})

    if(WIN32)
        target_link_libraries(engine-core PRIVATE ws2_32 dbghelp)
    endif()
endif()

# Lua's POSIX build uses mkstemp for temp files instead of the unsafe tmpnam.
if(UNIX AND NOT ENGINE_WEB_BUILD)
    set_source_files_properties(${LUA_SRC} PROPERTIES COMPILE_DEFINITIONS LUA_USE_POSIX)
endif()

# MinGW builds link the C++ runtime statically into each binary (see the
# windows-mingw Conan profile), but the posix-threads runtime still needs the
# shared winpthread DLL. Ship it next to the executables.
if(MINGW)
    execute_process(
        COMMAND ${CMAKE_CXX_COMPILER} -print-file-name=libwinpthread-1.dll
        OUTPUT_VARIABLE winpthreadDll
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(EXISTS "${winpthreadDll}")
        file(COPY "${winpthreadDll}" DESTINATION "${CMAKE_BINARY_DIR}/bin")
    else()
        message(WARNING "libwinpthread-1.dll not found; executables may not start")
    endif()

    # libstdc++ and libmingw32 each have a __cxa_thread_atexit, and SDL2 puts
    # libmingw32 first. Its one runs a thread_local's destructor after its
    # memory is freed, so a thread crashes as it ends: libstdc++'s is taken
    # ahead of the other libraries, in everything that links the engine (but
    # after a program's own objects, which may replace operator new).
    target_link_options(engine-core PUBLIC "LINKER:-u,__cxa_thread_atexit")
    target_link_libraries(engine-core PUBLIC "-l:libstdc++.a")
endif()

if(ENGINE_SANITIZE)
    # FastNoiseLite's hash multiply relies on signed integer overflow wrapping,
    # defined by convention but flagged by UBSan. noise.cpp is the only unit that
    # includes it, so drop just that one check for just this file.
    set_source_files_properties(
        "${CMAKE_CURRENT_SOURCE_DIR}/src/core/noise/noise.cpp"
        PROPERTIES COMPILE_OPTIONS -fno-sanitize=signed-integer-overflow)
    # Jolt is built without RTTI, so its classes have no typeinfo for UBSan's
    # vptr check to look up (undefined references at link time).
    # physicsSystem3D.cpp is the only unit that includes Jolt: drop that one
    # check for just this file. (Appended: it has other options of its own.)
    set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/systems/physicsSystem3D.cpp"
        APPEND PROPERTY COMPILE_OPTIONS -fno-sanitize=vptr)
endif()

# Namespaced alias so in-tree consumers (editor, player, web build) link the exact
# same target name an out-of-tree consumer gets from find_package(engine).
add_library(sfs::engine-core ALIAS engine-core)

# Public include roots use BUILD/INSTALL_INTERFACE so the exported target is
# relocatable: in-tree builds see the source dirs; installed consumers see the
# headers staged under the install prefix (see the install section below).
target_include_directories(engine-core
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/generated/include>"
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/lib>"
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/lib/glm>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/lib>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/lib/glm>"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/lib/lua"
)

target_compile_options(engine-core PRIVATE
    # -Wall is GCC/Clang syntax; MSVC's /Wall is a different, far noisier set.
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    # Clang-only (silences unknown -Wno-* flags); GCC doesn't recognise it.
    $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-unknown-warning-option>
    # MSVC caps a single object at 64k sections; the template-heavy units exceed
    # it without /bigobj.
    $<$<CXX_COMPILER_ID:MSVC>:/bigobj>
)

if(ENGINE_WEB_BUILD)
    target_compile_definitions(engine-core PUBLIC ENGINE_WEB=1)
    # Threads/atomics flags must match across every wasm object in the link.
    # Exceptions too: the engine throws and catches them (its JSON readers do),
    # and without them a throw aborts the page. WebAssembly's own exceptions:
    # every browser with WebGPU has them.
    target_compile_options(engine-core PUBLIC -pthread -matomics -mbulk-memory -fwasm-exceptions)
    target_link_options(engine-core PUBLIC -fwasm-exceptions)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(engine-core PUBLIC Threads::Threads)
endif()

# ----------------------------------------------------------------------------
# engine: the render/platform layer (SDL, imgui). Depends on engine-core.
# Skipped entirely by a core-only configure (e.g. the CI test job): no render
# lib, no SDL, nothing that needs Conan.
# ----------------------------------------------------------------------------
if(NOT ENGINE_CORE_ONLY)

file(GLOB_RECURSE ENGINE_RENDER_SRC CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/*.cpp"
)

file(GLOB_RECURSE ENGINE_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
)

add_library(engine ${ENGINE_LIBRARY_TYPE}
    ${ENGINE_RENDER_SRC}
    ${ENGINE_HEADERS}
)

add_library(sfs::engine ALIAS engine)
sfs_engine_library_output(engine)

target_link_libraries(engine PUBLIC engine-core)

# Reflection for the runtime's own types (scriptable objects such as
# VehicleSpec), registered as the engine's when the runtime loads (see
# scriptRegistry.cpp). Without codegen a stub registers nothing.
if(SFS_CODEGEN_AVAILABLE)
    sfs_generate_reflection(engine
        MODULE engine
        FUNCTION sfs::reflect::registerEngineRuntimeTypes
        FUNCTION_HEADER "engine/runtime/scripting/scriptRegistry.h"
        INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/include"
        NO_EVENT_TRAITS
        HEADERS
            "${CMAKE_CURRENT_SOURCE_DIR}/include/engine/runtime/navigation/vehicle/vehicleSpec.h")
else()
    target_sources(engine PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/stubs/noEngineRuntimeReflection.cpp")
endif()

target_include_directories(engine PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_options(engine PRIVATE
    # -Wall is GCC/Clang syntax; MSVC's /Wall is a different, far noisier set.
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    # Clang-only (silences unknown -Wno-* flags); GCC doesn't recognise it.
    $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-unknown-warning-option>
    # MSVC caps a single object at 64k sections; big units exceed it without
    # /bigobj.
    $<$<CXX_COMPILER_ID:MSVC>:/bigobj>
)

file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/include/assets
     DESTINATION ${CMAKE_BINARY_DIR}/bin)

if(ENGINE_WEB_BUILD)
    target_compile_options(engine PUBLIC
        -sUSE_SDL=2
        -sUSE_SDL_IMAGE=2
        -sSDL2_IMAGE_FORMATS=["png"]
        -sUSE_SDL_TTF=2
        -sUSE_SDL_MIXER=2
        -sSDL2_MIXER_FORMATS=["ogg","mp3"]
    )

    target_link_options(engine PUBLIC
        -sUSE_SDL=2
        -sUSE_SDL_IMAGE=2
        -sSDL2_IMAGE_FORMATS=["png"]
        -sUSE_SDL_TTF=2
        -sUSE_SDL_MIXER=2
        -sSDL2_MIXER_FORMATS=["ogg","mp3"]
        -sUSE_PTHREADS=1
        -sPTHREAD_POOL_SIZE=4
    )

    # Jolt (3D physics) and cgltf (model import) as on the desktop, fetched
    # and built for the browser (there's no Conan here), private to the engine.
    include(FetchContent)
    set(TARGET_UNIT_TESTS OFF CACHE BOOL "" FORCE)
    set(TARGET_HELLO_WORLD OFF CACHE BOOL "" FORCE)
    set(TARGET_PERFORMANCE_TEST OFF CACHE BOOL "" FORCE)
    set(TARGET_SAMPLES OFF CACHE BOOL "" FORCE)
    set(TARGET_VIEWER OFF CACHE BOOL "" FORCE)
    set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
    set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
    # The engine uses RTTI and exceptions; Jolt's defaults turn both off.
    set(CPP_RTTI_ENABLED ON CACHE BOOL "" FORCE)
    set(CPP_EXCEPTIONS_ENABLED ON CACHE BOOL "" FORCE)
    FetchContent_Declare(JoltPhysics
        GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
        GIT_TAG v5.2.0
        SOURCE_SUBDIR Build)
    FetchContent_MakeAvailable(JoltPhysics)
    target_compile_options(Jolt PRIVATE -pthread -matomics -mbulk-memory -fwasm-exceptions)

    FetchContent_Declare(cgltf
        GIT_REPOSITORY https://github.com/jkuhlmann/cgltf.git
        GIT_TAG v1.15
        SOURCE_SUBDIR do-not-build)
    FetchContent_MakeAvailable(cgltf)
    set(CGLTF_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/generated/cgltf.c")
    file(WRITE "${CGLTF_SOURCE}" "#define CGLTF_IMPLEMENTATION\n#include <cgltf.h>\n")
    add_library(sfs-cgltf STATIC "${CGLTF_SOURCE}")
    target_include_directories(sfs-cgltf PUBLIC "${cgltf_SOURCE_DIR}")
    target_compile_options(sfs-cgltf PRIVATE -pthread -matomics -mbulk-memory)

    target_link_libraries(engine PRIVATE Jolt sfs-cgltf)
    target_compile_definitions(engine PRIVATE SFS_HAS_PHYSICS=1 SFS_HAS_MODEL_IMPORT=1)
else()
    find_package(SDL2 REQUIRED)
    find_package(SDL2_image REQUIRED)
    find_package(SDL2_ttf REQUIRED)
    find_package(SDL2_mixer REQUIRED)
    find_package(imgui REQUIRED)
    find_package(Jolt REQUIRED)
    find_package(cgltf REQUIRED)

    # Static and private: Jolt (physics) and cgltf (model import) stay out of
    # the engine's headers, so games and the SDK never see them. The web build
    # has neither, and leaves those features out.
    target_link_libraries(engine PRIVATE Jolt::Jolt cgltf::cgltf)
    target_compile_definitions(engine PRIVATE SFS_HAS_PHYSICS=1 SFS_HAS_MODEL_IMPORT=1)
    # Jolt is the optimised package (its Release build) even in a Debug build
    # of the engine (conan install ... -s "joltphysics/*:build_type=Release"):
    # at -O0 it's ten times slower and the physics swamps the frame. Its
    # headers must then leave out the debug code and asserts its Release
    # library hasn't, which they otherwise switch on without NDEBUG.
    target_compile_definitions(engine PRIVATE JPH_NO_DEBUG)
    string(TOUPPER "${CMAKE_BUILD_TYPE}" SFS_CONFIG_UPPER)
    set(SFS_JOLT_INFO "${joltphysics_PACKAGE_FOLDER_${SFS_CONFIG_UPPER}}/conaninfo.txt")
    if(EXISTS "${SFS_JOLT_INFO}")
        file(STRINGS "${SFS_JOLT_INFO}" SFS_JOLT_BUILD_TYPE REGEX "^build_type=")
        if(SFS_JOLT_BUILD_TYPE STREQUAL "build_type=Debug")
            message(FATAL_ERROR
                "Jolt is its Debug package, which this engine's headers don't match. "
                "Install it optimised: conan install . --build=missing "
                "-s build_type=${CMAKE_BUILD_TYPE} -s \"joltphysics/*:build_type=Release\"")
        endif()
    endif()
    # Jolt's package is built for AVX2 (its defines say so) but doesn't pass on
    # the matching compiler flags; the code including its headers needs them.
    # Only that one file (the only one including Jolt) is built for AVX2; the
    # rest of the engine stays on the x86-64 baseline. ConanCenter's recipe has
    # no option for another instruction set (its package_info hard-codes the
    # AVX2 defines), so instead of crashing with an illegal instruction on an
    # older CPU, programs check for it at startup and say so
    # (missingCpuFeatures(), SFS_REQUIRE_AVX2).
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        target_compile_definitions(engine-core PRIVATE SFS_REQUIRE_AVX2=1)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        # (Appended, not set: the sanitizer build adds an option of its own.)
        set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/systems/physicsSystem3D.cpp"
            APPEND PROPERTY COMPILE_OPTIONS -mavx2 -mbmi -mpopcnt -mlzcnt -mf16c -mfma)
    endif()

    target_include_directories(engine PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/lib/imgui>"
    )

    target_sources(engine PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/backends/imgui_impl_sdl2.cpp"
    )

    # The backends compile into the engine, not into the (shared) imgui
    # library, so they must not inherit its dllimport linkage (IMGUI_IMPL_API
    # defaults to IMGUI_API). Public, because engine-webgpu calls them too.
    target_compile_definitions(engine PUBLIC "IMGUI_IMPL_API=")

    target_link_libraries(engine
        PUBLIC
            SDL2::SDL2
            SDL2_image::SDL2_image
            imgui::imgui
            sdl_ttf::sdl_ttf
            SDL2_mixer::SDL2_mixer
    )
endif()

# ----------------------------------------------------------------------------
# engine-webgpu: the WebGPU render backend and the renderer every game, flat,
# isometric or 3D, draws through. Natively on wgpu (Vulkan, Direct3D 12, Metal,
# or OpenGL where there's none of those); on the web, on the browser's WebGPU
# (emscripten's emdawnwebgpu port: the same webgpu.h).
# ----------------------------------------------------------------------------
if(NOT ENGINE_WEB_BUILD)
    include(FetchContent)

    # WebGPU via wgpu-native: the `webgpu` target and target_copy_webgpu_binaries().
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/wgpuNative.cmake")

    # The SDL2 -> WGPUSurface helper: one source file, compiled into
    # engine-webgpu itself (its own library isn't built), so a static engine
    # has nothing extra to export.
    FetchContent_Declare(sdl2webgpu
        GIT_REPOSITORY https://github.com/eliemichel/sdl2webgpu.git
        GIT_TAG eda8bedcb78a755f42c5efa00b732c62e89c23cb # main @ 2024
        SOURCE_SUBDIR do-not-build
    )
    FetchContent_MakeAvailable(sdl2webgpu)

    # The third-party notices, beside the editor's and the player's
    # executables, which an export copies too: the vendored libraries, the
    # fetched ones and every Conan package the build links, each with its
    # licence text.
    set(ENGINE_NOTICES "${CMAKE_BINARY_DIR}/bin/THIRD_PARTY_NOTICES.txt")
    get_filename_component(conanGenerators "${CMAKE_TOOLCHAIN_FILE}" DIRECTORY)
    set(conanLicenses "${conanGenerators}/third-party-licenses.txt")
    set(fetchedLicenses
        "sdl2webgpu|eda8bed|MIT|${sdl2webgpu_SOURCE_DIR}/LICENSE.txt"
        "wgpu-native|${SFS_WGPU_NATIVE_VERSION}|MIT OR Apache-2.0|-")
    list(JOIN fetchedLicenses "@@" fetchedLicenses)
    if(CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
        set(noticesTracy ON)
    else()
        set(noticesTracy OFF)
    endif()
    file(GLOB noticesInputs "${CMAKE_CURRENT_SOURCE_DIR}/lib/*/LICENSE*"
                            "${CMAKE_CURRENT_SOURCE_DIR}/lib/*/copying.txt")
    if(EXISTS "${conanLicenses}")
        list(APPEND noticesInputs "${conanLicenses}")
    endif()
    add_custom_command(
        OUTPUT "${ENGINE_NOTICES}"
        COMMAND "${CMAKE_COMMAND}"
            "-DOUTPUT=${ENGINE_NOTICES}"
            "-DENGINE_LIB=${CMAKE_CURRENT_SOURCE_DIR}/lib"
            "-DTRACY=${noticesTracy}"
            "-DFETCHED=${fetchedLicenses}"
            "-DCONAN_LICENSES=${conanLicenses}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/thirdPartyNotices.cmake"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/thirdPartyNotices.cmake"
                ${noticesInputs}
        COMMENT "Writing the third-party notices"
        VERBATIM)
    add_custom_target(engine-notices ALL DEPENDS "${ENGINE_NOTICES}")
    # Built with the engine, so whatever builds it (the player, the SDK) has
    # the notices beside it.
    add_dependencies(engine engine-notices)
endif()

# Embed the WGSL shaders, the engine's one shader language: real .wgsl
# files -> a generated byte-array header, included as
# <engine/generated/embeddedWgsl.h> (meshLit.wgsl ->
# sfs::shaders::meshLitWgsl).
set(ENGINE_WGSL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders")
file(GLOB_RECURSE ENGINE_WGSL_FILES CONFIGURE_DEPENDS "${ENGINE_WGSL_DIR}/*.wgsl")
set(ENGINE_WGSL_HEADER
    "${CMAKE_CURRENT_BINARY_DIR}/generated/engine/generated/embeddedWgsl.h")
add_custom_command(
    OUTPUT "${ENGINE_WGSL_HEADER}"
    COMMAND ${CMAKE_COMMAND}
        "-DSHADER_DIR=${ENGINE_WGSL_DIR}"
        "-DOUT=${ENGINE_WGSL_HEADER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embedShaders.cmake"
    DEPENDS ${ENGINE_WGSL_FILES} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embedShaders.cmake"
    COMMENT "Embedding WGSL shaders"
    VERBATIM)
add_custom_target(engineWgslShaders DEPENDS "${ENGINE_WGSL_HEADER}")
add_library(engine-wgsl INTERFACE)
target_include_directories(engine-wgsl INTERFACE
    "${CMAKE_CURRENT_BINARY_DIR}/generated")

file(GLOB_RECURSE ENGINE_WEBGPU_SRC CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/webgpu/*.cpp")

# Dear ImGui's WebGPU renderer backend (the SDL2 platform backend is already
# in `engine`). Multi-viewport rendering, which it lacks, lives in
# src/webgpu/imgui. The web build has no ImGui.
if(ENGINE_WEB_BUILD)
    list(FILTER ENGINE_WEBGPU_SRC EXCLUDE REGEX "/src/webgpu/imgui/")
else()
    list(APPEND ENGINE_WEBGPU_SRC
        "${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/backends/imgui_impl_wgpu.cpp")
endif()

add_library(engine-webgpu ${ENGINE_LIBRARY_TYPE} ${ENGINE_WEBGPU_SRC})
sfs_engine_library_output(engine-webgpu)

# Select the wgpu-native flavour of the backend's WebGPU API.
target_compile_definitions(engine-webgpu PRIVATE IMGUI_IMPL_WEBGPU_BACKEND_WGPU)
add_library(sfs::engine-webgpu ALIAS engine-webgpu)

if(ENGINE_WEB_BUILD)
    # The browser's WebGPU, as webgpu.h (public: the headers expose it).
    target_compile_options(engine-webgpu PUBLIC --use-port=emdawnwebgpu)
    target_link_options(engine-webgpu PUBLIC --use-port=emdawnwebgpu)
    target_link_libraries(engine-webgpu PUBLIC engine)

    # Nothing to stage beside a web page: it's all in the .wasm.
    function(sfs_deploy_runtime target)
    endfunction()
else()
    # wgpu-native is public, as the headers expose its API. The SDL2 ->
    # surface helper is private (Objective-C on Apple, for its Metal layer).
    target_link_libraries(engine-webgpu PUBLIC engine webgpu)
    set(SDL2WEBGPU_SOURCE "${sdl2webgpu_SOURCE_DIR}/sdl2webgpu.c")
    target_sources(engine-webgpu PRIVATE "${SDL2WEBGPU_SOURCE}")
    target_include_directories(engine-webgpu PRIVATE "${sdl2webgpu_SOURCE_DIR}")
    if(APPLE)
        set_source_files_properties("${SDL2WEBGPU_SOURCE}"
            PROPERTIES COMPILE_OPTIONS "-x;objective-c")
        target_link_libraries(engine-webgpu PRIVATE
            "-framework CoreVideo" "-framework IOKit" "-framework QuartzCore"
            "-framework Cocoa")
    endif()

    # Stage the engine's runtime libraries next to an executable:
    # wgpu-native (engine DLLs already build into the shared bin/). The
    # installed package defines the same function (engineConfig.cmake), so
    # a consumer calls it identically in-tree and against an install.
    function(sfs_deploy_runtime target)
        target_copy_webgpu_binaries(${target})
    endfunction()
endif()

target_include_directories(engine-webgpu PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src")

target_compile_options(engine-webgpu PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-unknown-warning-option>
    $<$<CXX_COMPILER_ID:MSVC>:/bigobj>
)

add_dependencies(engine-webgpu engineWgslShaders)
# Build-only (the generated shader header): kept out of the installed package,
# whose static engine-webgpu would otherwise name it as a link dependency.
target_link_libraries(engine-webgpu PRIVATE $<BUILD_INTERFACE:engine-wgsl>)

endif() # NOT ENGINE_CORE_ONLY

# ----------------------------------------------------------------------------
# Install / export. Lets a consumer `find_package(engine)` against an installed
# tree instead of vendoring this source (or pulling it in via add_subdirectory).
# Always exports engine-core; also exports the render `engine` lib when it was
# built. Skipped on the web toolchain, where an install has no meaning.
# ----------------------------------------------------------------------------
if(NOT ENGINE_WEB_BUILD)
    include(CMakePackageConfigHelpers)

    option(ENGINE_INSTALL_CMAKE_PACKAGE
        "Generate + install the CMake package config (engineConfig.cmake)" ON)

    set(ENGINE_INSTALL_TARGETS engine-core)
    if(TARGET engine)
        list(APPEND ENGINE_INSTALL_TARGETS engine)
        set(ENGINE_HAS_RENDER_LIB TRUE)
    else()
        set(ENGINE_HAS_RENDER_LIB FALSE)
    endif()

    # engine-webgpu (the renderer), plus the prebuilt wgpu-native library +
    # headers, which the installed config re-creates as the `webgpu` imported
    # target.
    if(TARGET engine-webgpu)
        list(APPEND ENGINE_INSTALL_TARGETS engine-webgpu)
        set(ENGINE_HAS_WEBGPU_LIB TRUE)

        get_target_property(wgpuRuntimeLib webgpu IMPORTED_LOCATION)
        get_filename_component(wgpuRuntimeName "${wgpuRuntimeLib}" NAME)
        get_filename_component(wgpuLibDir "${wgpuRuntimeLib}" DIRECTORY)
        get_filename_component(wgpuRoot "${wgpuLibDir}" DIRECTORY)
        set(ENGINE_WGPU_RUNTIME_NAME "${wgpuRuntimeName}")

        if(WIN32)
            install(FILES "${wgpuRuntimeLib}" DESTINATION ${CMAKE_INSTALL_BINDIR})
            # MSVC's import library is installed as wgpu_native.lib, the name a
            # consumer's `wgpu_native` link resolves to; MinGW's
            # libwgpu_native.dll.a is found under that name as it is.
            get_target_property(wgpuImportLib webgpu IMPORTED_IMPLIB)
            if(MSVC)
                set(ENGINE_WGPU_IMPLIB_NAME "wgpu_native.lib")
            else()
                get_filename_component(ENGINE_WGPU_IMPLIB_NAME "${wgpuImportLib}" NAME)
            endif()
            install(FILES "${wgpuImportLib}" DESTINATION ${CMAKE_INSTALL_LIBDIR}
                RENAME "${ENGINE_WGPU_IMPLIB_NAME}")
        else()
            install(FILES "${wgpuRuntimeLib}" DESTINATION ${CMAKE_INSTALL_LIBDIR})
        endif()

        install(DIRECTORY "${wgpuRoot}/include/"
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/wgpu-native)
    else()
        set(ENGINE_HAS_WEBGPU_LIB FALSE)
    endif()

    install(TARGETS ${ENGINE_INSTALL_TARGETS}
        EXPORT engineTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )

    # Public engine headers (engine/include/engine/...).
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/"
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        FILES_MATCHING
            PATTERN "*.h"
            PATTERN "*.hpp"
            PATTERN "*.inl"
    )

    # The engine's generated public headers (its event traits).
    install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated/include/"
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        OPTIONAL
        FILES_MATCHING PATTERN "*.h"
    )

    # Vendored header-only dependencies the public headers expose (glm, imgui,
    # nlohmann, FastNoiseLite, Lua). Staged under include/lib so the same
    # include roots used in-tree (lib, lib/glm, lib/imgui) resolve identically
    # against the install prefix.
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/lib/"
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lib
        FILES_MATCHING
            PATTERN "*.h"
            PATTERN "*.hpp"
            PATTERN "*.inl"
    )

    # Runtime assets the engine itself loads (the default font). Shipped with
    # every install/package so a standalone consumer can stage them next to its
    # executable; engineAssets.cmake exposes ENGINE_ASSET_DIR (resolved relative
    # to itself, so it works from any prefix / Conan package folder).
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/assets/"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/sfs-engine/assets
        PATTERN ".DS_Store" EXCLUDE
    )

    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/cmake/engineAssets.cmake"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/sfs-engine/cmake
    )

    # The libraries' licences, for whatever a consumer ships.
    if(ENGINE_NOTICES)
        install(FILES "${ENGINE_NOTICES}" DESTINATION ${CMAKE_INSTALL_DATADIR}/sfs-engine)
    endif()

    # sfs_generate_reflection / sfs_add_game_module, for projects built against
    # the package (included by engineConfig.cmake).
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/cmake/sfsCodegen.cmake"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/engine
    )

    # The generated CMake package config (engineConfig.cmake) backs a plain
    # `find_package(engine)` against a raw `cmake --install` tree. A Conan
    # package generates its own config from the recipe's package_info, so the
    # recipe turns this off to avoid shipping two competing configs.
    if(ENGINE_INSTALL_CMAKE_PACKAGE)
        install(EXPORT engineTargets
            FILE engineTargets.cmake
            NAMESPACE sfs::
            DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/engine
        )

        set(ENGINE_INSTALL_ASSETDIR "${CMAKE_INSTALL_DATADIR}/sfs-engine/assets")
        configure_package_config_file(
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/engineConfig.cmake.in"
            "${CMAKE_CURRENT_BINARY_DIR}/engineConfig.cmake"
            INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/engine
            PATH_VARS ENGINE_INSTALL_ASSETDIR
        )

        write_basic_package_version_file(
            "${CMAKE_CURRENT_BINARY_DIR}/engineConfigVersion.cmake"
            VERSION ${ENGINE_VERSION}
            COMPATIBILITY SameMajorVersion
        )

        install(FILES
            "${CMAKE_CURRENT_BINARY_DIR}/engineConfig.cmake"
            "${CMAKE_CURRENT_BINARY_DIR}/engineConfigVersion.cmake"
            DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/engine
        )
    endif()
endif()

# Engine tests (native only; the web build strips the desktop toolchain). Added
# after both targets exist: core/ tests link engine-core, runtime/ tests link
# engine. enable_testing() is called at the root so ctest finds them.
if(NOT ENGINE_WEB_BUILD AND ENGINE_BUILD_TESTS)
    add_subdirectory(tests)
endif()
