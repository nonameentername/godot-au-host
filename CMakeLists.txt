cmake_minimum_required(VERSION 3.15)

set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "" FORCE)

set(VCPKG_FEATURE_FLAGS versions)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/platform/vcpkg/triplets")
    list(APPEND VCPKG_OVERLAY_TRIPLETS "${CMAKE_CURRENT_SOURCE_DIR}/platform/vcpkg/triplets")
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/platform/vcpkg/ports")
    list(APPEND VCPKG_OVERLAY_PORTS "${CMAKE_CURRENT_SOURCE_DIR}/platform/vcpkg/ports")
endif()
set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/modules/vcpkg/scripts/buildsystems/vcpkg.cmake" CACHE STRING "Vcpkg toolchain file")

if(OSXCROSS_TARGET)
    if(CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64")
        set(VCPKG_TARGET_TRIPLET "x64-osxcross")
        set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/platform/osxcross/osx-x64.cmake")
    elseif(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
        set(VCPKG_TARGET_TRIPLET "arm64-osxcross")
        set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/platform/osxcross/osx-arm64.cmake")
    endif()
endif()

project(godot-au-host VERSION 0.1.0 LANGUAGES C CXX)

if(NOT APPLE)
    message(FATAL_ERROR "godot-au-host only targets macOS (Audio Units). Build on macOS or via ./platform/osxcross/build_*.sh.")
endif()

file(WRITE "${CMAKE_BINARY_DIR}/.gdignore" "")

message(STATUS "VCPKG_TARGET_TRIPLET: ${VCPKG_TARGET_TRIPLET}")
message(STATUS "CMAKE_TOOLCHAIN_FILE: ${CMAKE_TOOLCHAIN_FILE}")

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN TRUE)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

option(ENABLE_ASAN "Enable AddressSanitizer (address,undefined)" OFF)
option(AU_HOST_BUILD_TESTS "Build self-contained simple AU test plugin" ON)

find_package(audio-plugin-host CONFIG REQUIRED)

add_library(audio_plugin_host_au SHARED
    ${CMAKE_CURRENT_SOURCE_DIR}/src/au_host.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/au_host.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/au_backend.cpp
)

set_target_properties(audio_plugin_host_au PROPERTIES
    OUTPUT_NAME "audio_plugin_host_au"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/backends"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/backends"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

target_include_directories(audio_plugin_host_au PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(audio_plugin_host_au PRIVATE
    audio-plugin-host::backend-headers
    "-framework AudioToolbox"
    "-framework CoreFoundation"
    "-framework CoreGraphics"
    "-framework AppKit"
    objc
)

if(AU_HOST_BUILD_TESTS)
    set(SIMPLE_AU_BUNDLE_DIR "${CMAKE_BINARY_DIR}/tests/simple_plugin.component")

    add_library(simple_plugin MODULE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/simple_plugin/simple_plugin.cpp
    )

    target_link_libraries(simple_plugin PRIVATE
        "-framework AudioToolbox"
        "-framework CoreFoundation"
    )

    set_target_properties(simple_plugin PROPERTIES
        PREFIX ""
        OUTPUT_NAME "simple_plugin"
        SUFFIX ""
        LIBRARY_OUTPUT_DIRECTORY "${SIMPLE_AU_BUNDLE_DIR}/Contents/MacOS"
        RUNTIME_OUTPUT_DIRECTORY "${SIMPLE_AU_BUNDLE_DIR}/Contents/MacOS"
    )

    add_custom_command(TARGET simple_plugin POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${SIMPLE_AU_BUNDLE_DIR}/Contents"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/simple_plugin/Info.plist"
            "${SIMPLE_AU_BUNDLE_DIR}/Contents/Info.plist"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/simple_plugin/PkgInfo"
            "${SIMPLE_AU_BUNDLE_DIR}/Contents/PkgInfo"
    )
endif()

if(ENABLE_ASAN)
    message(STATUS "Building with AddressSanitizer instrumentation")
    target_compile_options(audio_plugin_host_au PRIVATE -fsanitize=address -fno-omit-frame-pointer -g)
    target_link_options(audio_plugin_host_au PRIVATE -fsanitize=address)
endif()
