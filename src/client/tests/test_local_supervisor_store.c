/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the supervisor's durable state: journal, state document and locks. */

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/supervisor/local_supervisor_store.h>

/**
 * @brief A clock fixed at 5 seconds.
 *
 * @param ctx  Unused.
 * @return 5.
 */

static double clock_five(void *ctx)
{
	return 5.0;
}

/**
 * @brief Steps are appended as sorted JSON lines; a torn last line is dropped.
 */

static void test_journal(void)
{
	char *dir = sp_fs_mkdtemp("test_store.", NULL, NULL);
	struct journal *journal = journal_new(dir, clock_five, NULL);
	sp_val *events;

	SP_EXPECT(journal != NULL);
	SP_EXPECT(!journal_load(journal) && !sp_err());
	SP_EXPECT_INT(journal_record(journal, spv_dict_of("event", spv_str("b\xc3\xa9"),
							  "item", spv_int(1), NULL)), 0);
	SP_EXPECT_INT(journal_record(journal, spv_dict_of("event", spv_str("x"),
							  "at", spv_int(9), NULL)), 0);
	SP_EXPECT_STR(sp_fs_read_text(journal->journal_path),
		      "{\"at\": 5.0, \"event\": \"b\xc3\xa9\", \"item\": 1}\n"
		      "{\"at\": 9, \"event\": \"x\"}\n");

	/* A crash in the middle of an append leaves a torn last line: it is dropped. */

	sp_fs_write_text(journal->journal_path,
			 sp_cat(sp_fs_read_text(journal->journal_path), "{\"at\": 1", NULL));
	events = journal_read_journal(journal, 1000);
	SP_EXPECT_INT(spv_len(events), 2);
	SP_EXPECT_INT(spv_len(journal_read_journal(journal, 1)), 1);

	/* A line before the last that does not parse means tampering. */

	sp_fs_write_text(journal->journal_path, "{bad\n{\"at\": 1}\n");
	SP_EXPECT(!journal_read_journal(journal, 1000));
	SP_EXPECT(sp_err_is(&JSONDecodeError));
	sp_err_clear();

	SP_EXPECT_INT(journal_save(journal, spv_dict_of("schema_version", spv_int(1),
							"k", spv_str("v"), NULL)), 0);
	SP_EXPECT_STR(sp_fs_read_text(journal->state_path),
		      "{\n \"k\": \"v\",\n \"schema_version\": 1\n}");
	SP_EXPECT_STR(spv_get_str(journal_load(journal), "k"), "v");
	journal_save(journal, spv_dict_of("schema_version", spv_int(2), NULL));
	SP_EXPECT(!journal_load(journal) && sp_err_is(&SupervisorLockError));
	sp_err_clear();
	sp_fs_rmtree(dir, true);
}

/**
 * @brief A second controller of the same directory, or of the same worker, is refused.
 */

static void test_locks(void)
{
	char *dir = sp_fs_mkdtemp("test_locks.", NULL, NULL);
	struct journal *first = journal_new(dir, NULL, NULL);
	struct journal *second = journal_new(dir, NULL, NULL);
	struct worker_lease *lease = worker_lease_new(dir, "http://b", "w1");
	struct worker_lease *other = worker_lease_new(dir, "http://b", "w1");

	SP_EXPECT_INT(journal_acquire(first), 0);
	SP_EXPECT_INT(journal_acquire(second), -1);
	SP_EXPECT(sp_err_is(&SupervisorLockError));
	SP_EXPECT_STR(sp_err_msg(), sp_fmt("a supervisor already runs against %s", dir));
	sp_err_clear();
	SP_EXPECT_INT(journal_release(first), 0);
	SP_EXPECT_INT(journal_acquire(second), 0);

	SP_EXPECT_INT(worker_lease_acquire(lease), 0);
	SP_EXPECT_INT(worker_lease_acquire(other), -1);
	SP_EXPECT(sp_err_is(&SupervisorLockError));
	sp_err_clear();
	SP_EXPECT(sp_endswith(lease->path, "/worker-0ac09755d3dcff3e26e0417777789417.lock"));
	SP_EXPECT_INT(worker_lease_release(lease), 0);
	SP_EXPECT_INT(worker_lease_release(lease), 0);
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_journal);
	SP_RUN(test_locks);

	return sp_test_report();
}
