#!/bin/sh
# Writes the patches that put Swift (swiftlang/swift `next`) on the upstream
# LLVM 23 the toolchain already builds:
#   swift/patches/llvm23-for-swift.patch  changes to upstream LLVM 23.1.4
#   swift/patches/swift-on-llvm23.patch   changes to Swift
# Usage: export-patches.sh UPSTREAM_LLVM_SRC SWIFT_SRC
set -eu
here=$(cd "$(dirname "$0")" && pwd)
llvm=${1:?upstream llvm-project checkout}
swift=${2:?swift checkout}
mkdir -p "$here/patches"
git -C "$llvm" diff --no-ext-diff > "$here/patches/llvm23-for-swift.patch"
git -C "$swift" diff --no-ext-diff > "$here/patches/swift-on-llvm23.patch"
wc -l "$here/patches/"*.patch
