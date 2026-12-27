cmake_minimum_required(VERSION 3.22.1)
project(wllink_jni LANGUAGES C CXX)

set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_STANDARD 17)

set(WLLINK_SHARED "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../shared")
set(PREBUILT_ABI "${WLLINK_DEPS_DIR}/${ANDROID_ABI}")

find_package(oboe REQUIRED CONFIG)

add_library(sodium STATIC IMPORTED)
set_target_properties(sodium PROPERTIES
    IMPORTED_LOCATION "${PREBUILT_ABI}/lib/libsodium.a"
    INTERFACE_INCLUDE_DIRECTORIES "${PREBUILT_ABI}/include"
)

add_library(opus STATIC IMPORTED)
set_target_properties(opus PROPERTIES
    IMPORTED_LOCATION "${PREBUILT_ABI}/lib/libopus.a"
    INTERFACE_INCLUDE_DIRECTORIES "${PREBUILT_ABI}/include"
)

add_library(wllink_jni SHARED
    "${WLLINK_SHARED}/proto.c"
    "${WLLINK_SHARED}/noise.c"
    wllink_jni.cpp
)

target_include_directories(wllink_jni PRIVATE
    "${WLLINK_SHARED}"
    "${PREBUILT_ABI}/include"
    "${PREBUILT_ABI}/include/opus"
)

target_compile_options(wllink_jni PRIVATE -O2 -Wall -Wextra)

target_link_libraries(wllink_jni
    sodium
    opus
    oboe::oboe
    log
)
