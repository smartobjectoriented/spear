/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Compiles each named test file with the workspace sources and runs every
 * test function it defines.
 *
 * Copied into a throwaway duplicate of the workspace by benchmarks/acceptance
 * and run there under the sandbox. It prints one JSON report per file on
 * stdout and exits non-zero if anything failed, so the parent never has to
 * parse prose.
 */

#include <client/benchmarks/acceptance.h>
#include <client/spear-acceptance-child/acceptance_child.h>
#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>

/* Build products, beside the tests in the oracle directory. */

#define BUILD_DIR ACCEPTANCE_ORACLE_DIR "/build"

/* Name a `main` of the workspace sources is given, so the driver's is the only one. */

#define WORKSPACE_MAIN "spear_workspace_main"

/* What ACCEPTANCE_CHILD_HEADER holds: the CHECK() macro the tests use. */

#define CHECK_HEADER                                                                   \
	"#ifndef SPEAR_ACCEPTANCE_H\n"                                                 \
	"#define SPEAR_ACCEPTANCE_H\n"                                                 \
	"\n"                                                                           \
	"void spear_acceptance_fail(const char *file, int line, const char *check)\n"  \
	"\t__attribute__((noreturn));\n"                                               \
	"\n"                                                                           \
	"#define CHECK(cond) \\\n"                                                     \
	"\t((cond) ? (void)0 : spear_acceptance_fail(__FILE__, __LINE__, #cond))\n"    \
	"\n"                                                                           \
	"#endif\n"

/**
 * @brief Builds one failure entry of a report.
 *
 * @param name       The test at fault, or "<import>".
 * @param error      One line saying what failed.
 * @param traceback  Where it failed; its end is kept.
 * @return {"test", "error", "traceback"}, both texts bounded.
 */

static sp_val *failure(const char *name, const char *error, const char *traceback)
{
	return spv_dict_of("test", spv_str(name), "error",
			   spv_str(sp_cpslice(error, 0, ACCEPTANCE_CHILD_MAX_ERROR_CHARS)),
			   "traceback",
			   spv_str(sp_cpslice(traceback, -ACCEPTANCE_CHILD_MAX_ERROR_CHARS, SP_END)),
			   NULL);
}

/**
 * @brief Describes an error that is pending, then clears it.
 *
 * @return "<type>: <message>".
 */

static char *pending_error(void)
{
	char *text = sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());

	sp_err_clear();

	return text;
}

/**
 * @brief Finds the test functions a test file defines.
 *
 * @param source  Text of the test file.
 * @return Their names, sorted and without duplicates.
 */

static Strv *test_names(const char *source)
{
	Strv *names;

	names = Re::findall_p("^void[ \\t]+(test\\w*)[ \\t]*\\([ \\t]*void[ \\t]*\\)", SP_RE_M,
				source);

	return (Strv::unique(names))->sorted();
}

/**
 * @brief Writes the program that runs one named test of a file.
 *
 * @param names  The test functions.
 * @return The driver's source text.
 */

static char *driver_source(const Strv *names)
{
	Buf *buf = Buf::create();
	size_t i;

	buf->add("#undef main\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n\n"
			"void spear_acceptance_fail(const char *file, int line, const char *check)\n"
			"{\n\tfprintf(stderr, \"CheckFailed: %s\\n  at %s:%d\\n\", check, file, line);\n"
			"\tfflush(stderr);\n\texit(1);\n}\n\n");

	for (i = 0; i < names->len; i++)
		buf->addf("void %s(void);\n", names->items[i]);

	buf->add("\nint main(int argc, char **argv)\n{\n\tif (argc != 2)\n\t\treturn 2;\n\n");

	for (i = 0; i < names->len; i++)
		buf->addf("\tif (strcmp(argv[1], \"%s\") == 0) {\n\t\t%s();\n\t\treturn 0;\n\t}\n\n",
			    names->items[i], names->items[i]);

	buf->add("\treturn 2;\n}\n");

	return buf->str();
}

/**
 * @brief Lists the code under test: the `*.c` files at the top of the tree.
 *
 * @return Their names, sorted; empty when the directory cannot be read.
 */

static Strv *workspace_sources(void)
{
	Strv *names = sp_fs_listdir(".");
	Strv *found = Strv::create();
	size_t i;

	if (!names) {
		sp_err_clear();

		return found;
	}

	for (i = 0; i < names->len; i++) {
		if (sp_endswith(names->items[i], ".c") && sp_fs_is_file(names->items[i]))
			found->push(names->items[i]);
	}

	found->sort();

	return found;
}

/**
 * @brief Picks the line of a compiler's output that says what went wrong.
 *
 * The linker driver's closing summary says only that the link failed; the
 * line before it naming the missing symbol is the useful one.
 *
 * @param output  What the compiler printed.
 * @return The first line reporting an error or an undefined reference, else
 *         the first line.
 */

static const char *first_error(const char *output)
{
	Strv *lines = sp_splitlines(output, false);
	size_t i;

	for (i = 0; i < lines->len; i++) {
		const char *line = lines->items[i];

		if (!sp_startswith(line, "collect2:") &&
		    (sp_contains(line, "error:") || sp_contains(line, "undefined reference")))
			return line;
	}

	return lines->len ? lines->items[0] : "no output";
}

/**
 * @brief Says why one test did not pass, from the run of its process.
 *
 * @param result  The run.
 * @return One line: the failed check, the signal, or the exit status.
 */

static char *test_error(const struct sp_proc_result *result)
{
	Strv *lines = sp_splitlines(result->err ? result->err : "", false);
	const char *signame;
	size_t i;

	for (i = 0; i < lines->len; i++) {
		if (sp_startswith(lines->items[i], "CheckFailed: "))
			return sp_strdup(lines->items[i]);
	}

	if (result->returncode < 0) {
		signame = sp_signal_name(-result->returncode);

		return sp_fmt("%s: terminated by signal %d", signame ? signame : "Signal",
			      -result->returncode);
	}

	return sp_fmt("SystemExit: %d", result->returncode);
}

/**
 * @brief Compiles a test file with its driver and the workspace sources.
 *
 * @param relative  The test file.
 * @param driver    Path of the driver source.
 * @param binary    Path of the program to produce.
 * @param error     Receives what failed, when the compilation does.
 * @param output    Receives what the compiler printed, when it fails.
 * @return true when the program was built.
 */

static bool compile(const char *relative, const char *driver, const char *binary,
		    const char **error, const char **output)
{
	Strv *argv = Strv::of("cc", "-std=gnu11", "-w", "-pipe", "-I.", "-I" BUILD_DIR,
					  "-Dmain=" WORKSPACE_MAIN, "-o", binary, driver, relative,
					  NULL);
	struct sp_proc_result *result;

	argv->extend(workspace_sources());
	argv->push("-lm");
	result = sp_proc_run(argv, SP_TEMP(struct sp_proc_opts, { .capture_output = true, .text = true,
							   .errors = SP_PROC_ERRORS_REPLACE }));

	if (!result) {
		*error = pending_error();
		*output = *error;

		return false;
	}

	if (result->returncode != 0) {
		*output = sp_cat(result->out ? result->out : "", result->err ? result->err : "",
				 NULL);
		*error = sp_cat("CompileError: ", first_error(*output), NULL);

		return false;
	}

	return true;
}

/**
 * @brief Compiles and runs one test file against the workspace.
 *
 * @param relative  Path of the test file, relative to the working directory.
 * @param index     Position of the file among the arguments; names its build
 *                  products.
 * @return The file's report dict; never NULL.
 */

sp_val *acceptance_child_run_file(const char *relative, int64_t index)
{
	sp_val *failures = spv_list();
	sp_val *report = spv_dict_of("path", spv_str(relative), "status", spv_str("passed"),
				     "tests", spv_int(0), "failures", failures, NULL);
	const char *error, *output;
	Strv *names;
	char *source, *driver, *binary;
	int64_t tests = 0;
	size_t i;

	source = sp_fs_read_text(relative);

	if (!source) {
		error = pending_error();
		spv_set_str(report, "status", "import_error");
		spv_append(failures, failure("<import>", error, error));

		return report;
	}

	names = test_names(source);
	driver = sp_path_abspath(sp_fmt(BUILD_DIR "/driver_%lld.c", (long long)index));
	binary = sp_path_abspath(sp_fmt(BUILD_DIR "/test_%lld", (long long)index));

	if (sp_fs_write_text(driver, driver_source(names)) < 0) {
		error = pending_error();
		spv_set_str(report, "status", "import_error");
		spv_append(failures, failure("<import>", error, error));

		return report;
	}

	/* A file that does not build is a failed acceptance test. */

	if (!compile(relative, driver, binary, &error, &output)) {
		spv_set_str(report, "status", "import_error");
		spv_append(failures, failure("<import>", error, output));

		return report;
	}

	for (i = 0; i < names->len; i++) {
		struct sp_proc_result *result;

		tests++;
		spv_set_int(report, "tests", tests);
		result = sp_proc_run(Strv::of(binary, names->items[i], NULL),
				     SP_TEMP(struct sp_proc_opts, { .capture_output = true, .text = true,
							     .errors = SP_PROC_ERRORS_REPLACE }));

		if (result && result->returncode == 0)
			continue;

		spv_set_str(report, "status", "failed");

		if (spv_len(failures) >= ACCEPTANCE_CHILD_MAX_FAILURES) {
			sp_err_clear();
			continue;
		}

		if (!result) {
			error = pending_error();
			spv_append(failures, failure(names->items[i], error, error));
		} else {
			spv_append(failures, failure(names->items[i], test_error(result),
						     result->err ? result->err : ""));
		}
	}

	/*
	 * A file that collects nothing proves nothing, and a task whose
	 * acceptance test silently stopped existing must not read as a pass.
	 */

	if (!tests) {
		spv_set_str(report, "status", "empty");
		spv_append(failures, spv_dict_of("test", spv_str("<collection>"), "error",
						 spv_str("no test functions"), NULL));
	}

	return report;
}

/**
 * @brief Entry point of spear-acceptance-child.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The program name, then the test files.
 * @return 0 when every file passed, 1 otherwise.
 */

int acceptance_child_main(int argc, char **argv)
{
	sp_val *reports = spv_list(), *item;
	bool passed = true;
	char *build;
	int i;

	if (sp_app_help(argc, argv,
			"FILE...\n"
			"\n"
			"Compiles each C test file with the workspace sources, runs its test\n"
			"functions and prints a JSON report on the standard output."))
		return 0;

	/*
	 * The compiler keeps its temporary files beside the build products: the
	 * duplicate of the workspace is the one place the sandbox lets it write.
	 * Its messages are wanted in plain ASCII, whatever the locale.
	 */

	build = sp_path_abspath(BUILD_DIR);

	if (sp_fs_mkdir(build, 0777, true, true) < 0 ||
	    sp_fs_write_text(sp_path_join(build, ACCEPTANCE_CHILD_HEADER, NULL), CHECK_HEADER) <
		    0) {
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	sp_env_set("TMPDIR", build);
	sp_env_set("LC_ALL", "C");

	for (i = 1; i < argc; i++)
		spv_append(reports, acceptance_child_run_file(argv[i], i - 1));

	printf("%s\n", sp_json_dumps(reports));
	fflush(stdout);

	SPV_LIST_FOREACH(reports, item) {
		if (!sp_streq(spv_get_str(item, "status"), "passed"))
			passed = false;
	}

	return passed ? 0 : 1;
}
