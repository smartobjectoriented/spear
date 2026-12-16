/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the training-host diagnostics over a scripted ssh runner. */

#include <client/models/inference_service.h>
#include <client/models/remote_readiness.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/training/training_launcher.h>
#include <client/training/training_store.h>

/**
 * @brief A runner that answers as a healthy host.
 */

class HealthyHostRunner : public TrainingLauncherCommandRunner {
public:
	struct training_launcher_command_result *run(const Strv *argv, const char *input_text,
						     int64_t timeout) override;
};

/**
 * @brief Answers every ssh command as a healthy host whose probe prints a
 *        fixed inventory.
 *
 * @param argv        The command.
 * @param input_text  The remote script, or NULL for the connection checks.
 * @param timeout     Ignored.
 * @return The result.
 */

struct training_launcher_command_result *HealthyHostRunner::run(const Strv *argv,
							      const char *input_text, int64_t timeout)
{
	struct training_launcher_command_result *r =
		SP_NEW(struct training_launcher_command_result);

	r->returncode = 0;
	r->stderr_text = "";
	r->stdout_text = input_text
		? "python=Python 3.12.3\naxolotl_available=yes\ncuda=available\n"
		  "gpu=NVIDIA A100, 81920, 1000, 80920, 3, 550.1\ntraining_root=usable\n"
		  "disk_available_kib=104857600\npackage=torch:2.10.1\n"
		  "package=transformers:4.50\npackage=peft:0.15\nnoise line\n"
		: "";

	return r;
}

/**
 * @brief The verdict, its reasons and the derived checks match the original's.
 */

static void test_inspect(void)
{
	TrainingLauncherCommandRunner *runner = new HealthyHostRunner();
	TrainingExecutionConfiguration *c = TrainingExecutionConfiguration::create();
	RemoteReadinessReport *report;
	SshRemoteProbe *probe;

	c->host = "gpu1";
	c->remote_root = "/srv/train";
	c->interpreter_executable = "/usr/bin/python3";
	c->axolotl_executable = "/usr/bin/axolotl";
	c->inference_service_type = "disabled";
	c->minimum_free_vram_gib = spv_float(40.0);
	c->minimum_model_storage_gib = spv_float(200.0);
	probe = SshRemoteProbe::create(c, runner, REMOTE_READINESS_SSH_REMOTE_PROBE_TIMEOUT);
	SP_EXPECT(probe != NULL);
	report = probe->inspect();

	SP_EXPECT_STR(report->state, "BLOCKED");
	SP_EXPECT_STR(sp_join(",", report->reasons),
		      "bitsandbytes_missing,pytorch_too_old,model_revision_missing");
	SP_EXPECT_STR(spv_get_str(report->checks, "current_gpu_availability"), "AVAILABLE");
	SP_EXPECT_STR(spv_get_str(report->checks, "hardware_capacity"), "READY");
	SP_EXPECT_STR(spv_get_str(report->checks, "model_storage_capacity"), "INSUFFICIENT");
	SP_EXPECT_STR(spv_get_str(report->checks, "environment_fingerprint"),
		      "8494c7365bb0766a4e51b445e30af9d593be8c8dda03026c96fe3f0b254395f9");
	SP_EXPECT_STR(spv_get_str(spv_get(report->checks, "ssh"), "detail"),
		      "non-interactive SSH succeeded");
	SP_EXPECT(!spv_has(report->checks, "noise line"));
}

/**
 * @brief A saved verdict reads back; another schema reads as no verdict.
 */

static void test_cache_round_trip(void)
{
	char *dir = sp_fs_mkdtemp("rr-", NULL, NULL);
	RemoteReadinessReport *report, *back;
	TrainingStore store = { 0 };
	char *path;

	report = RemoteReadinessReport::create("READY", Strv::of("x", NULL),
					     spv_dict_of("k", spv_int(1), NULL), "h",
					     "2026-01-01T00:00:00+00:00");
	path = remote_readiness_save_remote_readiness_at(dir, report);
	SP_EXPECT(path != NULL);
	SP_EXPECT_STR(sp_fs_read_text(path),
		      "{\"checked_at\":\"2026-01-01T00:00:00+00:00\",\"checks\":{\"k\":1},"
		      "\"host\":\"h\",\"reasons\":[\"x\"],\"schema_version\":1,\"state\":\"READY\"}\n");
	store.root = dir;
	back = remote_readiness_load_cached_remote_readiness(&store);
	SP_EXPECT(back && sp_streq(back->host, "h"));
	sp_fs_write_text(path, "{\"schema_version\": 2}");
	SP_EXPECT(remote_readiness_load_cached_remote_readiness(&store) == NULL);
	SP_EXPECT(!sp_err());
	sp_fs_rmtree(dir, true);
}

/**
 * @brief The test double stops, refuses and counts as configured.
 */

static void test_fake_controller(void)
{
	struct fake_inference_service_controller_opts opts =
		FAKE_INFERENCE_SERVICE_CONTROLLER_OPTS_INIT;
	FakeInferenceServiceController *fake;

	opts.release_ok = false;
	fake = FakeInferenceServiceController::create(&opts);
	SP_EXPECT_STR(fake->stop()->status, "RUNNING");
	SP_EXPECT_INT(fake->stop_calls, 1);
	opts.start_ok = false;
	fake = FakeInferenceServiceController::create(&opts);
	SP_EXPECT(!fake->start());
	SP_EXPECT_STR(sp_err_msg(), "fake start failed");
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
	SP_RUN(test_inspect);
	SP_RUN(test_cache_round_trip);
	SP_RUN(test_fake_controller);

	return sp_test_report();
}
