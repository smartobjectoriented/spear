/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Program arguments, executable location and the tree of run-time data files. */

#include <common/sp_app.h>
#include <common/sp_val.h>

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
 * @brief The exit status of a program whose entry returned status.
 *
 * An error still pending was never handled: it is reported instead of
 * exiting as if nothing happened. A pending SystemExit carries the status.
 *
 * @param status  What the entry returned.
 * @return status, 130 after an interrupt, a SystemExit's status, at least 1
 *         with another error pending.
 */

static int exit_status(int status)
{
	if (!sp_err())
		return status;

	if (sp_err_is(&KeyboardInterrupt))
		return 130;

	/* An argument parser's exit after --help or a usage error is no failure of its own. */

	if (sp_err_is(&SystemExit))
		return (int)spv_as_int(sp_err_payload(), status);

	fprintf(stderr, "%s: %s: %s\n", sp_app_prog(), sp_err_type()->name, sp_err_msg());

	return status ? status : 1;
}

/**
 * @brief Runs a program's entry function between the start-up and the exit report.
 *
 * @param argc   Argument count of main().
 * @param argv   Argument vector of main().
 * @param entry  The program's body.
 * @return The exit status for main(): entry's, 130 after an interrupt, and
 *         at least 1 with an error pending.
 */

int sp_app_run(int argc, char **argv, int (*entry)(int argc, char **argv))
{
	sp_init();
	sp_app_init(argc, argv);

	return exit_status(entry(argc, argv));
}

/**
 * @brief Lists a program's subcommands.
 *
 * @param out       Where to write.
 * @param prog      The program's name.
 * @param commands  The subcommands, ended by one with a NULL name.
 */

static void list_commands(FILE *out, const char *prog, const struct sp_command *commands)
{
	fprintf(out, "usage: %s <command> [arguments]\n\ncommands:\n", prog);

	for (const struct sp_command *command = commands; command->name; command++)
		fprintf(out, "  %-22s %s\n", command->name, command->summary);

	fprintf(out, "\n'%s <command> --help' describes one command.\n", prog);
}

/**
 * @brief Runs the subcommand argv[1] names, as sp_app_run() runs a program.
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
		list_commands(stderr, prog, commands);

		return 2;
	}

	if (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) {
		list_commands(stdout, prog, commands);

		return 0;
	}

	for (command = commands; command->name && strcmp(command->name, argv[1]); command++)
		;

	if (!command->name) {
		fprintf(stderr, "%s: unknown command '%s'\n\n", prog, argv[1]);
		list_commands(stderr, prog, commands);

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

	return exit_status(command->entry(argc, args));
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
 * @param name  Executable name, e.g. "spear-corpus index-dir".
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
 * @brief The client directory: what the code knew as its application directory.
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
