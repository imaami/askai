/** @file script.h
 *
 * The tools python and lean. The argument code of a call is a text. The
 * tool python runs the text as a program in a Python 3 interpreter. The
 * tool lean runs Lean 4, which checks the text as a Lean file. The result
 * of the call is the output of the interpreter.
 *
 * askai-cage (src/cage.c) is a child process on the client loop of the
 * call. It starts the interpreter in a cage, with the text as the
 * standard input, and waits for it. The interpreter can read only /usr,
 * the directories of its own installation and the directories of
 * --lean-path. It cannot write a file, use the network, start a process
 * or signal another process. The kernel stops it at its limits of
 * processor time and memory, and askai kills askai-cage and the
 * interpreter at the deadline of the call. Each call starts a new
 * interpreter.
 */
#ifndef ASKAI_SRC_SCRIPT_H_
#define ASKAI_SRC_SCRIPT_H_

#include <stdatomic.h>
#include <stdint.h>

#include "cstr_view.h"

struct config;
struct plugin;

/** The tools, as indexes of the scripts of a configuration. */
enum script_tool : unsigned {
	SCRIPT_PYTHON,
	SCRIPT_LEAN,
	SCRIPT_TOOLS
};

/** A tool in the configuration (src/config.h). script_check() sets the
 *  members after program, and script_config_fini() frees them.
 */
struct script_config {
	char const  *program;  /**< the path of the interpreter: the value of
	                            --python or --lean, or nullptr without the
	                            option */
	char       **reads;    /**< the paths that the interpreter may read
	                            besides /usr, without symbolic links, as
	                            the path words of askai-cage and a nullptr,
	                            if the tool is on; else nullptr */
	char       **envp;     /**< the environment of the interpreter, in the
	                            block of reads */
	char        *check;    /**< the line that the interpreter wrote about
	                            its version, if the tool is on; the reason
	                            why the tool is off, if the option is set;
	                            else nullptr */
};

/** The service of the tools, for all client loops. */
struct script {
	struct config const *cfg;
	/** The number of interpreters of all loops whose calls have not
	 *  ended; widened over the padding. */
	_Atomic uint64_t     running;
};

/** Initializes the service @p dest for the configuration @p cfg, with no
 *  interpreter running.
 */
extern void
script_init (struct script       *dest,
             struct config const *cfg);

/**
 * Checks the tools whose options --python and --lean are set in @p cfg.
 *
 * The interpreter of a tool may read /usr, the directory two levels above
 * its program (script_prefix()), and for lean the directories of
 * cfg->lean_path. The function resolves the symbolic links of each
 * directory once, checks the resolved path and stores that path for
 * askai-cage, without a directory that does not exist. A program must not
 * read a path that is not absolute, the root directory, a directory that
 * is or contains the home directory of askai's user, or /proc, /sys, /dev,
 * /run or a path in one of them. The home directory is the value of HOME
 * and the directory of the user in the password file. For such a path,
 * and if neither states a home directory, the function returns EINVAL
 * and stores the complaint, a new string that the caller frees, in
 * @p *why.
 *
 * The function then stores the path of askai-cage, the helper program in
 * the directory of the executable of askai, in cfg->cage_helper, and the
 * word parent=PID of askai's process in cfg->cage_parent, and runs
 * askai-cage --check. cfg->cage_check is then the line of the
 * confinement, or the reason why no tool is on. With a confinement, the
 * function runs each interpreter in the cage once, with arguments that
 * make the interpreter write its version. A tool is on if its interpreter
 * exits with status 0 after a line. The function sets the members of the
 * struct script_config of each tool as the comments of that struct
 * describe. Returns 0, EINVAL or ENOMEM.
 */
extern int
script_check (struct config *cfg,
              char         **why);

/** Returns the directory two levels above the file @p program, an absolute
 *  path, as a view of the start of @p program: /opt/lean for
 *  /opt/lean/bin/lean. The view is empty if the file is in the root
 *  directory or in a directory of the root directory.
 */
extern struct cstr_view
script_prefix (char const *program);

/** Frees what script_check() stored in @p sc. */
extern void
script_config_fini (struct script_config *sc);

/** Logs what the tools of @p cfg that are on run: the helper and the
 *  confinement under "caged tools:", the program and the version of each
 *  interpreter under "python tool:" and "lean tool:", and the directories
 *  that each interpreter can read under "python can read:" and "lean can
 *  read:". Logs nothing if no tool is on.
 */
extern void
script_report (struct config const *cfg);

/** The plugins of the tools python and lean, built into askai
 *  (src/plugin.h). The service of both is the struct script.
 */
extern struct plugin const script_python_plugin;
extern struct plugin const script_lean_plugin;

#endif /* ASKAI_SRC_SCRIPT_H_ */
