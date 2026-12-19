#!/usr/bin/env bash
# Configure, build, test and optionally install engine_memory.
#
# Usage:
#   ./scripts/build.sh [options]
#
# Options:
#   -c, --config <Debug|Release|RelWithDebInfo|MinSizeRel>  (default: Release)
#   -b, --build-dir <dir>                                   (default: build)
#   -g, --generator <generator>                             (default: CMake default)
#   -a, --arch <arch>                                       (Windows VS generator, default x64)
#   -p, --prefix <dir>                                      install prefix
#       --asan                                              enable AddressSanitizer
#       --no-tests                                          skip tests build/run
#       --no-bench                                          skip benchmark target
#       --clean                                             delete build dir first
#       --install                                           run cmake --install
#       --run-bench                                         run benchmark after build
#   -h, --help
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CONFIG="Release"
BUILD_DIR="$ROOT/build"
GENERATOR=""
ARCH="x64"
PREFIX=""
ASAN="OFF"
BUILD_TESTS="ON"
BUILD_BENCH="ON"
CLEAN=0
INSTALL=0
RUN_BENCH=0
CMAKE_BIN="${CMAKE:-cmake}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        -c|--config) CONFIG="$2"; shift 2 ;;
        -b|--build-dir) BUILD_DIR="$2"; shift 2 ;;
        -g|--generator) GENERATOR="$2"; shift 2 ;;
        -a|--arch) ARCH="$2"; shift 2 ;;
        -p|--prefix) PREFIX="$2"; shift 2 ;;
        --asan) ASAN="ON"; shift ;;
        --no-tests) BUILD_TESTS="OFF"; shift ;;
        --no-bench) BUILD_BENCH="OFF"; shift ;;
        --clean) CLEAN=1; shift ;;
        --install) INSTALL=1; shift ;;
        --run-bench) RUN_BENCH=1; shift ;;
        -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
done

if [[ "$CLEAN" -eq 1 && -d "$BUILD_DIR" ]]; then
    echo "Removing $BUILD_DIR"
    rm -rf "$BUILD_DIR"
fi

CONFIGURE_ARGS=(
    -S "$ROOT"
    -B "$BUILD_DIR"
    "-DENGINE_MEMORY_BUILD_TESTS=$BUILD_TESTS"
    "-DENGINE_MEMORY_BUILD_BENCH=$BUILD_BENCH"
    "-DENGINE_MEMORY_ASAN=$ASAN"
)
if [[ -n "$GENERATOR" ]]; then
    CONFIGURE_ARGS+=(-G "$GENERATOR")
    if [[ "$GENERATOR" == Visual\ Studio* ]]; then
        CONFIGURE_ARGS+=(-A "$ARCH")
    fi
fi
if [[ -n "$PREFIX" ]]; then
    CONFIGURE_ARGS+=("-DCMAKE_INSTALL_PREFIX=$PREFIX")
fi

echo "==> Configuring ($CONFIG)"
"$CMAKE_BIN" "${CONFIGURE_ARGS[@]}"

echo "==> Building ($CONFIG)"
"$CMAKE_BIN" --build "$BUILD_DIR" --config "$CONFIG" --parallel

if [[ "$BUILD_TESTS" == "ON" ]]; then
    echo "==> Running tests ($CONFIG)"
    ctest --test-dir "$BUILD_DIR" -C "$CONFIG" --output-on-failure
fi

if [[ "$RUN_BENCH" -eq 1 && "$BUILD_BENCH" == "ON" ]]; then
    echo "==> Running benchmark"
    BENCH_PATH="$(find "$BUILD_DIR" -type f -name 'engine_memory_bench*' -perm -111 2>/dev/null | head -n 1 || true)"
    if [[ -z "$BENCH_PATH" ]]; then
        BENCH_PATH="$(find "$BUILD_DIR" -type f -iname 'engine_memory_bench.exe' 2>/dev/null | head -n 1 || true)"
    fi
    if [[ -z "$BENCH_PATH" ]]; then
        echo "Benchmark executable not found." >&2
        exit 1
    fi
    "$BENCH_PATH"
fi

if [[ "$INSTALL" -eq 1 ]]; then
    echo "==> Installing"
    "$CMAKE_BIN" --install "$BUILD_DIR" --config "$CONFIG"
fi

echo "==> Done ($CONFIG)"
