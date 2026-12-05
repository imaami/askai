/** @file cage.c
 *
 * askai-cage, the helper program that runs a program which askai does not
 * trust, such as an interpreter with a text that a model wrote:
 *
 *     askai-cage cpu=SECONDS memory=MIB [threads=N] [parent=PID]
 *                [PATH]... -- PROGRAM [ARGUMENT]...
 *
 * askai-cage starts a process, which confines itself with the limits of
 * the words, memory in MiB, and then executes PROGRAM, an absolute path,
 * with the arguments. PROGRAM runs with the environment and the standard
 * input, output and error of askai-cage, without another descriptor, in
 * the root directory. PROGRAM can read and execute only /usr and each
 * PATH, which is a path without a symbolic link. PROGRAM cannot write a
 * file, use the network, start a process or signal another process
 * (confine_program() of src/confine.h). Without threads=N, PROGRAM
 * cannot start a thread. With threads=N, at most N threads of PROGRAM
 * exist at a time, the first thread included. askai-cage refuses to run
 * as root.
 *
 * askai-cage itself waits for PROGRAM. It kills PROGRAM when the thread
 * that started askai-cage ends, and when it receives SIGHUP, SIGINT,
 * SIGQUIT, SIGPIPE, SIGALRM, SIGTERM, SIGUSR1 or SIGUSR2. If askai-cage
 * ends in another way first, as by SIGKILL, the kernel kills PROGRAM,
 * unless PROGRAM has ended that setting of the kernel: the setting ends
 * when PROGRAM executes a file from a thread other than its first, or a
 * file with file capabilities. With parent=PID, askai-cage starts PROGRAM
 * only if the process PID is its parent, so PROGRAM does not start after
 * that process has ended.
 *
 *     askai-cage --check
 *
 * confines the process in the same way and then writes the confinement as
 * a line, such as "Landlock ABI 6, seccomp".
 *
 * The exit status is the exit status of PROGRAM. If a signal killed
 * PROGRAM, askai-cage ends by the same signal. The exit status is 125 if
 * a word is wrong or the process cannot be confined, and 126 if PROGRAM
 * cannot be executed. askai-cage then writes the reason to its standard
 * error, as a line that begins with "askai-cage: ".
 */
#define _GNU_SOURCE /* close_range() */
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "compat.h"
#include "confine.h"
#include "util.h"

enum {
	CAGE_REFUSED = 125,  /* the exit status without a confinement */
	CAGE_NO_EXEC = 126,  /* the exit status if PROGRAM cannot be executed */
};

/* Writes "askai-cage: WHAT: WHY" as a line to the standard error. Returns
 * @p status.
 */
static int
cage_fail (int         status,
           char const *what,
           char const *why)
{
	static char const name[] = "askai-cage: ";
	struct iovec const line[] = {
		{ (void *)name, sizeof name - 1 }, { (void *)what, strlen(what) },
		{ (void *)": ", 2 },               { (void *)why, strlen(why) },
		{ (void *)"\n", 1 },
	};
	/* Nothing can be done if the standard error cannot be written. */
	(void)!writev(2, line, array_size(line));
	return status;
}

/* The words of a command line of askai-cage. */
struct cage {
	struct confine_program program;
	uint64_t               parent;  /* the PID of parent=PID, or 0 */
};

/* Stores the word @p word in @p c: a number KEY=NUMBER, or a path, which
 * the function appends to the CONFINE_READS pointers at @p reads. Returns
 * 0, E2BIG for a path after CONFINE_READS paths, or EINVAL for another
 * word or a number that is not decimal digits, is 0 or is more than the
 * largest number of its key: 2^63 - 1 seconds, bytes or threads, or
 * 2^31 - 1 for a PID.
 */
static int
cage_word (struct cage *c,
           char const **reads,
           char const  *word)
{
#define CAGE_KEY(s) s, sizeof s - 1
	static struct {
		char const *key;
		size_t      len;    /* the bytes of key */
		size_t      member;
		uint64_t    max;
		uint64_t    shift;  /* 20: the number is MiB, the member bytes;
		                       widened over the padding */
	} const numbers[] = {
		{ CAGE_KEY("cpu="), offsetof(struct cage, program.cpu), INT64_MAX, 0 },
		{ CAGE_KEY("memory="), offsetof(struct cage, program.memory), INT64_MAX >> 20, 20 },
		{ CAGE_KEY("threads="), offsetof(struct cage, program.threads), INT64_MAX, 0 },
		{ CAGE_KEY("parent="), offsetof(struct cage, parent), INT32_MAX, 0 },
	};
#undef CAGE_KEY
	if (*word == '/') {
		if (c->program.n_reads == CONFINE_READS)
			return E2BIG;
		reads[c->program.n_reads++] = word;
		return 0;
	}
	size_t const bytes = strlen(word);
	for (size_t i = 0; i < array_size(numbers); ++i) {
		size_t const len = numbers[i].len;
		if (bytes < len || memcmp(word, numbers[i].key, len))
			continue;
		uint64_t *value = (uint64_t *)((char *)c + numbers[i].member);
		int const e = util_number(word + len, bytes - len, numbers[i].max, value);
		*value <<= numbers[i].shift;
		return e || !*value ? EINVAL : 0;
	}
	return EINVAL;
}

/* The signals whose action the process that waits changes: the signals
 * that would end it and that a handler can catch, which cage_end()
 * handles, and last SIGCHLD.
 */
static int const cage_signals[] = {
	SIGHUP, SIGINT, SIGQUIT, SIGPIPE, SIGALRM, SIGTERM, SIGUSR1, SIGUSR2, SIGCHLD,
};

/* The number of signals of cage_signals that cage_end() handles. */
enum { CAGE_ENDS = array_size(cage_signals) - 1 };

/* The signals of the process that waits. */
struct cage_signals {
	struct sigaction before[array_size(cage_signals)];  /* the action of each
	                                                       signal of cage_signals
	                                                       that askai-cage found */
	sigset_t         blocked;  /* the blocked signals that askai-cage found */
	sigset_t         ends;     /* the signals that cage_end() handles */
};

/* The process that runs the program, which cage_end() kills. It is 0
 * while no such process exists.
 */
static volatile sig_atomic_t cage_child;

/* Handles a signal of cage_signals in the process that waits for the
 * program: kills the program. The kernel sends SIGTERM when the parent
 * of askai-cage ends.
 */
static void
cage_end (int sig)
{
	(void)sig;
	/* The code that the signal interrupted may read errno next. */
	int const e = errno;
	if (cage_child > 0)
		(void)kill((pid_t)cage_child, SIGKILL);
	errno = e;
}

/* Sets up the signals of the process that waits, and stores in @p dest
 * what the process had before. The function blocks the signals that
 * cage_end() handles and sets cage_end() as their handler. It sets the
 * default action of SIGCHLD: the kernel reaps the children of a process
 * that ignores SIGCHLD, and waitid() then fails. Returns 0 or the error
 * number.
 */
static int
cage_signals_init (struct cage_signals *dest)
{
	struct sigaction end = { .sa_handler = cage_end };
	struct sigaction const child = { .sa_handler = SIG_DFL };
	if (sigemptyset(&end.sa_mask) || sigemptyset(&dest->ends))
		return errno;
	for (size_t i = 0; i < CAGE_ENDS; ++i)
		if (sigaddset(&dest->ends, cage_signals[i]))
			return errno;
	if (sigprocmask(SIG_BLOCK, &dest->ends, &dest->blocked))
		return errno;
	for (size_t i = 0; i < array_size(cage_signals); ++i)
		if (sigaction(cage_signals[i], i < CAGE_ENDS ? &end : &child, &dest->before[i]))
			return errno;
	return 0;
}

/* Sets the actions and the blocked signals that askai-cage found, which
 * are in @p s, in the process of the program. Returns 0 or the error
 * number.
 */
static int
cage_signals_restore (struct cage_signals const *s)
{
	for (size_t i = 0; i < array_size(cage_signals); ++i)
		if (sigaction(cage_signals[i], &s->before[i], nullptr))
			return errno;
	return sigprocmask(SIG_SETMASK, &s->blocked, nullptr) ? errno : 0;
}

/* Confines the process with the limits and the paths of @p p. Returns 0,
 * or CAGE_REFUSED after the reason is written.
 */
static int
cage_confine (struct confine_program const *p)
{
	char const *step;
	int const e = confine_program(p, &step);
	return !e ? 0
	     : cage_fail(CAGE_REFUSED, step,
	                 e == ENOTSUP ? "not supported by this kernel or processor"
	                 : e == ELOOP ? "a symbolic link in /usr or in a PATH" : strerror(e));
}

/* Runs in the process of the program, a child of the process @p waiter:
 * confines the process with @p p and executes the program @p argv.
 * Returns only if that fails, with the exit status.
 */
static int
cage_run (struct confine_program const *p,
          pid_t                         waiter,
          char *const                  *argv)
{
	/* The kernel kills the program if the process that waits for the
	 * program ends first. A program can end this setting (see main()),
	 * so the process that waits also kills the program itself. */
	if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != waiter)
		return cage_fail(CAGE_REFUSED, "the parent process", "ended");
	int const status = cage_confine(p);
	if (status)
		return status;
	execv(argv[0], argv);
	return cage_fail(CAGE_NO_EXEC, argv[0], strerror(errno));
}

/* Waits until the program, the process @p child, has ended, and ends in
 * the same way. Returns the exit status of the program. If a signal
 * killed the program, the function kills the own process with that
 * signal, so that the parent of askai-cage reads what it would read from
 * the program itself. @p ends are the signals that cage_end() handles.
 */
static int
cage_wait (pid_t           child,
           sigset_t const *ends)
{
	siginfo_t info;
	/* WNOWAIT: the program that has ended stays as it is, so that its
	 * number does not go to another process while cage_end() can run. */
	while (waitid(P_PID, (id_t)child, &info, WEXITED | WNOWAIT)) {
		if (errno == EINTR)
			continue;
		int const e = errno;
		(void)kill(child, SIGKILL);
		return cage_fail(CAGE_REFUSED, "the wait for the program", strerror(e));
	}
	/* cage_end() does not run from here on. The second wait removes the
	 * program that has ended. If the parent of askai-cage has set
	 * PR_SET_CHILD_SUBREAPER, the kernel would make that process the
	 * parent of the ended program, and that process does not wait for a
	 * process that it did not start. The second wait has a siginfo_t of
	 * its own, because a wait that fails clears it. */
	siginfo_t removed;
	(void)sigprocmask(SIG_BLOCK, ends, nullptr);
	(void)waitid(P_PID, (id_t)child, &removed, WEXITED);
	if (info.si_code == CLD_EXITED)
		return info.si_status;
	/* The default action of every signal that kills a process ends the
	 * process. signal() fails for SIGKILL, whose action is always the
	 * default. The process must not write a core file for a signal of
	 * the program. */
	sigset_t one;
	(void)sigemptyset(&one);
	(void)sigaddset(&one, info.si_status);
	(void)signal(info.si_status, SIG_DFL);
	(void)sigprocmask(SIG_UNBLOCK, &one, nullptr);
	(void)prctl(PR_SET_DUMPABLE, 0);
	(void)kill(getpid(), info.si_status);
	return CAGE_REFUSED;
}

int
main (int    argc,
      char **argv)
{
	pid_t const first = getppid();
	char const *reads[CONFINE_READS];
	struct cage c = { .program = { .reads = reads } };
	if (argc == 2 && !strcmp(argv[1], "--check")) {
		c.program.cpu = 10;
		c.program.memory = UINT64_C(1) << 30;
		/* The filter refuses the call that reads the version afterwards. */
		int const abi = confine_abi();
		int const status = cage_confine(&c.program);
		return status ? status
		     : dprintf(1, "Landlock ABI %d, seccomp\n", abi) < 0
		     ? cage_fail(CAGE_REFUSED, "standard output", strerror(errno)) : 0;
	}
	int at = 1;
	static_assert(CONFINE_READS == 32, "the reason says");
	for (; at < argc && strcmp(argv[at], "--"); ++at) {
		int const e = cage_word(&c, reads, argv[at]);
		if (e)
			return cage_fail(CAGE_REFUSED, argv[at], e == E2BIG
			                 ? "more than 32 paths" : "not a word of askai-cage");
	}
	if (!c.program.cpu || !c.program.memory || at + 1 >= argc || *argv[at + 1] != '/')
		return cage_fail(CAGE_REFUSED, "usage", "askai-cage cpu=SECONDS memory=MIB "
		                 "[threads=N] [parent=PID] [PATH]... -- PROGRAM [ARGUMENT]..., "
		                 "with PROGRAM an absolute path");
	/* This process stays as the parent of the program and waits for it.
	 * When the thread that started askai-cage ends, the kernel sends
	 * SIGTERM to this process, and cage_end() kills the program, so the
	 * program does not run on after askai. The same setting in the
	 * program alone would not do that: the setting is a property of a
	 * thread, and a program that executes a file from another thread
	 * continues without it. This process executes nothing.
	 *
	 * The signals of cage_end() are blocked until cage_child is set. If
	 * the parent ended before the setting, the parent of this process is
	 * now another process, and not the process of parent=PID. Without
	 * that word, the comparison is with the parent at the start of
	 * main(), which is already the other process if the parent ended
	 * before main(). */
	struct cage_signals signals;
	int const e = cage_signals_init(&signals);
	if (e || prctl(PR_SET_PDEATHSIG, SIGTERM))
		return cage_fail(CAGE_REFUSED, "the signals", strerror(e ? e : errno));
	if (getppid() != (c.parent ? (pid_t)c.parent : first))
		return cage_fail(CAGE_REFUSED, "the parent process", "ended");
	/* The program gets the standard input, output and error only. */
	if (chdir("/") || close_range(3, ~0U, 0))
		return cage_fail(CAGE_REFUSED, "the directory and the descriptors",
		                 strerror(errno));
	pid_t const waiter = getpid();
	pid_t const child = fork();
	if (child < 0)
		return cage_fail(CAGE_REFUSED, "the process of the program", strerror(errno));
	if (!child) {
		/* The program starts with the signals as askai-cage found them. */
		int const restored = cage_signals_restore(&signals);
		return restored ? cage_fail(CAGE_REFUSED, "the signals of the program",
		                            strerror(restored))
		                : cage_run(&c.program, waiter, argv + at + 1);
	}
	cage_child = child;
	if (sigprocmask(SIG_UNBLOCK, &signals.ends, nullptr)) {
		int const unblock = errno;
		(void)kill(child, SIGKILL);
		return cage_fail(CAGE_REFUSED, "the signals", strerror(unblock));
	}
	return cage_wait(child, &signals.ends);
}
