#!/bin/bash
# Configures cmark and the Swift compiler (C++, SwiftCompilerSources and swift-syntax, static) for iOS arm64, on the
# LLVM 23 that llvm/configure.sh builds for the app (with patches/llvm23-for-swift.patch), to be linked into
# llvm.framework next to clang. Like LLVM, it is built to run inside the app (llvm/ios-prefix.h).
# Usage: configure-ios.sh SWIFT_SRC CMARK_SRC LLVM_BUILD NATIVE_LLVM_BUILD NATIVE_SWIFT_BUILD BUILD_ROOT IOS_SYSTEM_XCFRAMEWORK
#   LLVM_BUILD: the iOS LLVM build; NATIVE_*: the Mac builds (census-mac.sh), whose tools run during the build.
#   Writes BUILD_ROOT/cmark-iphoneos and BUILD_ROOT/swift-iphoneos.
set -euo pipefail
SWIFT=$1; CMARK_SRC=$2; LLVM=$3; NATIVE_LLVM=$4; NATIVE_SWIFT=$5; ROOT=$6; IOS_SYSTEM=$7
HERE=$(cd "$(dirname "$0")" && pwd)
SHIM="$HERE/shim/include"
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
CMARK="$ROOT/cmark-iphoneos"; BUILD="$ROOT/swift-iphoneos"
IOS=(-DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_SYSROOT="$SDK"
     -DCMAKE_OSX_DEPLOYMENT_TARGET=17.0 -DCMAKE_BUILD_TYPE=MinSizeRel -DCMAKE_MACOSX_BUNDLE=OFF
     -DCMAKE_C_COMPILER="$(xcrun -f clang)" -DCMAKE_CXX_COMPILER="$(xcrun -f clang++)")
# LLVM's and clang's headers (the shim's prefix header reads them in every C++ file, CMake's checks included).
LLVM_SRC=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$LLVM/CMakeCache.txt")/..
INCLUDES="-I$LLVM_SRC/llvm/include -I$LLVM/include -I$LLVM_SRC/clang/include -I$LLVM/tools/clang/include"
FLAGS="-ffunction-sections -fdata-sections -include $HERE/../llvm/ios-prefix.h -ffile-prefix-map=$SWIFT=. -ffile-prefix-map=$ROOT=."

cmake -G Ninja -S "$CMARK_SRC" -B "$CMARK" "${IOS[@]}" -DCMAKE_C_FLAGS="$FLAGS" \
  -DCMARK_TESTS=OFF -DCMARK_SHARED=OFF -DCMARK_STATIC=ON -DBUILD_SHARED_LIBS=OFF > /dev/null
ninja -C "$CMARK" src/libcmark-gfm.a extensions/libcmark-gfm-extensions.a > /dev/null
# Clang's list of driver features, which LLVM 23's clang does not write and Swift's own merges in (as for the Mac).
mkdir -p "$LLVM/share/clang" && cp "$HERE/shim/share/clang/features.json" "$LLVM/share/clang/"

cmake -G Ninja -S "$SWIFT" -B "$BUILD" "${IOS[@]}" \
  -DCMAKE_Swift_COMPILER="$(xcrun -f swiftc)" -DCMAKE_Swift_COMPILER_TARGET=arm64-apple-ios17.0 \
  -DLLVM_DIR="$LLVM/lib/cmake/llvm" -DClang_DIR="$LLVM/lib/cmake/clang" \
  -DLLVM_TABLEGEN="$NATIVE_LLVM/bin/llvm-tblgen" -DCLANG_TABLEGEN="$NATIVE_LLVM/bin/clang-tblgen" \
  -DSWIFT_NATIVE_LLVM_TOOLS_PATH="$NATIVE_LLVM/bin" -DSWIFT_NATIVE_CLANG_TOOLS_PATH="$NATIVE_LLVM/bin" \
  -DSWIFT_NATIVE_SWIFT_TOOLS_PATH="$NATIVE_SWIFT/bin" \
  -DSWIFT_PATH_TO_CMARK_SOURCE="$CMARK_SRC" -DSWIFT_PATH_TO_CMARK_BUILD="$CMARK" -DSWIFT_CMARK_LIBRARY_DIR="$CMARK/src" \
  -DSWIFT_INCLUDE_TOOLS=ON -DSWIFT_BUILD_STDLIB=OFF -DSWIFT_BUILD_SDK_OVERLAY=OFF -DSWIFT_INCLUDE_TESTS=OFF \
  -DSWIFT_INCLUDE_DOCS=OFF -DSWIFT_BUILD_REMOTE_MIRROR=OFF -DSWIFT_BUILD_DYNAMIC_STDLIB=OFF \
  -DSWIFT_BUILD_STATIC_STDLIB=OFF -DSWIFT_BUILD_DYNAMIC_SDK_OVERLAY=OFF -DSWIFT_BUILD_STATIC_SDK_OVERLAY=OFF \
  -DSWIFT_BUILD_SOURCEKIT=OFF -DSWIFT_ENABLE_DISPATCH=OFF -DSWIFT_ENABLE_WASM_PLUGINS=OFF \
  -DSWIFT_BUILD_SWIFT_SYNTAX=ON -DSWIFT_PATH_TO_SWIFT_SYNTAX_SOURCE="$SWIFT/../swift-syntax" \
  -DSWIFT_BUILD_REGEX_PARSER_IN_COMPILER=ON \
  -DSWIFT_PATH_TO_STRING_PROCESSING_SOURCE="$SWIFT/../swift-experimental-string-processing" \
  -DSWIFT_HOST_VARIANT_SDK=IOS -DSWIFT_USE_LINKER= -DSWIFT_HOST_VARIANT_ARCH=arm64 -DSWIFT_DARWIN_DEPLOYMENT_VERSION_IOS=17.0 \
  -DSWIFT_SDKS=IOS -DBOOTSTRAPPING_MODE=HOSTTOOLS \
  -DCMAKE_C_FLAGS="$FLAGS -I$SHIM" \
  -DCMAKE_CXX_FLAGS="$FLAGS -std=c++17 -I$SHIM $INCLUDES -include $SHIM/swift-llvm23-prefix.h" \
  -DCMAKE_EXE_LINKER_FLAGS="-Wl,-dead_strip -F$IOS_SYSTEM/ios-arm64 -framework ios_system" \
  -DSWIFT_LLVM23_SHIM_DIR="$SHIM" -DLLVM_PARALLEL_LINK_JOBS=2
