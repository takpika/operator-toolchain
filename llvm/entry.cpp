// ios_system entry points: clang/clang++/cc/c++, wasm-ld, ar/ranlib and nm. They run on the calling command's thread
// and write to its streams. LLVM keeps global state, so one tool runs at a time; clang runs wasm-ld in-process.
#include "lld/Common/Driver.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/LLVMDriver.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/Timer.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <unistd.h>
#include <vector>

extern "C" {
extern __thread FILE *thread_stdin;
extern __thread FILE *thread_stdout;
extern __thread FILE *thread_stderr;
}

int clang_main(int, char **, const llvm::ToolContext &);
int llvm_ar_main(int, char **, const llvm::ToolContext &);
int llvm_nm_main(int, char **, const llvm::ToolContext &);
LLD_HAS_DRIVER(wasm)
LLD_HAS_DRIVER(macho)

#ifdef OPERATOR_SWIFT
// The Swift compiler, in the same framework on the same LLVM: its driver, frontend and other integrated tools.
namespace swift {
int mainEntry(int argc_, const char **argv_);
}
#endif

/// wasm-component-ld (component/, Rust): links with wasm-ld, then turns the module into a component.
extern "C" int operator_component_ld_main(int argc, const char **argv, int errors);

namespace {

pthread_mutex_t Lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

std::string dataRoot();
std::vector<std::string> clangArguments(const std::string &Root, int Argc, char **Argv);
int callClang(std::vector<std::string> &Arguments);

int linkWasm(llvm::ArrayRef<const char *> Args) {
  return lld::lldMain(Args, llvm::outs(), llvm::errs(), {{lld::Wasm, &lld::wasm::link}}).retCode;
}

/// lld's Mach-O linker (ld64.lld), for iOS apps.
int linkMachO(llvm::ArrayRef<const char *> Args) {
  return lld::lldMain(Args, llvm::outs(), llvm::errs(), {{lld::Darwin, &lld::macho::link}}).retCode;
}

/// Whether a linker run is clang's for an Apple target: it passes ld64's options.
bool isMachOLink(llvm::ArrayRef<llvm::StringRef> Args) {
  for (llvm::StringRef Arg : Args)
    if (Arg == "-platform_version" || Arg == "-arch" || Arg == "-syslibroot")
      return true;
  return false;
}

/// Programs clang starts: the linkers run here instead of in a new process.
int runChild(llvm::StringRef Program, llvm::ArrayRef<llvm::StringRef> Args, std::string *ErrMsg) {
  llvm::StringRef Name = llvm::sys::path::filename(Program);
  if (Name == "wasm-component-ld") {
    std::vector<std::string> Storage(Args.begin(), Args.end());
    std::vector<const char *> Argv;
    for (const std::string &Arg : Storage)
      Argv.push_back(Arg.c_str());
    llvm::errs().flush();
    return operator_component_ld_main(int(Argv.size()), Argv.data(), llvm::standardFD(2));
  }
  // clang runs `ld` for Apple targets (ld64's options), which is lld's Mach-O linker here.
  if (Name == "ld64.lld" || (Name == "ld" && isMachOLink(Args))) {
    std::vector<std::string> Storage(Args.begin(), Args.end());
    Storage[0] = "ld64.lld";
    std::vector<const char *> Argv;
    for (const std::string &Arg : Storage)
      Argv.push_back(Arg.c_str());
    return linkMachO(Argv);
  }
  if (Name == "wasm-ld" || Name == "ld" || Name == "lld") {
    std::vector<std::string> Storage(Args.begin(), Args.end());
    Storage[0] = "wasm-ld";
    std::vector<const char *> Argv;
    for (const std::string &Arg : Storage)
      Argv.push_back(Arg.c_str());
    return linkWasm(Argv);
  }
  // clang as a linker driver (Swift links with it), with the defaults `clang` has here. Swift's runtime is only static
  // (lib/swift_static) and its link puts the data at fixed addresses (--global-base), so its programs are static.
  if (Name == "clang" || Name == "clang++" || Name == "cc" || Name == "c++") {
    std::vector<std::string> Storage(Args.begin(), Args.end());
    Storage[0] = Name.str();
    bool Apple = std::any_of(Storage.begin(), Storage.end(), [](const std::string &Arg) { return Arg.find("-apple-") != std::string::npos; });
    if (!Apple && std::find(Storage.begin(), Storage.end(), "-shared") == Storage.end() &&
        std::find(Storage.begin(), Storage.end(), "-static") == Storage.end())
      Storage.insert(Storage.begin() + 1, "-static");
    std::vector<char *> Argv;
    for (std::string &Arg : Storage)
      Argv.push_back(Arg.data());
    std::vector<std::string> Arguments = clangArguments(dataRoot(), int(Argv.size()), Argv.data());
    return callClang(Arguments);
  }
#ifdef OPERATOR_SWIFT
  // The Swift driver's jobs: frontend jobs and swift-autolink-extract, run by name (they are this framework). The
  // driver runs frontend jobs with its own executable, which here is the app's.
  bool IsApp = Program == llvm::sys::fs::getMainExecutable(nullptr, nullptr);
  if (IsApp || Name == "swift-frontend" || Name == "swiftc" || Name == "swift" || Name == "swift-autolink-extract") {
    std::vector<std::string> Storage(Args.begin(), Args.end());
    Storage[0] = IsApp ? "swift-frontend" : Name.str();
    std::vector<const char *> Argv;
    for (const std::string &Arg : Storage)
      Argv.push_back(Arg.c_str());
    Argv.push_back(nullptr);
    return swift::mainEntry(int(Argv.size() - 1), Argv.data());
  }
#endif
  if (ErrMsg)
    *ErrMsg = "cannot run " + Program.str() + " on this device";
  return -1;
}

void finish(void *Timers) {
  llvm::outs().flush();
  llvm::errs().flush();
  // Groups the run left in the timer list (on a stack a failed cc1 jumped out of) are dropped (see patch.py).
  llvm::TimerGroup::restoreList(Timers);
  pthread_mutex_unlock(&Lock);
}

int descriptor(FILE *Stream, int Default) { return Stream ? fileno(Stream) : Default; }

/// Runs \p Tool with the command's streams; ios_exit (exit in LLVM) still releases the lock. Cancelling the thread
/// midway could leave LLVM's global state broken, so a stopped command finishes in the background instead.
template <typename F> int run(F Tool) {
  int Result = 1;
  int Previous = 0;
  pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &Previous);
  pthread_mutex_lock(&Lock);
  pthread_cleanup_push(finish, llvm::TimerGroup::listHead());
  llvm::setStandardFDs(descriptor(thread_stdin, 0), descriptor(thread_stdout, 1), descriptor(thread_stderr, 2));
  llvm::sys::setExecuteHook(runChild);
  Result = Tool();
  pthread_cleanup_pop(1);
  pthread_setcancelstate(Previous, nullptr);
  return Result;
}

bool hasOption(int Argc, char **Argv, const char *Name) {
  size_t Length = strlen(Name);
  for (int I = 1; I < Argc; ++I)
    if (!strncmp(Argv[I], Name, Length))
      return true;
  return false;
}

bool hasArgument(int Argc, char **Argv, const char *Name) {
  for (int I = 1; I < Argc; ++I)
    if (!strcmp(Argv[I], Name))
      return true;
  return false;
}

/// Whether this run links a program that uses shared libraries: a `.so` among the inputs, `-ldl`, `-rdynamic`, or
/// a `-l` library that the `-L` folders have only as `lib<name>.so`. The sysroot's own libraries don't count, so
/// ordinary programs stay static (one file, no linking when they start).
bool linksDynamically(int Argc, char **Argv) {
  std::vector<std::string> Folders;
  for (int I = 1; I < Argc; ++I) {
    llvm::StringRef Arg = Argv[I];
    if (Arg == "-L" && I + 1 < Argc)
      Folders.push_back(Argv[I + 1]);
    else if (Arg.starts_with("-L"))
      Folders.push_back(Arg.drop_front(2).str());
  }
  for (int I = 1; I < Argc; ++I) {
    llvm::StringRef Arg = Argv[I];
    if (I > 1 && (!strcmp(Argv[I - 1], "-o") || !strcmp(Argv[I - 1], "-L") || !strcmp(Argv[I - 1], "-I") ||
                  !strcmp(Argv[I - 1], "-include") || !strcmp(Argv[I - 1], "-isystem")))
      continue;
    if (!Arg.starts_with("-") && (Arg.ends_with(".so") || Arg.contains(".so.")))
      return true;
    if (Arg == "-ldl" || Arg == "-rdynamic" || Arg == "-Wl,-Bdynamic")
      return true;
    std::string Library;
    if (Arg == "-l" && I + 1 < Argc)
      Library = Argv[I + 1];
    else if (Arg.starts_with("-l"))
      Library = Arg.drop_front(2).str();
    if (Library.empty())
      continue;
    for (const std::string &Folder : Folders) {
      std::string Base = Folder + "/lib" + Library;
      if (access((Base + ".a").c_str(), F_OK) == 0)
        break;
      if (access((Base + ".so").c_str(), F_OK) == 0)
        return true;
    }
  }
  return false;
}

std::string home() {
  const char *Home = getenv("HOME");
  return Home ? Home : "";
}

/// The iOS SDK the user copied from Xcode for iOS apps: the first ~/.local/sdk/*.sdk (as `objc cheaders` finds it), or
/// "" if there is none.
std::string userSDK() {
  std::error_code Error;
  std::vector<std::string> Found;
  for (llvm::sys::fs::directory_iterator I(home() + "/.local/sdk", Error), End; I != End && !Error; I.increment(Error))
    if (llvm::StringRef(I->path()).ends_with(".sdk"))
      Found.push_back(I->path());
  std::sort(Found.begin(), Found.end());
  return Found.empty() ? "" : Found.front();
}

/// Where clang-setup unpacks what the tools need at run time.
std::string dataRoot() { return home() + "/.local/share/operator/clang/" CLANG_DATA_ID; }

bool dataReady(const char *Tool) {
  if (access((dataRoot() + "/.ready").c_str(), F_OK) == 0)
    return true;
  fprintf(thread_stderr ? thread_stderr : stderr, "%s is not set up for this app version. Run `clang-setup` first.\n", Tool);
  return false;
}

/// clang's arguments with the app's defaults: programs for WASI in the sysroot in the user's folder, \p Root (see
/// operator_clang_main); explicit options still win.
std::vector<std::string> clangArguments(const std::string &Root, int Argc, char **Argv) {
  std::vector<std::string> Extra;
  // Another target named outright (`--target=arm64-apple-ios -isysroot SDK`, as `objc cheaders` reads an SDK's
  // headers) gets clang as it is, with only its own headers: nothing of the WebAssembly setup below.
  for (int I = 1; I < Argc; ++I) {
    const char *Target = !strncmp(Argv[I], "--target=", 9) ? Argv[I] + 9 : (!strcmp(Argv[I], "-target") && I + 1 < Argc) ? Argv[I + 1] : nullptr;
    if (Target && !strstr(Target, "wasm")) {
      std::vector<std::string> Args{Argv[0]};
      if (!hasOption(Argc, Argv, "-resource-dir"))
        Args.push_back("-resource-dir=" + Root + "/lib/clang/" CLANG_MAJOR);
      // iOS apps, for installing: the SDK in ~/.local/sdk unless one is given, and calls to class methods as lld links
      // them (clang would use the stubs of the ld64 it was built next to, which lld lacks).
      if (strstr(Target, "apple")) {
        std::string SDK = userSDK();
        if (!hasOption(Argc, Argv, "-isysroot") && !hasOption(Argc, Argv, "--sysroot") && !getenv("SDKROOT") &&
            !SDK.empty()) {
          Args.push_back("-isysroot");
          Args.push_back(SDK);
        }
        if (!hasOption(Argc, Argv, "-fobjc-msgsend-class-selector-stubs") &&
            !hasOption(Argc, Argv, "-fno-objc-msgsend-class-selector-stubs"))
          Args.push_back("-fno-objc-msgsend-class-selector-stubs");
      }
      Args.insert(Args.end(), Argv + 1, Argv + Argc);
      return Args;
    }
  }
  // Programs are WASI 0.3 components (the sysroot is wasm32-wasip3). One that uses threads (-pthread) is a WASI 0.1
  // core module for wasm32-wasip1-threads instead, static, on a shared memory the app gives it: WASI 0.3 has no
  // threads that run in parallel, and the app runs each of its threads in a worker of its own.
  bool Threads = hasArgument(Argc, Argv, "-pthread") || hasArgument(Argc, Argv, "-pthreads") ||
                 hasOption(Argc, Argv, "--target=wasm32-wasip1-threads") || hasOption(Argc, Argv, "--target=wasm32-wasi-threads");
  if (!hasOption(Argc, Argv, "--target") && !hasOption(Argc, Argv, "-target"))
    Extra.push_back(Threads ? "--target=wasm32-wasip1-threads" : "--target=wasm32-wasip3");
  if (!hasOption(Argc, Argv, "--sysroot"))
    Extra.push_back("--sysroot=" + Root + "/wasi-sysroot");
  // Objective-C reaches iOS's own classes: GNUstep's 1.9 ABI (a message looks its method up, then calls it with the
  // declared types), headers that `objc headers` makes from the device's iOS in ~/.local/include/objc, and
  // liboperator-objc (objc/runtime.c), which sends each message to the app.
  if (!Threads) {
    if (!hasOption(Argc, Argv, "-fobjc-runtime"))
      Extra.push_back("-fobjc-runtime=gnustep-1.9");
    Extra.push_back("-isystem" + home() + "/.local/include/objc");
  }
  if (!hasOption(Argc, Argv, "-resource-dir"))
    Extra.push_back("-resource-dir=" + Root + "/lib/clang/" CLANG_MAJOR);
  for (const char *Flag : {"-D_WASI_EMULATED_SIGNAL", "-D_WASI_EMULATED_MMAN", "-D_WASI_EMULATED_PROCESS_CLOCKS",
                           "-Wno-unused-command-line-argument"})
    Extra.push_back(Flag);
  // Code is position-independent and its symbols visible (as on Linux), so any object can go into a shared library
  // (`-shared`, a `dylink.0` module) or a program that uses one.
  if (!hasOption(Argc, Argv, "-fno-pic") && !hasOption(Argc, Argv, "-fno-PIC") && !hasOption(Argc, Argv, "-fno-pie") &&
      !hasOption(Argc, Argv, "-fno-PIE"))
    Extra.push_back("-fPIC");
  if (!hasOption(Argc, Argv, "-fvisibility"))
    Extra.push_back("-fvisibility=default");
  // C++ code usually expects exceptions: WebAssembly exceptions (with libunwind) unless turned off.
  llvm::StringRef Name = llvm::sys::path::filename(Argv[0]);
  bool CXX = Name.ends_with("++");
  bool NoExceptions = hasOption(Argc, Argv, "-fno-exceptions") || hasOption(Argc, Argv, "-fno-wasm-exceptions") ||
                      hasOption(Argc, Argv, "-fno-cxx-exceptions");
  if (CXX && !NoExceptions && !hasOption(Argc, Argv, "-fwasm-exceptions"))
    Extra.push_back("-fwasm-exceptions");
  bool Exceptions = !NoExceptions && (CXX || hasOption(Argc, Argv, "-fwasm-exceptions"));
  // A program uses libc as a shared library, as elsewhere: it stays a core module with `dylink.0` (a position-independent
  // executable), which the app links with the libraries it needs when it starts, so it gets the system's libc, and dlopen
  // can load more. `-static` builds libc into the program. The sysroot's shared libc++ has no exceptions, so a program
  // that uses them links statically unless it names a shared library.
  bool Links = !hasArgument(Argc, Argv, "-c") && !hasArgument(Argc, Argv, "-S") && !hasArgument(Argc, Argv, "-E") &&
               !hasArgument(Argc, Argv, "-fsyntax-only") && !hasArgument(Argc, Argv, "-M") &&
               !hasArgument(Argc, Argv, "-MM");
  bool Program = Links && !hasArgument(Argc, Argv, "-shared") && !hasArgument(Argc, Argv, "-r") &&
                 !hasArgument(Argc, Argv, "-static") && !hasArgument(Argc, Argv, "-nostartfiles") &&
                 !hasArgument(Argc, Argv, "-nostdlib") && !hasOption(Argc, Argv, "-mexec-model=reactor") &&
                 !hasArgument(Argc, Argv, "-Wl,--no-entry");
  // An undefined function declared without its parameters (`char isatty();`, as configure scripts check for
  // functions) links against a shared library's definition as it does against a static one, instead of failing on the
  // signature: a check would otherwise find nothing in libc. A program that really calls it the wrong way fails when
  // the app links it at start, as the static stub traps when called.
  if (Program && !Threads && (!Exceptions || linksDynamically(Argc, Argv)))
    for (const char *Flag : {"-Wl,-pie", "-Wl,-Bdynamic", "-Wl,--import-memory", "-Wl,--export-dynamic",
                             "-Wl,--skip-wit-component", "-Wl,--no-shlib-sigcheck"})
      Extra.push_back(Flag);
  // A program with threads imports its memory (the app makes it shared, for every thread's worker) and says how far
  // it may grow, which a shared memory must.
  if (Links && Threads) {
    Extra.push_back("-Wl,--import-memory");
    Extra.push_back("-Wl,--export-memory");
    bool MaxGiven = false;
    for (int I = 1; I < Argc; ++I)
      if (strstr(Argv[I], "--max-memory"))
        MaxGiven = true;
    if (!MaxGiven)
      Extra.push_back("-Wl,--max-memory=1073741824");
  }
  // wasi-sdk's libraries use the standard (exnref) exception instructions; one module cannot mix them with the
  // legacy ones clang emits by default. setjmp/longjmp use the same mechanism.
  for (const char *Flag : {"-mllvm", "-wasm-use-legacy-eh=false", "-mllvm", "-wasm-enable-sjlj"})
    Extra.push_back(Flag);
  std::vector<std::string> Libraries;
  for (const char *Library : {"-lwasi-emulated-signal", "-lwasi-emulated-mman", "-lwasi-emulated-process-clocks"})
    Libraries.push_back(Library);
  Libraries.push_back("-lsetjmp");
  if (!Threads)
    Libraries.push_back("-loperator-objc");
  // Temporary files for programs with threads, which wasi-sdk's libc for them leaves out (threads-extras.c).
  if (Threads)
    Libraries.push_back("-loperator-threads");
  if (Exceptions)
    Libraries.push_back("-lunwind");
  std::vector<std::string> Args{Argv[0]};
  Args.insert(Args.end(), Extra.begin(), Extra.end());
  Args.insert(Args.end(), Argv + 1, Argv + Argc);
  Args.insert(Args.end(), Libraries.begin(), Libraries.end());
  return Args;
}


int callClang(std::vector<std::string> &Arguments) {
  std::vector<char *> Args;
  for (std::string &Arg : Arguments)
    Args.push_back(Arg.data());
  Args.push_back(nullptr);
  return clang_main(int(Args.size() - 1), Args.data(), {Args[0], nullptr, false});
}

} // namespace

extern "C" {

/// wasm-ld for wasm-component-ld, on the same thread.
int operator_run_wasm_ld(int Argc, const char **Argv) {
  return linkWasm(llvm::ArrayRef<const char *>(Argv, Argc));
}

/// The sysroot, clang's own headers and WASI's emulation libraries live in the user's folder, where clang-setup
/// unpacks them (~/.local/share/operator/clang/<data id>); explicit options still win.
__attribute__((visibility("default"))) int operator_clang_main(int Argc, char **Argv) {
  if (!dataReady("clang"))
    return 78;
  std::vector<std::string> Arguments = clangArguments(dataRoot(), Argc, Argv);
  return run([&] { return callClang(Arguments); });
}

#ifdef OPERATOR_SWIFT
/// swiftc and swift-frontend: programs for wasm32-unknown-wasip3 (as clang's), with the standard library for it in the
/// user's folder next to clang's data (lib/swift_static: modules and static libraries, as the WASI Swift SDK has
/// them); explicit options still win. The driver runs its jobs, the frontend
/// and clang as the linker, on this thread (SWIFT_JOBS_IN_PROCESS, runChild).
__attribute__((visibility("default"))) int operator_swift_main(int Argc, char **Argv) {
  if (!dataReady("swift"))
    return 78;
  std::string Root = dataRoot();
  // The name picks the tool, as for an executable: swiftc, swift (the driver) or swift-frontend.
  std::vector<std::string> Storage{llvm::sys::path::filename(Argv[0]).str()};
  Storage.insert(Storage.end(), Argv + 1, Argv + Argc);
  // iOS apps (`-target arm64-apple-ios17.0`) use the SDK in ~/.local/sdk unless one is given; their link is lld's Mach-O linker (runChild), with compiler-rt's builtins for iOS from the same data.
  bool Apple = false;
  for (int I = 1; I + 1 < Argc; ++I)
    if (!strcmp(Argv[I], "-target") && strstr(Argv[I + 1], "-apple-"))
      Apple = true;
  if (!hasOption(Argc, Argv, "-target")) {
    Storage.push_back("-target");
    Storage.push_back("wasm32-unknown-wasip3");
  }
  std::string SDK = Apple ? userSDK() : Root + "/wasi-sysroot";
  if (!hasOption(Argc, Argv, "-sdk") && !(Apple && getenv("SDKROOT")) && !SDK.empty()) {
    Storage.push_back("-sdk");
    Storage.push_back(SDK);
  }
  if (!hasOption(Argc, Argv, "-resource-dir")) {
    Storage.push_back("-resource-dir");
    Storage.push_back(Root + "/lib/swift_static");
  }
  std::vector<const char *> Args;
  for (const std::string &Arg : Storage)
    Args.push_back(Arg.c_str());
  Args.push_back(nullptr);
  return run([&] { return swift::mainEntry(int(Args.size() - 1), Args.data()); });
}
#endif

#ifdef OPERATOR_LLDB
int operator_lldb_driver_main(int Argc, const char **Argv);

/// lldb, for the apps built here: it reaches the device's debugserver through the app (`lldb --device`, which
/// connects it to the relay `device debugserver` opens). Its driver is patched to use the command's streams.
__attribute__((visibility("default"))) int operator_lldb_main(int Argc, char **Argv) {
  return run([&] { return operator_lldb_driver_main(Argc, const_cast<const char **>(Argv)); });
}
#endif

__attribute__((visibility("default"))) int operator_wasm_ld_main(int Argc, char **Argv) {
  return run([&] { return linkWasm(llvm::ArrayRef<const char *>(Argv, Argc)); });
}

__attribute__((visibility("default"))) int operator_ar_main(int Argc, char **Argv) {
  return run([&] { return llvm_ar_main(Argc, Argv, {Argv[0], nullptr, false}); });
}

__attribute__((visibility("default"))) int operator_nm_main(int Argc, char **Argv) {
  return run([&] { return llvm_nm_main(Argc, Argv, {Argv[0], nullptr, false}); });
}
}
