# wgpu-native, the desktop WebGPU implementation: the prebuilt release for the
# target platform, straight from gfx-rs/wgpu-native, pinned by version and
# checksum. Defines the `webgpu` imported target (headers, the shared library
# and, on Windows, its import library) and target_copy_webgpu_binaries(), which
# stages the shared library beside an executable.

include(FetchContent)

set(SFS_WGPU_NATIVE_VERSION "29.0.1.1")

# The release archives, each with the SHA-256 GitHub lists for it.
set(sfsWgpuHash_linux-x86_64 "95a4d90c071005a98d03eab348beaa6b07e16eb00d1dcdb9f8348f75eb97ec5a")
set(sfsWgpuHash_linux-aarch64 "015fcdf1dbae82e614a783cc38017e5399ae0927a889fe9b69c9b664bc61b47a")
set(sfsWgpuHash_windows-x86_64-gnu "d471e3614733c1d4ddd61bfd19868356477d0d37bf531bf8c6cb64a7f579bd2a")
set(sfsWgpuHash_windows-x86_64-msvc "7e67d7445c42aeb85e30f88930fd8d7d83ee769e3390aeb1ada75ebf3cf78132")
set(sfsWgpuHash_windows-aarch64-msvc "4a876421a8c1e5fe72f849b3722214280fe485cb1c56f77f8b0c82414be5b29f")
set(sfsWgpuHash_macos-x86_64 "8e2f7378548ddd0e2cf21e7d864dda46e953f0af724855a33778b85ead206d41")
set(sfsWgpuHash_macos-aarch64 "a5797a37b1adf720bcd5dcffb291edbbd5b7b14be0a3874c28e6393a655a7a3e")

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$")
    set(sfsWgpuArch "x86_64")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64|armv8)$")
    set(sfsWgpuArch "aarch64")
else()
    message(FATAL_ERROR "wgpu-native has no prebuilt release for the processor '${CMAKE_SYSTEM_PROCESSOR}'")
endif()

if(WIN32)
    if(MSVC)
        set(sfsWgpuPlatform "windows-${sfsWgpuArch}-msvc")
        set(sfsWgpuRuntime "wgpu_native.dll")
        set(sfsWgpuImplib "wgpu_native.dll.lib")
    else()
        set(sfsWgpuPlatform "windows-${sfsWgpuArch}-gnu")
        set(sfsWgpuRuntime "wgpu_native.dll")
        set(sfsWgpuImplib "libwgpu_native.dll.a")
    endif()
elseif(APPLE)
    set(sfsWgpuPlatform "macos-${sfsWgpuArch}")
    set(sfsWgpuRuntime "libwgpu_native.dylib")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(sfsWgpuPlatform "linux-${sfsWgpuArch}")
    set(sfsWgpuRuntime "libwgpu_native.so")
else()
    message(FATAL_ERROR "wgpu-native has no prebuilt release for the system '${CMAKE_SYSTEM_NAME}'")
endif()

if(NOT DEFINED sfsWgpuHash_${sfsWgpuPlatform})
    message(FATAL_ERROR "wgpu-native ${SFS_WGPU_NATIVE_VERSION} has no prebuilt release for ${sfsWgpuPlatform}")
endif()

FetchContent_Declare(wgpuNative
    URL "https://github.com/gfx-rs/wgpu-native/releases/download/v${SFS_WGPU_NATIVE_VERSION}/wgpu-${sfsWgpuPlatform}-release.zip"
    URL_HASH "SHA256=${sfsWgpuHash_${sfsWgpuPlatform}}"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(wgpuNative)

set(SFS_WGPU_NATIVE_DIR "${wgpunative_SOURCE_DIR}")

add_library(webgpu SHARED IMPORTED GLOBAL)
set_target_properties(webgpu PROPERTIES
    IMPORTED_LOCATION "${SFS_WGPU_NATIVE_DIR}/lib/${sfsWgpuRuntime}"
    INTERFACE_INCLUDE_DIRECTORIES "${SFS_WGPU_NATIVE_DIR}/include;${SFS_WGPU_NATIVE_DIR}/include/webgpu"
    INTERFACE_COMPILE_DEFINITIONS WEBGPU_BACKEND_WGPU)
if(WIN32)
    set_target_properties(webgpu PROPERTIES
        IMPORTED_IMPLIB "${SFS_WGPU_NATIVE_DIR}/lib/${sfsWgpuImplib}")
elseif(NOT APPLE)
    # The release's library has no SONAME, so link it by path.
    set_target_properties(webgpu PROPERTIES IMPORTED_NO_SONAME TRUE)
endif()

# Copies wgpu-native's shared library next to the target's output after it's built.
function(target_copy_webgpu_binaries target)
    get_target_property(runtimeLib webgpu IMPORTED_LOCATION)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${runtimeLib}" "$<TARGET_FILE_DIR:${target}>"
        COMMENT "Copying '${runtimeLib}' to '$<TARGET_FILE_DIR:${target}>'...")
endfunction()
