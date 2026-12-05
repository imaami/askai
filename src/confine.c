/** @file confine.c
 *
 * The confinement of askai-code, and of the program of askai-cage.
 */
#define _GNU_SOURCE /* syscall(), unshare(), CLONE_THREAD, O_TMPFILE */
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/futex.h>
#include <linux/landlock.h>
#include <linux/openat2.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "compat.h"
#include "confine.h"

/* The filters read the low half of an argument at the offset of the
 * argument, which is right only where the low half comes first. */
#if defined(__x86_64__)
#define CONFINE_ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define CONFINE_ARCH AUDIT_ARCH_AARCH64
#endif

/* Calls that the headers of an older kernel lack. A program that is built
 * with such headers still runs on a kernel that has the calls. Their
 * numbers are the same on every architecture. */
#ifndef __NR_fchmodat2
#define __NR_fchmodat2 452
#endif
#ifndef __NR_setxattrat
#define __NR_setxattrat 463
#define __NR_removexattrat 466
#endif
#ifndef __NR_file_setattr
#define __NR_file_setattr 469
#endif

/* Advice of madvise() that the headers of an older C library lack. */
#ifndef MADV_GUARD_INSTALL
#define MADV_GUARD_INSTALL 102
#define MADV_GUARD_REMOVE 103
#endif

/* The highest number of a system call when the lists of this file were
 * last compared with the calls of the kernel: fchroot() of Linux 7.3. The
 * filter of askai-code refuses every call with a higher number, so that it
 * does not allow a call that nobody has compared with its list.
 */
enum { CONFINE_NEWEST = 472 };

/* The flags with which the C libraries start a thread. */
enum : unsigned {
	CONFINE_THREAD = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD |
	                 CLONE_SYSVSEM | CLONE_SETTLS | CLONE_PARENT_SETTID |
	                 CLONE_CHILD_CLEARTID,
};

/* What clang reads outside the tree: /usr, and the files that the clang
 * driver reads to detect the distribution, the time zone and the processor.
 */
static char const *const confine_reads[] = {
	"/usr", "/etc/os-release", "/etc/lsb-release", "/etc/debian_version",
	"/etc/redhat-release", "/etc/localtime", "/proc/cpuinfo",
	"/proc/sys/vm/overcommit_memory", "/sys/devices/system/cpu",
};

int
confine_abi (void)
{
	long abi = syscall(SYS_landlock_create_ruleset, nullptr, 0,
	                   LANDLOCK_CREATE_RULESET_VERSION);
	return abi > 0 ? (int)abi : 0;
}

/* Lowers the hard limit of @p resource to @p hard, and the soft limit to
 * @p soft, or to the hard limit if that is less. A limit that is less
 * stays as it is.
 */
static int
confine_limit (int    resource,
               rlim_t soft,
               rlim_t hard)
{
	struct rlimit r;
	if (getrlimit(resource, &r))
		return errno;
	r.rlim_max = r.rlim_max < hard ? r.rlim_max : hard;
	soft = r.rlim_cur < soft ? r.rlim_cur : soft;
	r.rlim_cur = soft < r.rlim_max ? soft : r.rlim_max;
	return setrlimit(resource, &r) ? errno : 0;
}

/* Sets the limit of the size of a core file to 1 byte, or leaves it at 0
 * if the hard limit is 0, which the process cannot raise. No core file is
 * 1 byte small. A limit of 0 would do the same for a file, but the kernel
 * ignores that limit where it sends the core through a pipe to a program,
 * and does not ignore a limit of 1.
 */
static int
confine_core (void)
{
	struct rlimit r;
	if (getrlimit(RLIMIT_CORE, &r))
		return errno;
	r.rlim_max = r.rlim_max ? 1 : 0;
	r.rlim_cur = r.rlim_max;
	return setrlimit(RLIMIT_CORE, &r) ? errno : 0;
}

int
confine_limits (void)
{
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
		return errno;
	int e = confine_core();
	if (!e)
		e = confine_limit(RLIMIT_FSIZE, 0, 0);
	return e ? e : confine_limit(RLIMIT_AS, (rlim_t)1 << 30, (rlim_t)1 << 30);
}

/* Creates a Landlock ruleset that handles every file system right of the
 * kernel's Landlock ABI. Returns its descriptor. On failure it returns -1
 * and stores the error number in @p *e: ENOTSUP without Landlock.
 */
static int
confine_ruleset (int *e)
{
	/* The number of file system rights of each Landlock ABI, the low bits
	 * of handled_access_fs: REFER came in ABI 2, TRUNCATE in 3, IOCTL_DEV
	 * in 5 and RESOLVE_UNIX in 9. */
	static unsigned char const rights[] = { 0, 13, 14, 15, 15, 16, 16, 16, 16, 17 };
	size_t const abi = (size_t)confine_abi();
	if (!abi) {
		*e = ENOTSUP;
		return -1;
	}
	uint64_t const handled = (UINT64_C(1) << rights[abi < array_size(rights) ? abi
	                                               : array_size(rights) - 1]) - 1;
	/* The seccomp filters refuse sockets and signals to other processes.
	 * From ABI 4 and 6 on, Landlock refuses the same once more: the
	 * ruleset handles TCP and allows no port, and the process cannot
	 * signal a process, or connect to an abstract socket, outside it. */
	struct landlock_ruleset_attr const attr = {
		.handled_access_fs = handled,
#ifdef LANDLOCK_ACCESS_NET_BIND_TCP
		.handled_access_net = abi >= 4 ? LANDLOCK_ACCESS_NET_BIND_TCP |
		                                 LANDLOCK_ACCESS_NET_CONNECT_TCP : 0,
#endif
#ifdef LANDLOCK_SCOPE_SIGNAL
		.scoped = abi >= 6 ? LANDLOCK_SCOPE_SIGNAL | LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET : 0,
#endif
	};
	int const rs = (int)syscall(SYS_landlock_create_ruleset, &attr, sizeof attr, 0);
	*e = rs < 0 ? errno : 0;
	return rs;
}

/* Allows @p rights beneath @p path, if it exists, in the ruleset @p rs,
 * without READ_DIR for a file, which Landlock rejects. @p resolve is 0,
 * or RESOLVE_NO_SYMLINKS: the function then returns ELOOP if a part of
 * @p path is a symbolic link, so that a link that someone made after
 * the path was checked allows nothing.
 */
static int
confine_grant (int         rs,
               char const *path,
               uint64_t    rights,
               uint64_t    resolve)
{
	struct open_how const how = { .flags = O_PATH | O_CLOEXEC, .resolve = resolve };
	int fd = (int)syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof how);
	if (fd < 0)
		return errno == ENOENT ? 0 : errno;
	struct stat st;
	int e = fstat(fd, &st) ? errno : 0;
	struct landlock_path_beneath_attr const rule = {
		.allowed_access = !e && S_ISDIR(st.st_mode) ? rights
		                                            : rights & ~LANDLOCK_ACCESS_FS_READ_DIR,
		.parent_fd = fd,
	};
	if (!e && syscall(SYS_landlock_add_rule, rs, LANDLOCK_RULE_PATH_BENEATH, &rule, 0))
		e = errno;
	close(fd);
	return e;
}

/* The Landlock rights to read a directory and the files in it. */
enum : uint64_t { CONFINE_READ = LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR };

/* Allows reading and writing /dev/null in the ruleset @p rs unless @p e is
 * an error number, then restricts the process to the ruleset, and closes
 * the ruleset. Returns @p e, or the error number of a step that failed.
 */
static int
confine_restrict (int rs,
                  int e)
{
	if (!e)
		e = confine_grant(rs, "/dev/null", LANDLOCK_ACCESS_FS_READ_FILE |
		                                   LANDLOCK_ACCESS_FS_WRITE_FILE, 0);
	if (!e && syscall(SYS_landlock_restrict_self, rs, 0))
		e = errno;
	close(rs);
	return e;
}

/* Installs the seccomp filter of askai-code: the calls of deny fail with
 * EPERM, a call with a number above CONFINE_NEWEST fails with ENOSYS, and
 * every other call is allowed.
 */
static int
confine_seccomp (void)
{
#ifdef CONFINE_ARCH
	static unsigned const deny[] = {
		__NR_socket, __NR_socketpair, __NR_connect, __NR_bind, __NR_listen,
		__NR_accept, __NR_accept4, __NR_sendto, __NR_sendmsg, __NR_sendmmsg,
		__NR_execve, __NR_execveat, __NR_ptrace, __NR_process_vm_readv,
		__NR_process_vm_writev, __NR_io_uring_setup, __NR_io_uring_enter,
		__NR_io_uring_register, __NR_pidfd_open, __NR_pidfd_getfd,
		__NR_pidfd_send_signal, __NR_unshare, __NR_setns, __NR_mount, __NR_bpf,
		__NR_perf_event_open, __NR_userfaultfd, __NR_keyctl, __NR_add_key,
		__NR_request_key, __NR_tkill, __NR_setsid, __NR_setpgid, __NR_prlimit64,
		__NR_setpriority, __NR_sched_setaffinity, __NR_sched_setscheduler,
		__NR_sched_setparam, __NR_sched_setattr, __NR_ioprio_set, __NR_fchmod,
		__NR_fchmodat, __NR_fchown, __NR_fchownat, __NR_utimensat, __NR_setxattr,
		__NR_lsetxattr, __NR_fsetxattr, __NR_removexattr, __NR_lremovexattr,
		__NR_fremovexattr, __NR_truncate, __NR_ftruncate, __NR_fallocate,
		/* What the user's other processes share by a key or a name, and
		 * the placement of their memory. */
		__NR_shmget, __NR_shmat, __NR_shmctl, __NR_msgget, __NR_msgsnd, __NR_msgrcv,
		__NR_msgctl, __NR_semget, __NR_semop, __NR_semtimedop, __NR_semctl,
		__NR_mq_open, __NR_mq_unlink, __NR_mq_timedsend, __NR_mq_timedreceive,
		__NR_mq_notify, __NR_mq_getsetattr, __NR_migrate_pages, __NR_move_pages,
		/* Watches of directories that the process cannot read, and the
		 * counts of watches and of asynchronous requests that all
		 * processes of the user or of the system share. */
		__NR_inotify_init1, __NR_inotify_add_watch, __NR_fanotify_init,
		__NR_fanotify_mark, __NR_io_setup, __NR_io_destroy, __NR_io_submit,
		__NR_io_cancel, __NR_io_getevents, __NR_io_pgetevents,
		__NR_file_setattr, __NR_fchmodat2, __NR_setxattrat, __NR_removexattrat,
#ifdef __x86_64__
		__NR_chmod, __NR_chown, __NR_lchown, __NR_utime, __NR_utimes, __NR_futimesat,
		__NR_inotify_init,
#endif
	};
	/* Allowed only with the own PID first, so that abort() works. */
	static unsigned const own[] = {
		__NR_kill, __NR_tgkill, __NR_rt_sigqueueinfo, __NR_rt_tgsigqueueinfo,
	};
	/* The jumps go forward: the denied calls to ERR, the own ones to OWN,
	 * and fcntl() with F_SETOWN or F_SETOWN_EX, which would send the
	 * signals of a descriptor to another process, to ERR. */
	enum { HEAD = 5, FCNTL = HEAD + array_size(deny) + array_size(own) };
	enum { OWN = FCNTL + 4, OK = OWN + 2, ERR = OK + 1, KILL = ERR + 1, NOSYS = KILL + 1 };
	static_assert(NOSYS < 256, "a jump of the filter is at most 255 instructions long");
	struct sock_filter f[NOSYS + 1] = {
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, CONFINE_ARCH, 0, KILL - 2),
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
		/* x32 calls on x86_64 have bit 30 set; no call elsewhere has. */
		BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000, KILL - 4, 0),
		BPF_JUMP(BPF_JMP | BPF_JGT | BPF_K, CONFINE_NEWEST, NOSYS - 5, 0),
		[FCNTL] = BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_fcntl, 0, OK - FCNTL - 1),
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[1])),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, F_SETOWN, ERR - FCNTL - 3, 0),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, F_SETOWN_EX, ERR - FCNTL - 4, OK - FCNTL - 4),
		[OWN] = BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0])),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)getpid(), 0, 1),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
	};
	for (size_t i = 0, n = HEAD; i < array_size(deny); ++i, ++n)
		f[n] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, deny[i],
		                                    (uint8_t)(ERR - n - 1), 0);
	for (size_t i = 0, n = HEAD + array_size(deny); i < array_size(own); ++i, ++n)
		f[n] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, own[i],
		                                    (uint8_t)(OWN - n - 1), 0);
	struct sock_fprog const prog = { .len = array_size(f), .filter = f };
	return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) ? errno : 0;
#else
	return ENOTSUP;
#endif
}

/* Installs the seccomp filter of a program that askai-cage executes. The
 * filter allows the calls of allow, and the calls of checked with the
 * arguments that the comments of the blocks state. Every other call fails
 * with ENOSYS, as on a kernel without the call, so the filter also refuses
 * each call that a later kernel adds. A clone() call succeeds only if its
 * flags, without CLONE_DETACHED, are @p clone: CONFINE_THREAD allows
 * threads, and CLONE_DETACHED allows no clone() call.
 */
static int
confine_seccomp_program (unsigned clone)
{
#ifdef CONFINE_ARCH
	/* The calls that are allowed with any arguments. None of them opens
	 * or changes a file, starts a process, or takes the number of another
	 * process. clone3() is not among them, because a filter cannot read
	 * the flags of clone3(): the C library calls clone() after ENOSYS.
	 * close_range() is not, because with CLOSE_RANGE_UNSHARE it makes a
	 * separate descriptor table for the calling thread, and the limit of
	 * open descriptors applies to each table separately. */
	static unsigned short const allow[] = {
		/* The descriptors that the program has. */
		__NR_read, __NR_write, __NR_readv, __NR_writev, __NR_pread64, __NR_preadv,
		__NR_lseek, __NR_close, __NR_dup, __NR_dup3, __NR_pipe2,
		__NR_eventfd2, __NR_fstat, __NR_fstatfs, __NR_getdents64,
		__NR_ppoll, __NR_pselect6, __NR_epoll_create1, __NR_epoll_ctl, __NR_epoll_pwait,
		/* The names, sizes and times of files, which Landlock does not
		 * hide, and the directory of the process. */
		__NR_newfstatat, __NR_statx, __NR_faccessat, __NR_readlinkat, __NR_getcwd,
		__NR_chdir, __NR_fchdir, __NR_statfs,
		/* The memory of the process. mmap() and madvise() are among the
		 * checked calls. */
		__NR_brk, __NR_munmap, __NR_mprotect, __NR_mremap,
		/* The threads, the signal handlers and the clocks of the process.
		 * futex() is among the checked calls. */
		__NR_set_robust_list, __NR_set_tid_address, __NR_rseq,
		__NR_rt_sigaction, __NR_rt_sigprocmask, __NR_rt_sigreturn, __NR_rt_sigpending,
		__NR_rt_sigsuspend, __NR_rt_sigtimedwait, __NR_sigaltstack, __NR_sched_yield,
		__NR_getcpu, __NR_nanosleep, __NR_gettimeofday, __NR_setitimer,
		__NR_getitimer, __NR_restart_syscall, __NR_exit, __NR_exit_group,
		/* Facts about the process and the machine. */
		__NR_getpid, __NR_gettid, __NR_getppid, __NR_getuid, __NR_geteuid, __NR_getgid,
		__NR_getegid, __NR_getgroups, __NR_getresuid, __NR_getresgid,
		__NR_getrusage, __NR_times, __NR_uname,
		__NR_sysinfo, __NR_getrandom, __NR_umask,
		/* The program of askai-cage, and a program that it executes in
		 * turn, which the same filter confines. */
		__NR_execve, __NR_execveat,
#ifdef __NR_faccessat2
		__NR_faccessat2,
#endif
#ifdef __NR_epoll_pwait2
		__NR_epoll_pwait2,
#endif
#ifdef __NR_getrlimit
		__NR_getrlimit,
#endif
#ifdef __x86_64__
		__NR_stat, __NR_lstat, __NR_access, __NR_readlink, __NR_dup2, __NR_pipe,
		__NR_eventfd, __NR_poll, __NR_select, __NR_epoll_create, __NR_epoll_wait,
		__NR_getpgrp, __NR_time, __NR_alarm, __NR_arch_prctl,
#endif
	};
	/* The commands of fcntl() and of ioctl() that are allowed. They copy a
	 * descriptor, read or set the flags of a descriptor, and count the
	 * bytes that a descriptor can read. The other commands lock files,
	 * send signals to other processes, and change terminals and file
	 * systems. */
	static unsigned const fcntls[] = {
		F_GETFD, F_SETFD, F_GETFL, F_SETFL, F_DUPFD, F_DUPFD_CLOEXEC,
	};
	static unsigned const ioctls[] = { FIOCLEX, FIONCLEX, FIONBIO, FIONREAD };
	/* The advice of madvise() that is allowed: the order in which the
	 * process will read memory, memory that the process frees, and the
	 * guard pages of thread stacks. The other advice writes memory to the
	 * swap space on request, merges pages with those of other processes,
	 * or requires privileges. */
	static unsigned const advice[] = {
		MADV_NORMAL, MADV_RANDOM, MADV_SEQUENTIAL, MADV_WILLNEED, MADV_DONTNEED,
		MADV_FREE, MADV_HUGEPAGE, MADV_NOHUGEPAGE, MADV_DONTDUMP, MADV_DODUMP,
		MADV_GUARD_INSTALL, MADV_GUARD_REMOVE,
	};
	/* The commands of futex() that are allowed: those that wait for a
	 * word of memory and wake the threads that wait. The other commands
	 * lock a word for the thread whose number is in the word, and their
	 * results differ with whether such a thread exists in any process. */
	static unsigned const futexes[] = {
		FUTEX_WAIT, FUTEX_WAKE, FUTEX_REQUEUE, FUTEX_CMP_REQUEUE, FUTEX_WAKE_OP,
		FUTEX_WAIT_BITSET, FUTEX_WAKE_BITSET,
	};
	/* The blocks after the rules, as offsets from the first of them. A
	 * call without a rule arrives at NONE. */
	enum {
		NONE,                                       /* ENOSYS */
		OPEN,                                       /* the flags of open() */
		OPENAT = OPEN + 2,                          /* the flags of openat() */
		FLAGS,                                      /* no write, no new file */
		MMAP,                                       /* the flags of mmap() */
		CLONE = MMAP + 4,                           /* the flags of clone() */
		CLOCK = CLONE + 3,                          /* no clock of a process */
		FCNTL = CLOCK + 2,                          /* a command of fcntls */
		IOCTL = FCNTL + 1 + array_size(fcntls),     /* a command of ioctls */
		ADVICE = IOCTL + 1 + array_size(ioctls),    /* a value of advice */
		FUTEX = ADVICE + 1 + array_size(advice),    /* a command of futexes */
		READ = FUTEX + 2 + array_size(futexes),     /* no new limit, then LIMIT */
		LIMIT = READ + 4,                           /* the process itself, as
		                                               0 or by its PID */
		OWN = LIMIT + 2,                            /* the process itself, by
		                                               its PID */
		OK = OWN + 2,
		REFUSED,                                    /* EPERM */
		NO_ACCESS,                                  /* EACCES */
		NO_DEVICE,                                  /* ENOTTY */
		NO_ADVICE,                                  /* EINVAL */
		NO_CALL,                                    /* ENOSYS */
		KILL,
		BLOCKS
	};
	/* The calls that are allowed only with some arguments, each with the
	 * block that reads the arguments. kill() and the like signal only the
	 * process itself, so that abort() works. prlimit64() only reads the
	 * limits of the process itself: a program that could set a limit
	 * could set the limit of a core file back from 1 to 0 (confine_core()).
	 * getpgid(), getsid() and sched_getaffinity() succeed only for the
	 * process itself. A clock
	 * call fails for the clock of the processor time of a process or
	 * thread that the caller selects by number: the top bit of the
	 * number of such a clock is set. */
	static struct {
		unsigned short nr;
		unsigned short block;
	} const checked[] = {
		{ __NR_openat, OPENAT },        { __NR_mmap, MMAP },
		{ __NR_clone, CLONE },          { __NR_fcntl, FCNTL },
		{ __NR_ioctl, IOCTL },          { __NR_madvise, ADVICE },
		{ __NR_clock_gettime, CLOCK },  { __NR_clock_getres, CLOCK },
		{ __NR_clock_nanosleep, CLOCK }, { __NR_futex, FUTEX },
		{ __NR_prlimit64, READ },       { __NR_getpgid, LIMIT },
		{ __NR_getsid, LIMIT },         { __NR_sched_getaffinity, LIMIT },
		{ __NR_kill, OWN },             { __NR_tgkill, OWN },
		{ __NR_rt_sigqueueinfo, OWN },  { __NR_rt_tgsigqueueinfo, OWN },
#ifdef __x86_64__
		{ __NR_open, OPEN },
#endif
	};
	/* The filter is the head, a rule for each call of allow and of
	 * checked, and the blocks. Every jump goes forward. */
	enum { HEAD = 4, TAIL = HEAD + array_size(allow) + array_size(checked) };
	static_assert(TAIL + BLOCKS <= 256, "a jump of the filter is at most 255 "
	              "instructions long");
#define CONFINE_ARG(i) BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[i]))
#define CONFINE_HIGH(i) BPF_STMT(BPF_LD | BPF_W | BPF_ABS,                         \
                                 offsetof(struct seccomp_data, args[i]) + 4)
#define CONFINE_TO(to, at) (uint8_t)((to) - (at) - 1)
	struct sock_filter f[TAIL + BLOCKS] = {
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, CONFINE_ARCH, 0, TAIL + KILL - 2),
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
		/* x32 calls on x86_64 have bit 30 set; no call elsewhere has. */
		BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000, TAIL + KILL - 4, 0),
		[TAIL + NONE] = BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
		/* A program opens a file only to read it. The mask is the write
		 * modes and the flags that create or empty a file. */
		[TAIL + OPEN] = CONFINE_ARG(1),
		BPF_STMT(BPF_JMP | BPF_JA, FLAGS - OPEN - 2),
		[TAIL + OPENAT] = CONFINE_ARG(2),
		[TAIL + FLAGS] = BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K,
		                          O_ACCMODE | O_CREAT | O_TRUNC | (O_TMPFILE & ~O_DIRECTORY),
		                          CONFINE_TO(NO_ACCESS, FLAGS), CONFINE_TO(OK, FLAGS)),
		/* No limit of the process counts the pages of a stack that grows,
		 * of locked or huge pages, or of anonymous memory that is shared. */
		[TAIL + MMAP] = CONFINE_ARG(3),
		BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, MAP_GROWSDOWN | MAP_LOCKED | MAP_HUGETLB,
		         CONFINE_TO(REFUSED, MMAP + 1), 0),
		BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, MAP_ANONYMOUS, 0, CONFINE_TO(OK, MMAP + 2)),
		BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, MAP_SHARED, CONFINE_TO(REFUSED, MMAP + 3),
		         CONFINE_TO(OK, MMAP + 3)),
		/* The flags of a thread as the C libraries start one, and no
		 * other: a thread shares the descriptors and the memory of the
		 * process. The kernel ignores CLONE_DETACHED. */
		[TAIL + CLONE] = CONFINE_ARG(0),
		BPF_STMT(BPF_ALU | BPF_AND | BPF_K, ~(unsigned)CLONE_DETACHED),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, clone, CONFINE_TO(OK, CLONE + 2),
		         CONFINE_TO(REFUSED, CLONE + 2)),
		[TAIL + CLOCK] = CONFINE_ARG(0),
		BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, UINT32_C(1) << 31,
		         CONFINE_TO(REFUSED, CLOCK + 1), CONFINE_TO(OK, CLOCK + 1)),
		[TAIL + FCNTL] = CONFINE_ARG(1),
		[TAIL + IOCTL] = CONFINE_ARG(1),
		[TAIL + ADVICE] = CONFINE_ARG(2),
		/* The command without the flags of a private futex and of the
		 * clock of a timeout. */
		[TAIL + FUTEX] = CONFINE_ARG(1),
		BPF_STMT(BPF_ALU | BPF_AND | BPF_K,
		         ~(unsigned)(FUTEX_PRIVATE_FLAG | FUTEX_CLOCK_REALTIME)),
		/* The pointer to the new limit is null: both halves are 0. */
		[TAIL + READ] = CONFINE_ARG(2),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, CONFINE_TO(REFUSED, READ + 1)),
		CONFINE_HIGH(2),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, CONFINE_TO(REFUSED, READ + 3)),
		[TAIL + LIMIT] = CONFINE_ARG(0),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, CONFINE_TO(OK, LIMIT + 1), 0),
		[TAIL + OWN] = CONFINE_ARG(0),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)getpid(), 0, 1),
		[TAIL + OK] = BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EACCES),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOTTY),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EINVAL),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
	};
	size_t n = HEAD;
	for (size_t i = 0; i < array_size(allow); ++i, ++n)
		f[n] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, allow[i],
		                                    CONFINE_TO(TAIL + OK, n), 0);
	for (size_t i = 0; i < array_size(checked); ++i, ++n)
		f[n] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, checked[i].nr,
		                                    CONFINE_TO(TAIL + checked[i].block, n), 0);
	/* The lists of allowed values. The tests of a list start at first,
	 * after the instructions that load the value. A value that is not in
	 * the list falls out of the last test, to miss. */
	static struct {
		unsigned const *values;
		size_t          count;
		size_t          first;
		size_t          miss;
	} const lists[] = {
		{ fcntls, array_size(fcntls), FCNTL + 1, REFUSED },
		{ ioctls, array_size(ioctls), IOCTL + 1, NO_DEVICE },
		{ advice, array_size(advice), ADVICE + 1, NO_ADVICE },
		{ futexes, array_size(futexes), FUTEX + 2, NO_CALL },
	};
	for (size_t l = 0; l < array_size(lists); ++l)
		for (size_t i = 0; i < lists[l].count; ++i) {
			size_t const at = lists[l].first + i;
			f[TAIL + at] = (struct sock_filter)BPF_JUMP(
				BPF_JMP | BPF_JEQ | BPF_K, lists[l].values[i], CONFINE_TO(OK, at),
				i + 1 < lists[l].count ? 0 : CONFINE_TO(lists[l].miss, at));
		}
#undef CONFINE_TO
#undef CONFINE_HIGH
#undef CONFINE_ARG
	struct sock_fprog const prog = { .len = array_size(f), .filter = f };
	return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) ? errno : 0;
#else
	(void)clone;
	return ENOTSUP;
#endif
}

int
confine_cage (char const *tree)
{
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
		return errno;
	int e;
	int const rs = confine_ruleset(&e);
	if (rs < 0)
		return e;
	for (size_t i = 0; !e && i < array_size(confine_reads); ++i)
		e = confine_grant(rs, confine_reads[i], CONFINE_READ, 0);
	if (!e && tree)
		e = confine_grant(rs, tree, CONFINE_READ, 0);
	e = confine_restrict(rs, e);
	return e ? e : confine_seccomp();
}

/* Writes the @p len bytes at @p text to the file at @p path with one
 * write(). Returns 0 or the error number.
 */
static int
confine_write (char const *path,
               char const *text,
               size_t      len)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	int const e = write(fd, text, len) < 0 ? errno : 0;
	close(fd);
	return e;
}

/* Moves the process into a new user namespace, and maps the user and the
 * group of the process to their own numbers there. Returns 0 or the error
 * number.
 */
static int
confine_namespace (void)
{
	unsigned const ids[] = { geteuid(), getegid() };
	static char const *const maps[] = { "/proc/self/uid_map", "/proc/self/gid_map" };
	if (unshare(CLONE_NEWUSER))
		return errno;
	/* A process without privileges outside can map its group only once
	 * it can no longer change its supplementary groups. */
	int e = confine_write("/proc/self/setgroups", "deny", sizeof "deny" - 1);
	for (size_t i = 0; !e && i < array_size(maps); ++i) {
		char map[32];
		int const n = snprintf(map, sizeof map, "%u %u 1", ids[i], ids[i]);
		e = n < 0 || n >= (int)sizeof map ? EOVERFLOW : confine_write(maps[i], map, (size_t)n);
	}
	return e;
}

int
confine_program (struct confine_program const *p,
                 char const                  **step)
{
	char const *unused;
	step = step ? step : &unused;
	*step = "the arguments";
	if (!p || (p->n_reads && !p->reads))
		return EFAULT;
	if (!p->cpu || !p->memory || p->n_reads > CONFINE_READS)
		return EINVAL;
	for (size_t i = 0; i < p->n_reads; ++i) {
		if (!p->reads[i])
			return EFAULT;
		if (*p->reads[i] != '/')
			return EINVAL;
	}
	/* The capabilities of root would undo the limits and the filter's
	 * trust in the kernel's own refusals. */
	*step = "the user";
	if (!geteuid())
		return EPERM;
	*step = "the privileges";
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || setpriority(PRIO_PROCESS, 0, 19))
		return errno;
	/* A kernel before 4.3 has no ambient capabilities and answers EINVAL. */
	if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0) && errno != EINVAL)
		return errno;
	/* When the machine runs out of memory, the kernel ends this process
	 * before any other. */
	*step = "the out-of-memory score";
	int e = confine_write("/proc/self/oom_score_adj", "1000", sizeof "1000" - 1);
	if (e)
		return e;
	/* The namespace comes before the limit of the tasks: the kernel
	 * compares the tasks of the user outside with the limit that the
	 * process had when it made the namespace. */
	bool const threads = p->threads > 1;
	*step = "the user namespace";
	e = threads ? confine_namespace() : 0;
	if (e)
		return e;
	/* Room for the second between SIGXCPU and SIGKILL. */
	rlim_t const cpu = p->cpu < RLIM_INFINITY - 1 ? (rlim_t)p->cpu : RLIM_INFINITY - 2;
	rlim_t const tasks = threads ? (rlim_t)p->threads : RLIM_INFINITY;
	struct {
		rlim_t  soft;
		rlim_t  hard;
		int64_t resource;  /* widened over the padding */
	} const limits[] = {
		{ CONFINE_FILE, CONFINE_FILE, RLIMIT_FSIZE },
		{ CONFINE_FILES, CONFINE_FILES, RLIMIT_NOFILE },
		/* The address space counts every mapping, also memory that the
		 * program wrote and then made read-only, which RLIMIT_DATA would
		 * not count. So it is the limit of the memory of the program. */
		{ (rlim_t)p->memory, (rlim_t)p->memory, RLIMIT_AS },
		{ RLIM_INFINITY, CONFINE_STACK, RLIMIT_STACK },
		{ 0, 0, RLIMIT_MEMLOCK },
		{ 0, 0, RLIMIT_MSGQUEUE },
		/* All processes of the user share the count of queued signals. */
		{ CONFINE_SIGNALS, CONFINE_SIGNALS, RLIMIT_SIGPENDING },
		{ tasks, tasks, RLIMIT_NPROC },
		{ cpu, cpu + 1, RLIMIT_CPU },
	};
	*step = "the limits";
	e = confine_core();
	for (size_t i = 0; !e && i < array_size(limits); ++i)
		e = confine_limit((int)limits[i].resource, limits[i].soft, limits[i].hard);
	if (e)
		return e;
	*step = "Landlock";
	int const rs = confine_ruleset(&e);
	if (rs < 0)
		return e;
	uint64_t const run = CONFINE_READ | LANDLOCK_ACCESS_FS_EXECUTE;
	e = confine_grant(rs, "/usr", run, RESOLVE_NO_SYMLINKS);
	for (size_t i = 0; !e && i < p->n_reads; ++i)
		e = confine_grant(rs, p->reads[i], run, RESOLVE_NO_SYMLINKS);
	if (!e)
		e = confine_grant(rs, "/dev/urandom", LANDLOCK_ACCESS_FS_READ_FILE, 0);
	e = confine_restrict(rs, e);
	if (e)
		return e;
	*step = "the seccomp filter";
	return confine_seccomp_program(threads ? CONFINE_THREAD : CLONE_DETACHED);
}
