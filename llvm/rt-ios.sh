#!/bin/bash
# compiler-rt's builtins for iOS apps (libclang_rt.ios.a: __isPlatformVersionAtLeast for `@available` and
# `#available`, and the rest of the builtins), from the same LLVM source, built by a Mac build of its clang.
# Usage: rt-ios.sh LLVM_SRC BUILD LLVM_BIN  → BUILD/lib/darwin/libclang_rt.ios.a (for data.sh)
set -euo pipefail
SRC=$1; BUILD=$2; BIN=$3
cmake -G Ninja -S "$SRC/compiler-rt" -B "$BUILD" -DCMAKE_BUILD_TYPE=MinSizeRel \
  -DCMAKE_C_COMPILER="$BIN/clang" -DCMAKE_CXX_COMPILER="$BIN/clang++" -DCOMPILER_RT_STANDALONE_BUILD=ON \
  -DCOMPILER_RT_BUILD_BUILTINS=ON -DCOMPILER_RT_BUILD_SANITIZERS=OFF -DCOMPILER_RT_BUILD_XRAY=OFF \
  -DCOMPILER_RT_BUILD_LIBFUZZER=OFF -DCOMPILER_RT_BUILD_PROFILE=OFF -DCOMPILER_RT_BUILD_MEMPROF=OFF \
  -DCOMPILER_RT_BUILD_ORC=OFF -DCOMPILER_RT_BUILD_CTX_PROFILE=OFF -DCOMPILER_RT_ENABLE_IOS=ON \
  -DCOMPILER_RT_ENABLE_WATCHOS=OFF -DCOMPILER_RT_ENABLE_TVOS=OFF -DCOMPILER_RT_ENABLE_XROS=OFF \
  -DDARWIN_ios_BUILTIN_ARCHS=arm64 -DDARWIN_iossim_BUILTIN_ARCHS=arm64 -DDARWIN_osx_BUILTIN_ARCHS=arm64 > /dev/null
ninja -C "$BUILD" lib/darwin/libclang_rt.ios.a > /dev/null
