# CMakeLists.txt for n2n Android build
#
# Usage with Android NDK:
#   mkdir build && cd build
#   cmake -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK/build/cmake/android.toolchain.cmake \
#         -DANDROID_ABI=arm64-v8a \
#         -DANDROID_PLATFORM=android-21 \
#         ..
#   make

cmake_minimum_required(VERSION 3.10)
project(n2n_android C)

# Android-specific settings
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall -O2 -DNDEBUG")

# Define __ANDROID__ if not already defined by toolchain
add_definitions(-D__ANDROID__)
add_definitions(-DSKIP_MULTICAST_PEERS_DISCOVERY)  # Simplify for Android

# Include directories
include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}
)

# Core n2n source files (from src/)
set(N2N_CORE_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/n2n.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/edge_utils.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/wire.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/hexdump.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/minilzo.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/header_encryption.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/pearson.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/random_numbers.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/auth.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/curve25519.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/sn_selection.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/network_traffic_filter.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/n2n_regex.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/edge_management.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/management.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/json.c
)

# Transform/encryption sources
set(N2N_TRANSFORM_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/transform_null.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/transform_tf.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/transform_aes.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/transform_cc20.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/transform_speck.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/transform_lzo.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/aes.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/tf.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/cc20.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/speck.c
)

# Android-specific sources
set(N2N_ANDROID_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/tuntap_android.c
    ${CMAKE_CURRENT_SOURCE_DIR}/n2n_android.c
)

# Build shared library
add_library(n2n_android SHARED
    ${N2N_CORE_SOURCES}
    ${N2N_TRANSFORM_SOURCES}
    ${N2N_ANDROID_SOURCES}
)

# Link required libraries
target_link_libraries(n2n_android
    log     # Android logging
)

# Set library properties
set_target_properties(n2n_android PROPERTIES
    OUTPUT_NAME "n2n_android"
    VERSION 3.0.0
    SOVERSION 3
)

# Optional: Build with OpenSSL if available
find_package(OpenSSL QUIET)
if(OPENSSL_FOUND)
    target_compile_definitions(n2n_android PRIVATE HAVE_LIBCRYPTO)
    target_include_directories(n2n_android PRIVATE ${OPENSSL_INCLUDE_DIR})
    target_link_libraries(n2n_android ${OPENSSL_CRYPTO_LIBRARY})
    message(STATUS "Building with OpenSSL support")
else()
    message(STATUS "Building without OpenSSL (using built-in crypto)")
endif()

# Optional: Build with ZSTD if available
find_package(zstd QUIET)
if(zstd_FOUND)
    target_compile_definitions(n2n_android PRIVATE HAVE_ZSTD)
    target_link_libraries(n2n_android zstd::libzstd_shared)
    # Add zstd transform
    target_sources(n2n_android PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src/transform_zstd.c)
    message(STATUS "Building with ZSTD compression")
else()
    message(STATUS "Building without ZSTD compression")
endif()

# Install target
install(TARGETS n2n_android
    LIBRARY DESTINATION lib
    ARCHIVE DESTINATION lib
)

install(FILES n2n_android.h
    DESTINATION include
)
