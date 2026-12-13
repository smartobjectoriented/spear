/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the SSH training launcher over a scripted runner. */

#include <common/sp_test.h>
#include <client/training/training_jobs.h>
#include <client/training/training_launcher.h>

#define JOB_ID "ftjob_aaaaaaaaaaaaaaaaaaaaaaaa"
#define REMOTE "/srv/spear/jobs/" JOB_ID

/** A runner that answers every command with one fixed output. */

struct fake_runner {
	const char *output;
	const struct sp_strv *argv;   /**< Last command run. */
};

/**
 * @brief Answers a command with the configured output and remembers it.
 *
 * @param self        The fake runner.
 * @param argv        The command.
 * @param input_text  Ignored.
 * @param timeout     Ignored.
 * @return A successful result carrying the output.
 */

static struct training_launcher_command_result *fake_run(void *self, const struct sp_strv *argv,
							 const char *input_text, int64_t timeout)
{
	struct fake_runner *fake = static_cast<struct fake_runner*>(self);
	struct training_launcher_command_result *result =
		SP_NEW(struct training_launcher_command_result);

	fake->argv = argv;
	result->returncode = 0;
	result->stdout_text = fake->output;
	result->stderr_text = "";

	return result;
}

/**
 * @brief Builds a launcher whose commands are answered with one output.
 *
 * @param fake  The fake runner to use.
 * @return The launcher.
 */

static struct ssh_training_launcher *make_launcher(struct fake_runner *fake)
{
	struct training_execution_configuration *config = training_execution_configuration_new();
	struct training_launcher_command_runner *runner = training_launcher_command_runner_new();

	config->host = "gpu.example";
	config->remote_root = "/srv/spear";
	config->inference_service_type = "disabled";
	runner->run = fake_run;
	runner->self = fake;

	return ssh_training_launcher_new(config, runner);
}

/**
 * @brief Builds the running job the status calls are about.
 *
 * @return The job.
 */

static struct training_job *make_job(void)
{
	struct training_job *job = training_job_new();

	job->job_id = JOB_ID;
	job->remote_job_directory = REMOTE;
	job->remote_process_identity = spv_dict_of("pgid", spv_str("123"), NULL);

	return job;
}

/**
 * @brief Checks one status answer against the original's result.
 *
 * @param output    What the remote script printed.
 * @param expected  The original's result, as JSON.
 */

static void expect_status(const char *output, const char *expected)
{
	struct fake_runner fake = { .output = output };
	struct status_result *result = ssh_training_launcher_status(make_launcher(&fake),
								     make_job());

	SP_EXPECT(result != NULL);
	SP_EXPECT(result && spv_eq(status_result_to_val(result), sp_json_loads(expected)));

	if (result && !spv_eq(status_result_to_val(result), sp_json_loads(expected)))
		fprintf(stderr, "  got: %s\n", sp_json_dumps(status_result_to_val(result)));
}

/**
 * @brief Remote status output is parsed as the original parses it.
 */

static void test_status(void)
{
	struct fake_runner fake = { .output = "lost=1\n" };

	expect_status("started_at=2026-01-01T00:00:00Z\nterminal=1\nexit_code=0\n"
		      "completed_at=2026-01-02T00:00:00Z\n"
		      "SPEAR_LOG:{'loss': 0.5, 'learning_rate': 0.0001, 'epoch': 1.5}\n",
		      "{\"completed_at\": \"2026-01-02T00:00:00Z\", \"exit_code\": 0, "
		      "\"identity_valid\": true, \"metrics\": {\"epoch\": 1.5, "
		      "\"learning_rate\": 0.0001, \"loss\": 0.5}, \"output_reference\": \""
		      REMOTE "/output\", \"process_running\": false, \"started_at\": "
		      "\"2026-01-01T00:00:00Z\", \"terminal\": true}");
	expect_status("running=1\nSPEAR_LOG:step 3/10 Loss: 1.25\n",
		      "{\"completed_at\": null, \"exit_code\": null, \"identity_valid\": true, "
		      "\"metrics\": {\"loss\": 1.25}, \"output_reference\": \"" REMOTE
		      "/output\", \"process_running\": true, \"started_at\": null, "
		      "\"terminal\": false}");
	expect_status("identity=invalid\n",
		      "{\"completed_at\": null, \"exit_code\": null, \"identity_valid\": false, "
		      "\"metrics\": {}, \"output_reference\": null, \"process_running\": false, "
		      "\"started_at\": null, \"terminal\": false}");

	/* The original crashed on this exit code; it now reads as unknown. */

	expect_status("terminal=1\nexit_code=--5\n",
		      "{\"completed_at\": null, \"exit_code\": null, \"identity_valid\": true, "
		      "\"metrics\": {}, \"output_reference\": \"" REMOTE "/output\", "
		      "\"process_running\": false, \"started_at\": null, \"terminal\": true}");

	ssh_training_launcher_status(make_launcher(&fake), make_job());
	SP_EXPECT_STR(sp_join(" ", fake.argv),
		      "ssh -- gpu.example sh -s -- /srv/spear " JOB_ID " " REMOTE " 123");
}

/**
 * @brief Revisions, hosts and roots are validated with the original's messages.
 */

static void test_validation(void)
{
	struct training_execution_configuration *config = training_execution_configuration_new();
	struct fake_runner fake = { .output = "" };

	SP_EXPECT_STR(training_launcher_validate_source_model_revision(
			      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"),
		      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
	SP_EXPECT(!training_launcher_validate_source_model_revision("main"));
	SP_EXPECT_STR(sp_err_msg(),
		      "source model revision must be an immutable 40-64 character commit hash");
	sp_err_clear();

	config->inference_service_type = "disabled";
	config->remote_root = "/srv";
	config->host = "a b";
	SP_EXPECT_INT(training_execution_configuration_validate(config), -1);
	SP_EXPECT_STR(sp_err_msg(), "unsafe SSH host");
	sp_err_clear();
	config->host = "h";
	config->remote_root = "rel";
	SP_EXPECT_INT(training_execution_configuration_validate(config), -1);
	SP_EXPECT_STR(sp_err_msg(), "unsafe remote training root");
	sp_err_clear();

	SP_EXPECT_STR(ssh_training_launcher_remote_directory(make_launcher(&fake), JOB_ID), REMOTE);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_status);
	SP_RUN(test_validation);

	return sp_test_report();
}
