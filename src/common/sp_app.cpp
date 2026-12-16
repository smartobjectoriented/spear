/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Program arguments, executable location and the tree of run-time data files. */

#include <common/sp_app.h>
#include <common/sp_fs.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef SPEAR_SOURCE_DIR
#define SPEAR_SOURCE_DIR "."
#endif

static Strv *app_argv;

/**
 * @brief Reads an environment variable that counts only when it is not empty.
 *
 * @param name  Variable name.
 * @return Its value; NULL when unset or empty.
 */

static const char *env_nonempty(const char *name)
{
	const char *value = getenv(name);

	return value && value[0] ? value : NULL;
}

/**
 * @brief Directory part of a path.
 *
 * @param path  Path to cut.
 * @return Everything before the last slash; "." when there is none.
 */

static char *dir_of(const char *path)
{
	const char *slash = strrchr(path, '/');

	if (!slash)
		return sp_strdup(".");

	return slash == path ? sp_strdup("/") : sp_strndup(path, (size_t)(slash - path));
}

/**
 * @brief Records the program's arguments; every main() calls it after sp_init().
 *
 * @param argc  Argument count of main().
 * @param argv  Argument vector of main().
 */

void sp_app_init(int argc, char **argv)
{
	app_argv = Strv::from_argv(argc, argv);
}

/**
 * @brief Lists a program's subcommands.
 *
 * @param out       Where to write.
 * @param prog      The program's name.
 * @param commands  The subcommands, ended by one with a NULL name.
 */

void sp_app_list_commands(FILE *out, const char *prog, const struct sp_command *commands)
{
	fprintf(out, "usage: %s <command> [arguments]\n\ncommands:\n", prog);

	for (const struct sp_command *command = commands; command->name; command++)
		fprintf(out, "  %-22s %s\n", command->name, command->summary);

	fprintf(out, "\n'%s <command> --help' describes one command.\n", prog);
}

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

int sp_app_run_commands(int argc, char **argv, const struct sp_command *commands)
{
	const struct sp_command *command;
	const char *prog;
	char **args;

	sp_init();
	sp_app_init(argc, argv);
	prog = sp_app_prog();

	if (argc < 2) {
		sp_app_list_commands(stderr, prog, commands);

		return 2;
	}

	if (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) {
		sp_app_list_commands(stdout, prog, commands);

		return 0;
	}

	for (command = commands; command->name && strcmp(command->name, argv[1]); command++)
		;

	if (!command->name) {
		fprintf(stderr, "%s: unknown command '%s'\n\n", prog, argv[1]);
		sp_app_list_commands(stderr, prog, commands);

		return 2;
	}

	/*
	 * The subcommand sees itself as a program: its name in messages and
	 * usage is "program command", and sp_app_argv() holds its own arguments.
	 */

	args = SP_NEW_N(char *, argc + 1);
	memcpy(args, argv, (argc + 1) * sizeof(*args));

	if (command->whole) {
		args[0] = (char *)prog;
	} else {
		args++;
		argc--;
		args[0] = sp_fmt("%s %s", prog, command->name);
	}

	sp_app_init(argc, args);

	return command->entry(argc, args);
}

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

bool sp_app_help(int argc, char **argv, const char *usage)
{
	int i;

	for (i = 1; i < argc && strcmp(argv[i], "--"); i++) {
		if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
			/* Without arguments, usage starts with the blank line's first \n. */

			printf("usage: %s%s%s\n", sp_app_prog(), usage[0] == '\n' ? "\n" : " ", usage);

			return true;
		}
	}

	return false;
}

/**
 * @brief The arguments the program was started with, argv[0] included.
 *
 * @return The arguments; an empty vector before sp_app_init().
 */

const Strv *sp_app_argv(void)
{
	if (!app_argv)
		app_argv = Strv::create();

	return app_argv;
}

/**
 * @brief The name the program was started as, without its directory.
 *
 * @return The base name of argv[0]; "spear" before sp_app_init().
 */

const char *sp_app_prog(void)
{
	const char *arg0 = Strv::at(sp_app_argv(), 0);
	const char *slash;

	if (!arg0)
		return "spear";

	slash = strrchr(arg0, '/');

	return slash ? slash + 1 : arg0;
}

/**
 * @brief Absolute path of the running executable.
 *
 * @return The target of /proc/self/exe; argv[0] when it cannot be read.
 */

const char *sp_app_exe(void)
{
	static const char *exe;
	char buf[4096];
	ssize_t len;

	if (exe)
		return exe;

	len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);

	if (len > 0)
		exe = sp_strndup(buf, (size_t)len);
	else
		exe = sp_strdup(sp_or(Strv::at(sp_app_argv(), 0), "spear"));

	return exe;
}

/**
 * @brief Directory holding the harness executables.
 *
 * @return SPEAR_BIN_DIR when set and not empty, else the directory of the
 *         running executable.
 */

const char *sp_app_bin_dir(void)
{
	const char *env = env_nonempty("SPEAR_BIN_DIR");

	return env ? env : dir_of(sp_app_exe());
}

/**
 * @brief Path of another harness executable, to start it as a child.
 *
 * @param name  Executable name, e.g. "spear-chat corpus index-dir".
 * @return name under sp_app_bin_dir(); whether it exists is not checked.
 */

char *sp_app_program(const char *name)
{
	return sp_cat(sp_app_bin_dir(), "/", name, NULL);
}

/**
 * @brief Root of the tree holding client/, server/ and scripts/.
 *
 * @return SPEAR_ROOT when set and not empty, else the tree the program was
 *         built from.
 */

const char *sp_app_root(void)
{
	const char *env = env_nonempty("SPEAR_ROOT");

	return env ? env : SPEAR_SOURCE_DIR;
}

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

const char *sp_app_dir(void)
{
	const char *env = env_nonempty("SPEAR_APP_DIR");

	return env ? env : sp_cat(sp_app_root(), "/client", NULL);
}

/**
 * @brief Path of a data file that sits beside the client sources.
 *
 * @param relative  Path relative to the client directory, e.g.
 *                  "agent/tool_schemas.json".
 * @return The absolute path; whether it exists is not checked.
 */

char *sp_app_file(const char *relative)
{
	return sp_cat(sp_app_dir(), "/", relative, NULL);
}

/**
 * @brief A per-user directory of the XDG base directory layout.
 *
 * A relative XDG value is ignored, as the specification requires.
 *
 * @param spear_var  SPEAR_* variable that names the directory outright.
 * @param xdg_var    XDG variable naming the base, e.g. XDG_CONFIG_HOME.
 * @param home_rel   The base under the home directory when xdg_var is not
 *                   usable, e.g. ".config".
 * @return spear_var, else <xdg_var>/spear, else <home>/<home_rel>/spear.
 */

static char *user_dir(const char *spear_var, const char *xdg_var, const char *home_rel)
{
	const char *env = env_nonempty(spear_var);
	const char *xdg;

	if (env)
		return sp_path_pure(env);

	xdg = env_nonempty(xdg_var);

	if (xdg && xdg[0] == '/')
		return sp_path_div(xdg, "spear", NULL);

	return sp_path_div(sp_path_home(), home_rel, "spear", NULL);
}

/**
 * @brief Where this machine's configuration lives: local.conf, the corpus
 *        registry and the active-*.conf choices.
 *
 * @return SPEAR_CONFIG_DIR when set and not empty, else
 *         $XDG_CONFIG_HOME/spear, else ~/.config/spear; not created.
 */

const char *sp_app_config_dir(void)
{
	return user_dir("SPEAR_CONFIG_DIR", "XDG_CONFIG_HOME", ".config");
}

/**
 * @brief Where everything a session accumulates lives: history, audit trail,
 *        knowledge and the retrieval index.
 *
 * @return SPEAR_STATE_DIR when set and not empty, else
 *         $XDG_STATE_HOME/spear, else ~/.local/state/spear; not created.
 */

const char *sp_app_state_dir(void)
{
	return user_dir("SPEAR_STATE_DIR", "XDG_STATE_HOME", ".local/state");
}

/**
 * @brief Path of a file in the configuration directory.
 *
 * @param name  File name, e.g. "projects.json".
 * @return The absolute path; whether it exists is not checked.
 */

char *sp_app_config_file(const char *name)
{
	return sp_path_join(sp_app_config_dir(), name, NULL);
}

/**
 * @brief The server directory.
 *
 * @return SPEAR_SERVER_DIR when set and not empty, else server/ under
 *         sp_app_root().
 */

const char *sp_app_server_dir(void)
{
	const char *env = env_nonempty("SPEAR_SERVER_DIR");

	return env ? env : sp_cat(sp_app_root(), "/server", NULL);
}
