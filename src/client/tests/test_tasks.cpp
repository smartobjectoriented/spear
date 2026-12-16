/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the benchmark task table. Task ids, order and oracles are those
 * of the reference table; the fixtures themselves are C projects.
 */

#include <common/sp_test.h>

#include <client/benchmarks/tasks.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_proc.h>

/**
 * @brief A string is one fragment, a list is a set of alternatives.
 */

static void test_fragments(void)
{
	SP_EXPECT_STR(sp_join(",", tasks_fragments(spv_str("x"))), "x");
	SP_EXPECT_STR(sp_join(",", tasks_fragments(spv_list_of(2, spv_str("a"), spv_str("b")))),
		      "a,b");
}

/**
 * @brief The table keeps the reference's ids, order and oracles.
 */

static void test_table(void)
{
	const Vec *all = tasks_tasks();
	const BenchmarkTask *task;

	SP_EXPECT_INT((int64_t)all->len, 23);
	SP_EXPECT_STR(((const BenchmarkTask *)all->items[0])->task_id, "control-symbol");
	SP_EXPECT_STR(((const BenchmarkTask *)all->items[1])->task_id, "control-edit");
	SP_EXPECT_STR(((const BenchmarkTask *)all->items[2])->task_id, "control-test");

	task = static_cast<const BenchmarkTask*>(tasks_get_tasks(Strv::of("control-edit", NULL))->items[0]);
	SP_EXPECT_STR(sp_join(",", task->oracles()),
		      "expected,acceptance,agent_verification");
	SP_EXPECT_INT((int64_t)strlen(tasks_fixture_version(task)), 16);
}

/**
 * @brief Only new, changed and deleted files are reported; the reference
 *        reported every file of the fixture as well.
 */

static void test_changed_files(void)
{
	char *root = sp_fs_mkdtemp(NULL, NULL, NULL);
	sp_val *initial = spv_dict_of("a", spv_str(sp_sha256_hex("1")), "b",
				      spv_str(sp_sha256_hex("2")), "c",
				      spv_str(sp_sha256_hex("3")), NULL);

	sp_fs_write_text(sp_path_join(root, "a", NULL), "1");
	sp_fs_write_text(sp_path_join(root, "b", NULL), "changed");
	sp_fs_write_text(sp_path_join(root, "d", NULL), "new");
	SP_EXPECT_STR(sp_join(",", tasks_changed_files(root, initial)), "b,c,d");
	sp_fs_rmtree(root, true);
}

/**
 * @brief A generated test program passes, or fails with the failing check.
 */

static void test_test_case(void)
{
	char *directory = sp_fs_mkdtemp(NULL, NULL, NULL);
	char *source = sp_path_join(directory, "t.c", NULL);
	char *binary = sp_path_join(directory, "t", NULL);
	struct sp_proc_opts opts = { .capture_output = true, .text = true };
	struct sp_proc_result *result;

	sp_fs_write_text(source, tasks_test_case("", "test_one", "\tCHECK(1 + 1 == 2);\n"));
	result = sp_proc_run(Strv::of("cc", "-o", binary, source, NULL), &opts);
	SP_EXPECT_INT(result->returncode, 0);
	result = sp_proc_run(Strv::of(binary, NULL), &opts);
	SP_EXPECT_INT(result->returncode, 0);
	SP_EXPECT_STR(result->out, "OK\n");

	sp_fs_write_text(source, tasks_test_case("", "test_one", "\tCHECK(1 + 1 == 3);\n"));
	result = sp_proc_run(Strv::of("cc", "-o", binary, source, NULL), &opts);
	SP_EXPECT_INT(result->returncode, 0);
	result = sp_proc_run(Strv::of(binary, NULL), &opts);
	SP_EXPECT(result->returncode != 0);
	SP_EXPECT(sp_contains(result->err, "check failed: 1 + 1 == 3"));
	sp_fs_rmtree(directory, true);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_fragments);
	SP_RUN(test_table);
	SP_RUN(test_changed_files);
	SP_RUN(test_test_case);

	return sp_test_report();
}
