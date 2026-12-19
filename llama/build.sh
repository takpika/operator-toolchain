#!/bin/bash
# llama.framework: llama.cpp (MIT) with its chat server's inner part (templates, tool calls, reasoning, prompt cache),
# called through operator_llama.h; it opens no port and starts no process. Runs GGUF models on the GPU (Metal).
# Usage: build.sh iphoneos|iphonesimulator|macosx WORK (writes WORK/out/PLATFORM/llama.framework)
set -euo pipefail
PLATFORM=$1; WORK=$2
HERE=$(cd "$(dirname "$0")" && pwd)
VERSION=1.1.1
COMMIT=1579b02545274244eb159d204218d8dfab37baf0
SDK=$(xcrun --sdk "$PLATFORM" --show-sdk-path)
TARGETS=()
SYSTEM=()
case "$PLATFORM" in
    iphoneos) ARCHS=arm64; MIN=17.0; TARGETS=(arm64-apple-ios17.0); SYSTEM=(-DCMAKE_SYSTEM_NAME=iOS); NAME=iPhoneOS;;
    iphonesimulator) ARCHS=arm64; MIN=17.0; TARGETS=(arm64-apple-ios17.0-simulator); SYSTEM=(-DCMAKE_SYSTEM_NAME=iOS); NAME=iPhoneSimulator;;
    macosx) ARCHS="arm64;x86_64"; MIN=26.0; TARGETS=(arm64-apple-macos26.0 x86_64-apple-macos26.0); NAME=MacOSX;;
esac
SRC="$WORK/llama.cpp"
if [ ! -d "$SRC" ]; then
    git -c advice.detachedHead=false clone -q --depth 1 --branch "v$VERSION" https://github.com/ggml-org/llama.cpp.git "$SRC"
fi
[ "$(git -C "$SRC" rev-parse HEAD)" = "$COMMIT" ] || { echo "error: llama.cpp v$VERSION is not $COMMIT"; exit 1; }
BUILD="$WORK/llama-$PLATFORM"
FLAGS="-ffunction-sections -fdata-sections -fvisibility=hidden -ffile-prefix-map=$WORK=. -ffile-prefix-map=${WORK#/private}=. -Wno-everything"
cmake -G Ninja -S "$SRC" -B "$BUILD" ${SYSTEM[@]+"${SYSTEM[@]}"} -DCMAKE_OSX_ARCHITECTURES="$ARCHS" -DCMAKE_OSX_SYSROOT="$SDK" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=$MIN -DCMAKE_C_COMPILER="$(xcrun -f clang)" -DCMAKE_CXX_COMPILER="$(xcrun -f clang++)" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS="$FLAGS" -DCMAKE_CXX_FLAGS="$FLAGS" -DCMAKE_OBJC_FLAGS="$FLAGS" \
    -DBUILD_SHARED_LIBS=OFF -DGGML_NATIVE=OFF -DGGML_OPENMP=OFF -DGGML_METAL=ON -DGGML_METAL_EMBED_LIBRARY=ON \
    -DGGML_BLAS=OFF -DGGML_ACCELERATE=ON -DLLAMA_OPENSSL=OFF -DLLAMA_SUBPROCESS=OFF -DLLAMA_BUILD_APP=OFF \
    -DLLAMA_BUILD_TESTS=OFF -DLLAMA_BUILD_EXAMPLES=OFF -DLLAMA_USE_PREBUILT_UI=OFF -DLLAMA_BUILD_UI=OFF -DLLAMA_TOOLS_INSTALL=OFF \
    -DLLAMA_BUILD_IS_DEV=OFF -DCMAKE_MACOSX_BUNDLE=OFF > "$BUILD.configure.log" 2>&1 || { tail -30 "$BUILD.configure.log"; exit 1; }
ninja -C "$BUILD" server-context
FW="$WORK/out/$PLATFORM/llama.framework"
rm -rf "$FW"
if [ "$PLATFORM" = macosx ]; then
    BODY="$FW/Versions/A"; RESOURCES="$BODY/Resources"; INSTALL_NAME=@rpath/llama.framework/Versions/A/llama
else
    BODY="$FW"; RESOURCES="$FW"; INSTALL_NAME=@rpath/llama.framework/llama
fi
mkdir -p "$BODY/Headers" "$BODY/Modules" "$RESOURCES"
SLICES=()
LIBRARIES=()
while IFS= read -r library; do LIBRARIES+=("$library"); done < <(find "$BUILD" -name '*.a')
for TARGET in "${TARGETS[@]}"; do
    SLICE="$BUILD/llama-${TARGET%%-*}"
    xcrun clang++ -target "$TARGET" -isysroot "$SDK" -std=c++17 -O2 $FLAGS -dynamiclib -install_name "$INSTALL_NAME" \
        -I"$SRC/include" -I"$SRC/ggml/include" -I"$SRC/common" -I"$SRC/tools/server" -I"$SRC/tools/mtmd" -I"$SRC/vendor" \
        -Wl,-dead_strip -Wl,-exported_symbol,'_operator_llama_*' -o "$SLICE" "$HERE/operator_llama.cpp" "${LIBRARIES[@]}" \
        -framework Foundation -framework Metal -framework Accelerate -framework Security
    xcrun strip -x "$SLICE"
    SLICES+=("$SLICE")
done
xcrun lipo -create "${SLICES[@]}" -output "$BODY/llama"
cp "$HERE/operator_llama.h" "$BODY/Headers/"
printf 'framework module llama {\n    header "operator_llama.h"\n    export *\n}\n' > "$BODY/Modules/module.modulemap"
cat > "$RESOURCES/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>llama</string>
<key>CFBundleIdentifier</key><string>org.operator.llama</string>
<key>CFBundleName</key><string>llama</string>
<key>CFBundlePackageType</key><string>FMWK</string>
<key>CFBundleShortVersionString</key><string>$VERSION</string>
<key>CFBundleVersion</key><string>1</string>
<key>CFBundleSupportedPlatforms</key><array><string>$NAME</string></array>
<key>$( [ "$PLATFORM" = macosx ] && echo LSMinimumSystemVersion || echo MinimumOSVersion )</key><string>$MIN</string>
</dict></plist>
PLIST
cp "$SRC/LICENSE" "$RESOURCES/LICENSE"
if [ "$PLATFORM" = macosx ]; then
    ln -s A "$FW/Versions/Current"
    for item in llama Headers Modules Resources; do ln -s "Versions/Current/$item" "$FW/$item"; done
fi
echo "$FW: $(du -sh "$BODY/llama" | cut -f1)"
