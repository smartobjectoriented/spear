/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the benchmark runner's helpers.
 */

#include <stdlib.h>
#include <unistd.h>

#include <common/sp_test.h>

#include <client/benchmarks/runner.h>
#include <common/sp_fs.h>

/**
 * @brief Outside a repository the commit is "unknown"; the reference raised
 *        and lost the run.
 */

static void test_commit_outside_git(void)
{
	char *directory = sp_fs_mkdtemp(NULL, NULL, NULL);
	char *previous = sp_fs_getcwd();

	SP_EXPECT(chdir(directory) == 0);
	setenv("GIT_CEILING_DIRECTORIES", sp_fs_gettempdir(), 1);
	SP_EXPECT_STR(runner_commit(), "unknown");
	SP_EXPECT(chdir(previous) == 0);
	sp_fs_rmtree(directory, true);
}

/**
 * @brief The campaign database lives in the campaign, made absolute.
 */

static void test_campaign_db(void)
{
	SP_EXPECT_STR(runner_campaign_db("/srv/out"), "/srv/out/vector-store");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_commit_outside_git);
	SP_RUN(test_campaign_db);

	return sp_test_report();
}
