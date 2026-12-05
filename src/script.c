/** @file script.c
 *
 * The tools python and lean (src/script.h).
 */
#define _GNU_SOURCE /* memrchr(), mempcpy() */
#include <errno.h>
#include <inttypes.h>
#include <libgen.h>
#include <pwd.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <json-c/json.h>

#include "buf.h"
#include "child.h"
#include "config.h"
#include "confine.h"
#include "cstr_view.h"
#include "jb.h"
#include "log.h"
#include "loop.h"
#include "mcp.h"
#include "plugin.h"
#include "schema.h"
#include "script.h"
#include "tool.h"
#include "util.h"

enum {
	SCRIPT_CODE   = 1 << 20,    /* the bytes of the argument code at most */
	SCRIPT_OUTPUT = 256 << 10,  /* the bytes of the output of a call at most */
	SCRIPT_MAX    = 4,          /* the interpreters that run at a time at
	                               most */
	SCRIPT_CHECK  = 1 << 10,    /* the bytes of the output that
	                               script_check() reads */
	SCRIPT_ARGV   = 64,         /* the words of a command line of askai-cage
	                               at most, with the nullptr: room for
	                               CONFINE_READS paths */
	SCRIPT_NOTE   = 128,        /* the bytes of the note after the output of
	                               a call at most */

	/* The limits of a call of each tool: seconds to its deadline, seconds
	 * of processor time, MiB of address space, and for lean the threads
	 * that work on a file, the KiB of the stack of each thread, and all
	 * threads of the process. The address space is the limit of the
	 * memory of the interpreter. The compiled modules that Lean maps and
	 * the stacks of the threads of Lean count toward the address space.
	 * The default stack of Lean is 1 GiB: with that, Lean with Mathlib
	 * would use 16 GiB of address space before it checks anything. */
	SCRIPT_PYTHON_TIME   = 120,
	SCRIPT_PYTHON_CPU    = 60,
	SCRIPT_PYTHON_MEMORY = 4 << 10,
	SCRIPT_LEAN_TIME     = 300,
	SCRIPT_LEAN_CPU      = 1200,
	SCRIPT_LEAN_MEMORY   = 16 << 10,
	SCRIPT_LEAN_THREADS  = 4,
	SCRIPT_LEAN_STACK    = 256 << 10,
	SCRIPT_LEAN_TASKS    = 32,
};

/* The differences between the tools. Each array of words ends with a
 * nullptr.
 */
struct script_kind {
	char const       *name;
	char const       *limits[4];  /* the limits, as words of askai-cage */
	char const       *args[4];    /* the arguments of the interpreter in a
	                                 call */
	char const       *probe[5];   /* the arguments of the interpreter in
	                                 script_check() */
	char const       *env[6];     /* the environment of the interpreter */
	struct cstr_view  no_output;  /* the note of a call that succeeds
	                                 without output */
	uint64_t          timeout;    /* ns from the start of a call to its
	                                 deadline */
	uint64_t          cpu;        /* the limit of processor time, in
	                                 seconds */
};

/* The words of script_kinds and the descriptions of the tools state the
 * limits as text. The enumerators are the same numbers, and static
 * assertions compare the two. */
static_assert(SCRIPT_PYTHON_CPU == 60 && SCRIPT_PYTHON_MEMORY == 4096 && SCRIPT_LEAN_CPU == 1200 &&
              SCRIPT_LEAN_MEMORY == 16384 && SCRIPT_LEAN_THREADS == 4 &&
              SCRIPT_LEAN_STACK == 262144 && SCRIPT_LEAN_TASKS == 32,
              "the words of script_kinds say");

static struct script_kind const script_kinds[SCRIPT_TOOLS] = {
	[SCRIPT_PYTHON] = {
		.name    = "python",
		.limits  = { "cpu=60", "memory=4096" },
		.args    = { "-IBu", "-" },
		.probe   = { "-IB", "-c", "import sys; print('Python', sys.version.split()[0])" },
		/* A linear algebra library would start a thread for each
		 * processor, which the cage refuses. */
		.env     = { "LANG=C.UTF-8", "HOME=/nonexistent", "OPENBLAS_NUM_THREADS=1",
		             "OMP_NUM_THREADS=1", "MKL_NUM_THREADS=1" },
		.no_output = CSTR_VIEW_INIT("No output."),
		.timeout = SCRIPT_PYTHON_TIME * NS,
		.cpu     = SCRIPT_PYTHON_CPU,
	},
	[SCRIPT_LEAN] = {
		.name    = "lean",
		.limits  = { "cpu=1200", "memory=16384", "threads=32" },
		.args    = { "--stdin", "-j4", "--tstack=262144" },
		.probe   = { "--version" },
		.env     = { "LANG=C.UTF-8", "HOME=/nonexistent" },
		.no_output = CSTR_VIEW_INIT("No errors."),
		.timeout = SCRIPT_LEAN_TIME * NS,
		.cpu     = SCRIPT_LEAN_CPU,
	},
};

/* A call of a tool. */
struct script_call {
	struct child  *child;   /* the interpreter, or nullptr before the spawn */
	struct script *script;  /* the service, whose count of running
	                           interpreters contains the call */
	uint64_t       tool;    /* enum script_tool, widened over the padding */
};

void
script_init (struct script       *dest,
             struct config const *cfg)
{
	dest->cfg = cfg;
	atomic_init(&dest->running, 0);
}

void
script_config_fini (struct script_config *sc)
{
	free(sc->reads);
	sc->reads = nullptr;
	sc->envp = nullptr;
	free(sc->check);
	sc->check = nullptr;
}

/* Runs the command line @p argv of askai-cage with the environment
 * @p envp, and stores a new string in @p *line: the first line that the
 * program wrote if it exited with status 0, and else the reason why the
 * run failed. @p name is the name of the program in such a reason. Sets
 * @p *ok to whether the program exited with status 0 after a line.
 * Returns 0 or ENOMEM.
 */
static int
script_probe (char const *const *argv,
              char *const       *envp,
              char const        *name,
              char             **line,
              bool              *ok)
{
	enum : uint64_t { TIME = 30 * NS };
	struct child_cmd const cmd = child_cmd(
		.file     = argv[0],
		.argv     = argv,
		.envp     = envp,
		.max      = SCRIPT_CHECK,
		.deadline = loop_clock() + TIME,
		.flags    = { CHILD_CMD_STDERR }
	);
	struct buf out = buf();
	struct child_end end = child_end();
	int e = child_capture(&cmd, child_fds(), &out, &end);
	struct cstr_view rest = cstr_view_span(buf_peek(&out));
	struct cstr_view first = rest;
	(void)cstr_view_cut(&rest, '\n', &first);
	*ok = !e && !end.status && first.len;
	char why[SCRIPT_NOTE];
	/* The first line of the output is a better reason than the exit
	 * status: askai-cage writes a line if it cannot execute the program. */
	e = *ok || (first.len && (!e || e == EFBIG))
	    ? config_aprintf(line, "%.*s", (int)first.len, first.data)
	    : e == ENOENT ? config_aprintf(line, "no askai-cage beside askai")
	    : e && !end.code && !flag_any(end.flags, CHILD_LATE)
	    ? config_aprintf(line, "cannot run %s: %s", name, strerror(e))
	    : end.code == CLD_EXITED && !end.status && !flag_any(end.flags, CHILD_LATE)
	    ? config_aprintf(line, "%s wrote nothing", name)
	    : config_aprintf(line, "%s", child_end_why(&end, name, TIME, SCRIPT_CHECK, why,
	                                             sizeof why).data);
	buf_fini(&out);
	return e;
}

/* The home directories of the user of askai, each a new string with its
 * symbolic links resolved: the value of HOME, and the directory of the
 * user in the password file, which HOME can differ from. A member is
 * nullptr if HOME is not set or not absolute, if the password file
 * contains no entry for the user, or if the directory does not exist.
 */
struct script_homes {
	char     *env;
	char     *user;
	uint64_t  named;  /* the number of absolute paths that HOME and the
	                     password file state, whether the directories
	                     exist or not; widened over the padding */
};

/* Returns the home directories of the user of askai. Stores 0 in @p *e,
 * or ENOMEM, or the error number of getpwuid_r() or of realpath() for a
 * directory that exists: a path cannot be compared with a home directory
 * that is not known.
 */
static struct script_homes
script_homes (int *e)
{
	char buf[4096];
	struct passwd pw;
	struct passwd *user = nullptr;
	*e = getpwuid_r(geteuid(), &pw, buf, sizeof buf, &user);
	char const *const dirs[] = { getenv("HOME"), user ? user->pw_dir : nullptr };
	struct script_homes homes = {};
	char **const real[] = { &homes.env, &homes.user };
	for (size_t i = 0; i < array_size(dirs) && !*e; ++i) {
		if (!dirs[i] || *dirs[i] != '/')
			continue;
		++homes.named;
		*real[i] = realpath(dirs[i], nullptr);
		/* A directory that does not exist contains nothing. After
		 * another error the directory is not known. */
		if (!*real[i] && errno != ENOENT && errno != ENOTDIR)
			*e = errno;
	}
	return homes;
}

static void
script_homes_fini (struct script_homes *homes)
{
	free(homes->env);
	homes->env = nullptr;
	free(homes->user);
	homes->user = nullptr;
}

/* Returns true if @p path is the directory @p dir or a path in it. Both
 * are absolute paths without symbolic links. @p dir is not the root
 * directory, and @p path can be nullptr.
 */
static bool
script_in (struct cstr_view dir,
           char const      *path)
{
	return path && !strncmp(path, dir.data, dir.len) &&
	       (!path[dir.len] || path[dir.len] == '/');
}

/* Returns the reason why a program in askai-cage must not read the
 * directory or file @p real, an absolute path without symbolic links, or
 * nullptr if the program may read it. The reason is a predicate, such as
 * "is the root directory", for a message whose subject is the path.
 */
static char const *
script_path_problem (char const                *real,
                     struct script_homes const *homes)
{
	/* The directories of the running system. A program that reads /proc
	 * can read the command lines and the environments of the processes
	 * of the user, and the programs that run store their own files in
	 * the other directories. */
	static struct cstr_view const live[] = {
		CSTR_VIEW_INIT("/proc"), CSTR_VIEW_INIT("/sys"), CSTR_VIEW_INIT("/dev"),
		CSTR_VIEW_INIT("/run"),
	};
	if (!real[1])
		return "is the root directory";
	for (size_t i = 0; i < array_size(live); ++i)
		if (script_in(live[i], real))
			return "is /proc, /sys, /dev or /run, or in one of them";
	struct cstr_view const dir = cstr_view(real);
	return script_in(dir, homes->env) || script_in(dir, homes->user)
	       ? "contains the home directory" : nullptr;
}

struct cstr_view
script_prefix (char const *program)
{
	struct cstr_view prefix = cstr_view(program);
	for (unsigned i = 0; i < 2; ++i) {
		char const *slash = memrchr(prefix.data, '/', prefix.len);
		prefix.len = slash ? (size_t)(slash - prefix.data) : 0;
		/* "//" is one separator. */
		while (prefix.len && prefix.data[prefix.len - 1] == '/')
			--prefix.len;
	}
	return prefix;
}

/* Resolves the symbolic links of the directory @p dir and stores the
 * result, a new string, in @p *real: nullptr if the directory does not
 * exist. Stores in @p *problem the reason why a program in askai-cage
 * must not read the directory (script_path_problem()), or nullptr. The
 * reason is about the resolved path, which is also the path that the
 * caller stores for askai-cage, so no link can change between the check
 * and the use. Returns 0 or ENOMEM.
 */
static int
script_resolve (struct cstr_view           dir,
                struct script_homes const *homes,
                char                     **real,
                char const               **problem)
{
	*real = nullptr;
	*problem = *dir.data == '/' ? nullptr : "is not an absolute path";
	if (*problem)
		return 0;
	char *copy = strndup(dir.data, dir.len);
	if (!copy)
		return ENOMEM;
	*real = realpath(copy, nullptr);
	int const e = !*real && errno == ENOMEM ? ENOMEM : 0;
	free(copy);
	if (*real)
		*problem = script_path_problem(*real, homes);
	return e;
}

/* Allocates one block for the reads and the envp of @p sc, a tool of the
 * kind @p kind, and sets both. The reads are the prefix of the interpreter
 * (script_prefix()) unless the prefix is /usr, and the directories of
 * @p path, the value of --lean-path or nullptr. Each is stored with its
 * symbolic links resolved (script_resolve()), and a path that does not
 * exist is left out. With @p path, the environment contains LEAN_PATH.
 * Returns 0, ENOMEM, E2BIG for more than CONFINE_READS paths, or EINVAL
 * for a path that a program must not read: @p *why is then a new string,
 * the complaint about the path.
 */
static int
script_config_set (struct script_config      *sc,
                   struct script_kind const  *kind,
                   char const                *path,
                   struct script_homes const *homes,
                   char                     **why)
{
	static char const key[] = "LEAN_PATH=";
	char *real[CONFINE_READS] = {};
	size_t n_reads = 0;
	size_t bytes = path ? sizeof key + strlen(path) : 0;
	int e = 0;
	/* The candidates are the prefix and then each directory of the path. */
	struct cstr_view rest = cstr_view(path);
	struct cstr_view dir = script_prefix(sc->program);
	for (bool prefix = true, more = true; more && !e; prefix = false) {
		if (dir.len && !cstr_view_equal(dir, CSTR_VIEW("/usr"))) {
			char *resolved;
			char const *problem;
			e = script_resolve(dir, homes, &resolved, &problem);
			if (problem)
				e = (prefix ? config_aprintf(why, "--%s: the directory above the "
				                             "directory of PROGRAM %s: %s", kind->name,
				                             problem, sc->program)
				            : config_aprintf(why, "--lean-path: a directory %s: %.*s",
				                             problem, (int)dir.len, dir.data))
				    ? ENOMEM : EINVAL;
			else if (resolved && n_reads == CONFINE_READS)
				e = E2BIG;
			if (resolved && !e) {
				bytes += strlen(resolved) + 1;
				real[n_reads++] = resolved;
			} else {
				free(resolved);
			}
		}
		more = rest.len;
		if (more && !cstr_view_cut(&rest, ':', &dir)) {
			dir = rest;
			rest.len = 0;
		}
	}
	size_t n_env = 0;
	while (kind->env[n_env])
		++n_env;
	size_t const pointers = n_reads + 1 + n_env + 2;
	char **block = e ? nullptr : malloc(pointers * sizeof *block + bytes);
	if (!e && !block)
		e = ENOMEM;
	char *byte = e ? nullptr : (char *)(block + pointers);
	char **word = block;
	for (size_t i = 0; i < n_reads; ++i) {
		if (!e) {
			*word++ = byte;
			byte = stpcpy(byte, real[i]) + 1;
		}
		free(real[i]);
	}
	if (e)
		return e;
	*word++ = nullptr;
	sc->reads = block;
	sc->envp = word;
	for (size_t i = 0; i < n_env; ++i)
		*word++ = (char *)kind->env[i];
	if (path) {
		*word++ = byte;
		byte = stpcpy(stpcpy(byte, key), path) + 1;
	}
	*word = nullptr;
	return 0;
}

/* Writes the command line of askai-cage for the tool @p tool of @p cfg,
 * with the arguments @p args of the interpreter, to the SCRIPT_ARGV
 * pointers at @p argv. Returns 0, or E2BIG if the words do not fit.
 */
static int
script_argv (struct config const *cfg,
             enum script_tool     tool,
             char const *const   *args,
             char const         **argv)
{
	struct script_config const *sc = &cfg->scripts[tool];
	char const *const helper[] = { cfg->cage_helper, cfg->cage_parent, nullptr };
	char const *const program[] = { "--", sc->program, nullptr };
	char const *const *const parts[] = {
		helper, script_kinds[tool].limits, (char const *const *)sc->reads, program, args
	};
	return child_argv(argv, SCRIPT_ARGV, parts, array_size(parts));
}

/* Sets the reads and the envp of each tool of @p cfg whose option is set
 * (script_config_set()). A tool with more than CONFINE_READS paths is
 * off, and its check is the reason. Returns 0, ENOMEM, or EINVAL with the
 * complaint, a new string, in @p *why: a program in askai-cage must not
 * read /usr or a path of a tool, or the home directory of the user is
 * not known: the entry of the user in the password file cannot be read,
 * a home directory cannot be resolved, or no such entry exists and HOME
 * is not an absolute path.
 */
static int
script_paths (struct config *cfg,
              char         **why)
{
	/* The first tool whose option is set. A complaint that applies to
	 * every tool is written with the option of this tool. */
	char const *asked = nullptr;
	for (enum script_tool t = SCRIPT_TOOLS; t-- > 0; )
		if (cfg->scripts[t].program)
			asked = script_kinds[t].name;
	int e;
	struct script_homes homes = script_homes(&e);
	if (e && e != ENOMEM)
		e = config_aprintf(why, "--%s: the home directory of askai's user cannot be "
		                   "determined: %s", asked, strerror(e)) ? ENOMEM : EINVAL;
	else if (!e && !homes.named)
		e = config_aprintf(why, "--%s: the home directory of askai's user is not known: "
		                   "the password file has no entry for the user, and HOME is "
		                   "not an absolute path", asked) ? ENOMEM : EINVAL;
	/* Every program in askai-cage can read /usr. */
	char *usr = e ? nullptr : realpath("/usr", nullptr);
	char const *problem = usr ? script_path_problem(usr, &homes) : nullptr;
	free(usr);
	if (problem)
		e = config_aprintf(why, "--%s: /usr %s, and a program in askai-cage can read "
		                   "/usr", asked, problem) ? ENOMEM : EINVAL;
	for (enum script_tool t = 0; t < SCRIPT_TOOLS && !e; ++t) {
		struct script_config *sc = &cfg->scripts[t];
		if (!sc->program)
			continue;
		e = script_config_set(sc, &script_kinds[t],
		                      t == SCRIPT_LEAN ? cfg->lean_path : nullptr, &homes, why);
		static_assert(CONFINE_READS == 32, "the reason says");
		if (e == E2BIG)
			e = config_aprintf(&sc->check, "more than 32 directories for askai-cage, "
			                   "with the directory above the directory of bin");
	}
	script_homes_fini(&homes);
	return e;
}

int
script_check (struct config *cfg,
              char         **why)
{
	bool asked = false;
	for (enum script_tool t = 0; t < SCRIPT_TOOLS; ++t)
		asked |= !!cfg->scripts[t].program;
	if (!asked)
		return 0;
	int e = script_paths(cfg, why);
	if (e)
		return e;
	char *exe = realpath("/proc/self/exe", nullptr);
	bool caged = false;
	e = exe ? config_aprintf(&cfg->cage_helper, "%s/askai-cage", dirname(exe))
	        : config_aprintf(&cfg->cage_check, "askai's executable is not found: %s",
	                         strerror(errno));
	if (!e)
		e = config_aprintf(&cfg->cage_parent, "parent=%ld", (long)getpid());
	if (exe && !e) {
		char const *const argv[] = { cfg->cage_helper, "--check", nullptr };
		e = script_probe(argv, (char *[]){ nullptr }, "askai-cage", &cfg->cage_check,
		                 &caged);
	}
	free(exe);
	for (enum script_tool t = 0; t < SCRIPT_TOOLS && !e; ++t) {
		struct script_config *sc = &cfg->scripts[t];
		/* Without reads, the option is not set, or the check is already
		 * the reason why the tool is off. */
		if (!sc->reads)
			continue;
		char const *argv[SCRIPT_ARGV];
		bool ok = false;
		e = !caged ? config_aprintf(&sc->check, "%s", cfg->cage_check)
		  : script_argv(cfg, t, script_kinds[t].probe, argv)
		  ? config_aprintf(&sc->check, "too many words for askai-cage")
		  : script_probe(argv, sc->envp, script_kinds[t].name, &sc->check, &ok);
		if (!ok) {
			free(sc->reads);
			sc->reads = nullptr;
			sc->envp = nullptr;
		}
	}
	return e;
}

void
script_report (struct config const *cfg)
{
	bool on = false;
	for (enum script_tool t = 0; t < SCRIPT_TOOLS; ++t)
		on |= !!cfg->scripts[t].reads;
	if (!on)
		return;
	LOG_ALL(LOG_INFO, "caged tools:");
	LOG_ALL(LOG_INFO, "  helper       %s", cfg->cage_helper);
	LOG_ALL(LOG_INFO, "  confinement  %s", cfg->cage_check);
	for (enum script_tool t = 0; t < SCRIPT_TOOLS; ++t) {
		struct script_config const *sc = &cfg->scripts[t];
		if (!sc->reads)
			continue;
		LOG_ALL(LOG_INFO, "%s tool:", script_kinds[t].name);
		LOG_ALL(LOG_INFO, "  program  %s", sc->program);
		LOG_ALL(LOG_INFO, "  version  %s", sc->check);
		LOG_ALL(LOG_INFO, "%s can read:", script_kinds[t].name);
		LOG_ALL(LOG_INFO, "  /usr");
		for (char **dir = sc->reads; *dir; ++dir)
			LOG_ALL(LOG_INFO, "  %s", *dir);
	}
}

/* Kills the interpreter of the call in @p slot if it still runs, frees the
 * call and sets the call's own word to nullptr.
 */
static void
script_drop (struct mcp_slot *slot)
{
	void **own = mcp_slot_own(slot);
	struct script_call *call = *own;
	*own = nullptr;
	child_destroy(&call->child);
	atomic_fetch_sub(&call->script->running, 1);
	free(call);
}

/* Starts a call of the tool @p tool in @p slot: runs the interpreter in
 * askai-cage with the argument code of @p args as its standard input, and
 * parks the call until the interpreter ends.
 */
static void
script_start (struct mcp_slot    *slot,
              struct json_object *args,
              enum script_tool    tool)
{
	struct script *script = mcp_slot_part(slot);
	struct script_kind const *kind = &script_kinds[tool];
	struct cstr_view const code = jb_view(jb_get(args, "code"));
	static_assert(SCRIPT_CODE == 1 << 20 && SCRIPT_MAX == 4, "the texts say");
	if (!code.len || code.len > SCRIPT_CODE) {
		mcp_slot_tell(slot, CSTR_VIEW("The code argument must be a text of 1 byte to "
		                              "1 MiB."), TOOL_FAILED);
		return;
	}
	if (atomic_fetch_add(&script->running, 1) >= SCRIPT_MAX) {
		atomic_fetch_sub(&script->running, 1);
		mcp_slot_tell(slot, CSTR_VIEW("4 calls of python and lean are running. Try "
		                              "again in a few seconds."), TOOL_FAILED);
		return;
	}
	struct script_call *call = malloc(sizeof *call);
	if (!call) {
		atomic_fetch_sub(&script->running, 1);
		mcp_slot_fail(slot, ENOMEM);
		return;
	}
	*call = (struct script_call){ .script = script, .tool = tool };
	*mcp_slot_own(slot) = call;
	char const *argv[SCRIPT_ARGV];
	int e = script_argv(script->cfg, tool, kind->args, argv);
	struct child_cmd const cmd = child_cmd(
		.file     = argv[0],
		.argv     = argv,
		.envp     = script->cfg->scripts[tool].envp,
		.in       = { (unsigned char *)code.data, code.len },
		.max      = SCRIPT_OUTPUT,
		.deadline = mcp_slot_loop(slot)->now + kind->timeout,
		.flags    = { CHILD_CMD_STDERR }
	);
	if (!e)
		call->child = mcp_slot_spawn(slot, &cmd, &e);
	if (e == ENOMEM) {
		mcp_slot_fail(slot, e);
	} else if (e) {
		struct tool_scratch *scratch = mcp_slot_scratch(slot);
		mcp_slot_tell(slot, child_spawn_why(e, kind->name, scratch->text,
		                                    sizeof scratch->text), TOOL_FAILED);
	}
}

static void
script_python_start (struct mcp_slot    *slot,
                     struct json_object *args)
{
	script_start(slot, args, SCRIPT_PYTHON);
}

static void
script_lean_start (struct mcp_slot    *slot,
                   struct json_object *args)
{
	script_start(slot, args, SCRIPT_LEAN);
}

/* Ends the call in @p slot after its interpreter has ended. The result
 * of the call is the output of the interpreter. If the interpreter did
 * not exit with status 0, or wrote nothing, the function appends a note in
 * brackets that states the reason. The call fails unless the interpreter
 * exited with status 0.
 */
static void
script_step (struct mcp_slot *slot)
{
	struct script_call *call = *mcp_slot_own(slot);
	struct script_kind const *kind = &script_kinds[call->tool];
	struct child *c = call->child;
	struct span const out = buf_peek(&c->out);
	char buf[SCRIPT_NOTE];
	struct cstr_view note = child_end_why(&c->end, kind->name, kind->timeout, c->max, buf,
	                                      sizeof buf);
	bool failed = true;
	if (flag_get(c->end.flags, CHILD_CUT | CHILD_LATE) == CHILD_CUT) {
		static_assert(SCRIPT_OUTPUT == 256 << 10, "the note says");
		note = util_format_view(buf, sizeof buf, "%s wrote more than 256 KiB, and was "
		                        "stopped.", kind->name);
	} else if (!flag_any(c->end.flags, CHILD_LATE) && c->end.code != CLD_EXITED &&
	           c->end.status == SIGXCPU) {
		note = util_format_view(buf, sizeof buf, "%s used more than %" PRIu64 " s of "
		                        "processor time, and was stopped.", kind->name, kind->cpu);
	} else if (!child_status(c)) {
		note = out.len ? cstr_view(nullptr) : kind->no_output;
		failed = false;
	}
	struct cstr_view const p[] = {
		cstr_view_n((char const *)out.ptr, out.len),
		!out.len ? CSTR_VIEW("") : out.ptr[out.len - 1] == '\n' ? CSTR_VIEW("\n")
		                                                         : CSTR_VIEW("\n\n"),
		CSTR_VIEW("["),
		note,
		CSTR_VIEW("]"),
	};
	int e = 0;
	size_t taken;
	for (size_t i = 0; i < (note.data ? array_size(p) : 1) && !e; ++i)
		if (p[i].len)
			e = mcp_slot_write(slot, p[i], 0, &taken);
	script_drop(slot);
	if (e)
		mcp_slot_fail(slot, e);
	else
		mcp_slot_finish(slot, failed ? TOOL_FAILED : 0);
}

static struct json_object *
script_python_definition (void const *service)
{
	(void)service;
	static_assert(SCRIPT_PYTHON_TIME == 120 && SCRIPT_PYTHON_CPU == 60 &&
	              SCRIPT_PYTHON_MEMORY == 4 << 10 && SCRIPT_OUTPUT == 256 << 10,
	              "the description says");
	return jb_object(
		"name", json_object_new_string("python"),
		"title", json_object_new_string("Python program"),
		"description", json_object_new_string(
			"Run a Python 3 program on the server and return the text that "
			"the program prints. Use the tool to compute and to test a "
			"claim. Integers and fractions are exact and of any size. The "
			"program can import sympy, mpmath, numpy and scipy if the server "
			"has these modules. The program reads no input. The program "
			"cannot write files, use the network, or start processes or "
			"threads, and it can read only the files of the Python "
			"installation. The server stops the program after 2 minutes, "
			"after 60 seconds of processor time, or after 256 KiB of "
			"output. The program cannot use more than 4 GiB of memory. "
			"Each call starts a new interpreter, so no variable or "
			"definition remains from an earlier call."),
		"inputSchema", schema_object(
			jb_object(
				"code", schema_property("string",
					"The text of the program. Print each result: the "
					"result of the call is the standard output and the "
					"standard error of the program."),
				nullptr),
			&CSTR_VIEW("code"), 1),
		"annotations", jb_object(
			"readOnlyHint", json_object_new_boolean(1),
			"openWorldHint", json_object_new_boolean(0),
			nullptr),
		nullptr);
}

static struct json_object *
script_lean_definition (void const *service)
{
	(void)service;
	static_assert(SCRIPT_LEAN_TIME == 300 && SCRIPT_LEAN_CPU == 1200 &&
	              SCRIPT_LEAN_THREADS == 4 && SCRIPT_LEAN_MEMORY == 16 << 10,
	              "the description says");
	return jb_object(
		"name", json_object_new_string("lean"),
		"title", json_object_new_string("Lean 4 check"),
		"description", json_object_new_string(
			"Check a Lean 4 file on the server and return the messages of "
			"Lean: errors, warnings, and the output of commands such as "
			"#eval, #check and #print. Use the tool to verify a definition, "
			"a statement or a proof. The call succeeds if Lean reports no "
			"error. The file can import the modules that the server has, "
			"such as Mathlib with `import Mathlib` if Mathlib is installed. "
			"The programs of the file, such as those of #eval, cannot write "
			"files, use the network or start processes, and they can read "
			"only the files of the Lean installation and of the modules. "
			"The server stops Lean after 5 minutes, or after 20 minutes of "
			"processor time on 4 threads. Lean cannot use more than 16 GiB "
			"of memory, and the modules that the file imports count toward "
			"the 16 GiB. Each call checks one file, so the file must "
			"contain or import every definition that the file uses."),
		"inputSchema", schema_object(
			jb_object(
				"code", schema_property("string",
					"The text of the Lean file."),
				nullptr),
			&CSTR_VIEW("code"), 1),
		"annotations", jb_object(
			"readOnlyHint", json_object_new_boolean(1),
			"openWorldHint", json_object_new_boolean(0),
			nullptr),
		nullptr);
}

struct plugin const script_python_plugin = {
	.tools = {{
		.definition = script_python_definition,
		.start = script_python_start,
		.step = script_step,
		.drop = script_drop,
		.flags = TOOL_LENT | TOOL_DETACH
	}}
};

struct plugin const script_lean_plugin = {
	.tools = {{
		.definition = script_lean_definition,
		.start = script_lean_start,
		.step = script_step,
		.drop = script_drop,
		.flags = TOOL_LENT | TOOL_DETACH
	}}
};
