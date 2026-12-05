/** @file confine.h
 *
 * The confinement of askai's helper programs: of askai-code (src/cxi.h)
 * while clang parses committed code, and of the program that askai-cage
 * (src/cage.c) executes for a tool.
 */
#ifndef ASKAI_SRC_CONFINE_H_
#define ASKAI_SRC_CONFINE_H_

#include <stddef.h>
#include <stdint.h>

/** Returns the Landlock ABI version of the kernel, or 0 without Landlock. */
extern int
confine_abi (void);

/** Sets no_new_privs and the limits of the process: no core file, a file
 *  size of 0, so that a write to a regular file fails, and 1 GiB of address
 *  space. Returns 0 or the error number.
 */
extern int
confine_limits (void);

/**
 * Sets no_new_privs, but not the limits, so that askai-code --check can
 * write to the memfd of child_capture(). Then, with Landlock, the process
 * can read only /usr, a few system files that clang reads and @p tree
 * unless it is nullptr, and write only /dev/null. With seccomp, a system
 * call of another architecture kills the process, and the calls that
 * create sockets, run programs, trace or signal other processes, change
 * namespaces, the limits, priority or session of a process, or the mode,
 * owner, times, extended attributes or size of a file fail with EPERM. So
 * do the calls of System V shared memory, of the message queues and
 * semaphores of System V, of POSIX message queues, and those that move the
 * pages of a process.
 * Returns 0, ENOTSUP without Landlock or a seccomp filter, or the error
 * number.
 */
extern int
confine_cage (char const *tree);

enum {
	/** The largest file that a process can write after confine_program(),
	 *  in bytes.
	 */
	CONFINE_FILE  = 4 << 20,

	/** The number of descriptors that such a process can open at most. */
	CONFINE_FILES = 64,

	/** The paths of a struct confine_program at most. */
	CONFINE_READS = 32,

	/** The largest stack of the first thread of such a process, in bytes. */
	CONFINE_STACK = 64 << 20,

	/** The signals that such a process can have queued at most. */
	CONFINE_SIGNALS = 16,
};

/** The limits and the files of a program that askai-cage executes. */
struct confine_program {
	char const *const *reads;    /**< the directories and files that the
	                                  program may read and execute besides
	                                  /usr: n_reads absolute paths without
	                                  symbolic links */
	size_t             n_reads;  /**< at most CONFINE_READS */
	uint64_t           cpu;      /**< seconds of processor time, at least 1 */
	uint64_t           memory;   /**< bytes of address space: the limit of
	                                  the memory of the program, which the
	                                  files that it maps and the stacks of
	                                  its threads count toward */
	uint64_t           threads;  /**< the largest number of threads of the
	                                  program at a time, the first thread
	                                  included; with 0 or 1 the program
	                                  can start no thread */
};

/**
 * Confines the process before it executes a program that askai does not
 * trust, such as a text that a model wrote for an interpreter. The
 * function refuses the user root.
 *
 * It sets no_new_privs and the lowest priority, clears the ambient
 * capabilities, and makes the process the first that the kernel ends when
 * the machine runs out of memory. If p->threads is more than 1, the
 * process then enters a new user namespace, in which the user and the
 * group of the process are mapped to their own numbers. The kernel counts
 * the tasks of a user in each user namespace separately, so the limit of
 * p->threads tasks counts the threads of the program and not the other
 * processes of the user. The capabilities of the process in the namespace
 * end when the process executes the program.
 *
 * The limits are: a core file of 1 byte, a file size of CONFINE_FILE
 * bytes, CONFINE_FILES open descriptors, p->memory bytes of address space,
 * a stack of CONFINE_STACK bytes for the first thread, no locked memory,
 * CONFINE_SIGNALS queued signals, and p->cpu seconds of processor time. At
 * that time the kernel sends SIGXCPU, and one second later SIGKILL. No
 * core file is 1 byte small, so the process writes none. The limit is 1
 * and not 0 because the kernel ignores a limit of 0 where it sends a core
 * through a pipe to a program. A process that inherits a hard limit of 0
 * cannot raise the limit, and the limit stays 0. The limits do not count
 * memory of the kernel that the program makes the kernel use, such as its
 * cache of the names that the program looks up. Only a memory control
 * group would count that.
 *
 * With Landlock, the process can then read and execute only /usr and
 * p->reads, read /dev/urandom, and read and write /dev/null. A path of
 * p->reads that does not exist allows nothing. The caller resolves the
 * symbolic links of a path before it checks what the path allows, so a
 * path with a symbolic link is an error.
 *
 * The seccomp filter allows a list of system calls, and every other call
 * fails with ENOSYS. The process can open a file only to read it, and it
 * cannot create, change or lock a file. It has no sockets, no timers
 * other than its interval timers, and no watches of files. It cannot
 * start a process, and it can start a thread only if p->threads is more
 * than 1. A thread shares the descriptors of the process. The process
 * can signal only itself, and it can read its own limits but set none. A
 * call with the number of a process as an argument fails for the number
 * of another process. The process can map memory that is private, or
 * that is a file, and neither locked nor huge: the limit of the address
 * space counts all such memory. It can execute a program, which the same
 * filter confines. The names, sizes and times of the files of the machine
 * stay visible to it, because neither Landlock nor the filter hides them,
 * and a name that it looks up can make the system mount a file system
 * that is set up to be mounted at its first use. On x86_64 the kernel
 * exempts two calls from every filter, uretprobe() and uprobe(), with
 * which the code of a probe returns to the kernel. Without a probe they
 * end the process with SIGILL or fail.
 *
 * Returns 0 or an error number, and stores in @p *step, unless @p step is
 * nullptr, the words for the step that failed: "the arguments", "the
 * user", "the privileges", "the out-of-memory score", "the user
 * namespace", "the limits", "Landlock" or "the seccomp filter". The error
 * is EFAULT if @p p is nullptr or p->n_reads is not 0 and p->reads is
 * nullptr, EINVAL if p->cpu or p->memory is 0, a path is not absolute or
 * there are more than CONFINE_READS paths, EPERM for the user root,
 * ENOTSUP without Landlock or a seccomp filter, ELOOP if a part of /usr or
 * of a path is a symbolic link, or the error number of the step, such as
 * EPERM or ENOSPC if the kernel refuses a user namespace.
 */
extern int
confine_program (struct confine_program const *p,
                 char const                  **step);

#endif /* ASKAI_SRC_CONFINE_H_ */
