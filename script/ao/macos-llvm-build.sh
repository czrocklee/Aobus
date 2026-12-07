#!/usr/bin/env bash
# Builds the relocatable LLVM toolchain archive pinned by macos-llvm-toolchain.json
# for the host architecture. The CMake configuration follows Homebrew's llvm
# formula on macOS so the archive is a drop-in replacement for its keg, minus
# the PGO bootstrap and the projects, runtimes and optional libraries Aobus does
# not use.
set -euo pipefail

if [[ $# -ne 2 ]]; then
    printf 'usage: %s <work-directory> <output-directory>\n' "$0" >&2
    exit 64
fi

lock="$(cd "$(dirname "$0")" && pwd)/macos-llvm-toolchain.json"
mkdir -p "$1" "$2"
work="$(cd "$1" && pwd)"
output="$(cd "$2" && pwd)"

field() {
    plutil -extract "$1" raw -o - "$lock"
}

version="$(field version)"
source_sha256="$(field sourceSha256)"
deployment_target="$(field deploymentTarget)"
arch="$(uname -m)"
case "$arch" in
    arm64 | x86_64) ;;
    *)
        printf 'unsupported macOS architecture: %s\n' "$arch" >&2
        exit 1
        ;;
esac
name="llvm-$version-$arch-apple-darwin"

sha256_of() {
    shasum -a 256 "$1" | cut -d ' ' -f 1
}

tarball="$work/llvm-project-$version.src.tar.xz"
if [[ ! -f "$tarball" || "$(sha256_of "$tarball")" != "$source_sha256" ]]; then
    curl -fL --retry 3 -o "$tarball.partial" \
        "https://github.com/llvm/llvm-project/releases/download/llvmorg-$version/llvm-project-$version.src.tar.xz"
    mv "$tarball.partial" "$tarball"
fi
if [[ "$(sha256_of "$tarball")" != "$source_sha256" ]]; then
    printf 'llvm-project %s source does not match the locked SHA-256\n' "$version" >&2
    exit 1
fi

source="$work/llvm-project-$version.src"
build="$work/build"
stage="$work/stage"
rm -rf "$source" "$build" "$stage"
tar -xf "$tarball" -C "$work"

export MACOSX_DEPLOYMENT_TARGET="$deployment_target"
cmake -S "$source/llvm" -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$stage/$name" \
    -DCMAKE_C_COMPILER="$(xcrun --find clang)" \
    -DCMAKE_CXX_COMPILER="$(xcrun --find clang++)" \
    -DLLVM_ENABLE_PROJECTS="clang;clang-tools-extra" \
    -DLLVM_ENABLE_RUNTIMES="compiler-rt;libcxx;libcxxabi;libunwind" \
    -DLLVM_TARGETS_TO_BUILD="AArch64;X86" \
    -DLLVM_BUILD_EXTERNAL_COMPILER_RT=ON \
    -DLLVM_LINK_LLVM_DYLIB=ON \
    -DLLVM_ENABLE_EH=OFF \
    -DLLVM_ENABLE_RTTI=ON \
    -DLLVM_ENABLE_FFI=OFF \
    -DLLVM_ENABLE_Z3_SOLVER=OFF \
    -DLLVM_ENABLE_ZSTD=OFF \
    -DLLVM_INCLUDE_BENCHMARKS=OFF \
    -DLLVM_INCLUDE_DOCS=OFF \
    -DLLVM_INCLUDE_EXAMPLES=OFF \
    -DLLVM_INCLUDE_TESTS=OFF \
    -DLLVM_INSTALL_UTILS=ON \
    -DLLVM_OPTIMIZED_TABLEGEN=ON \
    -DLLVM_PARALLEL_LINK_JOBS="${AOBUS_LLVM_LINK_JOBS:-2}" \
    -DLLVM_USE_RELATIVE_PATHS_IN_FILES=ON \
    -DLLVM_SOURCE_PREFIX=. \
    -DLLVM_CREATE_XCODE_TOOLCHAIN=OFF \
    -DLLVM_ENABLE_LIBCXX=ON \
    -DCLANG_FORCE_MATCHING_LIBCLANG_SOVERSION=OFF \
    -DCLANG_CONFIG_FILE_SYSTEM_DIR=../etc/clang \
    -DCLANG_USE_XCSELECT=ON \
    -DLIBCXX_ENABLE_VENDOR_AVAILABILITY_ANNOTATIONS=ON \
    -DLIBCXX_INSTALL_MODULES=ON \
    -DLIBCXX_PSTL_BACKEND=libdispatch \
    -DLIBCXX_INSTALL_LIBRARY_DIR=lib/c++ \
    -DLIBCXXABI_INSTALL_LIBRARY_DIR=lib/c++ \
    -DLIBUNWIND_INSTALL_LIBRARY_DIR=lib/unwind \
    "-DRUNTIMES_CMAKE_ARGS=-DCMAKE_INSTALL_RPATH=@loader_path|@loader_path/../unwind" \
    "-DBUILTINS_CMAKE_ARGS=-DCOMPILER_RT_ENABLE_IOS=OFF;-DCOMPILER_RT_ENABLE_WATCHOS=OFF;-DCOMPILER_RT_ENABLE_TVOS=OFF"
cmake --build "$build"
cmake --install "$build"

archive="$output/$name.tar.xz"
tar -C "$stage" -cJf "$archive" "$name"
(cd "$output" && shasum -a 256 "$name.tar.xz" >"$name.tar.xz.sha256")
printf 'Built %s\n' "$archive"
