#!/usr/bin/env python3
"""Compute the transitive include closure of Hoard's public entry points."""
import os, re, sys, json
from collections import OrderedDict

# Where the upstream checkouts live. Override with the environment:
#   HOARD_UPSTREAM=/path/to/Hoard  HEAPLAYERS_UPSTREAM=/path/to/Heap-Layers
HOARD_UPSTREAM = os.environ.get("HOARD_UPSTREAM", "/workspace/hoard")
HEAPLAYERS_UPSTREAM = os.environ.get("HEAPLAYERS_UPSTREAM", "/workspace/Heap-Layers")
HOARD_INC = os.path.join(HOARD_UPSTREAM, "src/include")
HL_INC    = HEAPLAYERS_UPSTREAM
SRC       = os.path.join(HOARD_UPSTREAM, "src")

inc_re = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.M)

# index: basename-ish -> list of real paths, for resolution
roots = [HOARD_INC, HL_INC,
         f"{HOARD_INC}/hoard", f"{HOARD_INC}/util", f"{HOARD_INC}/superblocks",
         f"{HL_INC}/heaps", f"{HL_INC}/utility", f"{HL_INC}/locks",
         f"{HL_INC}/threads", f"{HL_INC}/wrappers"]

SYS_HDRS = set("""assert.h assert cassert cstddef cstdint cerrno cstring new atomic
cstdlib cstdio cmath climits cstdarg ctime utility type_traits initializer_list
new cmath climits cstring cstdlib cstdio stddef.h stdint.h errno.h stdio.h math.h
limits.h stdlib.h stdio.h time.h ctime cctype cinttypes cstddef os/lock.h sys/mman.h
sys/types.h sys/stat.h sys/syscall.h sys/rseq.h fcntl.h dlfcn.h sched.h pthread.h
unistd.h tchar.h windows.h intrin.h linux/futex.h psapi.h malloc.h signal.h
ucontext.h sys/ucontext.h machine/thread_state.h stdatomic.h""".split())

def resolve(inc, cur_file):
    cands = []
    if not inc.startswith("/"):
        cands.append(os.path.normpath(os.path.join(os.path.dirname(cur_file), inc)))
    for r in roots:
        cands.append(os.path.normpath(os.path.join(r, inc)))
    for c in cands:
        if os.path.isfile(c):
            return c
    return None

def closure(roots_files):
    seen = OrderedDict()
    missing = []
    stack = list(roots_files)
    while stack:
        f = stack.pop(0)
        if f in seen:
            continue
        if not os.path.isfile(f):
            missing.append(f); continue
        try:
            txt = open(f, encoding="utf-8", errors="replace").read()
        except Exception as e:
            missing.append(f"{f} ({e})"); continue
        seen[f] = txt
        for inc in inc_re.findall(txt):
            r = resolve(inc, f)
            if r and r not in seen:
                stack.append(r)
            elif not r:
                base = os.path.basename(inc)
                if base in SYS_HDRS or inc.startswith("os/") or inc.startswith("sys/"):
                    continue
                missing.append(f"UNRESOLVED: {inc}  (from {os.path.relpath(f, '/workspace')})")
    return seen, missing

if __name__ == "__main__":
    entry = sys.argv[1:] or [
        f"{HOARD_INC}/hoardheap.h",
        f"{SRC}/source/libhoard.cpp",
        f"{SRC}/source/unixtls.cpp",
    ]
    seen, missing = closure(entry)
    hoard_files = [f for f in seen if f.startswith(HOARD_INC)]
    hl_files    = [f for f in seen if f.startswith(HL_INC)]
    other       = [f for f in seen if not f.startswith(HOARD_INC) and not f.startswith(HL_INC)]
    print(f"=== closure: {len(seen)} files ===")
    print(f"  hoard src/include : {len(hoard_files)}")
    print(f"  Heap-Layers       : {len(hl_files)}")
    print(f"  other             : {len(other)}")
    for o in other: print("   OTHER:", o)
    print("\n--- Heap-Layers files in closure ---")
    for f in sorted(hl_files):
        print("  ", os.path.relpath(f, HL_INC))
    print("\n--- unresolved includes ---")
    for m in sorted(set(missing)): print("  ", m)
