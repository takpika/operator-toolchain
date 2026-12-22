#!/bin/bash
# The data clang needs, unpacked into the user's folder by clang-setup: the wasm32-wasip3 sysroot (wasi-libc,
# libc++ with and without exceptions, static and shared), wasm32-wasip1-threads' (for -pthread) and clang's own headers
# and builtins; with SWIFT_STATIC (lib/swift_static of swift/stdlib-wasip3.sh's build), Swift's standard library for the
# same target, which swiftc finds at lib/swift_static; with RT_IOS (rt-ios.sh's lib/darwin), compiler-rt's builtins
# for iOS apps. Output: OUT/clang-data.tar
# Usage: data.sh BUILD OUT [SWIFT_STATIC] [RT_IOS]
set -euo pipefail
BUILD=$1; OUT=$2; SWIFT_STATIC=${3:-}; RT_IOS=${4:-}
WASI_SDK=34
SYSROOT_SHA=9d813544eeebe38b7b8f2244ed591de46b6db812c6dd1a257ff9f0d2a905a2be
BUILTINS_SHA=eee3e634dcf71aa22b1333391623cf5c9965a637dc428a27b1a858c026c587f1
MAJOR=$(sed -n 's/^#define CLANG_VERSION_MAJOR \([0-9]*\)/\1/p' "$BUILD/tools/clang/include/clang/Basic/Version.inc")
WORK="$OUT/data-work"
rm -rf "$WORK"; mkdir -p "$WORK/download"
BASE="https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-$WASI_SDK"
for pair in "wasi-sysroot-$WASI_SDK.0.tar.gz:$SYSROOT_SHA" "libclang_rt-$WASI_SDK.0.tar.gz:$BUILTINS_SHA"; do
    name=${pair%%:*}
    curl -fsSL "$BASE/$name" -o "$WORK/download/$name"
    echo "${pair##*:}  $WORK/download/$name" | shasum -a 256 -c -
    tar -xzf "$WORK/download/$name" -C "$WORK/download"
done
ROOT="$WORK/root"
SYSROOT="$ROOT/wasi-sysroot"
mkdir -p "$SYSROOT/include" "$SYSROOT/lib" "$SYSROOT/share"
FROM="$WORK/download/wasi-sysroot-$WASI_SDK.0"
cp -R "$FROM/include/wasm32-wasip3" "$SYSROOT/include/"
# Empty, but clang reads the libc++ version (v1) from it before using the per-target headers.
mkdir -p "$SYSROOT/include/c++/v1"
cp -R "$FROM/lib/wasm32-wasip3" "$SYSROOT/lib/"
cp -R "$FROM/share/wasm32-wasip3" "$SYSROOT/share/" 2>/dev/null || true
# wasi-libc is this project's own build: see libc/build.sh.
"$(dirname "$0")/libc/build.sh" "$SYSROOT" "$WORK/download/libclang_rt-$WASI_SDK.0/wasm32-unknown-wasip3/libclang_rt.builtins.a" "$WORK"
# Objective-C's runtime for programs that message iOS's own classes (objc/), and the header the generated ones start from.
mkdir -p "$SYSROOT/include/wasm32-wasip3/objc"
cp "$(dirname "$0")/objc/operator.h" "$SYSROOT/include/wasm32-wasip3/objc/operator.h"
python3 -I "$(dirname "$0")/objc/trampolines.py" "$WORK/objc-trampolines.c" > /dev/null
for source in "$(dirname "$0")/objc/runtime.c" "$WORK/objc-trampolines.c"; do
    "${LLVM_BIN:-/opt/homebrew/opt/llvm/bin}/clang" --target=wasm32-wasip3 --sysroot="$SYSROOT" -O2 -fPIC \
        -c "$source" -o "$WORK/$(basename "$source" .c).o"
done
"${LLVM_BIN:-/opt/homebrew/opt/llvm/bin}/llvm-ar" rcs "$SYSROOT/lib/wasm32-wasip3/liboperator-objc.a" "$WORK/runtime.o" "$WORK/objc-trampolines.o"
# Programs that use threads (-pthread) are built for wasm32-wasip1-threads, with wasi-sdk's own libraries for it; its
# headers that are the same as wasm32-wasip3's (most of libc++'s) are links to those.
cp -R "$FROM/include/wasm32-wasip1-threads" "$SYSROOT/include/"
cp -R "$FROM/lib/wasm32-wasip1-threads" "$SYSROOT/lib/"
rm -rf "$SYSROOT/lib/wasm32-wasip1-threads/llvm-lto" "$SYSROOT/lib/wasm32-wasip1-threads"/*/llvm-lto
# Temporary files, which wasi-sdk's libc leaves out (threads-extras.c), declared where it would.
python3 -I - "$SYSROOT/include/wasm32-wasip1-threads/stdlib.h" <<'PY'
import sys
path = sys.argv[1]; text = open(path).read()
for block in ("int mkstemp (char *);\nint mkostemp (char *, int);\nchar *mkdtemp (char *);\n",
              "char *mktemp (char *);\nint mkstemps (char *, int);\nint mkostemps (char *, int, int);\n"):
    guarded = "#ifdef __wasilibc_unmodified_upstream /* WASI has no temp directories */\n" + block + "#endif\n"
    assert guarded in text, block
    text = text.replace(guarded, block.replace("char *mktemp (char *);\n", ""))
open(path, "w").write(text)
PY
"${LLVM_BIN:-/opt/homebrew/opt/llvm/bin}/clang" --target=wasm32-wasip1-threads --sysroot="$SYSROOT" -pthread -O2 \
    -c "$(dirname "$0")/threads-extras.c" -o "$WORK/threads-extras.o"
"${LLVM_BIN:-/opt/homebrew/opt/llvm/bin}/llvm-ar" rcs "$SYSROOT/lib/wasm32-wasip1-threads/liboperator-threads.a" "$WORK/threads-extras.o"
python3 -I "$(dirname "$0")/link-same.py" "$SYSROOT/include/wasm32-wasip1-threads" "$SYSROOT/include/wasm32-wasip3"
# Shared libraries (wasi-libc, libc++ without exceptions) for programs that use dynamic linking, without their DWARF;
# LTO libraries are only for -flto.
find "$SYSROOT/lib" -name "*.so" -exec python3 -I "$(dirname "$0")/strip-debug.py" {} +
rm -rf "$SYSROOT/lib/wasm32-wasip3/llvm-lto" "$SYSROOT/lib/wasm32-wasip3"/*/llvm-lto
RESOURCE="$ROOT/lib/clang/$MAJOR"
mkdir -p "$RESOURCE/lib/wasm32-unknown-wasip3"
cp -R "$BUILD/lib/clang/$MAJOR/include" "$RESOURCE/"
# Intrinsics and wrappers for other CPUs and GPUs (arm64's NEON and ACLE headers stay, for iOS apps).
( cd "$RESOURCE/include" && rm -rf cuda_wrappers openmp_wrappers ppc_wrappers llvm_libc_wrappers zos_wrappers \
    hlsl hlsl*.h *intrin*.h arm_sve.h arm_sme.h arm_mve.h arm_cde.h arm_cmse.h avx*.h amx*.h riscv_*.h sifive_*.h hexagon_*.h hvx_*.h __clang_cuda_*.h \
    __clang_hip_*.h cuda*.h opencl-c*.h htm*.h altivec.h s390intrin.h vecintrin.h velintrin*.h lasx*.h lsx*.h \
    larchintrin.h msa.h mmintrin.h xmmintrin.h emmintrin.h pmmintrin.h tmmintrin.h smmintrin.h nmmintrin.h \
    wmmintrin.h ammintrin.h mm3dnow.h mm_malloc.h cpuid.h gfni*.h sha*.h vaes*.h vpclmul*.h prfchw*.h \
    __wmmintrin_*.h 2>/dev/null || true )
cp "$WORK/download/libclang_rt-$WASI_SDK.0/wasm32-unknown-wasip3/libclang_rt.builtins.a" \
    "$RESOURCE/lib/wasm32-unknown-wasip3/"
mkdir -p "$RESOURCE/lib/wasm32-unknown-wasip1-threads"
cp "$WORK/download/libclang_rt-$WASI_SDK.0/wasm32-unknown-wasip1-threads/libclang_rt.builtins.a" \
    "$RESOURCE/lib/wasm32-unknown-wasip1-threads/"
if [ -n "$RT_IOS" ]; then
    mkdir -p "$RESOURCE/lib/darwin"
    cp "$RT_IOS/libclang_rt.ios.a" "$RESOURCE/lib/darwin/"
fi
if [ -n "$SWIFT_STATIC" ]; then
    SWIFT="$ROOT/lib/swift_static"
    mkdir -p "$SWIFT"
    cp -R "$SWIFT_STATIC/wasip3" "$SWIFT_STATIC/shims" "$SWIFT_STATIC/apinotes" "$SWIFT_STATIC/SwiftPlatform" \
        "$SWIFT_STATIC/module.modulemap" "$SWIFT/"
    # Clang's headers for Swift's importer: the ones above.
    ln -s "../clang/$MAJOR" "$SWIFT/clang"
    # The standard library's tests' own libraries; documentation and the private interfaces; the copies of the libraries
    # in wasm32/ (swiftc links the ones above it, and takes only swiftrt.o and the module map from there).
    ( cd "$SWIFT/wasip3" && rm -rf *Unittest* *SwiftPrivate* \
        && find . \( -name "*.swiftdoc" -o -name "*.private.swiftinterface" \) -delete && rm -f wasm32/*.a )
fi
cp "$(dirname "$0")/data-id" "$ROOT/VERSION"
COPYFILE_DISABLE=1 tar --no-mac-metadata --no-xattrs --uid 0 --gid 0 --uname root --gname wheel -cf "$OUT/clang-data.tar" -C "$ROOT" .
du -sh "$ROOT" "$OUT/clang-data.tar"
