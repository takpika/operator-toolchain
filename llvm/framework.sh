#!/bin/bash
# Links the built LLVM libraries and entry.cpp into llvm.framework for one platform.
# Usage: framework.sh SRC BUILD iphoneos|iphonesimulator IOS_SYSTEM_XCFRAMEWORK OUT_DIR [SWIFT_BUILD]
# With SWIFT_BUILD (swift/configure-ios.sh's build of swift-frontend on this LLVM), the framework also has swiftc.
set -euo pipefail
SRC=$1; BUILD=$2; PLATFORM=$3; IOS_SYSTEM=$4; OUT=$5; SWIFT_BUILD=${6:-}
HERE=$(cd "$(dirname "$0")" && pwd)
SDK=$(xcrun --sdk "$PLATFORM" --show-sdk-path)
case "$PLATFORM" in
    iphoneos) TARGET=arm64-apple-ios17.0; SLICE=ios-arm64;;
    iphonesimulator) TARGET=arm64-apple-ios17.0-simulator; SLICE=ios-arm64_x86_64-simulator;;
esac
CXX=$(xcrun -f clang++)
# Matches data.sh: the folder clang-setup unpacks into.
DATA_ID=$(cat "$HERE/data-id")
MAJOR=$(sed -n 's/^#define CLANG_VERSION_MAJOR \([0-9]*\)/\1/p' "$BUILD/tools/clang/include/clang/Basic/Version.inc")
# Libraries the clang, lld and llvm-ar executables link, in their order.
libraries() {
    grep -A3 "^build $1:" "$BUILD/build.ninja" | sed -n 's/^ *LINK_LIBRARIES = //p' | tr ' ' '\n' | grep -E '\.a$' | sed "s|^|$BUILD/|"
}
LIBS=$( { libraries "bin/clang-$MAJOR"; libraries bin/lld; libraries bin/llvm-ar; libraries bin/llvm-nm; } \
    | grep -v "lldCOFF\|lldELF\|lldMinGW" | awk '!seen[$0]++')
DRIVER="$BUILD/tools/clang/tools/driver/CMakeFiles/clang.dir"
WORK="$OUT/work-$PLATFORM"
mkdir -p "$WORK"
EXPORTS="$HERE/exports.txt"
SWIFT_DEFINE=; SWIFT_LINK=
if [ -n "$SWIFT_BUILD" ]; then
    # What swift-frontend links, but its main (entry.cpp calls swift::mainEntry): Swift's libraries, the LLVM ones
    # (the same files as above), the Swift runtime the compiler's Swift code uses, and the paths to find it.
    swift_link() { grep -A8 "^build bin/swift-frontend:" "$SWIFT_BUILD/build.ninja" | sed -n "s/^ *$1 = //p"; }
    SWIFT_LIBS=$(swift_link LINK_LIBRARIES | tr ' ' '\n' | grep -v '^$' | grep -v -- '-Wl,-rpath' \
        | sed "s|^lib/|$SWIFT_BUILD/lib/|")
    # The macro plugin server and its macros (swift/macros/build.sh), linked in because the app cannot load plugins;
    # the compiler refers to it only weakly, so its entry points are pulled in by name.
    MACROS=
    if [ -d "$SWIFT_BUILD/operator-macros" ]; then
        MACROS="-Wl,-u,_swift_builtin_macro_plugin_modules -Wl,-u,_swift_builtin_macro_plugins_handle_message $(ls "$SWIFT_BUILD"/operator-macros/*.a | tr '\n' ' ')"
    fi
    SWIFT_LINK="$(swift_link LINK_PATH) $MACROS $SWIFT_LIBS $MACROS $SWIFT_LIBS -lobjc"
    SWIFT_DEFINE=-DOPERATOR_SWIFT
    EXPORTS="$WORK/exports.txt"
    { cat "$HERE/exports.txt"; echo _operator_swift_main; } > "$EXPORTS"
fi
# lldb, when the build has it (LLVM_ENABLE_PROJECTS with lldb): liblldb's objects (its shared library is not built
# for iOS) and its libraries, and the driver.
LLDB_DEFINE=; LLDB_LINK=
if [ -f "$BUILD/lib/liblldbCore.a" ]; then
    LLDB_LIBS=$(grep -A8 "^build lib/liblldb\.[0-9.]*dylib:" "$BUILD/build.ninja" | sed -n 's/^ *LINK_LIBRARIES = //p' \
        | sed "s|lib/\([^ ]*\.a\)|$BUILD/lib/\1|g")
    LLDB_LINK="$(ls "$BUILD"/tools/lldb/source/API/CMakeFiles/liblldb.dir/*.o | tr '\n' ' ') \
        $BUILD/tools/lldb/tools/driver/CMakeFiles/lldb.dir/Driver.cpp.o \
        $BUILD/tools/lldb/tools/driver/CMakeFiles/lldb.dir/Platform.cpp.o $LLDB_LIBS $LLDB_LIBS"
    LLDB_DEFINE=-DOPERATOR_LLDB
    [ "$EXPORTS" = "$HERE/exports.txt" ] && { cp "$HERE/exports.txt" "$WORK/exports.txt"; EXPORTS="$WORK/exports.txt"; }
    echo _operator_lldb_main >> "$EXPORTS"
fi
"$CXX" -target "$TARGET" -isysroot "$SDK" -Os -std=c++17 -fvisibility=hidden -ffile-prefix-map="$SRC"=. -ffile-prefix-map="$HERE"=. -DCLANG_MAJOR="\"$MAJOR\"" -DCLANG_DATA_ID="\"$DATA_ID\"" $SWIFT_DEFINE $LLDB_DEFINE \
    -I"$SRC/llvm/include" -I"$BUILD/include" -I"$SRC/lld/include" -c "$HERE/entry.cpp" -o "$WORK/entry.o"
FW="$OUT/$PLATFORM/llvm.framework"
rm -rf "$FW"; mkdir -p "$FW"
# Archives twice, so the order between them does not matter.
"$CXX" -target "$TARGET" -isysroot "$SDK" -dynamiclib -install_name @rpath/llvm.framework/llvm \
    -Wl,-dead_strip -Wl,-exported_symbols_list,"$EXPORTS" -F"$IOS_SYSTEM/$SLICE" -framework ios_system \
    -o "$FW/llvm" "$WORK/entry.o" "$DRIVER/driver.cpp.o" "$DRIVER/cc1_main.cpp.o" "$DRIVER/cc1as_main.cpp.o" \
    "$DRIVER/cc1gen_reproducer_main.cpp.o" "$BUILD/tools/llvm-ar/CMakeFiles/llvm-ar.dir/llvm-ar.cpp.o" \
    "$BUILD/tools/llvm-nm/CMakeFiles/llvm-nm.dir/llvm-nm.cpp.o" "$OUT/$PLATFORM/libcomponent-ld.a" $LIBS $LIBS $SWIFT_LINK $LLDB_LINK
# Kept outside the framework, to name the frames of a stack taken on the device (atos -o llvm.unstripped).
cp "$FW/llvm" "$OUT/$PLATFORM/llvm.unstripped"
xcrun strip -x "$FW/llvm"
cat > "$FW/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>llvm</string>
<key>CFBundleIdentifier</key><string>org.operator.llvm</string>
<key>CFBundleName</key><string>llvm</string>
<key>CFBundlePackageType</key><string>FMWK</string>
<key>CFBundleShortVersionString</key><string>$MAJOR</string>
<key>CFBundleVersion</key><string>1</string>
<key>CFBundleSupportedPlatforms</key><array><string>$( [ "$PLATFORM" = iphoneos ] && echo iPhoneOS || echo iPhoneSimulator )</string></array>
<key>MinimumOSVersion</key><string>17.0</string>
<key>OperatorClangDataID</key><string>$DATA_ID</string>
</dict></plist>
PLIST
cp "$SRC/llvm/LICENSE.TXT" "$FW/LICENSE"
echo "$FW: $(du -sh "$FW/llvm" | cut -f1)"
