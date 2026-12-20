#!/usr/bin/env python3
"""Lets clang, wasm-ld, ar and nm run as commands inside an iOS app (ios_system threads): no process-wide signal
handlers or shutdown, standard streams that follow the running command, and child programs run in-process."""
import pathlib, sys

root = pathlib.Path(sys.argv[1])

def patch(path, old, new, count=1):
    file = root / path
    text = file.read_text()
    if new and new in text:
        return
    if text.count(old) != count:
        sys.exit(f"{path}: expected {count} match(es) for {old[:60]!r}")
    file.write_text(text.replace(old, new))

IOS = "#if defined(__APPLE__)\n#include <TargetConditionals.h>\n#endif\n"

# The driver asks cc1 not to free its memory at exit (-disable-free), to end a process sooner. In the app every compile
# runs in one long-lived process, so that memory stayed: about 2 MB a compile, gigabytes over a build of FFmpeg.
patch("clang/lib/Driver/ToolChains/Clang.cpp", '#include "Clang.h"\n', '#include "Clang.h"\n' + IOS)
patch("clang/lib/Driver/ToolChains/Clang.cpp",
      '  if (!C.isForDiagnostics())\n    CmdArgs.push_back("-disable-free");',
      '#if !TARGET_OS_IPHONE\n  if (!C.isForDiagnostics())\n    CmdArgs.push_back("-disable-free");\n#endif')

# Standard streams: the command's descriptors, set before each run.
patch("llvm/include/llvm/Support/raw_ostream.h", "LLVM_ABI raw_fd_ostream &outs();",
      "LLVM_ABI raw_fd_ostream &outs();\n\n"
      "/// The descriptors outs(), errs(), \"-\" and stdin use (0, 1, 2 unless an embedding host sets others).\n"
      "LLVM_ABI int standardFD(int Which);\nLLVM_ABI void setStandardFDs(int In, int Out, int Err);")
patch("llvm/include/llvm/Support/raw_ostream.h", "  void close();",
      "  void close();\n\n  /// Writes to \\p NewFD from now on (after flushing), without owning it.\n  void resetFD(int NewFD);", count=1)
patch("llvm/lib/Support/raw_ostream.cpp", "    sys::ChangeStdoutMode(Flags);\n    return STDOUT_FILENO;",
      "    sys::ChangeStdoutMode(Flags);\n    return standardFD(1);")
patch("llvm/lib/Support/raw_ostream.cpp", "  if (FD <= STDERR_FILENO)\n    ShouldClose = false;",
      "  if (FD <= STDERR_FILENO || FD == standardFD(1) || FD == standardFD(2))\n    ShouldClose = false;")
patch("llvm/lib/Support/raw_ostream.cpp", "  static raw_fd_ostream S(STDERR_FILENO, false, true);\n  return S;\n}",
      "  static raw_fd_ostream S(standardFD(2), false, true);\n  return S;\n}\n\n"
      "static int StandardFDs[3] = {0, 1, 2};\n\n"
      "int llvm::standardFD(int Which) { return StandardFDs[Which]; }\n\n"
      "void llvm::setStandardFDs(int In, int Out, int Err) {\n"
      "  StandardFDs[0] = In;\n  StandardFDs[1] = Out;\n  StandardFDs[2] = Err;\n"
      "  outs().resetFD(Out);\n  errs().resetFD(Err);\n}\n\n"
      "void raw_fd_ostream::resetFD(int NewFD) {\n  flush();\n  FD = NewFD;\n  ShouldClose = false;\n"
      "  SupportsSeeking = false;\n  IsRegularFile = false;\n  pos = 0;\n  EC = std::error_code();\n}")
patch("llvm/lib/Support/Unix/Path.inc",
      "file_t getStdinHandle() { return 0; }\nfile_t getStdoutHandle() { return 1; }\nfile_t getStderrHandle() { return 2; }",
      "file_t getStdinHandle() { return llvm::standardFD(0); }\nfile_t getStdoutHandle() { return llvm::standardFD(1); }\n"
      "file_t getStderrHandle() { return llvm::standardFD(2); }")
patch("llvm/lib/Support/Path.cpp", '#include "llvm/Support/Process.h"',
      '#include "llvm/Support/Process.h"\n#include "llvm/Support/raw_ostream.h"')

# Child programs (clang running wasm-ld): an embedding host can run them itself.
patch("llvm/include/llvm/Support/Program.h", "LLVM_ABI int ExecuteAndWait(",
      "/// Runs programs for ExecuteAndWait instead of spawning processes, when set: returns the exit code, or -1 with\n"
      "/// \\p ErrMsg set.\n"
      "using ExecuteHook = int (*)(StringRef Program, ArrayRef<StringRef> Args, std::string *ErrMsg);\n"
      "LLVM_ABI void setExecuteHook(ExecuteHook Hook);\n\nLLVM_ABI int ExecuteAndWait(")
patch("llvm/lib/Support/Program.cpp", "  assert(Redirects.empty() || Redirects.size() == 3);\n  ProcessInfo PI;\n  if (Execute(PI, Program, Args, Env, Redirects, MemoryLimit, ErrMsg,\n              AffinityMask, /*DetachProcess=*/false)) {",
      "  assert(Redirects.empty() || Redirects.size() == 3);\n"
      "  if (CurrentExecuteHook) {\n    int Result = CurrentExecuteHook(Program, Args, ErrMsg);\n"
      "    if (ExecutionFailed)\n      *ExecutionFailed = Result == -1;\n    return Result;\n  }\n"
      "  ProcessInfo PI;\n  if (Execute(PI, Program, Args, Env, Redirects, MemoryLimit, ErrMsg,\n              AffinityMask, /*DetachProcess=*/false)) {")
patch("llvm/lib/Support/Program.cpp", "int sys::ExecuteAndWait(StringRef Program, ArrayRef<StringRef> Args,",
      "static sys::ExecuteHook CurrentExecuteHook = nullptr;\n\n"
      "void sys::setExecuteHook(ExecuteHook Hook) { CurrentExecuteHook = Hook; }\n\n"
      "int sys::ExecuteAndWait(StringRef Program, ArrayRef<StringRef> Args,")

# Inside an app: no process-wide signal or new handlers, and no shutdown, so the tools can run again.
patch("llvm/lib/Support/InitLLVM.cpp", '#include "llvm/Support/InitLLVM.h"\n',
      '#include "llvm/Support/InitLLVM.h"\n' + IOS)
patch("llvm/lib/Support/InitLLVM.cpp", "  // Bring stdin/stdout/stderr into a known state.\n#ifdef _WIN32",
      "#if TARGET_OS_IPHONE\n  (void)InstallPipeSignalExitHandler;\n  (void)NeedsPOSIXUtilitySignalHandling;\n  return;\n#endif\n"
      "  // Bring stdin/stdout/stderr into a known state.\n#ifdef _WIN32")
patch("llvm/lib/Support/InitLLVM.cpp", "InitLLVM::~InitLLVM() {\n  CleanupStdHandles(nullptr);\n  llvm_shutdown();\n}",
      "InitLLVM::~InitLLVM() {\n  CleanupStdHandles(nullptr);\n#if !TARGET_OS_IPHONE\n  llvm_shutdown();\n#endif\n}")
patch("lld/Common/ErrorHandler.cpp", "  if (!CrashRecoveryContext::GetCurrent())\n    llvm_shutdown();",
      "#if !(defined(__APPLE__) && TARGET_OS_IPHONE)\n  if (!CrashRecoveryContext::GetCurrent())\n    llvm_shutdown();\n#endif")
patch("lld/Common/ErrorHandler.cpp", '#include "lld/Common/ErrorHandler.h"\n',
      '#include "lld/Common/ErrorHandler.h"\n' + IOS)
# clang runs cc1 in-process only for single-job commands; compiling and linking at once must stay in-process too.
patch("clang/lib/Driver/Driver.cpp", "  if (C.getJobs().size() > 1 || CCPrintProcessStats)\n    for (auto &J : C.getJobs())\n      J.InProcess = false;",
      "#if !TARGET_OS_IPHONE\n  if (C.getJobs().size() > 1 || CCPrintProcessStats)\n    for (auto &J : C.getJobs())\n      J.InProcess = false;\n#endif")
patch("clang/lib/Driver/Driver.cpp", "#include <unistd.h> // getpid", "#include <unistd.h> // getpid\n" + IOS.rstrip("\n"))
# A failed in-process cc1 (a fatal "error in backend", a crash) jumps out of its stack, leaving TimerGroups that lived
# there in the global list. Upstream the driver then buries the timer globals and the process ends; in an app the
# next clang rebuilt them ("Option 'info-output-file' registered more than once") and walked the dead groups, hanging
# with the tools' lock held. Instead the host notes the list's head before each run and puts it back after
# (entry.cpp), and the driver leaves the globals alone.
patch("llvm/include/llvm/Support/Timer.h", "  LLVM_ABI static void *acquireTimerGlobals();\n",
      "  LLVM_ABI static void *acquireTimerGlobals();\n\n"
      "  /// The first group in the list of all groups, for restoreList.\n"
      "  LLVM_ABI static void *listHead();\n"
      "  /// Drops the groups added to the list since listHead() returned \\p Head (still live or not: an embedding host\n"
      "  /// calls it after a run, whose groups were destroyed, leaked or left on a stack it jumped out of).\n"
      "  LLVM_ABI static void restoreList(void *Head);\n")
patch("llvm/lib/Support/Timer.cpp", "void *TimerGroup::acquireTimerGlobals() { return ManagedTimerGlobals.claim(); }",
      "void *TimerGroup::acquireTimerGlobals() { return ManagedTimerGlobals.claim(); }\n\n"
      "void *TimerGroup::listHead() {\n  sys::SmartScopedLock<true> L(timerLock());\n  return TimerGroupList;\n}\n\n"
      "void TimerGroup::restoreList(void *Head) {\n  sys::SmartScopedLock<true> L(timerLock());\n"
      "  TimerGroupList = static_cast<TimerGroup *>(Head);\n  if (TimerGroupList)\n"
      "    TimerGroupList->Prev = &TimerGroupList;\n}")
patch("clang/tools/driver/driver.cpp", "  if (!UseNewCC1Process && IsCrash) {\n    // When crashing in -fintegrated-cc1 mode, bury the timer pointers, because\n    // the internal linked list might point to already released stack frames.\n    llvm::BuryPointer(llvm::TimerGroup::acquireTimerGlobals());\n  } else {",
      "  if (!UseNewCC1Process && IsCrash) {\n#if !TARGET_OS_IPHONE\n    // When crashing in -fintegrated-cc1 mode, bury the timer pointers, because\n    // the internal linked list might point to already released stack frames.\n    llvm::BuryPointer(llvm::TimerGroup::acquireTimerGlobals());\n#endif\n  } else {")
patch("clang/tools/driver/driver.cpp", '#include "llvm/Support/CrashRecoveryContext.h"\n',
      '#include "llvm/Support/CrashRecoveryContext.h"\n' + IOS)
# llvm-ar and llvm-nm keep their options and inputs in file-level globals, set or appended to while parsing: the
# next run in the same app saw the last one's (`ar rc b.a x.o` then failed on `rc` and on stale environment strings).
# Each run starts from the defaults.
patch("llvm/tools/llvm-ar/llvm-ar.cpp", "int llvm_ar_main(int argc, char **argv, const llvm::ToolContext &) {\n  ToolName = argv[0];\n",
      "int llvm_ar_main(int argc, char **argv, const llvm::ToolContext &) {\n"
      "  MRILineNumber = 0;\n  ParsingMRIScript = false;\n  PositionalArgs.clear();\n  MRI = false;\n"
      "  FormatType = Default;\n  Options.clear();\n  BitMode = BitModeTy::Bit32;\n"
      "  AddAfter = AddBefore = Create = OriginalDates = DisplayMemberOffsets = CompareFullPath = OnlyUpdate = false;\n"
      "  Verbose = false;\n  Symtab = SymtabWritingMode::NormalSymtab;\n  Deterministic = true;\n  Thin = false;\n"
      "  AddLibrary = false;\n  RelPos.clear();\n  CountParam = 0;\n  ArchiveName.clear();\n  OutputDir.clear();\n"
      "  ArchiveBuffers.clear();\n  Archives.clear();\n  Members.clear();\n  Alloc.Reset();\n"
      "  ToolName = argv[0];\n")
patch("llvm/tools/llvm-nm/llvm-nm.cpp", "int llvm_nm_main(int argc, char **argv, const llvm::ToolContext &) {\n",
      "int llvm_nm_main(int argc, char **argv, const llvm::ToolContext &) {\n"
      "  ArchAll = false;\n  ArchFlags.clear();\n  SegSect.clear();\n  MachOPrintSizeWarning = false;\n"
      "  PrintAddress = true;\n  MultipleFiles = false;\n  HadError = false;\n")
# Objective-C for WebAssembly (the app's iOS classes, GNUstep's 1.9 ABI) refers to classes by name at run time: no
# __objc_class_name_X symbol for each class used, which only forced their definitions in at link time and here would
# be undefined (iOS's classes are not linked in).
patch("clang/lib/CodeGen/CGObjCGNU.cpp", "void CGObjCGNU::EmitClassRef(const std::string &className) {\n",
      "void CGObjCGNU::EmitClassRef(const std::string &className) {\n  if (CGM.getTriple().isWasm())\n    return;\n")
# abort() (renamed by ios-prefix.h, including in libc++'s inline code) ends the command, not the app.
with open(root / "llvm/lib/Support/ErrorHandling.cpp") as f:
    text = f.read()
if "operator_llvm_abort" not in text:
    with open(root / "llvm/lib/Support/ErrorHandling.cpp", "a") as f:
        f.write("\n#if defined(__APPLE__)\n#include <TargetConditionals.h>\n#endif\n#if TARGET_OS_IPHONE\n"
                "extern \"C\" void operator_llvm_abort(void) {\n  llvm::errs() << \"LLVM aborted.\\n\";\n"
                "  llvm::errs().flush();\n  ios_exit(134);\n}\n#endif\n")
# lldb, when its sources are there (debugging the apps built in Operator through the device's debugserver). The iOS
# SDK lacks a few macOS headers; lldb's on-device-only code reads dyld's private shared cache SPI.
if (root / "lldb").is_dir():
    patch("lldb/source/Host/posix/ProcessLauncherPosixFork.cpp", "#include <sys/ptrace.h>\n",
          IOS + "#if !TARGET_OS_IPHONE\n#include <sys/ptrace.h>\n#endif\n")
    patch("lldb/source/Host/posix/ProcessLauncherPosixFork.cpp",
          "#else\n    if (ptrace(PT_TRACE_ME, 0, nullptr, 0) == -1)\n#endif",
          "#elif TARGET_OS_IPHONE\n    // An iOS app cannot trace its children (nor start any).\n    if (true)\n"
          "#else\n    if (ptrace(PT_TRACE_ME, 0, nullptr, 0) == -1)\n#endif")
    patch("lldb/source/Plugins/Process/Utility/StopInfoMachException.cpp",
          "#if defined(__APPLE__)\n// Needed for the EXC_RESOURCE interpretation macros\n#include <kern/exc_resource.h>\n#endif",
          "#if defined(__APPLE__)\n#include <TargetConditionals.h>\n#endif\n"
          "#if defined(__APPLE__) && !TARGET_OS_IPHONE\n// Needed for the EXC_RESOURCE interpretation macros\n"
          "#include <kern/exc_resource.h>\n#elif defined(__APPLE__)\n"
          "// The iOS SDK has no kern/exc_resource.h: the fields of an EXC_RESOURCE code, as XNU lays them out.\n"
          "#define EXC_RESOURCE_DECODE_RESOURCE_TYPE(code) (((code) >> 61) & 0x7ULL)\n"
          "#define RESOURCE_TYPE_CPU 1\n#define RESOURCE_TYPE_WAKEUPS 2\n#define RESOURCE_TYPE_MEMORY 3\n#define RESOURCE_TYPE_IO 4\n"
          "#define EXC_RESOURCE_CPUMONITOR_DECODE_PERCENTAGE(code) ((code) & 0x7FULL)\n"
          "#define EXC_RESOURCE_CPUMONITOR_DECODE_PERCENTAGE_OBSERVED(subcode) ((subcode) & 0x7FULL)\n"
          "#define EXC_RESOURCE_CPUMONITOR_DECODE_WAKEUPS_PERMITTED(code) ((code) & 0xFFFULL)\n"
          "#define EXC_RESOURCE_CPUMONITOR_DECODE_WAKEUPS_OBSERVED(subcode) ((subcode) & 0xFFFFFULL)\n"
          "#define EXC_RESOURCE_HWM_DECODE_LIMIT(code) ((code) & 0xFFFFULL)\n"
          "#define EXC_RESOURCE_IO_DECODE_LIMIT(code) ((code) & 0x7FFFULL)\n"
          "#define EXC_RESOURCE_IO_OBSERVED(subcode) ((subcode) & 0x7FFFULL)\n#endif")
    patch("lldb/source/Plugins/ObjectContainer/BSD-Archive/ObjectContainerBSDArchive.cpp",
          "#if defined(_WIN32) || defined(_AIX)\n// Defines from ar, missing on Windows",
          IOS + "#if defined(_WIN32) || defined(_AIX) || TARGET_OS_IPHONE\n// Defines from ar, missing on Windows and in the iOS SDK")
    # CMake calls iOS "iOS", not "Darwin": the Darwin host layer, the Darwin platforms (remote-ios among them) and
    # the dSYM symbol vendor are Apple's on iOS too.
    for path in ("lldb/source/Host/CMakeLists.txt", "lldb/source/Plugins/Platform/MacOSX/CMakeLists.txt",
                 "lldb/source/Plugins/SymbolVendor/CMakeLists.txt"):
        text = (root / path).read_text()
        if 'MATCHES "Darwin|iOS"' not in text:
            assert text.count('MATCHES "Darwin")') == 1, path
            (root / path).write_text(text.replace('MATCHES "Darwin")', 'MATCHES "Darwin|iOS")'))
    patch("lldb/source/Host/macosx/objcxx/Host.mm", "#include <libproc.h>\n",
          "#if !TARGET_OS_IPHONE\n#include <libproc.h>\n#endif\n")
    # Static code signatures (SecStaticCode) are macOS-only: no dSYM bundle is trusted to run its scripts.
    patch("lldb/source/Host/macosx/objcxx/HostInfoMacOSX.mm",
          "bool HostInfoMacOSX::IsBundleCodeSignTrusted(const FileSpec &bundle_path) {\n",
          "bool HostInfoMacOSX::IsBundleCodeSignTrusted(const FileSpec &bundle_path) {\n#if TARGET_OS_IPHONE\n"
          "  return false;\n#else\n")
    patch("lldb/source/Host/macosx/objcxx/HostInfoMacOSX.mm",
          "  return SecStaticCodeCheckValidity(static_code, kSecCSDefaultFlags,\n                                    requirement) == errSecSuccess;\n}",
          "  return SecStaticCodeCheckValidity(static_code, kSecCSDefaultFlags,\n                                    requirement) == errSecSuccess;\n#endif\n}")
    # The lldb command runs as a thread of the app (operator_lldb_main in entry.cpp): its streams are the command's,
    # no process-wide signal handlers, the command's stdin is not the debugger's to close, and lldb stays initialized
    # between runs.
    D = "lldb/tools/driver/Driver.cpp"
    patch(D, "static void reset_stdin_termios();\n",
          IOS + "#if TARGET_OS_IPHONE\nextern \"C\" {\nextern __thread FILE *thread_stdin;\n"
          "extern __thread FILE *thread_stdout;\nextern __thread FILE *thread_stderr;\n}\n#undef stdin\n#undef stdout\n"
          "#undef stderr\n#define stdin thread_stdin\n#define stdout thread_stdout\n#define stderr thread_stderr\n"
          "#undef STDIN_FILENO\n#define STDIN_FILENO fileno(thread_stdin)\n#endif\n\nstatic void reset_stdin_termios();\n")
    patch(D, "    m_debugger.SetInputFileHandle(stdin, true);\n",
          "    m_debugger.SetInputFileHandle(stdin, !TARGET_OS_IPHONE);\n")
    patch(D, "  reset_stdin_termios();\n  fclose(stdin);\n",
          "  reset_stdin_termios();\n#if !TARGET_OS_IPHONE\n  fclose(stdin);\n#endif\n")
    patch(D, "int main(int argc, char const *argv[]) {\n",
          "#if TARGET_OS_IPHONE\nextern \"C\" int operator_lldb_driver_main(int argc, char const *argv[]) {\n#else\n"
          "int main(int argc, char const *argv[]) {\n#endif\n")
    patch(D, "#ifdef _WIN32\n  signal(SIGINT, sigint_handler);\n#else\n",
          "#if TARGET_OS_IPHONE\n  // In the app: no process-wide signal handlers.\n#elif defined(_WIN32)\n"
          "  signal(SIGINT, sigint_handler);\n#else\n")
    patch(D, "  {\n    std::future<void> future =\n        std::async(std::launch::async, []() { SBDebugger::Terminate(); });\n",
          "#if !TARGET_OS_IPHONE\n  {\n    std::future<void> future =\n        std::async(std::launch::async, []() { SBDebugger::Terminate(); });\n")
    patch(D, "    future.wait();\n  }\n\n#if !defined(_WIN32)\n  // Try to interrupt the signal thread.",
          "    future.wait();\n  }\n#endif\n\n#if !defined(_WIN32) && !TARGET_OS_IPHONE\n  // Try to interrupt the signal thread.")
    # Connecting to a debugserver that has no process yet (the device's, through the relay): a synchronous
    # `process connect` must not wait for a stop that cannot come.
    patch("lldb/source/Target/Platform.cpp",
          "  if (synchronous) {\n    EventSP event_sp;\n    process_sp->WaitForProcessToStop(",
          "  if (synchronous && process_sp->GetID() == LLDB_INVALID_PROCESS_ID) {\n"
          "    // Connected to a stub with no process: nothing will stop, but taking the \"connected\" state change\n"
          "    // makes it public, so `process attach` then attaches through this connection.\n"
          "    EventSP event_sp;\n    listener_sp->GetEvent(event_sp, std::chrono::seconds(5));\n"
          "    process_sp->RestoreProcessEvents();\n"
          "  } else if (synchronous) {\n    EventSP event_sp;\n    process_sp->WaitForProcessToStop(")
    # The shared cache segment SPI (dyld_image_segment_data_4HWTrace, for macOS 26.4) does not work in an app on
    # the iPhone: a module loader thread ended inside it while holding its lock, and every other loader waited
    # forever. Without it, lldb reads the system libraries from the shared cache mapped in its own process, which on
    # the device is the debugged app's.
    patch("lldb/source/Host/macosx/objcxx/HostInfoMacOSX.mm",
          "    g_spis.image_retain_4HWTrace =\n",
          "#if TARGET_OS_IPHONE\n    if ((true))\n      return;\n#endif\n    g_spis.image_retain_4HWTrace =\n")
    # Reading the local symbols out of this device's own shared cache needs dyld's private SPI.
    patch("lldb/source/Plugins/ObjectFile/Mach-O/ObjectFileMachO.cpp",
          "#if TARGET_OS_IPHONE\n\n  // Some recent builds of the dyld_shared_cache",
          "#if TARGET_OS_IPHONE && defined(LLDB_HAVE_DYLD_SHARED_CACHE_SPI)\n\n  // Some recent builds of the dyld_shared_cache")
print("patched", root)
