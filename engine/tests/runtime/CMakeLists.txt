# Runtime tests link the full engine (SDL/imgui). They drive systems and render
# modules through their seams (a mock IRenderer, stub backends), so they run
# headless with no window or GPU. add_runtime_test(name source)
# declares one in a line.
function(add_runtime_test name source)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE engine)
    # These are plain console programs with their own main(). On Windows SDL's
    # SDL_main.h otherwise renames main -> SDL_main and SDL2main's WinMain wrapper
    # then can't find the SDL_main(int, char**) it expects (the tests take no
    # args); SDL_MAIN_HANDLED opts out of the entry-point wrapper. No-op where SDL
    # doesn't hijack main (Linux). The tests run headless and never SDL_Init, so
    # nothing needs the wrapper.
    target_compile_definitions(${name} PRIVATE SDL_MAIN_HANDLED)
    if(WIN32)
        target_sources(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/sdlMainStub.cpp)
    endif()
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES LABELS runtime)
endfunction()

# systems/
add_runtime_test(spriteFrameTests assetStore/spriteFrameTests.cpp)
add_runtime_test(physicsSystem2DTests systems/physicsSystem2DTests.cpp)
add_runtime_test(cameraSystemTests systems/cameraSystemTests.cpp)
add_runtime_test(physicsSystem3DTests systems/physicsSystem3DTests.cpp)
add_runtime_test(ragdollTests systems/ragdollTests.cpp)
add_runtime_test(characterController3DTests systems/characterController3DTests.cpp)
add_runtime_test(animatorControllerTests animation/animatorControllerTests.cpp)
add_runtime_test(lifespanSystemTests systems/lifespanSystemTests.cpp)
add_runtime_test(colliderFitTests systems/colliderFitTests.cpp)
add_runtime_test(prefabSystemTests systems/prefabSystemTests.cpp)
add_runtime_test(transformSystemTests systems/transformSystemTests.cpp)
add_runtime_test(markGathererTests rendering/markGathererTests.cpp)
add_runtime_test(wheelSystemTests systems/wheelSystemTests.cpp)
add_runtime_test(gameTests game/gameTests.cpp)

# navigation/
add_runtime_test(steeringTests navigation/vehicle/steeringTests.cpp)
add_runtime_test(plannerTests navigation/vehicle/plannerTests.cpp)
add_runtime_test(wayCheckTests navigation/vehicle/wayCheckTests.cpp)
add_runtime_test(navBenchTests navigation/navBenchTests.cpp)
# The way checks, navBench's scenarios, behaviour checks and planner runner,
# which these share (wayChecks.h, navBench.h, behaviourChecks.h,
# benchPlanner.h).
foreach(wayCheckUser wayCheckTests navBenchTests)
    target_sources(${wayCheckUser} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/navigation/vehicle/wayChecks.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/navigation/navBench.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/navigation/behaviourChecks.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/navigation/benchPlanner.cpp)
endforeach()
add_runtime_test(trafficTests navigation/trafficTests.cpp)
add_runtime_test(distanceFieldTests navigation/distanceFieldTests.cpp)
add_runtime_test(gridTests navigation/gridTests.cpp)
add_runtime_test(laneGraphTests navigation/laneGraphTests.cpp)
add_runtime_test(fleetTests navigation/fleetTests.cpp)
add_runtime_test(schedulerTests navigation/schedulerTests.cpp)
add_runtime_test(costmapTests navigation/costmapTests.cpp)
add_runtime_test(footprintCheckTests navigation/footprintCheckTests.cpp)
add_runtime_test(navigationSystemTests systems/navigationSystemTests.cpp)

# particles/
add_runtime_test(colliderParticleCollisionTests particles/colliderParticleCollisionTests.cpp)
add_runtime_test(terrainParticleCollisionTests particles/terrainParticleCollisionTests.cpp)

# input/
add_runtime_test(keyboardInputTests input/keyboardInputTests.cpp)
add_runtime_test(mouseInputTests input/mouseInputTests.cpp)
add_runtime_test(gamepadInputTests input/gamepadInputTests.cpp)

# audio/
add_runtime_test(audioTests audio/audioTests.cpp)

# facilities/
add_runtime_test(facilitiesTests facilities/facilitiesTests.cpp)
sfs_event_traits(facilitiesTests FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/facilities/facilitiesTests.cpp")
add_runtime_test(jobsTests facilities/jobsTests.cpp)
sfs_event_traits(jobsTests FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/facilities/jobsTests.cpp")

# sceneManager/
add_runtime_test(sceneTests sceneManager/sceneTests.cpp)
sfs_event_traits(sceneTests FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/sceneManager/sceneTests.cpp")

# rendering/

# rendering/modules/

# assetStore/
add_runtime_test(modelImporterTests assetStore/modelImporterTests.cpp)
add_runtime_test(assetStoreTests assetStore/assetStoreTests.cpp)

# game/
add_runtime_test(gameManifestTests game/gameManifestTests.cpp)
add_runtime_test(runTests game/runTests.cpp)

# rendering/
add_runtime_test(renderSystemTests rendering/renderSystemTests.cpp)
add_runtime_test(grassTilesTests rendering/grassTilesTests.cpp)
add_runtime_test(scene2DTests rendering/scene2DTests.cpp)
add_runtime_test(projectedDecalsTests rendering/projectedDecalsTests.cpp)
add_runtime_test(uiLayoutTests ui/uiLayoutTests.cpp)
add_runtime_test(pickingTests rendering/pickingTests.cpp)
add_runtime_test(debugLinesTests rendering/debugLinesTests.cpp)
add_runtime_test(drawnTerrainTests rendering/drawnTerrainTests.cpp)

# serialization/
add_runtime_test(sceneSerializerTests serialization/sceneSerializerTests.cpp)
sfs_event_traits(sceneSerializerTests FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/serialization/sceneSerializerTests.cpp")
add_runtime_test(prefabTests serialization/prefabTests.cpp)
add_runtime_test(relationSerializationTests
    serialization/relationSerializationTests.cpp)
# Enums, sets, structs and lists in fields, reflected by the real sfs-codegen.
if(SFS_CODEGEN_AVAILABLE)
    set(value_types "${CMAKE_CURRENT_SOURCE_DIR}/serialization/valueTypes")
    add_runtime_test(valueTypesTests serialization/valueTypesTests.cpp)
    target_include_directories(valueTypesTests PRIVATE
        "${value_types}" "${CMAKE_CURRENT_SOURCE_DIR}/serialization")
    sfs_generate_reflection(valueTypesTests
        MODULE ValueTypesTests
        FUNCTION tests::registerValueTypes
        FUNCTION_HEADER "${value_types}/registerValueTypes.h"
        INCLUDE_ROOT "${value_types}"
        HEADERS "${value_types}/Door.h" "${value_types}/Spawner.h"
                "${value_types}/EnemyDef.h" "${value_types}/Banner.h"
                "${value_types}/PropDef.h")
    # Saves of the same reflected types.
    add_runtime_test(savesTests facilities/savesTests.cpp)
    target_include_directories(savesTests PRIVATE
        "${value_types}" "${CMAKE_CURRENT_SOURCE_DIR}/serialization")
    sfs_generate_reflection(savesTests
        MODULE SavesTests
        FUNCTION tests::registerValueTypes
        FUNCTION_HEADER "${value_types}/registerValueTypes.h"
        INCLUDE_ROOT "${value_types}"
        HEADERS "${value_types}/Door.h" "${value_types}/Spawner.h"
                "${value_types}/EnemyDef.h" "${value_types}/Banner.h"
                "${value_types}/PropDef.h")
endif()
sfs_event_traits(relationSerializationTests FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/serialization/relationSerializationTests.cpp")

# scripting/
add_runtime_test(scriptRegistryTests scripting/scriptRegistryTests.cpp)
# Two game modules for ModuleHost to load: one built as sfs_add_game_module
# builds them (reporting the engine ABI it was built against), and one from
# before modules reported it.
add_library(moduleHostCurrentModule SHARED scripting/moduleFixture.cpp)
target_compile_definitions(moduleHostCurrentModule PRIVATE SFS_GAME_MODULE)
add_library(moduleHostStaleModule SHARED scripting/moduleFixture.cpp)
foreach(fixture moduleHostCurrentModule moduleHostStaleModule)
    # A module takes the C++ runtime's operator new and delete: a static engine's
    # allocation tracking replaces them, which is only sound in one binary (see
    # allocationMetrics.cpp). The runtime linked ahead of the engine provides them.
    if(NOT MSVC)
        target_link_libraries(${fixture} PRIVATE stdc++)
    endif()
    target_link_libraries(${fixture} PRIVATE engine)
    set_target_properties(${fixture} PROPERTIES
        PREFIX ""
        # Not in bin/ (see ../CMakeLists.txt): exports copy the DLLs there.
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON)
endforeach()
add_runtime_test(moduleHostTests scripting/moduleHostTests.cpp)
add_dependencies(moduleHostTests moduleHostCurrentModule moduleHostStaleModule)
target_compile_definitions(moduleHostTests PRIVATE
    SFS_CURRENT_MODULE="$<TARGET_FILE:moduleHostCurrentModule>"
    SFS_STALE_MODULE="$<TARGET_FILE:moduleHostStaleModule>")

# Scripts declaring an event type in a .cpp, which must get its traits (the
# build failing is the test): compiled as a game module's scripts are, and,
# where the engine is a shared library, as a game module.
if(SFS_CODEGEN_AVAILABLE)
    set(event_scripts "${CMAKE_CURRENT_SOURCE_DIR}/eventModule/scripts")
    add_library(eventSourcesFixture OBJECT "${event_scripts}/SparkSystem.cpp")
    target_link_libraries(eventSourcesFixture PRIVATE engine)
    target_include_directories(eventSourcesFixture PRIVATE "${event_scripts}")
    target_compile_definitions(eventSourcesFixture PRIVATE SFS_GAME_MODULE)
    sfs_generate_reflection(eventSourcesFixture
        MODULE EventSourcesFixture
        FUNCTION sfsRegisterModule
        FUNCTION_HEADER engine/runtime/scripting/gameModule.h
        INCLUDE_ROOT "${event_scripts}"
        HEADERS "${event_scripts}/SparkSystem.h"
        EVENT_SOURCES "${event_scripts}/SparkSystem.cpp")
    if(ENGINE_LIBRARY_TYPE STREQUAL "SHARED")
        sfs_add_game_module(EventModuleFixture SCRIPTS_DIR "${event_scripts}")
    endif()
endif()

# scriptableObjects/
add_runtime_test(scriptableObjectsTests scriptableObjects/scriptableObjectsTests.cpp)
# Only a static engine counts allocations (allocationMetrics); otherwise the
# test counts them itself, so its no-allocation checks always check.
if(NOT ENGINE_LIBRARY_TYPE STREQUAL "STATIC")
    target_compile_definitions(scriptableObjectsTests PRIVATE SFS_TEST_COUNTS_ALLOCATIONS=1)
endif()
add_runtime_test(renderBackendsTests rendering/renderBackendsTests.cpp)
