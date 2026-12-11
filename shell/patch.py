#!/usr/bin/env python3
"""Fixes to mvdan.cc/sh, applied to a copy of the module that build.sh makes (the module cache stays as go.sum
verified it)."""
import pathlib, sys

root = pathlib.Path(sys.argv[1])

def patch(path, old, new):
    file = root / path
    text = file.read_text()
    if new in text:
        return
    if text.count(old) != 1:
        sys.exit(f"{path}: expected 1 match for {old[:60]!r}")
    file.write_text(text.replace(old, new))

# `return` without a status returned 0 instead of the last command's status, as POSIX shells do: in configure scripts
# `test_cc ... || return` then reported a failed compile as success (FFmpeg's found windows.h, and missed isatty).
patch("interp/builtin.go",
      "\t\tswitch len(args) {\n\t\tcase 0:\n\t\tcase 1:\n\t\t\tn, err := strconv.Atoi(args[0])\n\t\t\tif err != nil {\n\t\t\t\treturn failf(2, \"invalid return status code: %q\\n\", args[0])",
      "\t\tswitch len(args) {\n\t\tcase 0:\n\t\t\t// The status of the last command run, as in POSIX shells (`false || return` returns 1).\n\t\t\texit.code = r.lastExit.code\n\t\tcase 1:\n\t\t\tn, err := strconv.Atoi(args[0])\n\t\t\tif err != nil {\n\t\t\t\treturn failf(2, \"invalid return status code: %q\\n\", args[0])")
print("patched", root)
