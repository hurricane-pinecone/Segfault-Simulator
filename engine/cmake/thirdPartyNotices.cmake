# Writes the third-party notices shipped beside the editor and the player, and
# copied into every export: each library the engine, editor and player use,
# with its licence text, as Godot's COPYRIGHT.txt. Run at build time:
#
#   cmake -DOUTPUT=<file> -DENGINE_LIB=<engine/lib> -DTRACY=ON|OFF
#         -DFETCHED=<name|version|licence|file@@...>
#         -DCONAN_LICENSES=<generators>/third-party-licenses.txt
#         -P thirdPartyNotices.cmake
#
# The vendored libraries' texts come from engine/lib, the fetched ones' from
# their sources (FETCHED; a file of "-" when the download carries none), and
# the Conan packages' from the file conanfile.py's generate() writes with
# every package the build links (rerun `conan install` once if it's missing).

cmake_minimum_required(VERSION 3.20)

# name|version|licence|its file, under engine/lib. Tracy is linked into
# RelWithDebInfo builds only.
set(vendored
    "FastNoiseLite|1.1.1|MIT|FastNoiseLite/LICENSE"
    "GLM|1.0.3|MIT (the Happy Bunny licence is its alternative)|glm/copying.txt"
    "Dear ImGui backends|1.92.7-docking|MIT|imgui/LICENSE.txt"
    "Lua|5.4.8|MIT|lua/LICENSE"
    "JSON for Modern C++ (nlohmann)|3.12.0|MIT|nlohmann/LICENSE.MIT")

if(TRACY)
    list(APPEND vendored "Tracy Profiler|0.13.1|BSD-3-Clause|tracy/LICENSE")
endif()

set(notices "Third-party notices\n===================\n\n")
string(APPEND notices
    "This program uses the libraries below. Each is listed with its version,\n"
    "its licence and the licence's text, as its authors ask.\n")

# One library's section: its heading, underlined, then its licence text.
function(append_section heading text)
    string(LENGTH "${heading}" length)
    string(REPEAT "-" ${length} rule)
    string(STRIP "${text}" text)
    set(notices "${notices}\n\n${heading}\n${rule}\n\n${text}\n" PARENT_SCOPE)
endfunction()

string(REPLACE "@@" ";" fetched "${FETCHED}")

foreach(entry IN LISTS vendored fetched)
    string(REPLACE "|" ";" parts "${entry}")
    list(GET parts 0 name)
    list(GET parts 1 version)
    list(GET parts 2 licence)
    list(GET parts 3 file)

    if(NOT IS_ABSOLUTE "${file}" AND NOT file STREQUAL "-")
        set(file "${ENGINE_LIB}/${file}")
    endif()

    if(EXISTS "${file}")
        file(READ "${file}" text)
    else()
        set(text "Licensed under ${licence}; its download carries no licence file.")
    endif()

    append_section("${name} ${version} (${licence})" "${text}")
endforeach()

if(EXISTS "${CONAN_LICENSES}")
    file(READ "${CONAN_LICENSES}" conan)
    string(APPEND notices "\n\n${conan}\n")
else()
    message(WARNING "No ${CONAN_LICENSES}: the Conan packages' licences are "
                    "missing from the third-party notices (run conan install)")
endif()

file(WRITE "${OUTPUT}.part" "${notices}")
file(COPY_FILE "${OUTPUT}.part" "${OUTPUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${OUTPUT}.part")
