/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Where the running program lives: its arguments, its executable, and the
 * source tree holding the data files the code reads at run time (prompts,
 * tool schemas, rules, launch scripts).
 */

#ifndef SP_APP_H
#define SP_APP_H

#include <common/sp_core.h>
#include <common/sp_str.h>

/**
 * @brief Marks the main() that ends a program's own source file.
 *
 * That file is also in its component's library, where a test reaches the
 * program's functions: weak, its main() gives way to the test's own.
 */

#define SP_PROGRAM __attribute__((weak))

/**
 * @brief Records the program's arguments; every main() calls it after sp_init().
 *
 * @param argc  Argument count of main().
 * @param argv  Argument vector of main().
 */

void sp_app_init(int argc, char **argv);

/**
 * @brief One subcommand of a program that groups several.
 */

struct sp_command {
	/** @brief What follows the program's name on the command line. */
	const char *name;

	/** @brief The subcommand's body, called as a program's entry. */
	int (*entry)(int argc, char **argv);

	/** @brief One line for the program's list of subcommands. */
	const char *summary;

	/**
	 * @brief Whether entry parses the subcommand itself: it then sees
	 * argv[1] = name, else argv[0] = "program name".
	 */
	bool whole;
};

/**
 * @brief Lists a program's subcommands, with a usage line first.
 *
 * @param out       Where to write.
 * @param prog      The program's name.
 * @param commands  The subcommands, ended by one with a NULL name.
 */

void sp_app_list_commands(FILE *out, const char *prog, const struct sp_command *commands);

/**
 * @brief Runs the subcommand argv[1] names as main() runs a program's entry.
 *
 * Starts the support library, records the arguments, and returns the
 * subcommand's status. With no subcommand, -h or --help, lists them.
 *
 * @param argc      Argument count of main().
 * @param argv      Argument vector of main().
 * @param commands  The subcommands, ended by one with a NULL name.
 * @return The exit status for main(); 2 for a missing or unknown subcommand.
 */

int sp_app_run_commands(int argc, char **argv, const struct sp_command *commands);

/**
 * @brief Answers -h and --help for an entry that reads its arguments itself.
 *
 * An entry calls it first, before anything with a side effect. When an
 * argument before "--" is -h or --help, prints "usage: <program> <usage>" on
 * the standard output.
 *
 * @param argc   Argument count of the entry.
 * @param argv   Argument vector of the entry, its name first.
 * @param usage  The arguments after the program's name; a blank line then
 *               starts what the program does.
 * @return true when the help was printed: the entry then returns 0.
 */

bool sp_app_help(int argc, char **argv, const char *usage);

/**
 * @brief The arguments the program was started with, argv[0] included.
 *
 * @return The arguments; an empty vector before sp_app_init().
 */

const Strv *sp_app_argv(void);

/**
 * @brief The name the program was started as, without its directory.
 *
 * @return The base name of argv[0]; "spear" before sp_app_init().
 */

const char *sp_app_prog(void);

/**
 * @brief Absolute path of the running executable.
 *
 * @return The target of /proc/self/exe; argv[0] when it cannot be read.
 */

const char *sp_app_exe(void);

/**
 * @brief Directory holding the harness executables.
 *
 * @return SPEAR_BIN_DIR when set and not empty, else the directory of the
 *         running executable.
 */

const char *sp_app_bin_dir(void);

/**
 * @brief Path of another harness executable, to start it as a child.
 *
 * @param name  Executable name, e.g. "spear-chat corpus index-dir".
 * @return name under sp_app_bin_dir(); whether it exists is not checked.
 */

char *sp_app_program(const char *name);

/**
 * @brief Root of the tree holding client/, server/ and scripts/.
 *
 * @return SPEAR_ROOT when set and not empty, else the tree the program was
 *         built from.
 */

const char *sp_app_root(void);

/**
 * @brief The client directory: the tracked content the programs ship with.
 *
 * Rules, skills, schemas and benches are read here; nothing is written here
 * and no machine setting is read from here: see sp_app_config_dir() and
 * sp_app_state_dir().
 *
 * @return SPEAR_APP_DIR when set and not empty, else client/ under
 *         sp_app_root().
 */

const char *sp_app_dir(void);

/**
 * @brief Path of a data file that sits beside the client sources.
 *
 * @param relative  Path relative to the client directory, e.g.
 *                  "agent/tool_schemas.json".
 * @return The absolute path; whether it exists is not checked.
 */

char *sp_app_file(const char *relative);

/**
 * @brief Where this machine's configuration lives: local.conf, the corpus
 *        registry and the active-*.conf choices.
 *
 * @return SPEAR_CONFIG_DIR when set and not empty, else
 *         $XDG_CONFIG_HOME/spear, else ~/.config/spear; not created.
 */

const char *sp_app_config_dir(void);

/**
 * @brief Where everything a session accumulates lives: history, audit trail,
 *        knowledge and the retrieval index.
 *
 * @return SPEAR_STATE_DIR when set and not empty, else
 *         $XDG_STATE_HOME/spear, else ~/.local/state/spear; not created.
 */

const char *sp_app_state_dir(void);

/**
 * @brief Path of a file in the configuration directory.
 *
 * @param name  File name, e.g. "projects.json".
 * @return The absolute path; whether it exists is not checked.
 */

char *sp_app_config_file(const char *name);

/**
 * @brief The server directory.
 *
 * @return SPEAR_SERVER_DIR when set and not empty, else server/ under
 *         sp_app_root().
 */

const char *sp_app_server_dir(void);

#endif
