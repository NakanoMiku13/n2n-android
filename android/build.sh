#!/bin/bash
#
# Build script for n2n Android native library
#
# Prerequisites:
#   - Android NDK installed
#   - ANDROID_NDK environment variable set (or pass as argument)
#   - CMake installed
#
# Usage:
#   ./build.sh                    # Build all architectures
#   ./build.sh arm64-v8a          # Build specific architecture
#   ./build.sh clean              # Clean build artifacts
#
# Environment variables:
#   ANDROID_NDK     - Path to Android NDK (required)
#   ANDROID_API     - Minimum API level (default: 21)
#   OUTPUT_DIR      - Output directory (default: ./output)
#

set -e  # Exit on error

# Colors for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

# Configuration
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ANDROID_API=${ANDROID_API:-21}
OUTPUT_DIR=${OUTPUT_DIR:-"$SCRIPT_DIR/output"}

# Supported architectures
ARCHS=("arm64-v8a" "armeabi-v7a" "x86_64" "x86")

# Functions
log_info() {
    echo -e "${GREEN}[INFO]${NC} $1"
}

log_warn() {
    echo -e "${YELLOW}[WARN]${NC} $1"
}

log_error() {
    echo -e "${RED}[ERROR]${NC} $1"
}

check_ndk() {
    if [ -z "$ANDROID_NDK" ]; then
        # Try to find NDK in common locations
        if [ -d "$HOME/Android/Sdk/ndk" ]; then
            # Find the latest NDK version
            ANDROID_NDK=$(ls -d $HOME/Android/Sdk/ndk/*/ 2>/dev/null | sort -V | tail -1)
        elif [ -d "$ANDROID_HOME/ndk" ]; then
            ANDROID_NDK=$(ls -d $ANDROID_HOME/ndk/*/ 2>/dev/null | sort -V | tail -1)
        fi
    fi

    if [ -z "$ANDROID_NDK" ] || [ ! -d "$ANDROID_NDK" ]; then
        log_error "ANDROID_NDK not set or not found"
        log_error "Please set ANDROID_NDK environment variable to your NDK path"
        log_error "Example: export ANDROID_NDK=\$HOME/Android/Sdk/ndk/25.2.9519653"
        exit 1
    fi

    TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake"
    if [ ! -f "$TOOLCHAIN_FILE" ]; then
        log_error "CMake toolchain file not found: $TOOLCHAIN_FILE"
        exit 1
    fi

    log_info "Using NDK: $ANDROID_NDK"
}

check_cmake() {
    if ! command -v cmake &> /dev/null; then
        log_error "CMake not found. Please install CMake."
        exit 1
    fi
    log_info "Using CMake: $(cmake --version | head -1)"
}

build_arch() {
    local arch=$1
    local build_dir="$SCRIPT_DIR/build/$arch"
    local lib_output="$OUTPUT_DIR/lib/$arch"

    log_info "Building for $arch..."

    # Create build directory
    mkdir -p "$build_dir"
    cd "$build_dir"

    # Run CMake
    cmake \
        -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI="$arch" \
        -DANDROID_PLATFORM="android-$ANDROID_API" \
        -DCMAKE_BUILD_TYPE=Release \
        "$SCRIPT_DIR"

    # Build
    cmake --build . --config Release -- -j$(nproc 2>/dev/null || echo 4)

    # Copy output
    mkdir -p "$lib_output"
    cp libn2n_android.so "$lib_output/"

    log_info "Built $arch -> $lib_output/libn2n_android.so"

    cd "$SCRIPT_DIR"
}

clean() {
    log_info "Cleaning build artifacts..."
    rm -rf "$SCRIPT_DIR/build"
    rm -rf "$OUTPUT_DIR"
    log_info "Clean complete"
}

copy_headers() {
    local include_dir="$OUTPUT_DIR/include"
    mkdir -p "$include_dir"
    cp "$SCRIPT_DIR/n2n_android.h" "$include_dir/"
    log_info "Copied headers to $include_dir"
}

print_usage() {
    echo "Usage: $0 [command|architecture]"
    echo ""
    echo "Commands:"
    echo "  clean           Clean build artifacts"
    echo "  help            Show this help"
    echo ""
    echo "Architectures:"
    echo "  arm64-v8a       Build for ARM64 (64-bit)"
    echo "  armeabi-v7a     Build for ARM (32-bit)"
    echo "  x86_64          Build for x86_64 (emulator)"
    echo "  x86             Build for x86 (emulator)"
    echo "  all             Build all architectures (default)"
    echo ""
    echo "Environment variables:"
    echo "  ANDROID_NDK     Path to Android NDK"
    echo "  ANDROID_API     Minimum API level (default: 21)"
    echo "  OUTPUT_DIR      Output directory (default: ./output)"
}

# Main
main() {
    case "${1:-all}" in
        clean)
            clean
            ;;
        help|--help|-h)
            print_usage
            ;;
        all)
            check_ndk
            check_cmake
            for arch in "${ARCHS[@]}"; do
                build_arch "$arch"
            done
            copy_headers
            log_info "Build complete! Output in: $OUTPUT_DIR"
            ;;
        arm64-v8a|armeabi-v7a|x86_64|x86)
            check_ndk
            check_cmake
            build_arch "$1"
            copy_headers
            log_info "Build complete! Output in: $OUTPUT_DIR"
            ;;
        *)
            log_error "Unknown command or architecture: $1"
            print_usage
            exit 1
            ;;
    esac
}

main "$@"
