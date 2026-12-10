# Installs the engine SDK for game modules. cmake --install goes into a staging folder beside the build, where it keeps
# each source file's time and so copies again only what the build changed; then only the files whose contents differ
# from the SDK's are copied into it, each stamped with the time it's installed. A header changed before a game module
# was last compiled, but installed after, then looks newer than the module's objects, so they're rebuilt against it;
# and an install that changes nothing touches nothing, so it rebuilds no module.
#
#   cmake -DBUILD=<engine build dir> -DPREFIX=<sdk dir> -P installSdk.cmake
cmake_minimum_required(VERSION 3.21)

set(staging "${BUILD}/sdk-staging")
execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${BUILD}" --prefix "${staging}"
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message("${out}${err}")
    message(FATAL_ERROR "Installing the engine SDK failed (${result})")
endif()

# Every file the install has: what cmake --install just copied into the staging folder is compared with the SDK's, and
# so is anything newer than the SDK's copy (left by an install stopped before it was done).
string(REGEX MATCHALL "-- (Installing|Up-to-date): [^\n]+" listed "${out}")
set(changed 0)
foreach(line IN LISTS listed)
    string(REGEX REPLACE "^-- [^:]+: " "" staged "${line}")
    if(IS_DIRECTORY "${staged}")
        continue()
    endif()
    file(RELATIVE_PATH relative "${staging}" "${staged}")
    set(installed "${PREFIX}/${relative}")
    if(NOT line MATCHES "^-- Installing" AND NOT "${staged}" IS_NEWER_THAN "${installed}")
        continue()
    endif()
    if(EXISTS "${installed}")
        file(SHA256 "${staged}" stagedHash)
        file(SHA256 "${installed}" installedHash)
        if(stagedHash STREQUAL installedHash)
            continue()
        endif()
    endif()
    get_filename_component(folder "${installed}" DIRECTORY)
    file(MAKE_DIRECTORY "${folder}")
    file(COPY_FILE "${staged}" "${installed}")
    file(TOUCH_NOCREATE "${installed}")
    message("-- Installing: ${installed}")
    math(EXPR changed "${changed} + 1")
endforeach()
message("-- The engine SDK in ${PREFIX}: ${changed} changed files installed")
