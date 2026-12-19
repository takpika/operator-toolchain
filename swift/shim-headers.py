#!/usr/bin/env python3
"""Copy into the shim the headers Swift reads that upstream LLVM lacks, from Swift's LLVM fork, following their own
includes. Usage: shim-headers.py SWIFT_SRC UPSTREAM_LLVM FORK_LLVM SHIM_INCLUDE"""
import os, re, shutil, sys
swift, up, fork, shim = sys.argv[1:5]
inc = re.compile(r'#\s*include\s*[<"]((?:llvm|llvm-c|clang|clang-c)/[^">]+)[">]')
def root(h): return 'clang/include' if h.startswith('clang') else 'llvm/include'
def upstream_has(h):
    p = os.path.join(up, root(h), h)
    return any(os.path.exists(p + s) for s in ('', '.in', '.cmake')) or h.endswith('.inc') or os.path.exists(os.path.join(shim, h))
todo = set()
for d in ('include', 'lib', 'tools'):
    for dp, _, fs in os.walk(os.path.join(swift, d)):
        for f in fs:
            if f.endswith(('.h', '.cpp', '.def', '.mm')):
                todo |= set(inc.findall(open(os.path.join(dp, f), errors='ignore').read()))
copied, missing = [], []
seen = set()
while todo:
    h = todo.pop()
    if h in seen or upstream_has(h): continue
    seen.add(h)
    src = os.path.join(fork, root(h), h)
    if not os.path.exists(src): missing.append(h); continue
    dst = os.path.join(shim, h); os.makedirs(os.path.dirname(dst), exist_ok=True); shutil.copy(src, dst); copied.append(h)
    todo |= set(inc.findall(open(src, errors='ignore').read()))
print('copied', len(copied)); print('\n'.join(sorted(copied)))
print('not in fork either', len(missing)); print('\n'.join(sorted(missing)))
