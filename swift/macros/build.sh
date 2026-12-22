#!/bin/bash
# Builds the macro plugin server that is linked into the compiler (Sources/OperatorMacroServer, see Server.swift)
# with the macros it implements, as static libraries in SWIFT_BUILD/operator-macros, against the compiler's own
# swift-syntax (the one swift-frontend links, from SWIFT_BUILD/_deps/compilerswiftsyntax-build).
#   ObservationMacros, SwiftMacros    the Swift sources' lib/Macros
#   FoundationMacros                  swift-foundation's Sources/FoundationMacros
#   OperatorSwiftUIMacros             ours: what SwiftUI and DeveloperToolsSupport declare
# llvm/framework.sh links them when SWIFT_BUILD/operator-macros exists.
# Usage: build.sh SWIFT_SRC SWIFT_FOUNDATION_SRC SWIFT_BUILD TARGET SDK
#   e.g. TARGET arm64-apple-ios17.0 with the iPhoneOS SDK (the app), or arm64-apple-macosx14.0 (tests on the Mac).
set -euo pipefail
SWIFT=$1; FOUNDATION=$2; BUILD=$3; TARGET=$4; SDK=$5
HERE=$(cd "$(dirname "$0")" && pwd)
OUT="$BUILD/operator-macros"
SYNTAX="$BUILD/_deps/compilerswiftsyntax-build/Sources"
rm -rf "$OUT"; mkdir -p "$OUT"

INCLUDES=(-I "$OUT")
for module in "$SYNTAX"/*/; do INCLUDES+=(-I "$module"); done
INCLUDES+=(-I "$SWIFT/../swift-syntax/Sources/_SwiftSyntaxCShims/include")
SWIFTC=$(xcrun -f swiftc)

module() { # NAME SOURCES... : a static library and module, built with what the compiler's Swift code is built with
    local name=$1; shift
    "$SWIFTC" -target "$TARGET" -sdk "$SDK" -Osize -parse-as-library -module-name "$name" -module-link-name "$name" \
        -emit-library -static -emit-module -emit-module-path "$OUT/$name.swiftmodule" \
        -Xfrontend -disable-implicit-string-processing-module-import "${INCLUDES[@]}" "${@}" \
        -o "$OUT/lib$name.a"
}

module ObservationMacros "$SWIFT"/lib/Macros/Sources/ObservationMacros/*.swift
module SwiftMacros $(find "$SWIFT/lib/Macros/Sources/SwiftMacros" -name '*.swift' | sort)
# As in Apple's Foundation: one module named Foundation, with its extra predicate functions.
module FoundationMacros -DFOUNDATION_MACROS_LIBRARY -DFOUNDATION_FRAMEWORK -DFOUNDATION_SINGLE_MODULE "$FOUNDATION"/Sources/FoundationMacros/*.swift
module OperatorSwiftUIMacros "$HERE"/Sources/OperatorSwiftUIMacros/*.swift
module OperatorMacroServer "$HERE"/Sources/OperatorMacroServer/*.swift
ls -l "$OUT"/*.a | awk '{print $5, $9}'
