//! wasm-component-ld for llvm.framework: clang links wasm32-wasip3 programs with it, in-process. Also the app's
//! dynamic linker: a program built against shared libraries is linked with them into a component when it starts.

use std::ffi::{CStr, OsString, c_char};
use std::fs::File;
use std::io::Write;
use std::mem::ManuallyDrop;
use std::os::fd::FromRawFd;
use std::os::unix::ffi::OsStringExt;

/// Writes `text` to `errors` (a descriptor the caller keeps open).
fn report(errors: i32, text: &str) {
    let mut stream = ManuallyDrop::new(unsafe { File::from_raw_fd(errors) });
    let _ = writeln!(stream, "{text}");
    let _ = stream.flush();
}

/// Runs `work`, turning a panic into an error written to `errors` and `code`: a panic would otherwise abort, which in
/// the app (ios_system's abort) ends only the command's thread, silently, with its message on the app's own stderr.
fn guarded(errors: i32, code: i32, work: impl FnOnce() -> i32 + std::panic::UnwindSafe) -> i32 {
    std::panic::set_hook(Box::new(|_| {}));
    let result = std::panic::catch_unwind(work);
    let _ = std::panic::take_hook();
    result.unwrap_or_else(|payload| {
        let message = payload
            .downcast_ref::<&str>()
            .map(|s| s.to_string())
            .or_else(|| payload.downcast_ref::<String>().cloned())
            .unwrap_or_else(|| "unknown panic".to_string());
        report(errors, &format!("error: internal error: {message}"));
        code
    })
}

/// `wasm-component-ld` with these arguments; errors go to `errors` (a descriptor the caller keeps open).
#[unsafe(no_mangle)]
pub extern "C" fn operator_component_ld_main(argc: i32, argv: *const *const c_char, errors: i32) -> i32 {
    let arguments: Vec<OsString> = (0..argc as usize)
        .map(|i| OsString::from_vec(unsafe { CStr::from_ptr(*argv.add(i)) }.to_bytes().to_vec()))
        .collect();
    guarded(errors, 1, move || {
        let mut stream = ManuallyDrop::new(unsafe { File::from_raw_fd(errors) });
        let code = wasm_component_ld::run_with(arguments, &mut *stream);
        let _ = stream.flush();
        code
    })
}

/// Links `count` WebAssembly shared libraries (`dylink.0` modules: a program and every library it needs, by
/// `names[i]` as `dylink.0` names them, read from `paths[i]`) into one component at `output`, with wit-component's
/// shared-everything linker. A library with `dl_openable[i]` set can also be found by `dlopen`/`dlsym`;
/// wit-component's own libdl takes the place of any `libdl.so`. Returns 0, or 1 with the error written to `errors`.
#[unsafe(no_mangle)]
pub extern "C" fn operator_component_link(output: *const c_char, count: i32, names: *const *const c_char,
                                          paths: *const *const c_char, dl_openable: *const u8, errors: i32) -> i32 {
    let string = |pointer: *const c_char| unsafe { CStr::from_ptr(pointer) }.to_string_lossy().into_owned();
    guarded(errors, 1, move || {
    let result = (|| -> anyhow::Result<()> {
        let mut linker = wit_component::Linker::default();
        linker.use_built_in_libdl(true);
        linker.encoder().validate(true);
        let mut given = std::collections::HashSet::new();
        for i in 0..count as usize {
            let name = string(unsafe { *names.add(i) });
            // wit-component refuses a library named twice (it asserts): each once.
            if name == "libdl.so" || !given.insert(name.clone()) {
                continue;
            }
            let path = string(unsafe { *paths.add(i) });
            let module = std::fs::read(&path).map_err(|e| anyhow::anyhow!("{path}: {e}"))?;
            linker.library(&name, &module, unsafe { *dl_openable.add(i) } != 0)?;
        }
        std::fs::write(string(output), linker.encode()?)?;
        Ok(())
    })();
    match result {
        Ok(()) => 0,
        Err(error) => {
            report(errors, &format!("{error:#}"));
            1
        }
    }
    })
}
