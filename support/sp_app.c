/* SPDX-License-Identifier: Apache-2.0 */
/* Program arguments, executable location and the tree of run-time data files. */

#include "sp_app.h"

#include <stdlib.h>
#include <unistd.h>

#ifndef SPEAR_SOURCE_DIR
#define SPEAR_SOURCE_DIR "."
#endif

static struct sp_strv *app_argv;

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

void sp_app_init(int argc, char **argv)
{
	app_argv = sp_strv_from_argv(argc, argv);
}

const struct sp_strv *sp_app_argv(void)
{
	if (!app_argv)
		app_argv = sp_strv_new();

	return app_argv;
}

const char *sp_app_prog(void)
{
	const char *arg0 = sp_strv_at(sp_app_argv(), 0);
	const char *slash;

	if (!arg0)
		return "spear";

	slash = strrchr(arg0, '/');

	return slash ? slash + 1 : arg0;
}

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
		exe = sp_strdup(sp_or(sp_strv_at(sp_app_argv(), 0), "spear"));

	return exe;
}

const char *sp_app_bin_dir(void)
{
	const char *env = env_nonempty("SPEAR_BIN_DIR");

	return env ? env : dir_of(sp_app_exe());
}

char *sp_app_program(const char *name)
{
	return sp_cat(sp_app_bin_dir(), "/", name, NULL);
}

const char *sp_app_root(void)
{
	const char *env = env_nonempty("SPEAR_ROOT");

	return env ? env : SPEAR_SOURCE_DIR;
}

const char *sp_app_dir(void)
{
	const char *env = env_nonempty("SPEAR_APP_DIR");

	return env ? env : sp_cat(sp_app_root(), "/client", NULL);
}

char *sp_app_file(const char *relative)
{
	return sp_cat(sp_app_dir(), "/", relative, NULL);
}

const char *sp_app_server_dir(void)
{
	const char *env = env_nonempty("SPEAR_SERVER_DIR");

	return env ? env : sp_cat(sp_app_root(), "/server", NULL);
}
