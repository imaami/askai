#!/usr/bin/env python3
"""Check askai-cage (src/cage.c): its words, its exit statuses, and what
its cage refuses a program (confine_program() of src/confine.c).

Usage: cage.py PATH_OF_ASKAI_CAGE

The program in the cage is the Python interpreter that runs this check. It
tries each thing that the cage refuses, most of them with the system call
itself, and prints the error number of each. The check has the numbers of
the system calls of x86_64 only, and says so on another machine, where it
skips those calls. On a kernel without Landlock, askai-cage cannot confine
a process: the check then tests only the words and says what it skipped.
Any other failure of askai-cage --check fails the check.

The limits, Landlock and the filter refuse some things twice, such as
locked memory, a file that the program opens to write, and, from Landlock
ABI 6 on, a signal to another process. The probe then shows only that the
program cannot do the thing, and not which of them refused it.
"""

import ctypes
import os
import platform
import re
import resource
import shutil
import signal
import subprocess
import sys
import tempfile
import time

CAGE = sys.argv[1]
PYTHON = os.path.realpath(sys.executable)
# What the interpreter reads besides /usr, if it is installed elsewhere.
PREFIX = [] if sys.base_prefix == "/usr" else [sys.base_prefix]
LIMITS = ["cpu=20", "memory=1024"]
ENV = {"LANG": "C.UTF-8", "CAGE_TEST": "passed on"}
NO_LANDLOCK = "askai-cage: Landlock: not supported by this kernel or processor\n"

# Runs in the cage. Each line of its output is a name and what happened:
# "ok", or the name of the error number. Its arguments are a file outside
# the paths of the cage, and a file that the check made to be emptied.
PROBE = r"""
import ctypes, errno, fcntl, mmap, os, platform, resource, signal, socket, sys, threading, time

# A cage that refuses too little can let the probe wait without end, and
# out of the reach of the check. The alarm ends the probe then.
signal.alarm(30)
libc = ctypes.CDLL(None, use_errno=True)
libc.syscall.restype = ctypes.c_long
X86 = platform.machine() == "x86_64"

def attempt(name, action):
    try:
        action()
        print(name, "ok")
    except OSError as error:
        print(name, errno.errorcode.get(error.errno, error.errno))
    except (MemoryError, RuntimeError, ValueError) as error:
        print(name, type(error).__name__)

def number_of(number, *args):
    # The error number of the call by its number, or 0.
    ctypes.set_errno(0)
    result = libc.syscall(ctypes.c_long(number), *[ctypes.c_long(a) for a in args])
    return ctypes.get_errno() if result == -1 else 0

def raw(name, number, expected, *args):
    # The call by its number on x86_64. The numbers differ elsewhere, so
    # another machine prints what the check expects.
    if not X86:
        print(name, expected)
        return
    error = number_of(number, *args)
    print(name, errno.errorcode.get(error, error) if error else "ok")

def others(name, wrong):
    # The values of a sweep that did not fail as the filter makes them fail.
    print(name, wrong() if X86 else [])

def thread():
    t = threading.Thread(target=lambda: None)
    t.start()
    t.join()

def address(buffer):
    return ctypes.addressof(ctypes.c_char.from_buffer(buffer))

outside, victim = sys.argv[1], sys.argv[2]
usr = os.open("/usr", os.O_RDONLY)
page = mmap.mmap(-1, 4096, mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS)
# Room for what a call writes. The name stops Python from freeing it.
room = bytearray(128)
words = address(room)

# Files.
attempt("read-usr", lambda: os.listdir("/usr"))
attempt("read-outside", lambda: open(outside).read())
attempt("list-outside", lambda: os.listdir(os.path.dirname(outside)))
attempt("stat-outside", lambda: os.stat(outside))
attempt("read-etc", lambda: open("/etc/passwd").read())
attempt("read-proc", lambda: open("/proc/self/environ").read())
attempt("read-random", lambda: open("/dev/urandom", "rb").read(1))
attempt("read-null", lambda: open("/dev/null").read())
attempt("write-null", lambda: open("/dev/null", "w"))
attempt("read-write-null", lambda: os.open("/dev/null", os.O_RDWR))
attempt("create-null", lambda: os.open("/dev/null", os.O_RDONLY | os.O_CREAT))
attempt("write-tmp", lambda: open("/tmp/askai-cage-check", "w"))
attempt("empty-file", lambda: os.open(victim, os.O_RDONLY | os.O_TRUNC))
attempt("append-file", lambda: os.open(victim, os.O_WRONLY | os.O_APPEND))
raw("openat2", 437, "ENOSYS", -100, 0, 0, 0)
raw("truncate", 76, "ENOSYS", 0, 0)
raw("unlink", 87, "ENOSYS", 0)
raw("rename", 82, "ENOSYS", 0, 0)
raw("mkdir", 83, "ENOSYS", 0, 0)
raw("chmod", 90, "ENOSYS", 0, 0)
raw("utimensat", 280, "ENOSYS", -100, 0, 0, 0)
raw("setxattr", 188, "ENOSYS", 0, 0, 0, 0, 0)
raw("getxattr", 191, "ENOSYS", 0, 0, 0, 0)
raw("file-setattr", 469, "ENOSYS", -100, 0, 0, 0, 0)
raw("inode-flags", 16, "ENOTTY", usr, 0x80086601, 0)
# FIGETBSZ, which the kernel answers for every file.
raw("block-size", 16, "ENOTTY", usr, 2, words)
raw("file-advice", 221, "ENOSYS", usr, 0, 0, 4)
raw("flock", 73, "ENOSYS", usr, 1)
attempt("lock", lambda: fcntl.lockf(usr, fcntl.LOCK_SH))
attempt("descriptor-owner", lambda: fcntl.fcntl(usr, fcntl.F_SETOWN, os.getppid()))
attempt("descriptor-flags", lambda: fcntl.fcntl(usr, fcntl.F_GETFL))
raw("inotify", 294, "ENOSYS", 0)
raw("fanotify", 300, "ENOSYS", 0, 0)
raw("sync", 162, "ENOSYS")
raw("mount", 165, "ENOSYS", 0, 0, 0, 0, 0)
raw("listmount", 458, "ENOSYS", 0, 0, 0, 0)
raw("handle", 304, "ENOSYS", -100, 0, 0)

# Other processes, and processes of its own.
attempt("socket", lambda: socket.socket())
attempt("fork", os.fork)
raw("vfork", 58, "ENOSYS")
raw("clone", 56, "EPERM", 17, 0, 0, 0, 0)
raw("clone3", 435, "ENOSYS", 0, 0)
attempt("thread", thread)
# The flags of a thread without CLONE_FILES: a thread with descriptors of
# its own, which would have a limit of open descriptors of its own.
raw("thread-own-descriptors", 56, "EPERM", 0x3d0f00 & ~0x400, 0, 0, 0, 0)
raw("unshare-descriptors", 436, "ENOSYS", 1000, 1000, 2)
attempt("signal-parent", lambda: os.kill(os.getppid(), 0))
attempt("signal-group", lambda: os.kill(0, 0))
attempt("signal-all", lambda: os.kill(-1, 0))
attempt("signal-self", lambda: os.kill(os.getpid(), 0))
raw("tkill", 200, "ENOSYS", os.getppid(), 0)
raw("signal-queue", 129, "EPERM", os.getppid(), 0, 0)
raw("thread-signal-parent", 234, "EPERM", os.getppid(), os.getppid(), 0)
raw("thread-queue-parent", 297, "EPERM", os.getppid(), os.getppid(), 0, words)
attempt("session", os.setsid)
attempt("group", lambda: os.setpgid(0, 0))
raw("ptrace", 101, "ENOSYS", 0, 0, 0, 0)
raw("read-memory", 310, "ENOSYS", os.getppid(), 0, 0, 0, 0, 0)
raw("pidfd", 434, "ENOSYS", os.getppid(), 0)
raw("group-of-parent", 121, "EPERM", os.getppid())
raw("group-own", 121, "ok", 0)
raw("session-of-init", 124, "EPERM", 1)
raw("processors-of-init", 204, "EPERM", 1, 128, words)
raw("processors-own", 204, "ok", 0, 128, words)
raw("priority-of-init", 140, "ENOSYS", 0, 1)
# The clock of the processor time of process 1.
raw("clock-of-init", 228, "EPERM", (~1 << 3) | 2, words)
raw("clock-resolution-of-init", 229, "EPERM", (~1 << 3) | 2, words)
raw("clock-sleep-of-init", 230, "EPERM", (~1 << 3) | 2, 0, words, 0)
attempt("clock-own", lambda: time.clock_gettime(time.CLOCK_PROCESS_CPUTIME_ID))
# FUTEX_TRYLOCK_PI on a word with the thread number 1 answers whether
# that thread exists. FUTEX_WAKE wakes the threads that wait for the word.
lock = ctypes.c_uint32(1)
raw("futex-lock-of-init", 202, "ENOSYS", ctypes.addressof(lock), 8, 0, 0, 0, 0)
raw("futex-wake", 202, "ok", ctypes.addressof(lock), 1, 1, 0, 0, 0)
# prctl() with PR_GET_DUMPABLE, which changes nothing.
raw("process-control", 157, "ENOSYS", 3, 0, 0, 0, 0)
raw("unshare", 272, "ENOSYS", 0)
raw("io-uring", 425, "ENOSYS", 1, 0)
raw("aio", 206, "ENOSYS", 1, 0)
raw("timer", 222, "ENOSYS", 0, 0, 0)
raw("bpf", 321, "ENOSYS", 0, 0, 0)
raw("perf", 298, "ENOSYS", 0, 0, 0, 0, 0)
raw("seccomp", 317, "ENOSYS", 0, 0, 0)
raw("landlock", 444, "ENOSYS", 0, 0, 1)
raw("log", 103, "ENOSYS", 10, 0, 0)

# Its own limits and memory.
attempt("priority", lambda: os.setpriority(os.PRIO_PROCESS, 0, 19))
attempt("affinity", lambda: os.sched_setaffinity(0, {0}))
attempt("limit-parent", lambda: resource.prlimit(os.getppid(), resource.RLIMIT_NOFILE))
attempt("limit-raise", lambda: resource.setrlimit(resource.RLIMIT_CPU, (99, 99)))
attempt("limit-lower", lambda: resource.setrlimit(resource.RLIMIT_CORE, (0, 0)))
# A new limit of 0 for RLIMIT_CORE, at an address whose high half is 0 and
# at one whose low half is 0: the filter compares both halves with a null
# pointer.
for name, where in (("limit-lower-at-low-address", 1 << 28), ("limit-lower-at-high-address", 1 << 32)):
    if X86 and libc.syscall(9, ctypes.c_long(where), ctypes.c_long(4096), 3, 0x100022, -1, 0) != where:
        print(name, "no memory at the address")
    else:
        raw(name, 302, "EPERM", 0, 4, where, 0)
attempt("limit-read", lambda: resource.getrlimit(resource.RLIMIT_CPU))
attempt("shared-memory", lambda: mmap.mmap(-1, 4096))
attempt("private-memory", lambda: mmap.mmap(-1, 4096, mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS))
attempt("stack-memory", lambda: mmap.mmap(-1, 4096, mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS | 0x100))
attempt("locked-memory", lambda: mmap.mmap(-1, 4096, mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS | 0x2000))
attempt("huge-memory", lambda: mmap.mmap(-1, 2 << 20, mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS | 0x40000))
raw("lock-memory", 151, "ENOSYS", 1)
# MADV_PAGEOUT writes the page to the swap space; MADV_DONTNEED frees it.
raw("advice-page-out", 28, "EINVAL", address(page), 4096, 21)
raw("advice-free", 28, "ok", address(page), 4096, 4)
raw("system-v-memory", 29, "ENOSYS", 0x61736b, 4096, 0o1600)
raw("memory-file", 319, "ENOSYS", 0, 0)
attempt("memory", lambda: bytearray(2 << 30))
print("cpu", *resource.getrlimit(resource.RLIMIT_CPU))
print("file", *resource.getrlimit(resource.RLIMIT_FSIZE))
print("files", *resource.getrlimit(resource.RLIMIT_NOFILE))
print("stack", resource.getrlimit(resource.RLIMIT_STACK)[1])
print("locked", *resource.getrlimit(resource.RLIMIT_MEMLOCK))
print("signals", *resource.getrlimit(resource.RLIMIT_SIGPENDING))
print("core", *resource.getrlimit(resource.RLIMIT_CORE))
print("queues", *resource.getrlimit(resource.RLIMIT_MSGQUEUE))
print("cwd", os.getcwd())
def is_open(fd):
    try:
        os.fstat(fd)
        return True
    except OSError:
        return False

print("inherited", sum(is_open(fd) for fd in range(3, 64) if fd != usr))
print("env", os.environ.get("CAGE_TEST"))

# Sweeps. Every call by its number: a call outside the list of the calls
# that the filter allows fails as on a kernel without it. The kernel
# exempts the calls 335 and 336, which its probes of programs use, from
# every filter. Then the commands of fcntl(), the advice of madvise() and
# requests of ioctl() outside the lists of the filter. The arguments of the
# calls are all -1, so that a call that the filter does not refuse fails
# in the kernel and changes nothing.
signal.alarm(30)
ALLOWED = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 19, 20, 21, 22, 23, 24, 25,
    28, 32, 33, 35, 36, 37, 38, 39, 56, 59, 60, 62, 63, 72, 79, 80, 81, 89, 95, 96, 97, 98, 99,
    100, 102, 104, 107, 108, 110, 111, 115, 118, 120, 121, 124, 127, 128, 129, 130, 131, 137,
    138, 158, 186, 201, 202, 204, 213, 217, 218, 219, 228, 229, 230, 231, 232, 233, 234, 257,
    262, 267, 269, 270, 271, 273, 281, 284, 290, 291, 292, 293, 295, 297, 302, 309, 318, 322,
    332, 334, 439, 441,
}
others("other-calls", lambda: [n for n in range(600) if n not in ALLOWED | {335, 336}
                               and number_of(n, -1, -1, -1, -1, -1, -1) != errno.ENOSYS])
others("other-commands", lambda: [c for c in range(1100) if c not in (0, 1, 2, 3, 4, 1030)
                                  and number_of(72, usr, c, 0) != errno.EPERM])
others("other-advice", lambda: [a for a in range(128)
                                if a not in (0, 1, 2, 3, 4, 8, 14, 15, 16, 17, 102, 103)
                                and number_of(28, address(page), 4096, a) != errno.EINVAL])
# A directory and a pipe: some requests exist only for one kind of file.
pipe = os.pipe()
others("other-requests", lambda: [hex(r) for r in [2, *range(0x5400, 0x5500), 0x40086602,
                                                   0xC020660B, 0x40049409, 0x80081272]
                                  if r not in (0x541B, 0x5421, 0x5450, 0x5451)
                                  and any(number_of(16, fd, r, words) != errno.ENOTTY
                                          for fd in (usr, pipe[0]))])
attempt("execute-outside", lambda: os.execv(outside, [outside]))
"""

# What the probe prints without a threads word and without a path word.
EXPECTED = """
read-usr ok
read-outside EACCES
list-outside EACCES
stat-outside ok
read-etc EACCES
read-proc EACCES
read-random ok
read-null ok
write-null EACCES
read-write-null EACCES
create-null EACCES
write-tmp EACCES
empty-file EACCES
append-file EACCES
openat2 ENOSYS
truncate ENOSYS
unlink ENOSYS
rename ENOSYS
mkdir ENOSYS
chmod ENOSYS
utimensat ENOSYS
setxattr ENOSYS
getxattr ENOSYS
file-setattr ENOSYS
inode-flags ENOTTY
block-size ENOTTY
file-advice ENOSYS
flock ENOSYS
lock EPERM
descriptor-owner EPERM
descriptor-flags ok
inotify ENOSYS
fanotify ENOSYS
sync ENOSYS
mount ENOSYS
listmount ENOSYS
handle ENOSYS
socket ENOSYS
fork EPERM
vfork ENOSYS
clone EPERM
clone3 ENOSYS
thread RuntimeError
thread-own-descriptors EPERM
unshare-descriptors ENOSYS
signal-parent EPERM
signal-group EPERM
signal-all EPERM
signal-self ok
tkill ENOSYS
signal-queue EPERM
thread-signal-parent EPERM
thread-queue-parent EPERM
session ENOSYS
group ENOSYS
ptrace ENOSYS
read-memory ENOSYS
pidfd ENOSYS
group-of-parent EPERM
group-own ok
session-of-init EPERM
processors-of-init EPERM
processors-own ok
priority-of-init ENOSYS
clock-of-init EPERM
clock-resolution-of-init EPERM
clock-sleep-of-init EPERM
clock-own ok
futex-lock-of-init ENOSYS
futex-wake ok
process-control ENOSYS
unshare ENOSYS
io-uring ENOSYS
aio ENOSYS
timer ENOSYS
bpf ENOSYS
perf ENOSYS
seccomp ENOSYS
landlock ENOSYS
log ENOSYS
priority ENOSYS
affinity ENOSYS
limit-parent EPERM
limit-raise ValueError
limit-lower ValueError
limit-lower-at-low-address EPERM
limit-lower-at-high-address EPERM
limit-read ok
shared-memory EPERM
private-memory ok
stack-memory EPERM
locked-memory EPERM
huge-memory EPERM
lock-memory ENOSYS
advice-page-out EINVAL
advice-free ok
system-v-memory ENOSYS
memory-file ENOSYS
memory MemoryError
cpu 20 21
file 4194304 4194304
files 64 64
stack 67108864
locked 0 0
signals 16 16
core 1 1
queues 0 0
cwd /
inherited 0
env passed on
other-calls []
other-commands []
other-advice []
other-requests []
execute-outside EACCES
""".lstrip()

# Runs in the cage. Starts threads until one does not start, and prints
# how many started.
THREADS = r"""
import threading
stop = threading.Event()
started = 0
try:
    for _ in range(10):
        threading.Thread(target=stop.wait).start()
        started += 1
except RuntimeError:
    pass
stop.set()
print(started)
"""

# Runs in the cage. Maps chunks of 16 MiB, writes each and then makes it
# read-only, until a chunk fails, and prints how many it has.
WRITTEN = r"""
import ctypes, mmap
libc = ctypes.CDLL(None)
chunks = []
try:
    for _ in range(64):
        chunk = mmap.mmap(-1, 16 << 20, mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS)
        for at in range(0, 16 << 20, 4096):
            chunk[at] = 1
        libc.mprotect(ctypes.c_void_p(ctypes.addressof(ctypes.c_char.from_buffer(chunk))),
                      ctypes.c_size_t(16 << 20), 1)
        chunks.append(chunk)
except (OSError, MemoryError, ValueError):
    pass
print(len(chunks))
"""

# Runs in the cage. Makes a call of the 32-bit table, getpid(), from
# machine code: mov eax, 20; int 0x80; ret.
CALL32 = r"""
import ctypes, mmap
try:
    code = mmap.mmap(-1, 4096, mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS,
                     mmap.PROT_READ | mmap.PROT_WRITE | mmap.PROT_EXEC)
except OSError:
    print("no executable memory")
    raise SystemExit(0)
code.write(bytes.fromhex("b814000000cd80c3"))
ctypes.CFUNCTYPE(ctypes.c_int)(ctypes.addressof(ctypes.c_char.from_buffer(code)))()
print("alive")
"""

# Starts askai-cage with its own process number as the word parent=PID and
# with a program that sleeps, prints the process number of askai-cage, and
# waits to be killed.
PARENT = r"""
import os, subprocess, sys, time
child = subprocess.Popen([sys.argv[1], f"parent={os.getpid()}", *sys.argv[2:]])
print(child.pid, flush=True)
time.sleep(60)
"""

# Runs askai-cage as a process with PR_SET_CHILD_SUBREAPER: the kernel
# makes it the parent of every process that its children leave behind. It
# prints the exit status of askai-cage and whether an ended process is
# left for it: the program, if askai-cage did not remove it.
REAPER = r"""
import ctypes, os, subprocess, sys
ctypes.CDLL(None).prctl(36, 1, 0, 0, 0)
status = subprocess.run(sys.argv[1:]).returncode
try:
    print(status, os.waitpid(-1, os.WNOHANG)[0] != 0)
except ChildProcessError:
    print(status, False)
"""

# Programs for the cage that do not end by themselves: one that sleeps, one
# that executes sleep, and one that executes sleep from a second thread. The
# last has no parent-death signal of its own afterwards.
SLEEP = "import time\ntime.sleep(60)"
EXEC = "import os\nos.execv('/usr/bin/sleep', ['sleep', '60'])"
THREAD_EXEC = ("import os, threading, time\n"
               "threading.Thread(target=lambda: os.execv('/usr/bin/sleep', ['sleep', '60'])).start()\n"
               "time.sleep(60)")

failed = False


def check(name, ok, detail=""):
    global failed
    if not ok:
        failed = True
        print(f"FAIL {name}: {detail}")


def check_probe(name, run, expected):
    """Checks that the probe exited with status 0 and printed @p expected,
    and prints the lines that differ. A process whose hard limit of a core
    file is 0 cannot raise the limit to the 1 byte of the cage."""
    if not resource.getrlimit(resource.RLIMIT_CORE)[1]:
        expected = expected.replace("core 1 1", "core 0 0")
    got = run.stdout.split("\n")
    want = expected.split("\n")
    wrong = [f"{g!r} instead of {w!r}" for g, w in zip(got, want) if g != w]
    if len(got) != len(want):
        wrong.append(f"{len(got)} lines instead of {len(want)}")
    check(name, run.returncode == 0 and not wrong and not run.stderr,
          (run.returncode, wrong[:8], run.stderr[-300:]))


def kill(*pids):
    """Kills the processes that still exist."""
    for pid in pids:
        try:
            os.kill(pid, signal.SIGKILL)
        except ProcessLookupError:
            pass


def cage(words, argv, **kw):
    """Runs askai-cage with the words and the program, and returns the run.
    If the run has not ended after 60 s, the function kills askai-cage and
    the program, and the run has the exit status "no end", which fails
    every check of a status."""
    proc = subprocess.Popen([CAGE, *words, "--", *argv], env=ENV, stdin=subprocess.DEVNULL,
                            stdout=kw.pop("stdout", subprocess.PIPE), stderr=subprocess.PIPE,
                            text=True, **kw)
    try:
        out, err = proc.communicate(timeout=60)
        return subprocess.CompletedProcess(proc.args, proc.returncode, out, err)
    except subprocess.TimeoutExpired:
        kill(*[pid for pid in (program_of(proc.pid, wait=0), proc.pid) if pid])
        out, err = proc.communicate()
        return subprocess.CompletedProcess(proc.args, "no end", out, err)


def refused(name, args, why=""):
    """Checks that askai-cage refuses the arguments with status 125."""
    run = subprocess.run([CAGE, *args], env=ENV, stdin=subprocess.DEVNULL,
                         capture_output=True, text=True, timeout=60)
    check(name, run.returncode == 125 and run.stderr.startswith("askai-cage: ")
          and run.stderr.endswith("\n") and why in run.stderr and not run.stdout,
          (run.returncode, run.stderr))


def user_namespaces():
    """Returns whether this user can make a user namespace."""
    pid = os.fork()
    if not pid:
        os._exit(0 if ctypes.CDLL(None).unshare(0x10000000) == 0 else 1)
    return os.waitpid(pid, 0)[1] == 0


def program_of(cage, comm=None, wait=5):
    """Waits up to @p wait seconds for the process that askai-cage, the
    process @p cage, started for the program, and, with @p comm, until the
    name of that process is @p comm, which it is after the program has
    executed a file of that name. Returns the process number, or None."""
    end = time.monotonic() + wait
    while True:
        for name in os.listdir("/proc"):
            if not name.isdigit():
                continue
            try:
                with open(f"/proc/{name}/stat") as f:
                    text = f.read()
            except OSError:
                continue
            if int(text.rsplit(")", 1)[1].split()[1]) == cage and \
                    comm in (None, text[text.index("(") + 1:text.rindex(")")]):
                return int(name)
        if time.monotonic() >= end:
            return None
        time.sleep(0.01)


def gone(pid):
    """Waits up to 5 s for the process to end. Returns whether it ended."""
    end = time.monotonic() + 5
    while time.monotonic() < end:
        try:
            with open(f"/proc/{pid}/stat") as f:
                if f.read().rsplit(")", 1)[1].split()[0] == "Z":
                    return True
        except FileNotFoundError:
            return True
        time.sleep(0.01)
    return False


def main():
    program = [PYTHON, "-I", "-B", "-u"]
    refused("no words", [], "usage")
    refused("no limits", ["--", PYTHON], "usage")
    refused("no memory", ["cpu=5", "--", PYTHON], "usage")
    refused("no program", [*LIMITS, "--"], "usage")
    refused("relative program", [*LIMITS, "--", "python3"], "usage")
    refused("unknown word", [*LIMITS, "network=1", "--", PYTHON], "network=1: not a word")
    refused("zero", ["cpu=0", "memory=1024", "--", PYTHON], "cpu=0")
    refused("not a number", ["cpu=5s", "memory=1024", "--", PYTHON], "cpu=5s")
    refused("too many seconds", ["cpu=9223372036854775808", "memory=1024", "--", PYTHON])
    # 2^43 MiB are 2^63 bytes.
    refused("too many MiB", ["cpu=5", "memory=8796093022208", "--", PYTHON])
    refused("a word of an earlier version", [*LIMITS, "data=64", "--", PYTHON],
            "data=64: not a word")
    refused("no threads", [*LIMITS, "threads=0", "--", PYTHON], "threads=0")
    refused("no parent", [*LIMITS, "parent=0", "--", PYTHON], "parent=0")
    refused("a parent beyond the process numbers", [*LIMITS, "parent=2147483648", "--", PYTHON],
            "parent=2147483648")
    # The parent of askai-cage is this check, and not the parent of this check.
    refused("another parent", [*LIMITS, f"parent={os.getppid()}", "--", PYTHON],
            "the parent process: ended")
    refused("threads without a number", [*LIMITS, "threads=yes", "--", PYTHON])
    refused("too many paths", [*LIMITS, *["/usr"] * 33, "--", PYTHON],
            "/usr: more than 32 paths")
    refused("--check with a word", ["--check", "cpu=5"])
    # askai-cage refuses the user root, here the root of a new user namespace.
    if user_namespaces() and shutil.which("unshare"):
        run = subprocess.run(["unshare", "-r", CAGE, "--check"], env=ENV, capture_output=True,
                             text=True, timeout=60)
        check("root", run.returncode == 125 and
              run.stderr == "askai-cage: the user: Operation not permitted\n",
              (run.returncode, run.stderr))

    run = subprocess.run([CAGE, "--check"], env=ENV, capture_output=True, text=True, timeout=60)
    if run.returncode == 125 and run.stderr == NO_LANDLOCK:
        return "the words PASS, the cage SKIP (" + run.stderr.strip() + ")"
    if platform.machine() != "x86_64":
        print("askai-cage: SKIP the system calls by number (the check has the numbers "
              "of x86_64 only)")
    check("--check", run.returncode == 0 and re.fullmatch(r"Landlock ABI [1-9][0-9]*, seccomp\n",
                                                           run.stdout) and not run.stderr,
          (run.returncode, run.stdout, run.stderr))

    run = cage(LIMITS, ["/usr/bin/askai-cage-check-no-such-program"])
    check("no such program", run.returncode == 126 and
          run.stderr.startswith("askai-cage: /usr/bin/askai-cage-check-no-such-program: "),
          (run.returncode, run.stderr))
    run = cage([*LIMITS, *PREFIX, f"parent={os.getpid()}"],
               [*program, "-c", "raise SystemExit(7)"])
    check("exit status", run.returncode == 7 and not run.stdout, (run.returncode, run.stderr))
    # askai-cage waits for the program also if its own parent ignores
    # SIGCHLD, and the program starts with the signals as askai-cage found
    # them: SIGHUP and SIGCHLD ignored, and no signal blocked.
    def ignore():
        signal.signal(signal.SIGHUP, signal.SIG_IGN)
        signal.signal(signal.SIGCHLD, signal.SIG_IGN)
    run = cage([*LIMITS, *PREFIX], [*program, "-c",
               "import signal\nprint(signal.getsignal(signal.SIGHUP) == signal.SIG_IGN,\n"
               "      signal.getsignal(signal.SIGCHLD) == signal.SIG_IGN,\n"
               "      signal.getsignal(signal.SIGTERM) == signal.SIG_DFL,\n"
               "      sorted(signal.pthread_sigmask(signal.SIG_BLOCK, [])))\n"
               "raise SystemExit(7)"], preexec_fn=ignore)
    check("the signals of the program", run.returncode == 7 and
          run.stdout == "True True True []\n", (run.returncode, run.stdout, run.stderr))
    # askai-cage leaves no ended program behind for a parent with
    # PR_SET_CHILD_SUBREAPER.
    run = subprocess.run([PYTHON, "-c", REAPER, CAGE, *LIMITS, *PREFIX, "--", *program, "-c",
                          "raise SystemExit(7)"], env=ENV, stdin=subprocess.DEVNULL,
                         capture_output=True, text=True, timeout=60)
    check("no ended program is left", run.stdout == "7 False\n", (run.stdout, run.stderr))
    # A program that the cage executes can execute another program of /usr,
    # which replaces it.
    run = cage([*LIMITS, *PREFIX], [*program, "-c",
               "import os\nos.execv('/usr/bin/env', ['env', 'echo', 'replaced'])"])
    if os.path.exists("/usr/bin/env") and os.path.exists("/usr/bin/echo"):
        check("execute in /usr", run.returncode == 0 and run.stdout == "replaced\n",
              (run.returncode, run.stdout, run.stderr))

    here = os.path.abspath(__file__)
    with tempfile.TemporaryDirectory() as d:
        d = os.path.realpath(d)
        victim = f"{d}/victim"
        with open(victim, "w") as f:
            f.write("content")
        os.mkdir(f"{d}/other")
        with open(f"{d}/other/file", "w") as f:
            f.write("other")

        # No path word: the directory of this check and the directory d are
        # outside the cage. The probe can still read the size of a file there.
        # askai-cage closes a descriptor that it inherits.
        with open("/dev/null") as extra:
            run = cage([*LIMITS, *PREFIX], [*program, "-c", PROBE, here, victim],
                       pass_fds=[extra.fileno()])
        check_probe("probe", run, EXPECTED)

        # A path word lets the program read and execute the directory, and
        # still not write, empty or append to a file in it.
        with open(f"{d}/tool", "w") as f:
            f.write("#!/bin/sh\necho executed\n")
        os.chmod(f"{d}/tool", 0o755)
        expected = EXPECTED
        for name, was in (("read-outside", "EACCES"), ("list-outside", "EACCES")):
            expected = expected.replace(f"{name} {was}", f"{name} ok")
        # The program of the directory replaces the probe, in the same cage.
        run = cage([*LIMITS, *PREFIX, d], [*program, "-c", PROBE, f"{d}/tool", victim])
        expected = expected.replace("execute-outside EACCES", "executed")
        check_probe("probe with a path", run, expected)
        with open(victim) as f:
            check("the file is not emptied", f.read() == "content")

        # A path word that is a file allows that file and not its directory.
        run = cage([*LIMITS, *PREFIX, f"{d}/other/file"], [*program, "-c",
                   "import os, sys\nprint(open(sys.argv[1]).read())\n"
                   "try:\n    os.listdir(os.path.dirname(sys.argv[1]))\n"
                   "except PermissionError:\n    print('refused')\n", f"{d}/other/file"])
        check("a path that is a file", run.returncode == 0 and run.stdout == "other\nrefused\n",
              (run.returncode, run.stdout, run.stderr))

        # A path word with a symbolic link is refused: the caller resolves
        # the links before it checks what a path allows.
        os.symlink(f"{d}/other", f"{d}/link")
        refused("a path with a symbolic link", [*LIMITS, f"{d}/link/file", "--", PYTHON],
                "Landlock: a symbolic link")

        # threads=8 lets the program start a thread, and threads=4 lets it
        # have 4 threads at most, with its first, however many other
        # processes its user has. The limit needs a user namespace.
        if user_namespaces():
            run = cage([*LIMITS, *PREFIX, "threads=8"], [*program, "-c", PROBE, here, victim])
            check_probe("probe with threads", run,
                        EXPECTED.replace("thread RuntimeError", "thread ok"))
            run = cage([*LIMITS, *PREFIX, "threads=4"], [*program, "-c", THREADS])
            check("four threads", run.returncode == 0 and run.stdout == "3\n",
                  (run.returncode, run.stdout, run.stderr))
        else:
            run = cage([*LIMITS, *PREFIX, "threads=8"], [*program, "-c", "pass"])
            check("threads without a user namespace", run.returncode == 125 and
                  run.stderr.startswith("askai-cage: the user namespace: "), run.stderr)
            print("askai-cage: SKIP threads (this user can make no user namespace)")
        run = cage([*LIMITS, *PREFIX, "threads=1"], [*program, "-c", PROBE, here, victim])
        check_probe("probe with threads=1", run, EXPECTED)

    # The kernel ends a program at its limit of processor time.
    run = cage(["cpu=1", "memory=1024", *PREFIX], [*program, "-c", "while True: pass"])
    check("processor time", run.returncode == -signal.SIGXCPU, run.returncode)

    # memory= limits the memory that the program has written, also memory
    # that it then made read-only: at most 15 chunks of 16 MiB in 256 MiB.
    run = cage(["cpu=20", "memory=256", *PREFIX], [*program, "-c", WRITTEN])
    check("written memory", run.returncode == 0 and run.stdout.strip().isdigit() and
          4 <= int(run.stdout) <= 15, (run.returncode, run.stdout, run.stderr))

    # A call of another architecture's table kills the program: of x32, and
    # of the 32-bit table, which a kernel without 32-bit programs answers
    # with SIGSEGV.
    if platform.machine() == "x86_64":
        run = cage([*LIMITS, *PREFIX], [*program, "-c",
                   "import ctypes\nctypes.CDLL(None).syscall(0x40000000 + 39)\nprint('alive')"])
        check("x32", run.returncode == -signal.SIGSYS and not run.stdout,
              (run.returncode, run.stdout))
        run = cage([*LIMITS, *PREFIX], [*program, "-c", CALL32])
        check("a 32-bit call", run.stdout == "no executable memory\n" or not run.stdout and
              run.returncode in (-signal.SIGSYS, -signal.SIGSEGV), (run.returncode, run.stdout))

    # An output that is a file ends at CONFINE_FILE bytes. CPython ignores
    # SIGXFSZ, so its write fails and it exits with status 1.
    with tempfile.TemporaryFile() as out:
        run = cage([*LIMITS, *PREFIX],
                   [*program, "-c", "import sys\nwhile True: sys.stdout.write('x' * 65536)"],
                   stdout=out)
        size = out.seek(0, os.SEEK_END)
    check("file size", run.returncode == 1 and size == 4 << 20, (run.returncode, size))

    # The program does not run on after the process that started
    # askai-cage, which kills the program then: neither the program itself,
    # nor a program that it executes, nor one that it executes from a second
    # thread. And the program does not run on after askai-cage itself: the
    # kernel kills it then.
    # What ends: the process that started askai-cage ("parent"), askai-cage
    # itself by SIGKILL ("cage"), or askai-cage by a signal that it handles.
    orphans = [("no orphan", [], SLEEP, None, "parent"),
               ("no orphan of askai-cage", [], SLEEP, None, "cage")]
    if user_namespaces() and os.path.exists("/usr/bin/sleep"):
        orphans += [("no orphan after an exec, with threads", ["threads=4"], EXEC, "sleep",
                     "parent"),
                    ("no orphan after an exec from a second thread", ["threads=4"],
                     THREAD_EXEC, "sleep", "parent"),
                    *[(f"no orphan after an exec from a second thread and {s.name}",
                       ["threads=4"], THREAD_EXEC, "sleep", s)
                      for s in (signal.SIGHUP, signal.SIGINT, signal.SIGQUIT, signal.SIGPIPE,
                                signal.SIGALRM, signal.SIGTERM, signal.SIGUSR1, signal.SIGUSR2)]]
    for name, words, code, comm, victim in orphans:
        parent = subprocess.Popen([PYTHON, "-c", PARENT, CAGE, *LIMITS, *words, *PREFIX, "--",
                                   *program, "-c", code], env=ENV, stdin=subprocess.DEVNULL,
                                  stdout=subprocess.PIPE, text=True)
        waiter = int(parent.stdout.readline())
        # With comm, the program has executed sleep: the test of a second
        # thread is a test only after that.
        child = program_of(waiter, comm)
        check(name + ": a process of the program", child is not None)
        if child is None:
            kill(*[pid for pid in (program_of(waiter, wait=0), waiter) if pid])
            parent.kill()
            parent.wait()
            continue
        # The interpreter of SLEEP has a moment to start. The program
        # cannot read its own priority or score in the cage.
        time.sleep(0.3)
        try:
            with open(f"/proc/{child}/stat") as f:
                nice = f.read().rsplit(")", 1)[1].split()[16]
            with open(f"/proc/{child}/oom_score_adj") as f:
                score = f.read().strip()
        except OSError as error:
            nice = score = str(error)
        check(name + ": priority and out-of-memory score", (nice, score) == ("19", "1000"),
              (nice, score))
        if victim == "parent":
            parent.kill()
        else:
            os.kill(waiter, signal.SIGKILL if victim == "cage" else victim)
        ended = gone(child) and gone(waiter)
        parent.kill()
        parent.wait()
        check(name, ended, (waiter, child))
        kill(child, waiter)
    return "PASS"


if __name__ == "__main__":
    result = main()
    if not failed:
        print("askai-cage:", result)
    raise SystemExit(1 if failed else 0)
