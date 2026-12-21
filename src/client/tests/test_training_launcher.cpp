/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the SSH training launcher over a scripted runner. */

#include <common/sp_test.h>
#include <client/training/training_jobs.h>
#include <client/training/training_launcher.h>

#define JOB_ID "ftjob_aaaaaaaaaaaaaaaaaaaaaaaa"
#define REMOTE "/srv/spearka/jobs/" JOB_ID

/** A runner that answers every command with one fixed output. */

struct fake_runner {
	const char *output;
	const Strv *argv;   /**< Last command run. */
};

/**
 * @brief The runner over a fake_runner.
 */

class ScriptedRunner : public TrainingLauncherCommandRunner {
public:
	struct fake_runner *fake; /**< What it answers and remembers. */

	struct training_launcher_command_result *run(const Strv *argv, const char *input_text,
						     int64_t timeout) override;
};

/**
 * @brief Answers a command with the configured output and remembers it.
 *
 * @param argv        The command.
 * @param input_text  Ignored.
 * @param timeout     Ignored.
 * @return A successful result carrying the output.
 */

struct training_launcher_command_result *ScriptedRunner::run(const Strv *argv,
							   const char *input_text, int64_t timeout)
{
	struct fake_runner *fake = this->fake;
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

static SshTrainingLauncher *make_launcher(struct fake_runner *fake)
{
	TrainingExecutionConfiguration *config = TrainingExecutionConfiguration::create();
	ScriptedRunner *runner = new ScriptedRunner();

	config->host = "gpu.example";
	config->remote_root = "/srv/spearka";
	config->inference_service_type = "disabled";
	runner->fake = fake;

	return SshTrainingLauncher::create(config, runner);
}

/**
 * @brief Builds the running job the status calls are about.
 *
 * @return The job.
 */

static TrainingJob *make_job(void)
{
	TrainingJob *job = TrainingJob::create();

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
	StatusResult *result = make_launcher(&fake)->status(
								     make_job());

	SP_EXPECT(result != NULL);
	SP_EXPECT(result && spv_eq(result->to_val(), sp_json_loads(expected)));

	if (result && !spv_eq(result->to_val(), sp_json_loads(expected)))
		fprintf(stderr, "  got: %s\n", sp_json_dumps(result->to_val()));
}

/**
 * @brief Remote status output is parsed as the original parses it.
 */

static void test_status(void)
{
	struct fake_runner fake = { .output = "lost=1\n" };

	expect_status("started_at=2026-01-01T00:00:00Z\nterminal=1\nexit_code=0\n"
		      "completed_at=2026-01-02T00:00:00Z\n"
		      "SPEARKA_LOG:{'loss': 0.5, 'learning_rate': 0.0001, 'epoch': 1.5}\n",
		      "{\"completed_at\": \"2026-01-02T00:00:00Z\", \"exit_code\": 0, "
		      "\"identity_valid\": true, \"metrics\": {\"epoch\": 1.5, "
		      "\"learning_rate\": 0.0001, \"loss\": 0.5}, \"output_reference\": \""
		      REMOTE "/output\", \"process_running\": false, \"started_at\": "
		      "\"2026-01-01T00:00:00Z\", \"terminal\": true}");
	expect_status("running=1\nSPEARKA_LOG:step 3/10 Loss: 1.25\n",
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

	make_launcher(&fake)->status(make_job());
	SP_EXPECT_STR(sp_join(" ", fake.argv),
		      "ssh -- gpu.example sh -s -- /srv/spearka " JOB_ID " " REMOTE " 123");
}

/**
 * @brief Revisions, hosts and roots are validated with the original's messages.
 */

static void test_validation(void)
{
	TrainingExecutionConfiguration *config = TrainingExecutionConfiguration::create();
	struct fake_runner fake = { .output = "" };

	SP_EXPECT_STR(TrainingLauncher::validate_source_model_revision(
			      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"),
		      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
	SP_EXPECT(!TrainingLauncher::validate_source_model_revision("main"));
	SP_EXPECT_STR(sp_err_msg(),
		      "source model revision must be an immutable 40-64 character commit hash");
	sp_err_clear();

	config->inference_service_type = "disabled";
	config->remote_root = "/srv";
	config->host = "a b";
	SP_EXPECT_INT(config->validate(), -1);
	SP_EXPECT_STR(sp_err_msg(), "unsafe SSH host");
	sp_err_clear();
	config->host = "h";
	config->remote_root = "rel";
	SP_EXPECT_INT(config->validate(), -1);
	SP_EXPECT_STR(sp_err_msg(), "unsafe remote training root");
	sp_err_clear();

	SP_EXPECT_STR(make_launcher(&fake)->remote_directory(JOB_ID), REMOTE);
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
