#!/usr/bin/env python3
"""Log file activity under a folder (recursively) with CLOCK_MONOTONIC timestamps, to line up
with dwarfforker's trace. Reads are logged as `read` (closed without writing), writes as `wrote`.
  fswatch.py DIR OUT.log      (runs until killed)
"""
import ctypes, os, struct, sys, time

IN_ACCESS, IN_MODIFY, IN_CLOSE_WRITE, IN_CLOSE_NOWRITE, IN_OPEN = 0x2, 0x2, 0x8, 0x10, 0x20
IN_MOVED_FROM, IN_MOVED_TO, IN_CREATE, IN_DELETE, IN_DELETE_SELF = 0x40, 0x80, 0x100, 0x200, 0x400
IN_ISDIR, IN_Q_OVERFLOW = 0x40000000, 0x4000
MASK = IN_CLOSE_WRITE | IN_CLOSE_NOWRITE | IN_MOVED_FROM | IN_MOVED_TO | IN_CREATE | IN_DELETE
NAMES = [(IN_CLOSE_WRITE, "wrote"), (IN_CLOSE_NOWRITE, "read"), (IN_MOVED_FROM, "moved-from"),
         (IN_MOVED_TO, "moved-to"), (IN_CREATE, "created"), (IN_DELETE, "deleted")]

libc = ctypes.CDLL("libc.so.6", use_errno=True)
root, out = sys.argv[1], open(sys.argv[2], "a", buffering=1)
fd = libc.inotify_init1(0)
wds = {}

def watch(d):
    wd = libc.inotify_add_watch(fd, os.fsencode(d), MASK)
    if wd >= 0:
        wds[wd] = d

for d, subdirs, _ in os.walk(root):
    watch(d)
out.write(f"{time.monotonic():.3f}  watching {root} ({len(wds)} folders)\n")
while True:
    buf = os.read(fd, 1 << 20)
    t = time.monotonic()
    i = 0
    while i < len(buf):
        wd, mask, cookie, n = struct.unpack_from("iIII", buf, i)
        name = buf[i + 16:i + 16 + n].rstrip(b"\0").decode(errors="replace")
        i += 16 + n
        if mask & IN_Q_OVERFLOW:
            out.write(f"{t:.3f}  (events lost)\n")
            continue
        path = os.path.relpath(os.path.join(wds.get(wd, "?"), name), root)
        if mask & IN_ISDIR and mask & (IN_CREATE | IN_MOVED_TO):
            watch(os.path.join(root, path))
        what = ",".join(w for b, w in NAMES if mask & b)
        out.write(f"{t:.3f}  {what:<10} {path}{'/' if mask & IN_ISDIR else ''}\n")
