/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Runs a task's oracle tests against the workspace a run left behind.
 *
 * Two properties make this an oracle rather than a formality:
 *
 * - the tests are the task's, not the workspace's. A test file the model
 *   could edit is a test file the model can make pass, so the sources live in
 *   the task definition and are written into a duplicate the run never saw;
 * - the code they exercise was written by the model, so it runs under the
 *   same sandbox confinement and the same resource contract as everything
 *   the harness runs, not in a bare child process of the scorer.
 *
 * The tests are plain `void test*(void)` C functions and need no test
 * framework: the child program staged beside them (spear-acceptance-child,
 * benchmarks/acceptance_child) compiles them with the workspace sources and
 * runs them, and is the whole of what they need.
 */

#ifndef BENCHMARKS_ACCEPTANCE_H
#define BENCHMARKS_ACCEPTANCE_H

#include <common/sp.h>

class ToolRuntimeCommandRunner;

/**
 * @brief Directory, inside the duplicated workspace, where the oracle lands.
 *
 * Nothing the model wrote shares the name, and whatever did is removed before
 * the tests are written.
 */

#define ACCEPTANCE_ORACLE_DIR ".spear-oracle"

/**
 * @brief Runs a task's oracle tests in a sandboxed duplicate of a workspace.
 *
 * The workspace is duplicated into a temporary directory, without its
 * version-control data and build products (.build/, object files); the
 * spear-acceptance-child executable, found beside the running one, is
 * copied under ACCEPTANCE_ORACLE_DIR with the tests and run there with read
 * access to the filesystem and write access to the duplicate only. The
 * temporary directory is removed before returning.
 *
 * One report per test file is expected. A sandbox that cannot be established,
 * or that refuses or never starts the command, yields a single report of
 * status "not_run"; output that is not the expected JSON, or that does not
 * hold one report per file, yields "unreadable" (or the reports received).
 * Neither is a pass: an oracle that could not be evaluated has decided
 * nothing.
 *
 * @param root     Workspace the run left behind.
 * @param tests    Dict, test file name -> source text. Empty or NULL: nothing
 *                 runs and the answer is true with no report.
 * @param timeout  Seconds allowed for the whole run; callers default to 60.
 *                 Unused when a runner is given.
 * @param runner   Runner to execute through; NULL for the shared one of this
 *                 timeout, created on first use so that the sandbox preflight
 *                 happens once per scoring process.
 * @param reports  Receives the list of per-file reports (dicts with "path",
 *                 "status" and either "tests" and "failures" or "error").
 *                 May be NULL.
 * @return true when every file reported "passed" and the child did not exit
 *         with a failure status. false otherwise, and also with a pending
 *         error: test sp_err().
 * @exception OSError when the workspace cannot be duplicated, or the child
 *            program or the tests cannot be staged.
 */

bool acceptance_run_acceptance_tests(const char *root, const sp_val *tests, int64_t timeout,
				     ToolRuntimeCommandRunner *runner,
				     sp_val **reports);

#endif
