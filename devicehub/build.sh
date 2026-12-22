#!/bin/bash
# DeviceHubFFI.framework: Device Hub's Rust transport (device-hub-ios, MIT, with idevice by Jackson Coxson, MIT), which
# lets Operator see this iPhone's screen and send touch, keyboard and Home input through its own developer services
# (iOS 27). Operator calls its C ABI (device_hub_ffi.h) directly.
# Changes on top of the pinned sources, as in skydive-ios (Apache-2.0): PNG screenshots with input (skydive's
# devicehub-media-diagnostics.patch, in devicehub-operator.patch), sessions without the two-minute limit, the Home
# button, frames every 65 ms on one screenshot connection, the pairing code shown before the iPhone connects
# (idevice-pairing-code.patch), and two-finger touches sent as CoreDevice digitizer events (idevice-digitizer.patch,
# with dh_session_send_two_touch in devicehub-operator.patch), and developer sessions for the `device` command:
# install, launch (also stopped, for a debugger), apps, processes, kill, uninstall and logs, and a relay to the
# device's debugserver for `lldb --device` (devicehub-operator.patch, with idevice's debug_proxy feature;
# idevice-app-list.patch adds the keys iOS 27's app list asks for).
# Usage: build.sh iphoneos|iphonesimulator WORK (writes WORK/out/PLATFORM/DeviceHubFFI.framework). Needs rustup with
# Rust 1.95.0 and the aarch64-apple-ios and aarch64-apple-ios-sim targets.
set -euo pipefail
PLATFORM=$1; WORK=$2
HERE=$(cd "$(dirname "$0")" && pwd)
DEVICEHUB_COMMIT=1fcdfb0a6799b62f05625d0cbb359bec57256b94
IDEVICE_COMMIT=a64b8867815b3da17b5c927531bdba877e8456ef
IDEVICE_PATCH_SHA=6654ef68a966f5a05e04470d08871e1f70f5b4747eb4d5865b6fcb2ea32d00bd
RUST=1.95.0
MIN=17.0
case "$PLATFORM" in
    iphoneos) TARGET=aarch64-apple-ios; CLANG_TARGET=arm64-apple-ios$MIN; NAME=iPhoneOS;;
    iphonesimulator) TARGET=aarch64-apple-ios-sim; CLANG_TARGET=arm64-apple-ios$MIN-simulator; NAME=iPhoneSimulator;;
    *) echo "error: DeviceHubFFI is for iOS only"; exit 1;;
esac
SDK=$(xcrun --sdk "$PLATFORM" --show-sdk-path)

SRC="$WORK/device-hub-ios"
if [ ! -d "$SRC" ]; then
    git clone -q --filter=blob:none --no-checkout https://github.com/JaviSoto/device-hub-ios.git "$SRC"
    git -C "$SRC" -c advice.detachedHead=false checkout -q "$DEVICEHUB_COMMIT"
    git -C "$SRC" apply "$HERE/devicehub-operator.patch"
fi
[ "$(git -C "$SRC" rev-parse HEAD)" = "$DEVICEHUB_COMMIT" ] || { echo "error: device-hub-ios is not $DEVICEHUB_COMMIT"; exit 1; }
IDEVICE="$SRC/Vendor/idevice"
if [ ! -d "$IDEVICE" ]; then
    echo "$IDEVICE_PATCH_SHA  $SRC/Vendor/patches/idevice-device-hub.patch" | shasum -a 256 -c - > /dev/null
    git clone -q --filter=blob:none --no-checkout https://github.com/jkcoxson/idevice.git "$IDEVICE"
    git -C "$IDEVICE" -c advice.detachedHead=false checkout -q "$IDEVICE_COMMIT"
    git -C "$IDEVICE" apply "$SRC/Vendor/patches/idevice-device-hub.patch"
    git -C "$IDEVICE" apply "$HERE/idevice-pairing-code.patch"
    git -C "$IDEVICE" apply "$HERE/idevice-digitizer.patch"
    git -C "$IDEVICE" apply "$HERE/idevice-app-list.patch"
fi
[ "$(git -C "$IDEVICE" rev-parse HEAD)" = "$IDEVICE_COMMIT" ] || { echo "error: idevice is not $IDEVICE_COMMIT"; exit 1; }

export CARGO_TARGET_DIR="$WORK/devicehub-cargo"
export IPHONEOS_DEPLOYMENT_TARGET=$MIN
SDKROOT="$SDK" rustup run "$RUST" cargo build -q --manifest-path "$SRC/Rust/Cargo.toml" --package device-hub-ffi \
    --release --locked --target "$TARGET"
LIBRARY="$CARGO_TARGET_DIR/$TARGET/release/libdevice_hub_ffi.a"

FW="$WORK/out/$PLATFORM/DeviceHubFFI.framework"
rm -rf "$FW"
mkdir -p "$FW/Headers" "$FW/Modules"
xcrun clang -target "$CLANG_TARGET" -isysroot "$SDK" -dynamiclib -install_name @rpath/DeviceHubFFI.framework/DeviceHubFFI \
    -Wl,-dead_strip -Wl,-exported_symbol,'_dh_*' -Wl,-force_load,"$LIBRARY" -o "$FW/DeviceHubFFI" \
    -framework Foundation -framework Security -framework SystemConfiguration -lresolv
xcrun strip -x "$FW/DeviceHubFFI"
cp "$SRC/Rust/DeviceHubFFI/include/device_hub_ffi.h" "$FW/Headers/"
printf 'framework module DeviceHubFFI {\n    header "device_hub_ffi.h"\n    export *\n}\n' > "$FW/Modules/module.modulemap"
cat > "$FW/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>DeviceHubFFI</string>
<key>CFBundleIdentifier</key><string>org.operator.devicehub</string>
<key>CFBundleName</key><string>DeviceHubFFI</string>
<key>CFBundlePackageType</key><string>FMWK</string>
<key>CFBundleShortVersionString</key><string>0.1.0</string>
<key>CFBundleVersion</key><string>1</string>
<key>CFBundleSupportedPlatforms</key><array><string>$NAME</string></array>
<key>MinimumOSVersion</key><string>$MIN</string>
</dict></plist>
PLIST
cat "$SRC/LICENSE" > "$FW/LICENSE"
printf '\n\n--- idevice ---\n\n' >> "$FW/LICENSE"
cat "$IDEVICE/LICENSE"* >> "$FW/LICENSE"
echo "$FW: $(du -sh "$FW/DeviceHubFFI" | cut -f1)"
