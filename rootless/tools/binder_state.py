#!/usr/bin/env python3
"""Shows who waits for whom in the binder of a running no-root guest. usage: binder_state.py ROOT (keep in step with binder.c)"""
import ctypes as c, mmap, sys
U, L = c.c_uint32, c.c_uint64
PROCS, THREADS, NODES, REFS, TXNS, BUFS, WORKS, HASH = 256, 8192, 32768, 65536, 8192, 16384, 65536, 16384
def st(name, u32s, u64s="", mid=None, tail=None):
    f = [(n, U) for n in u32s.split()] + [(n, L) for n in u64s.split()] + ([(tail, U * 2)] if tail else [])
    return type(name, (c.Structure,), {"_fields_": f})
Work = st("Work", "next type arg pad", "cookie")
Proc = st("Proc", "next used pid uid ctx serial max_threads started requested signaled threads bufs refs nodes desc", "at size", tail="todo")
Thread = st("Thread", "next tid proc stack looper waiting seq", tail="todo")
Node = st("Node", "next used proc strong weak told_strong told_weak wait_strong wait_weak flags queued async_busy", "ptr cookie", tail="async_")
Ref = st("Ref", "next used proc node desc strong weak death by_desc by_node", "cookie")
Txn = st("Txn", "next from_ from_proc to_proc to from_parent to_parent code flags uid pid buf node reply fds dead live", "id")
Buf = st("Buf", "next off size data offs node extra async_")
class State(c.Structure):
    _fields_ = [("magic", U), ("lock", U), ("free", U * 8), ("used", U * 8), ("manager", U * 3), ("serial", U), ("faults", U), ("fault_line", U), ("id", L),
                ("by_desc", U * HASH), ("by_node", U * HASH), ("procs", Proc * PROCS), ("threads", Thread * THREADS), ("nodes", Node * NODES),
                ("refs", Ref * REFS), ("txns", Txn * TXNS), ("bufs", Buf * BUFS), ("works", Work * WORKS)]
with open(sys.argv[1] + "/dev/.binder/0", "rb") as f: S = State.from_buffer_copy(f.read(c.sizeof(State)).ljust(c.sizeof(State), b"\0"))
print("lock held by", S.lock & 0x7fffffff, "managers", list(S.manager), "faults", S.faults, "last at line", S.fault_line)
def chain(l):
    w, out = l[0], []
    while w and len(out) < 20: k = S.works[w]; out.append((["", "txn", "code", "node", "dead", "cleared"][k.type], k.arg)); w = k.next
    return out
for i, p in enumerate(S.procs):
    if not p.used: continue
    print(f"proc {i} pid {p.pid} uid {p.uid} ctx {p.ctx} threads {p.started}+{p.requested}/{p.max_threads} signaled {p.signaled} todo {chain(p.todo)}")
    t = p.threads
    while t:
        T = S.threads[t]
        if T.stack or T.todo[0] or T.waiting:
            s = f"  thread {t} tid {T.tid} looper {T.looper} waiting {T.waiting} todo {chain(T.todo)}"
            if T.stack:
                x = S.txns[T.stack]
                s += f" | txn {T.stack} from thread {x.from_} (tid {S.threads[x.from_].tid} of proc {x.from_proc}) to thread {x.to} of proc {x.to_proc}, code {x.code}"
            print(s)
        t = T.next
