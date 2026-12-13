/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the training job records and their crash-safe store. */

#include <stdio.h>
#include <unistd.h>

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/training/training_jobs.h>

#define JOB_A "ftjob_aaaaaaaaaaaaaaaaaaaaaaaa"
#define JOB_B "ftjob_bbbbbbbbbbbbbbbbbbbbbbbb"

/**
 * @brief Builds a valid job pinned to fake lineage.
 *
 * @param job_id      Identifier.
 * @param created_at  Creation time, which orders the listing.
 * @return The job.
 */

static struct training_job *make_job(const char *job_id, const char *created_at)
{
	struct training_job *job = training_job_new();

	job->job_id = job_id;
	job->method = "SFT";
	job->bundle_id = "b1";
	job->bundle_path = "/tmp";
	job->bundle_checksum = "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";
	job->training_config_checksum =
		"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd";
	job->source_model = "Qwen/Qwen4-35B-A3B";
	job->source_model_revision = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
	job->dataset_checksums = spv_dict();
	job->launcher_type = "fake";
	job->target_host = "fake";
	job->remote_job_directory = "fake://x";
	job->created_at = created_at;

	return job;
}

/**
 * @brief Identifiers are derived from the seed and checked against the safe pattern.
 */

static void test_job_ids(void)
{
	SP_EXPECT_STR(training_job_store_new_job_id("seed"), "ftjob_19b25856e1c150ca834cffc8");
	SP_EXPECT(!training_job_store_validate_job_id("../x"));
	SP_EXPECT_STR(sp_err_msg(), "unsafe training job id");
	sp_err_clear();
	SP_EXPECT_STR(training_job_store_validate_job_id(JOB_A), JOB_A);
}

/**
 * @brief Malformed records are refused with the original's messages.
 */

static void test_from_val(void)
{
	SP_EXPECT(!training_job_from_val(spv_dict_of("zz", spv_int(1), "aa", spv_int(2), NULL)));
	SP_EXPECT_STR(sp_err_msg(), "unknown training job fields: ['aa', 'zz']");
	sp_err_clear();
	SP_EXPECT(!training_job_from_val(spv_dict_of("job_id", spv_str("x"), NULL)));
	SP_EXPECT_STR(sp_err_msg(),
		      "malformed training job: TrainingJob.__init__() missing 11 required "
		      "positional arguments: 'method', 'bundle_id', 'bundle_path', "
		      "'bundle_checksum', 'training_config_checksum', 'source_model', "
		      "'source_model_revision', 'dataset_checksums', 'launcher_type', "
		      "'target_host', and 'remote_job_directory'");
	sp_err_clear();
}

/**
 * @brief Jobs move only along allowed transitions, list newest first, and
 *        survive a lost snapshot through their journal.
 */

static void test_store(void)
{
	char *root = sp_fs_mkdtemp("tjobs.", NULL, NULL);
	struct training_job_store *store = training_job_store_new(sp_path_div(root, "jobs", NULL));
	struct training_job *job;
	struct sp_vec *jobs;
	char *directory;
	FILE *journal;

	job = training_job_store_create(store, make_job(JOB_A, "2026-01-01T00:00:00+00:00"));
	SP_EXPECT(job != NULL);
	SP_EXPECT_STR(job->status, "PREPARED");
	SP_EXPECT(!training_job_store_transition(store, job, TRAINING_JOB_STATUS_RUNNING, NULL,
						 NULL));
	SP_EXPECT_STR(sp_err_msg(), "invalid training job transition: PREPARED -> RUNNING");
	sp_err_clear();
	job = training_job_store_transition(store, job, TRAINING_JOB_STATUS_PREFLIGHT, NULL, NULL);
	SP_EXPECT_STR(job->status, "PREFLIGHT");
	SP_EXPECT_STR(training_job_store_load(store, JOB_A)->status, "PREFLIGHT");

	training_job_store_create(store, make_job(JOB_B, "2026-01-02T00:00:00+00:00"));
	jobs = training_job_store_list(store);
	SP_EXPECT_INT(jobs->len, 2);
	SP_EXPECT_STR(((struct training_job *)jobs->items[0])->job_id, JOB_B);

	directory = sp_path_div(root, "jobs", JOB_A, NULL);
	SP_EXPECT_INT(training_job_store_cache_logs(store, JOB_A, "abcdef", 4), 0);
	SP_EXPECT_STR(sp_fs_read_text(sp_path_div(directory, "logs-cache.txt", NULL)), "cdef");

	/* A journal line that is JSON but not a record is skipped, not fatal. */

	unlink(sp_path_div(directory, "job.json", NULL));
	journal = fopen(sp_path_div(directory, "events.jsonl", NULL), "a");
	fputs("[1]\n", journal);
	fclose(journal);
	job = training_job_store_load(store, JOB_A);
	SP_EXPECT(job != NULL);
	SP_EXPECT_STR(job ? job->status : NULL, "PREFLIGHT");
	sp_err_clear();
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_job_ids);
	SP_RUN(test_from_val);
	SP_RUN(test_store);

	return sp_test_report();
}
