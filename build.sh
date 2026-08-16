#!/usr/bin/env bash
#
# build.sh - compiles the ZAF packer/unpacker into a single binary.
#
# Layout expected (relative to this script):
#   main.c
#   create_directories.cpp
#   directory_structure.cpp
#   file_creator.cpp
#   headers/version.h
#   headers/zaf_types.h
#
# Usage:
#   ./build.sh            # builds ./zaf
#   ./build.sh clean      # removes build artifacts

set -euo pipefail
cd "$(dirname "$0")"

CC=${CC:-gcc}
CXX=${CXX:-g++}
OUT=${OUT:-zaf}

C_STD="-std=c11"
CXX_STD="-std=c++17"
WARN_FLAGS="-Wall -Wextra"

C_SOURCES="main.c"
CXX_SOURCES="create_directories.cpp directory_structure.cpp file_creator.cpp"

if [[ "${1:-}" == "clean" ]]; then
    echo "Cleaning build artifacts..."
    rm -f -- *.o "$OUT"
    exit 0
fi

echo "Compiling C sources..."
$CC $C_STD $WARN_FLAGS -c $C_SOURCES

echo "Compiling C++ sources..."
$CXX $CXX_STD $WARN_FLAGS -c $CXX_SOURCES

echo "Linking..."
OBJS=$(echo $C_SOURCES $CXX_SOURCES | tr ' ' '\n' | sed -E 's/\.(c|cpp)$/.o/' | tr '\n' ' ')
# -lstdc++fs is required for std::filesystem on older GCC/libstdc++ (pre-9);
# it's a harmless no-op flag to pass on newer toolchains where filesystem
# support is already part of the standard library.
$CXX $CXX_STD $WARN_FLAGS -o "$OUT" $OBJS -lstdc++fs

echo "Build complete: ./$OUT"
echo "Usage:"
echo "  ./$OUT pack   <directoryPath> <archiveName>   # writes <archiveName>.zaf"
echo "  ./$OUT unpack <directoryPath> <archiveName>   # reads <archiveName>.zaf"