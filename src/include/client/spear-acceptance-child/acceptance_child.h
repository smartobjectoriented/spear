/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Child runner of a task's acceptance tests: the program
 * spear-acceptance-child.
 *
 * A task's oracle tests are C files held by the task definition and written
 * at run time into a throwaway duplicate of the finished workspace. They are
 * not known when the harness is built, so they can neither be linked in nor
 * looked up in a table of registered entry points: each one has to be
 * compiled, at run time, together with the sources the run produced.
 * benchmarks/acceptance therefore copies this program beside the tests and
 * runs it there, under the sandbox, with the staged test files as arguments.
 *
 * What the program does, and what its parent relies on:
 *
 * - its working directory, the workspace root, is on the include path and
 *   its top-level `*.c` files are the code under test; a `main` they define
 *   is renamed so that it cannot clash with the test driver;
 * - every non-static `void test*(void)` function of a test file is a test,
 *   run in sorted order, each in a process of its own so that a crash fails
 *   that test only. The CHECK() macro of ACCEPTANCE_CHILD_HEADER, written
 *   beside the tests, ends the test with a failure naming the check;
 * - a test file that does not compile, or does not link with the workspace,
 *   is a failed acceptance test ("import_error"), not an error of the runner;
 * - one JSON list is printed on stdout, with one report per file:
 *   {"path", "status", "tests", "failures"}. The status is "passed",
 *   "failed", "import_error", or "empty" for a file that defines no test: a
 *   file that collects nothing proves nothing. Each failure is {"test",
 *   "error", "traceback"}, the test being "<import>" or "<collection>" when
 *   no test function is at fault;
 * - the exit status is 0 when every file passed, 1 otherwise, so the parent
 *   never has to parse prose.
 *
 * The report is kept small on purpose: the sandbox truncates a long stdout,
 * and a truncated report is one the parent cannot read at all.
 */

#ifndef SPEAR_ACCEPTANCE_CHILD_ACCEPTANCE_CHILD_H
#define SPEAR_ACCEPTANCE_CHILD_ACCEPTANCE_CHILD_H

#include <common/sp.h>

/**
 * @brief Failures reported per test file at most; later ones only set the status.
 */

#define ACCEPTANCE_CHILD_MAX_FAILURES 5

/**
 * @brief Characters kept of a failure's error text, and of the end of its traceback.
 */

#define ACCEPTANCE_CHILD_MAX_ERROR_CHARS 300

/**
 * @brief Header the oracle tests include for their CHECK() macro.
 *
 * Written by the program into its build directory, which is on the include
 * path of every test file it compiles.
 */

#define ACCEPTANCE_CHILD_HEADER "spear_acceptance.h"

/**
 * @brief Compiles and runs one test file against the workspace.
 *
 * @param relative  Path of the test file, relative to the working directory.
 * @param index     Position of the file among the arguments; names its build
 *                  products.
 * @return The file's report dict; never NULL.
 */

sp_val *acceptance_child_run_file(const char *relative, int64_t index);

/**
 * @brief Entry point of spear-acceptance-child.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The program name, then the test files.
 * @return 0 when every file passed, 1 otherwise.
 */

int acceptance_child_main(int argc, char **argv);

#endif
