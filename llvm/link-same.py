#!/usr/bin/env python3
"""Replaces each file under FOLDER that is the same as the one at the same path under OTHER with a relative link to
it: the two targets' headers are mostly the same (libc++'s), and the data is downloaded and unpacked on the device.
Usage: link-same.py FOLDER OTHER"""
import filecmp, os, sys

folder, other = sys.argv[1], sys.argv[2]
linked = 0
for root, _, names in os.walk(folder):
    for name in names:
        path = os.path.join(root, name)
        twin = os.path.join(other, os.path.relpath(path, folder))
        if os.path.islink(path) or not os.path.isfile(twin) or not filecmp.cmp(path, twin, shallow=False):
            continue
        os.remove(path)
        os.symlink(os.path.relpath(twin, root), path)
        linked += 1
print(f"linked {linked} files in {folder}")
