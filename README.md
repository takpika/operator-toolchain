# Operator toolchain

Prebuilt developer tools for the Operator iOS app, built by the scripts in this
repository. The app embeds the frameworks and runs them as commands inside itself (through
[ios_system](https://github.com/holzschu/ios_system)); what they compile runs as WebAssembly (WASI) in the app.

| Release asset | What it is |
| --- | --- |
| `llvm.xcframework.zip` | clang/clang++, wasm-ld, ar/ranlib and nm from LLVM, WebAssembly target only, plus [wasm-component-ld](https://github.com/bytecodealliance/wasm-component-ld) (which turns linked programs into WASI 0.3 components) and [wit-component](https://github.com/bytecodealliance/wasm-tools/tree/main/crates/wit-component)'s linker (which the app uses to link a program with its shared libraries into a component when it starts), in one framework |
| `git.xcframework.zip` | `git`: [libgit2](https://github.com/libgit2/libgit2) with [a-Shell](https://github.com/holzschu/a-shell)'s lg2 commands, HTTPS via Apple's Security framework |
| `make.xcframework.zip` | `make`: [kati](https://github.com/google/kati), Google's GNU make clone (GNU Makefile syntax and functions); recipes and `$(shell)` run in the app's `sh` |
| `sh.xcframework.zip` | `operator-sh` (the app's `sh` and `bash`): [mvdan.cc/sh](https://github.com/mvdan/sh), a POSIX and bash interpreter written as a Go library. Its state is per interpreter, so any number run at once (dash needs a copy of its framework for each). Scripts run by path or by a name on PATH: shell scripts in a new interpreter, Python scripts (`#!` naming python, or the app's executable, as pip writes it) in `python3` |
| `llama.xcframework.zip` | [llama.cpp](https://github.com/ggml-org/llama.cpp) (iPhone, simulator and Mac), which runs GGUF models on the GPU. Its chat server's inner part (chat templates, tool calls, reasoning, prompt cache) is called directly through `llama/operator_llama.h`: no port is opened and no process started. No model is included |
| `DeviceHubFFI.xcframework.zip` | [device-hub-ios](https://github.com/JaviSoto/device-hub-ios)'s Rust transport with [idevice](https://github.com/jkcoxson/idevice) (iPhone and simulator; both MIT), through which the app sees its own iPhone's screen and sends touch, keyboard and Home input via the iPhone's developer services (iOS 27, Developer Mode, a loopback VPN such as LocalDevVPN). Called through its C ABI (`device_hub_ffi.h`). `devicehub/` holds the changes, as in [skydive-ios](https://github.com/JuanQuenga/skydive-ios): PNG screenshots with input, no two-minute limit, the Home button, faster frames, and the pairing code shown before the iPhone connects |
| `clang-data.lzma` | A tar (LZMA-compressed by Apple's Compression framework, as the app reads it) of what clang needs at run time, unpacked into the user's folder by the app's `clang-setup`: the [wasi-sdk](https://github.com/WebAssembly/wasi-sdk) wasm32-wasip3 sysroot (wasi-libc, libc++ with and without exceptions; static, and shared without DWARF) and clang's own headers and builtins |
| `component-runtime.lzma` | A tar (compressed the same way) of what the app's web view needs to run WASI 0.2/0.3 components: [jco](https://github.com/bytecodealliance/jco)'s js-component-bindgen and its browser WASI 0.2 and 0.3 shims, with package imports rewritten to relative paths |

## Building

```sh
./build.sh
```

Needs Xcode, cmake, ninja, Go 1.24+ and Rust (with the `aarch64-apple-ios` and `aarch64-apple-ios-sim` targets). It downloads pinned sources (checked by commit or SHA-256), builds for iOS devices and
the simulator, and writes the assets and `SHA256SUMS` to `dist/`.

## What is changed

- `llvm/patch.py` and `llvm/ios-prefix.h` let the tools run as threads of an app: `exit` and `abort` end only the
  command, output goes to the command's own streams, clang runs the linker in-process instead of starting a process,
  and LLVM installs no process-wide signal handlers and does not shut down its global state, so it can run again.
  A cc1 that fails in-process (a fatal backend error) leaves timer groups from the stack it jumped out of in LLVM's
  global list: the driver keeps the timer globals rather than burying them, and `entry.cpp` puts the list back as it
  was before each run, so the next run neither registers the timer options twice nor walks freed groups.
- `llvm/entry.cpp` is what the app calls. It makes clang build WASI 0.3 components (`wasm32-wasip3`), points it at the sysroot in the user's folder, enables WASI's
  emulated signal/mman/process-clocks, setjmp/longjmp, and C++ exceptions (standard WebAssembly exception
  instructions, as wasi-sdk's libraries use). Code is position-independent with visible symbols by default, so any
  object can go into a shared library (`-shared`). A program uses libc as a shared library unless it says `-static` (or uses C++ exceptions, which the
  sysroot's shared libc++ lacks): it is left as a position-independent core module with `dylink.0` instead of a
  component, and the app links it with its libraries when it starts.
- With `-pthread`, `llvm/entry.cpp` builds for `wasm32-wasip1-threads` instead: a static WASI 0.1 core module on a
  shared memory it imports, with wasi-sdk's own libraries for that target (in `clang-data`, with headers that are the
  same as wasm32-wasip3's as links to them) and `llvm/threads-extras.c` for the temporary files that libc leaves out.
  The app runs each of its threads in a worker of its own. Such a program has wasi-sdk's libc, not the app kernel's.
- `llvm/libc/` is wasi-libc as this project builds it, in place of wasi-sdk's: the working directory, paths as written,
  exit codes, process identity, permissions, locks, commands (`system`, `popen`, `exec`), sockets and names are the app's
  kernel's (`system.wit`), through an `operator:system` import.
  `operator.patch` is against the commit wasi-sdk-34 uses.
- `component/src/lib.rs` also exports `operator_component_link`, wit-component's shared-everything `Linker` (with its
  built-in libdl, since the sysroot's `libdl.so` is a stub), which the app calls to do that.
- `component/patch.py` lets wasm-component-ld run in-process: it gets its arguments from the caller, runs the
  framework's own wasm-ld instead of starting a process, and returns errors instead of exiting.
- `git/patch.py` makes plain `git branch` list branches and removes a debug line from `git status`; `git/entry.c`
  adds git's leading `-C <dir>`.
- `kati/patch.py` makes kati's globals thread-local (each run is a new thread, so it starts fresh), removes its
  SIGSEGV handler and runs its commands through `command/command.c`.
- `command/` is shared by tools that run shell commands: `prefix.h` sends their standard streams to the running
  command's and their `system`/`popen` to `command.c`, which runs each command in `dash -c` as an ios_system command
  and waits for it.

## Licenses

Each framework carries its project's license: LLVM and wasm-component-ld are Apache-2.0 with LLVM exceptions; jco and its shims are Apache-2.0 with LLVM exceptions; libgit2 is GPL-2.0 with a
linking exception; the lg2 commands are CC0; kati is Apache-2.0; mvdan.cc/sh is BSD-3-Clause; wasi-sdk's sysroot is Apache-2.0 with LLVM exceptions (wasi-libc also
includes MIT-licensed musl). The scripts in this repository are MIT-licensed.
