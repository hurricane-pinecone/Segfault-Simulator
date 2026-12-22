# Editor unit tests for code that doesn't need a window (protocol parsing,
# models). Each test compiles the editor sources it covers.
set(EDITOR_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../src")

function(add_editor_test name source)
    add_executable(${name} ${source} ${ARGN})
    target_include_directories(${name} PRIVATE
        "${EDITOR_SRC_DIR}"
        "${PROJECT_SOURCE_DIR}/engine/lib/glm")
    # Console programs with their own main(), as the runtime tests are (see
    # engine/tests/runtime/CMakeLists.txt): an engine header that includes SDL
    # would otherwise rename main for SDL2main's wrapper on Windows.
    target_compile_definitions(${name} PRIVATE SDL_MAIN_HANDLED)
    if(WIN32)
        target_sources(${name} PRIVATE
            "${PROJECT_SOURCE_DIR}/engine/tests/runtime/sdlMainStub.cpp")
    endif()
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES LABELS editor)
endfunction()

add_editor_test(msgpackTests msgpackTests.cpp "${EDITOR_SRC_DIR}/nvim/msgpack.cpp")
add_editor_test(nvimScreenTests nvimScreenTests.cpp "${EDITOR_SRC_DIR}/nvim/nvimScreen.cpp" "${EDITOR_SRC_DIR}/nvim/msgpack.cpp")

add_editor_test(nvimClientTests nvimClientTests.cpp
    "${EDITOR_SRC_DIR}/nvim/nvimClient.cpp"
    "${EDITOR_SRC_DIR}/nvim/nvimScreen.cpp"
    "${EDITOR_SRC_DIR}/nvim/msgpack.cpp"
    "${EDITOR_SRC_DIR}/build/childProcess.cpp"
    "${EDITOR_SRC_DIR}/build/buildEnvironment.cpp")
target_include_directories(nvimClientTests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/../generated")
target_compile_definitions(nvimClientTests PRIVATE
    SFS_TEST_NVIM_CONFIG="${CMAKE_CURRENT_SOURCE_DIR}/../nvim"
    SFS_TEST_EDITOR_TOOLS="$<TARGET_FILE_DIR:SfsEditor>/tools")
target_link_libraries(nvimClientTests PRIVATE sfs::engine-core)
# With SFS_EDITOR_BUNDLE_TOOLS, the live checks drive the editor's own Neovim.
if(TARGET SfsEditorTools)
    add_dependencies(nvimClientTests SfsEditorTools)
endif()
# The engine config starts the built sfs-lsp (SFS_EDITOR_LSP) in its tests.
if(TARGET sfs-lsp)
    add_dependencies(nvimClientTests sfs-lsp)
endif()

add_editor_test(projectFilesTests projectFilesTests.cpp "${EDITOR_SRC_DIR}/project/project.cpp")
target_link_libraries(projectFilesTests PRIVATE sfs::engine-core)
# The SFS tree's own .clangd must say what a project's says about attributes.
target_compile_definitions(projectFilesTests PRIVATE SFS_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

add_editor_test(gameExporterTests gameExporterTests.cpp
    "${EDITOR_SRC_DIR}/build/gameExporter.cpp"
    "${EDITOR_SRC_DIR}/project/project.cpp")
target_link_libraries(gameExporterTests PRIVATE sfs::engine)

add_editor_test(fieldMigrationTests fieldMigrationTests.cpp "${EDITOR_SRC_DIR}/scripting/fieldMigration.cpp")
target_link_libraries(fieldMigrationTests PRIVATE sfs::engine-core)

add_editor_test(fieldEditsTests fieldEditsTests.cpp "${EDITOR_SRC_DIR}/scene/fieldEdits.cpp")
target_link_libraries(fieldEditsTests PRIVATE sfs::engine-core)

add_editor_test(gltfFilesTests gltfFilesTests.cpp "${EDITOR_SRC_DIR}/assets/gltfFiles.cpp")
target_link_libraries(gltfFilesTests PRIVATE sfs::engine-core)

add_editor_test(historyStepsTests historyStepsTests.cpp "${EDITOR_SRC_DIR}/history/historySteps.cpp")
target_link_libraries(historyStepsTests PRIVATE sfs::engine-core)

add_editor_test(nodeIdUpgradeTests nodeIdUpgradeTests.cpp "${EDITOR_SRC_DIR}/build/nodeIdUpgrade.cpp")
target_link_libraries(nodeIdUpgradeTests PRIVATE sfs::engine)

add_editor_test(referencesTests referencesTests.cpp
    "${EDITOR_SRC_DIR}/scene/references.cpp"
    "${EDITOR_SRC_DIR}/scene/parts.cpp"
    "${EDITOR_SRC_DIR}/scene/unusedOverrides.cpp"
    "${EDITOR_SRC_DIR}/build/fillParts.cpp")
target_link_libraries(referencesTests PRIVATE sfs::engine)

add_editor_test(assetChangesTests assetChangesTests.cpp "${EDITOR_SRC_DIR}/assets/assetChanges.cpp")
target_link_libraries(assetChangesTests PRIVATE sfs::engine-core)

add_editor_test(prefabsTests prefabsTests.cpp
    "${EDITOR_SRC_DIR}/scene/fieldEdits.cpp"
    "${EDITOR_SRC_DIR}/scene/prefabs.cpp"
    "${EDITOR_SRC_DIR}/scene/editorScene.cpp"
    "${EDITOR_SRC_DIR}/scene/gridModule.cpp"
    "${EDITOR_SRC_DIR}/scene/sceneDocument.cpp"
    "${EDITOR_SRC_DIR}/scene/references.cpp"
    "${EDITOR_SRC_DIR}/scene/parts.cpp"
    "${EDITOR_SRC_DIR}/scene/unusedOverrides.cpp"
    "${EDITOR_SRC_DIR}/history/editorHistory.cpp"
    "${EDITOR_SRC_DIR}/history/historySteps.cpp")
target_link_libraries(prefabsTests PRIVATE sfs::engine)

# Relationship types declared in the test get their compile-time traits, as a
# game module's do (the engine's codegen: a host one in a cross build); without
# a codegen to write them, the test is left out.
if(SFS_CODEGEN_EXECUTABLE)
    set(SFS_CODEGEN_COMMAND "${SFS_CODEGEN_EXECUTABLE}")
    set(SFS_CODEGEN_DEPENDS "${SFS_CODEGEN_EXECUTABLE}")
elseif(TARGET sfs-codegen)
    set(SFS_CODEGEN_COMMAND sfs-codegen)
    set(SFS_CODEGEN_DEPENDS sfs-codegen)
endif()
if(SFS_CODEGEN_COMMAND)
    add_editor_test(relationshipsTests relationshipsTests.cpp
        "${EDITOR_SRC_DIR}/scene/deletion.cpp"
        "${EDITOR_SRC_DIR}/scene/fieldEdits.cpp"
        "${EDITOR_SRC_DIR}/scene/prefabs.cpp"
        "${EDITOR_SRC_DIR}/scene/editorScene.cpp"
        "${EDITOR_SRC_DIR}/scene/gridModule.cpp"
        "${EDITOR_SRC_DIR}/scene/sceneDocument.cpp"
        "${EDITOR_SRC_DIR}/scene/references.cpp"
        "${EDITOR_SRC_DIR}/scene/parts.cpp"
        "${EDITOR_SRC_DIR}/scene/unusedOverrides.cpp"
        "${EDITOR_SRC_DIR}/history/editorHistory.cpp"
        "${EDITOR_SRC_DIR}/history/historySteps.cpp")
    target_link_libraries(relationshipsTests PRIVATE sfs::engine)
    sfs_event_traits(relationshipsTests FILES "${CMAKE_CURRENT_SOURCE_DIR}/relationshipsTests.cpp")
endif()

# The New Script templates, written by the editor's own code at the build,
# then reflected by sfs-codegen and compiled as a game module's scripts are
# (a template that doesn't build fails the build); the test checks what they
# register. The writer runs on the build machine, so not in a cross build.
if(SFS_CODEGEN_COMMAND AND NOT CMAKE_CROSSCOMPILING)
    set(template_fixtures "${CMAKE_CURRENT_SOURCE_DIR}/scriptTemplates")
    set(template_scripts "${CMAKE_CURRENT_BINARY_DIR}/templateScripts")
    add_executable(scriptTemplatesWriter "${template_fixtures}/scriptTemplatesWriter.cpp"
        "${EDITOR_SRC_DIR}/scripting/scriptTemplates.cpp"
        "${EDITOR_SRC_DIR}/scripting/scriptFiles.cpp"
        "${EDITOR_SRC_DIR}/platform/paths.cpp")
    target_include_directories(scriptTemplatesWriter PRIVATE "${EDITOR_SRC_DIR}")
    target_link_libraries(scriptTemplatesWriter PRIVATE sfs::engine-core)
    # One header per template (scriptTemplates::kinds()), and the holder of
    # the value types.
    set(template_headers)
    foreach(kind GameObjectScript System Service Component Tag Relationship
            ScriptableObjectTemplate ValueStruct Enum NewsEvent EntityNewsEvent
            Request Holder)
        list(APPEND template_headers "${template_scripts}/Template${kind}.h")
    endforeach()
    add_custom_command(
        OUTPUT ${template_headers}
        COMMAND scriptTemplatesWriter "${template_scripts}"
        COMMAND ${CMAKE_COMMAND} -E copy "${template_fixtures}/TemplateHolder.h"
                "${template_scripts}/TemplateHolder.h"
        DEPENDS scriptTemplatesWriter "${template_fixtures}/TemplateHolder.h"
        COMMENT "Writing the New Script templates"
        VERBATIM)
    add_editor_test(scriptTemplatesTests scriptTemplatesTests.cpp
        "${EDITOR_SRC_DIR}/scripting/scriptTemplates.cpp"
        "${EDITOR_SRC_DIR}/scripting/scriptFiles.cpp"
        "${EDITOR_SRC_DIR}/platform/paths.cpp")
    target_sources(scriptTemplatesTests PRIVATE ${template_headers})
    target_include_directories(scriptTemplatesTests PRIVATE
        "${template_scripts}" "${template_fixtures}")
    target_link_libraries(scriptTemplatesTests PRIVATE sfs::engine)
    sfs_generate_reflection(scriptTemplatesTests
        MODULE TemplateScripts
        FUNCTION tests::registerTemplateScripts
        FUNCTION_HEADER "${template_fixtures}/registerTemplateScripts.h"
        INCLUDE_ROOT "${template_scripts}"
        HEADERS ${template_headers})
endif()

add_editor_test(codeFontTests codeFontTests.cpp "${EDITOR_SRC_DIR}/widgets/codeFont.cpp")
target_link_libraries(codeFontTests PRIVATE sfs::engine)
target_compile_definitions(codeFontTests PRIVATE
    SFS_TEST_FONTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../fonts")

add_editor_test(widgetsTests widgetsTests.cpp "${EDITOR_SRC_DIR}/widgets/widgets.cpp")
target_link_libraries(widgetsTests PRIVATE sfs::engine)

add_editor_test(panelTests panelTests.cpp
    "${EDITOR_SRC_DIR}/panels/consolePanel.cpp"
    "${EDITOR_SRC_DIR}/panels/panel.cpp"
    "${EDITOR_SRC_DIR}/widgets/widgets.cpp")
target_link_libraries(panelTests PRIVATE sfs::engine)

add_editor_test(uiPreviewTests uiPreviewTests.cpp "${EDITOR_SRC_DIR}/panels/uiPreviewDraw.cpp")
target_link_libraries(uiPreviewTests PRIVATE sfs::engine)

add_editor_test(boardCanvasTests boardCanvasTests.cpp "${EDITOR_SRC_DIR}/widgets/boardCanvas.cpp")
target_link_libraries(boardCanvasTests PRIVATE sfs::engine)

add_editor_test(architectureTests architectureTests.cpp
    "${EDITOR_SRC_DIR}/architecture/graph.cpp"
    "${EDITOR_SRC_DIR}/architecture/highlight.cpp"
    "${EDITOR_SRC_DIR}/architecture/layout.cpp"
    "${EDITOR_SRC_DIR}/architecture/positions.cpp"
    "${EDITOR_SRC_DIR}/architecture/routing.cpp"
    "${EDITOR_SRC_DIR}/architecture/generator.cpp"
    "${EDITOR_SRC_DIR}/build/childProcess.cpp")
target_link_libraries(architectureTests PRIVATE sfs::engine)

add_editor_test(selectionTests selectionTests.cpp)
target_link_libraries(selectionTests PRIVATE sfs::engine)

if(NOT WIN32)
    add_editor_test(childProcessTests childProcessTests.cpp
        "${EDITOR_SRC_DIR}/build/childProcess.cpp"
        "${EDITOR_SRC_DIR}/build/buildEnvironment.cpp")
    target_include_directories(childProcessTests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/../generated")
    target_link_libraries(childProcessTests PRIVATE sfs::engine-core)
endif()

add_editor_test(scriptFilesTests scriptFilesTests.cpp "${EDITOR_SRC_DIR}/scripting/scriptFiles.cpp"
    "${EDITOR_SRC_DIR}/platform/paths.cpp")
target_link_libraries(scriptFilesTests PRIVATE sfs::engine-core)

add_editor_test(moduleBuilderTests moduleBuilderTests.cpp
    "${EDITOR_SRC_DIR}/build/moduleBuilder.cpp"
    "${EDITOR_SRC_DIR}/build/buildEnvironment.cpp"
    "${EDITOR_SRC_DIR}/build/childProcess.cpp"
    "${EDITOR_SRC_DIR}/project/project.cpp")
target_include_directories(moduleBuilderTests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/../generated")
target_link_libraries(moduleBuilderTests PRIVATE sfs::engine)
