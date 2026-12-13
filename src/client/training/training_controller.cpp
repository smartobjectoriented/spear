/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Operator-only training control plane over frozen bundles and launchers:
 * readiness, ingestion of recorded usage, bundle preparation, and the life
 * cycle of remote training jobs, the GPU handoff included.
 */

#include <client/training/training_controller.h>

#include <client/models/inference_service.h>
#include <client/models/remote_readiness.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <client/training/training_bundle.h>
#include <client/training/training_data.h>
#include <client/training/training_handoff.h>
#include <client/training/training_jobs.h>
#include <client/training/training_launcher.h>
#include <client/training/training_promotion.h>
#include <client/training/training_readiness.h>
#include <client/training/training_store.h>
#include <client/training/trajectory_episodes.h>

SP_EXC_DEFINE(TrainingControllerError, RuntimeError);

static const char *const method_configs[] = {
	"axolotl-sft.yml", /* TRAINING_METHOD_SFT */
	"axolotl-kto.yml", /* TRAINING_METHOD_KTO */
	"axolotl-dpo.yml", /* TRAINING_METHOD_DPO */
};
static_assert(TRAINING_METHOD_SFT == 0 && TRAINING_METHOD_KTO == 1 &&
	      TRAINING_METHOD_DPO == 2,
	      "the table follows the order of its enum");

/**
 * @brief Allocates a result with every field unset.
 *
 * @return The new result.
 */

struct training_control_result *training_control_result_new(void)
{
	struct training_control_result *self = SP_NEW(struct training_control_result);

	self->action = "";
	self->message = "";

	return self;
}

/**
 * @brief Builds a control result.
 *
 * @param ok           The command achieved what was asked.
 * @param action       Command name.
 * @param message      Line for the operator.
 * @param readiness    Readiness dict; may be NULL.
 * @param bundle_id    Bundle identifier; may be NULL.
 * @param bundle_path  Bundle directory; may be NULL.
 * @param job          Job; may be NULL.
 * @return The result.
 */

static struct training_control_result *make_result(bool ok, const char *action,
						   const char *message, sp_val *readiness,
						   const char *bundle_id, const char *bundle_path,
						   struct training_job *job)
{
	struct training_control_result *result = training_control_result_new();

	result->ok = ok;
	result->action = action;
	result->message = message;
	result->readiness = readiness;
	result->bundle_id = bundle_id;
	result->bundle_path = bundle_path;
	result->job = job;

	return result;
}

/**
 * @brief Builds a controller over a training store and a training root.
 *
 * @param training_store  Store of sealed episodes.
 * @param training_root   Directory holding bundles, jobs and the GPU lease.
 * @param opts            Options; NULL for the defaults.
 * @return The controller; NULL with a pending error on failure.
 * @exception OSError when the job store cannot be created.
 */

struct training_controller *
training_controller_new(struct training_store *training_store, const char *training_root,
			const struct training_controller_new_opts *opts)
{
	static const struct training_controller_new_opts defaults = {};
	struct training_controller *self = SP_NEW(struct training_controller);

	if (!opts)
		opts = &defaults;

	self->training_store = training_store;
	self->training_root = sp_path_resolve(training_root, false);

	if (!self->training_root)
		return NULL;

	self->job_store = training_job_store_new(sp_path_div(self->training_root, "jobs", NULL));

	if (!self->job_store)
		return NULL;

	self->execution = opts->execution;
	self->launcher = opts->launcher;
	self->remote_probe = opts->remote_probe;
	self->resource_handoff = opts->resource_handoff;
	self->bundle_configuration = opts->bundle_configuration
					     ? opts->bundle_configuration
					     : training_bundle_configuration_new();
	self->event_sink = opts->event_sink;
	self->event_sink_ctx = opts->event_sink_ctx;

	return self;
}

/**
 * @brief Gives the launcher, building the SSH one on first use.
 *
 * @param self  Controller.
 * @return The launcher; NULL with a pending error.
 * @exception TrainingControllerError when execution is not configured.
 * @exception TrainingLauncherError when the configuration does not validate.
 */

static struct training_launcher *get_launcher(struct training_controller *self)
{
	struct ssh_training_launcher *ssh;

	if (self->launcher)
		return self->launcher;

	if (!self->execution)
		return static_cast<struct training_launcher*>(sp_raise(&TrainingControllerError, "training execution is not configured"));

	ssh = ssh_training_launcher_new(self->execution, NULL);

	if (!ssh)
		return NULL;

	self->launcher = ssh_training_launcher_as_launcher(ssh);

	return self->launcher;
}

/**
 * @brief Gives the kind of a launcher, an undeclared one reading as "ssh".
 *
 * @param launcher  Launcher interface.
 * @return Its launcher type.
 */

static const char *launcher_type(const struct training_launcher *launcher)
{
	return launcher->launcher_type ? launcher->launcher_type : "ssh";
}

/**
 * @brief Gives the GPU handoff, built on first use; NULL when nothing owns the card.
 *
 * @param self    Controller.
 * @param handoff Receives the handoff, or NULL.
 * @return 0 on success, -1 with a pending error.
 * @exception TrainingLauncherError when the launcher cannot be built.
 * @exception OSError when the lease directory cannot be created.
 */

static int get_handoff(struct training_controller *self, struct training_resource_handoff **handoff)
{
	struct training_launcher *launcher;
	struct ssh_inference_service_controller *service;
	struct training_resource_lease *lease;

	*handoff = self->resource_handoff;

	if (*handoff)
		return 0;

	/*
	 * Only a real SSH launch contends with the inference service for the
	 * GPU; a fake launcher has no card to hand over.
	 */

	if (!self->execution)
		return 0;

	launcher = get_launcher(self);

	if (!launcher)
		return -1;

	if (!sp_streq(launcher_type(launcher), "ssh"))
		return 0;

	service = ssh_inference_service_controller_new(self->execution, NULL);

	if (!service)
		return -1;

	lease = training_resource_lease_new(sp_path_div(self->training_root, "assigned-gpu.lease",
							NULL));

	if (!lease)
		return -1;

	self->resource_handoff = training_resource_handoff_new(
		ssh_inference_service_controller_as_controller(service), lease);
	*handoff = self->resource_handoff;

	return 0;
}

/**
 * @brief Hands an event to the sink, when there is one.
 *
 * @param self     Controller.
 * @param event    Event name.
 * @param details  Dict of details.
 */

static void emit(struct training_controller *self, const char *event, sp_val *details)
{
	if (self->event_sink)
		self->event_sink(self->event_sink_ctx, event, details);
}

/**
 * @brief Reads the training method an operator named.
 *
 * @param value   "sft", "kto" or "dpo" in any case; NULL for SFT.
 * @param method  Receives the method.
 * @return 0 on success, -1 with a pending error.
 * @exception TrainingControllerError when the name is unknown.
 */

static int parse_method(const char *value, enum training_method *method)
{
	if (!value) {
		*method = TRAINING_METHOD_SFT;

		return 0;
	}

	if (!training_method_parse(sp_upper(value), method))
		return SP_RAISE_INT(&TrainingControllerError, "method must be sft, kto, or dpo");

	return 0;
}

/**
 * @brief Gives the readiness stage a training method depends on.
 *
 * @param report  Readiness dict.
 * @param method  Training method.
 * @return The stage dict; NULL with KeyError pending when it is absent.
 */

static sp_val *method_stage(const sp_val *report, enum training_method method)
{
	static const char *const keys[] = {
		"sft", /* TRAINING_METHOD_SFT */
		"unpaired_preference", /* TRAINING_METHOD_KTO */
		"paired_preference", /* TRAINING_METHOD_DPO */
	};
static_assert(TRAINING_METHOD_SFT == 0 && TRAINING_METHOD_KTO == 1 &&
	      TRAINING_METHOD_DPO == 2,
	      "the table follows the order of its enum");

	if (!spv_has(report, keys[method]))
		return static_cast<sp_val*>(sp_raise(&KeyError, "%s", sp_repr(keys[method])));

	return spv_get(report, keys[method]);
}

/**
 * @brief Reads a key that must be present, as a subscript does.
 *
 * @param value  Dict to read.
 * @param key    Key wanted.
 * @return The value; NULL with KeyError pending when it is absent (NULL is
 *         also a stored null: test sp_err()).
 */

static sp_val *need(const sp_val *value, const char *key)
{
	if (!spv_has(value, key))
		return static_cast<sp_val*>(sp_raise(&KeyError, "%s", sp_repr(key)));

	return spv_get(value, key);
}

/**
 * @brief Evaluates the readiness of the training store.
 *
 * @param self  Controller.
 * @return The readiness report as a dict; NULL with a pending error on failure.
 * @exception TrainingStoreError when an indexed episode cannot be loaded.
 */

sp_val *training_controller_readiness(struct training_controller *self)
{
	struct training_readiness_report *report;

	report = training_readiness_evaluator_evaluate(
		training_readiness_evaluator_new(self->training_store,
						 self->bundle_configuration->readiness,
						 self->bundle_configuration->governance,
						 self->bundle_configuration->split),
		NULL);

	return report ? training_readiness_report_to_val(report) : NULL;
}

/**
 * @brief Gives a value of a nested readiness dict, "UNKNOWN" when it is absent.
 *
 * @param data   Readiness dict.
 * @param stage  Stage key.
 * @return The stage's state.
 */

static sp_val *stage_state(const sp_val *data, const char *stage)
{
	sp_val *value = spv_get(data, stage);

	if (!spv_has(data, stage))
		return spv_str("UNKNOWN");

	return spv_has(value, "state") ? spv_get(value, "state") : spv_str("UNKNOWN");
}

/**
 * @brief Copies a remote report with other checks.
 *
 * @param report  Report to copy.
 * @param checks  Checks of the copy.
 * @return The copy.
 */

static struct remote_readiness_report *with_checks(const struct remote_readiness_report *report,
						   sp_val *checks)
{
	struct remote_readiness_report *copy = SP_NEW(struct remote_readiness_report);

	*copy = *report;
	copy->checks = checks;

	return copy;
}

/**
 * @brief Runs the local checks, and optionally one bounded fresh remote probe.
 *
 * Probing the remote host is never implicit: without remote the last cached
 * verdict is returned, however old it is. A fresh probe also asks a reachable
 * host who holds the GPU, and is cached.
 *
 * @param self           Controller.
 * @param remote         Probes the training host over SSH.
 * @param remote_report  Receives the remote verdict, or NULL when none was
 *                       ever cached; may itself be NULL.
 * @return The local report, data readiness included; NULL with a pending
 *         error on failure.
 * @exception TrainingLauncherError when the execution configuration does not
 *            validate for a remote probe.
 * @exception OSError when the verdict cannot be cached.
 */

struct local_doctor_report *
training_controller_doctor(struct training_controller *self, bool remote,
			   struct remote_readiness_report **remote_report)
{
	struct training_execution_configuration *configuration;
	struct ssh_inference_service_controller *controller;
	struct inference_service_result *service = NULL;
	struct remote_readiness_report *report;
	struct local_doctor_report *local;
	struct ssh_remote_probe *probe;
	const char *revision;
	const char *kind;
	sp_val *checks;
	sp_val *data;
	sp_val *ssh;

	if (remote_report)
		*remote_report = NULL;

	revision = self->bundle_configuration->model->revision;

	if (sp_empty(revision))
		revision = self->execution ? self->execution->source_model_revision : NULL;

	local = remote_readiness_local_doctor(self->training_store, self->training_root,
					      self->execution, revision);

	if (!local)
		return NULL;

	/*
	 * Data readiness is folded into the local report so one command answers
	 * both "can this host launch" and "is there anything to launch with".
	 */

	data = training_controller_readiness(self);

	if (!data)
		return NULL;

	checks = spv_copy(local->checks);

	if (!spv_is_dict(checks))
		checks = spv_dict();

	spv_set(checks, "data_readiness",
		spv_dict_of("sft", stage_state(data, "sft"),
			    "unpaired", stage_state(data, "unpaired_preference"),
			    "paired", stage_state(data, "paired_preference"),
			    "recommendation", spv_has(data, "recommendation")
						      ? spv_get(data, "recommendation")
						      : spv_str("UNKNOWN"),
			    NULL));
	local = local_doctor_report_new(checks, local->state, local->reasons);

	/*
	 * Probing the remote host is never implicit: without remote the last
	 * cached verdict is returned, however old it is.
	 */

	if (!remote) {
		report = remote_readiness_load_cached_remote_readiness(self->training_store);

		if (!report && sp_err())
			return NULL;

		if (remote_report)
			*remote_report = report;

		return local;
	}

	configuration = self->execution ? self->execution : training_execution_configuration_new();
	probe = self->remote_probe ? self->remote_probe
				   : ssh_remote_probe_new(configuration, NULL, 20);

	if (!probe)
		return NULL;

	report = ssh_remote_probe_inspect(probe);

	if (!report)
		return NULL;

	/*
	 * Who currently holds the GPU decides whether a launch may proceed, so a
	 * reachable host is asked about its inference service as well.
	 */

	ssh = spv_get(report->checks, "ssh");

	if (sp_streq(spv_get_str(ssh, "status"), "ok") &&
	    !sp_streq(configuration->inference_service_type, "disabled")) {
		kind = configuration->inference_service_type;
		controller = ssh_inference_service_controller_new(configuration, NULL);

		if (controller)
			service = ssh_inference_service_controller_status(controller);

		checks = spv_copy(report->checks);

		if (service) {
			const char *owner;

			spv_set(checks, "inference_service",
				spv_dict_of("status", spv_str(service->status),
					    "health", spv_str(service->health),
					    "identity_verified",
					    spv_bool(service->identity_verified),
					    "controller", spv_str(kind),
					    NULL));

			/*
			 * Only a service this harness can positively identify
			 * counts as a workload it may stop; anything else is
			 * BUSY_UNKNOWN, which start refuses rather than displacing.
			 */

			if (sp_streq(service->status, "RUNNING") && service->identity_verified)
				owner = "BUSY_BY_MANAGED_INFERENCE";
			else if (sp_streq(spv_get_str(report->checks, "current_gpu_availability"),
					  "BUSY"))
				owner = "BUSY_UNKNOWN";
			else
				owner = "AVAILABLE";

			spv_set_str(checks, "gpu_workload_owner", owner);
			report = with_checks(report, checks);
		} else if (sp_err_is(&InferenceServiceError) || sp_err_is(&OSError)) {
			/*
			 * An unanswerable service is treated as an unknown owner,
			 * which is the conservative reading: it may well be using
			 * the card.
			 */

			sp_err_clear();
			spv_set(checks, "inference_service",
				spv_dict_of("status", spv_str("UNKNOWN"),
					    "health", spv_str("UNKNOWN"),
					    "identity_verified", spv_bool(false),
					    "controller", spv_str(kind),
					    NULL));
			spv_set_str(checks, "gpu_workload_owner", "BUSY_UNKNOWN");
			report = with_checks(report, checks);
		} else {
			return NULL;
		}
	}

	if (!remote_readiness_save_remote_readiness(self->training_store, report))
		return NULL;

	if (remote_report)
		*remote_report = report;

	return local;
}

/**
 * @brief Gives the bundle configuration a command runs under.
 *
 * @param self   Controller.
 * @param force  Relaxes the readiness thresholds, and only those.
 * @return A configuration derived from the controller's, which is left untouched.
 */

static struct training_bundle_configuration *configuration_for(struct training_controller *self,
								bool force)
{
	struct training_bundle_configuration *config = SP_NEW(struct training_bundle_configuration);
	struct source_model_profile *model = SP_NEW(struct source_model_profile);
	struct training_readiness_policy *readiness;

	*config = *self->bundle_configuration;
	*model = *config->model;

	if (self->execution && !sp_empty(self->execution->source_model_revision))
		model->revision = self->execution->source_model_revision;

	if (force) {
		/*
		 * Threshold override only. Governance, checksums, structure, and
		 * model validation remain exactly the production policies.
		 */

		readiness = SP_NEW(struct training_readiness_policy);
		*readiness = *config->readiness;
		readiness->sft_smoke_train_samples = 1;
		readiness->minimum_validation_samples = 0;
		readiness->minimum_test_samples = 0;
		readiness->unpaired_smoke_per_class = 1;
		readiness->paired_smoke_pairs = 1;
		readiness->allow_preference_without_sft_baseline = true;
		config->readiness = readiness;
	}

	config->model = model;

	return config;
}

/**
 * @brief Turns what usage recorded into episodes the dataset builders can read.
 *
 * Nothing here judges anything: the verdict was decided when the turn ran.
 * Each row is scrubbed and promoted before it reaches the store. Converting
 * twice is safe: an episode's identifier comes from its content.
 *
 * @param self  Controller.
 * @param path  Trajectory file, one JSON row per line.
 * @return The result, whose message counts what was stored, refused and
 *         skipped; NULL with a pending error on failure.
 * @exception TrainingControllerError when path is not a file.
 * @exception TrainingStoreError when an episode cannot be saved.
 */

struct training_control_result *training_controller_ingest(struct training_controller *self,
							   const char *path)
{
	struct trajectory_episodes_rows_from_file_result *item;
	struct promotion_decision *decision;
	struct training_episode *episode;
	struct sp_strv *problems = sp_strv_new();
	struct sp_vec *rows;
	char *source = sp_path_pure(path);
	char *detail;
	char *counts;
	int64_t stored = 0;
	int64_t skipped = 0;
	int64_t refused = 0;
	int64_t positive = 0;
	size_t i;

	if (!sp_fs_is_file(source))
		return static_cast<struct training_control_result*>(sp_raise(&TrainingControllerError, "no trajectory file at %s", source));

	emit(self, "finetune_ingest_started", spv_dict_of("source", spv_str(source), NULL));

	/*
	 * Conversion says what the row IS; promotion says what may be done with
	 * it. Both run here, so nothing unscrubbed reaches the store and nothing
	 * unverified is ever labelled worth imitating.
	 */

	rows = trajectory_episodes_rows_from_file(source);

	if (!rows)
		return NULL;

	for (i = 0; i < rows->len; i++) {
		item = static_cast<struct trajectory_episodes_rows_from_file_result*>(rows->items[i]);

		if (item->error) {
			skipped++;

			if (problems->len < 3)
				sp_strv_push(problems, item->error);

			continue;
		}

		decision = training_promotion_promote(item->row, NULL, &episode);

		if (!decision) {
			if (!sp_err_is(&TrajectoryConversionError))
				return NULL;

			skipped++;

			if (problems->len < 3)
				sp_strv_push(problems, sp_err_msg());

			sp_err_clear();
			continue;
		}

		if (!episode) {
			refused++;

			if (problems->len < 3)
				sp_strv_push(problems, promotion_decision_describe(decision));

			continue;
		}

		if (!training_store_save_episode(self->training_store, episode))
			return NULL;

		stored++;
		positive += decision->positive ? 1 : 0;
	}

	emit(self, "finetune_ingest_finished",
	     spv_dict_of("stored", spv_int(stored), "skipped", spv_int(skipped),
			 "refused", spv_int(refused), "positive", spv_int(positive), NULL));

	detail = const_cast<char*>(problems->len ? sp_cat("; ", sp_join("; ", problems), NULL) : "");
	counts = sp_fmt("%lld episode(s) stored (%lld to imitate), %lld refused, "
			"%lld row(s) skipped",
			(long long)stored, (long long)positive, (long long)refused,
			(long long)skipped);

	return make_result(skipped == 0 && refused == 0, "ingest",
			   sp_fmt("Ingested %s: %s%s", source, counts, detail), NULL, NULL, NULL,
			   NULL);
}

/**
 * @brief Prepares a bundle for an already parsed method.
 *
 * @param self      Controller.
 * @param selected  Training method.
 * @param force     Relaxes the readiness thresholds.
 * @return As training_controller_prepare().
 */

static struct training_control_result *prepare_method(struct training_controller *self,
						      enum training_method selected, bool force)
{
	const char *method = training_method_str(selected);
	struct training_bundle_builder *builder;
	const char *path = NULL;
	char *text;
	char *config_path;
	char *reasons;
	sp_val *manifest;
	sp_val *readiness;
	sp_val *stage;
	sp_val *level;
	sp_val *source;
	sp_val *revision;
	sp_val *bundle_id;
	bool ready;

	emit(self, "finetune_prepare_started", spv_dict_of("method", spv_str(method), NULL));

	builder = training_bundle_builder_new(self->training_store, configuration_for(self, force),
					      NULL);

	if (!builder || !training_bundle_builder_freeze(builder, self->training_root, false, &path))
		return NULL;

	manifest = training_bundle_validate_training_bundle(path, self->training_store);

	if (!manifest)
		return NULL;

	text = sp_fs_read_text(sp_path_div(path, "readiness.json", NULL));

	if (!text)
		return NULL;

	readiness = sp_json_loads(text);

	if (sp_err())
		return NULL;

	stage = method_stage(readiness, selected);

	if (!stage && sp_err())
		return NULL;

	config_path = sp_path_div(path, "configs", method_configs[selected], NULL);
	level = need(stage, "level");
	bundle_id = need(manifest, "bundle_id");

	if (sp_err())
		return NULL;

	/*
	 * Both halves are required: the stage may be ready and the bundle still
	 * carry no config for this method.
	 */

	ready = !spv_eq(level, spv_str(readiness_level_str(READINESS_LEVEL_NOT_READY))) &&
		sp_fs_is_file(config_path);

	emit(self, "finetune_bundle_selected",
	     spv_dict_of("bundle_id", bundle_id, "method", spv_str(method),
			 "ready", spv_bool(ready), NULL));

	reasons = sp_join(", ", spv_to_strv(spv_get(stage, "reasons")));
	source = need(manifest, "source_model");

	if (sp_err())
		return NULL;

	revision = spv_get(source, "revision");

	if (!need(stage, "state") && sp_err())
		return NULL;

	return make_result(ready, "prepare",
			   sp_fmt("Prepared bundle %s for %s. Readiness: %s / %s. Reasons: %s. "
				  "Source revision: %s.",
				  spv_to_str(bundle_id), method,
				  spv_to_str(spv_get(stage, "state")),
				  spv_to_str(level), reasons[0] ? reasons : "none",
				  spv_truthy(revision) ? spv_to_str(revision)
						       : "UNPINNED (start will refuse)"),
			   readiness, spv_to_str(bundle_id), path, NULL);
}

/**
 * @brief Freezes and validates a bundle, and reports whether a method can run on it.
 *
 * @param self    Controller.
 * @param method  "sft", "kto" or "dpo" in any case; NULL for SFT.
 * @param force   Relaxes the readiness thresholds, and only those.
 * @return The result, with the bundle and its readiness; NULL with a pending
 *         error on failure.
 * @exception TrainingControllerError when the method is unknown.
 * @exception TrainingBundleError when the bundle cannot be built or validated.
 */

struct training_control_result *training_controller_prepare(struct training_controller *self,
							    const char *method, bool force)
{
	enum training_method selected;

	if (parse_method(method, &selected) < 0)
		return NULL;

	return prepare_method(self, selected, force);
}

/**
 * @brief Hashes a file's bytes.
 *
 * @param path  File to hash.
 * @return The SHA-256 hex digest; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 */

static char *digest(const char *path)
{
	struct sp_bytes *bytes = sp_fs_read_bytes(path);

	return bytes ? sp_sha256_hex_bytes(bytes->data, bytes->len) : NULL;
}

/**
 * @brief Applies the gates a bundle must clear to be trained; force never relaxes them.
 *
 * @param self      Controller.
 * @param path      Bundle directory.
 * @param manifest  Validated manifest.
 * @param method    Training method.
 * @param checksum  Receives the digest of the configuration to run.
 * @return The configuration path; NULL with a pending error.
 * @exception TrainingControllerError naming the gate that failed.
 * @exception TrainingBundleError when the source model does not validate.
 */

static char *hard_bundle_checks(struct training_controller *self, const char *path,
				const sp_val *manifest, enum training_method method,
				char **checksum)
{
	struct source_model_profile *model;
	sp_val *source;
	sp_val *revision;
	sp_val *checksums;
	sp_val *expected;
	char *config_path;
	char *actual;

	if (spv_truthy(spv_get(manifest, "smoke_test_only")))
		return static_cast<char*>(sp_raise(&TrainingControllerError,
				"smoke/synthetic bundle cannot be remotely trained"));

	source = need(manifest, "source_model");

	if (sp_err())
		return NULL;

	model = source_model_profile_from_val(source);

	if (!model || source_model_profile_validate(model) < 0)
		return NULL;

	/*
	 * An unpinned revision would make the run irreproducible, so the source
	 * model has to name a concrete one.
	 */

	revision = spv_get(source, "revision");

	if (!spv_truthy(revision))
		return static_cast<char*>(sp_raise(&TrainingControllerError,
				"a concrete source model revision is required"));

	if (!training_launcher_validate_source_model_revision(spv_as_str(revision))) {
		char *message;

		if (!sp_err_is(&TrainingLauncherError))
			return NULL;

		message = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<char*>(sp_raise(&TrainingControllerError, "%s", message));
	}

	config_path = sp_path_div(path, "configs", method_configs[method], NULL);

	if (!sp_fs_is_file(config_path))
		return static_cast<char*>(sp_raise(&TrainingControllerError,
				"requested training configuration is not active"));

	/*
	 * The config is re-hashed against the manifest: what is launched must
	 * be the file the bundle was frozen with, not one edited since.
	 */

	checksums = need(manifest, "config_checksums");

	if (sp_err())
		return NULL;

	expected = spv_get(checksums, sp_cat("configs/", method_configs[method], NULL));
	actual = digest(config_path);

	if (!actual)
		return NULL;

	if (!spv_truthy(expected) || !spv_eq(spv_str(actual), expected))
		return static_cast<char*>(sp_raise(&TrainingControllerError,
				"training configuration checksum mismatch"));

	*checksum = actual;

	return config_path;
}

/**
 * @brief Moves a job to a status, journaling the given updates.
 *
 * @param self     Controller.
 * @param job      Job as it stands.
 * @param status   Status to reach.
 * @param event    Event name; NULL for the default one.
 * @param updates  Dict of fields to change; NULL for none.
 * @return The saved job; NULL with a pending error.
 */

static struct training_job *transition(struct training_controller *self,
				       const struct training_job *job,
				       enum training_job_status status, const char *event,
				       sp_val *updates)
{
	return training_job_store_transition(self->job_store, job, status, event, updates);
}

/**
 * @brief Gives the GPU back after a failed launch step.
 *
 * @param handoff   The handoff; may be NULL.
 * @param job       Job that took the GPU.
 * @param metadata  Handoff metadata recorded on the job.
 * @return The updated metadata (unchanged when nothing was taken); NULL
 *         with a pending error.
 */

static sp_val *restore_handoff(struct training_resource_handoff *handoff,
			       const struct training_job *job, sp_val *metadata)
{
	if (!handoff || !spv_truthy(metadata))
		return metadata;

	return training_resource_handoff_restore(handoff, job->job_id, metadata);
}

/**
 * @brief Records a failed launch step: GPU given back, job failed.
 *
 * @param self       Controller.
 * @param handoff    The handoff; may be NULL.
 * @param job        Job being launched.
 * @param metadata   Handoff metadata.
 * @param event      Event name; NULL for the default one.
 * @param failure    Failure summary, cut to 1000 characters.
 * @param message    Line for the operator.
 * @param readiness  Readiness dict.
 * @return The result; NULL with a pending error.
 */

static struct training_control_result *launch_failed(struct training_controller *self,
						     struct training_resource_handoff *handoff,
						     struct training_job *job, sp_val *metadata,
						     const char *event, const char *failure,
						     const char *message, sp_val *readiness)
{
	char *now;

	metadata = restore_handoff(handoff, job, metadata);

	if (!metadata && sp_err())
		return NULL;

	now = training_jobs_utc_now();

	if (!now)
		return NULL;

	job = transition(self, job, TRAINING_JOB_STATUS_FAILED, event,
			 spv_dict_of("failure_summary", spv_str(sp_cpslice(failure, 0, 1000)),
				     "completion_time", spv_str(now),
				     "inference_handoff", metadata ? metadata : spv_dict(), NULL));

	if (!job)
		return NULL;

	return make_result(false, "start", message, readiness, job->bundle_id, job->bundle_path,
			   job);
}

/**
 * @brief Tells whether an active job already runs this bundle, method and config.
 *
 * @param self      Controller.
 * @param bundle    Bundle identifier.
 * @param method    Training method value.
 * @param checksum  Digest of the configuration.
 * @return 0 when none does, -1 with a pending error otherwise.
 * @exception TrainingControllerError naming the equivalent job.
 */

static int refuse_duplicate(struct training_controller *self, const char *bundle,
			    const char *method, const char *checksum)
{
	struct sp_vec *jobs = training_job_store_list(self->job_store);
	const struct training_job *existing;
	size_t i;

	if (!jobs)
		return -1;

	/*
	 * The same bundle, method and config already running is a duplicate
	 * launch, which would have two jobs writing the same remote output.
	 */

	for (i = 0; i < jobs->len; i++) {
		existing = static_cast<const struct training_job*>(jobs->items[i]);

		if ((sp_streq(existing->status, "STARTING") ||
		     sp_streq(existing->status, "RUNNING") ||
		     sp_streq(existing->status, "PREFLIGHT")) &&
		    sp_streq(existing->bundle_id, bundle) && sp_streq(existing->method, method) &&
		    sp_streq(existing->training_config_checksum, checksum))
			return SP_RAISE_INT(&TrainingControllerError,
					    "equivalent job already active: %s", existing->job_id);
	}

	return 0;
}

/**
 * @brief Checks the cached remote verdict before a real SSH launch.
 *
 * @param self     Controller.
 * @param force    Acknowledges remote warnings.
 * @param refusal  Receives the refusal message, or NULL to go on.
 * @return 0 on success, -1 with a pending error.
 */

static int remote_gate(struct training_controller *self, bool force, const char **refusal)
{
	struct remote_readiness_report *remote;
	const char *owner;
	char *reason;

	*refusal = NULL;
	remote = remote_readiness_load_cached_remote_readiness(self->training_store);

	if (!remote && sp_err())
		return -1;

	if (!remote || (!sp_streq(remote->state, "READY") && !sp_streq(remote->state, "WARNING"))) {
		if (!remote) {
			reason = (char*)"remote_readiness_unknown";
		} else {
			reason = sp_join(",", remote->reasons);
			reason = const_cast<char*>(reason[0] ? reason : "remote_not_ready");
		}

		*refusal = sp_fmt("Fine-tuning not started: remote host is not ready (%s).",
				  reason);

		return 0;
	}

	if (sp_streq(remote->state, "WARNING") && !force) {
		*refusal = "Fine-tuning not started: remote host has warnings; use --force to "
			   "acknowledge.";

		return 0;
	}

	/*
	 * An uncontrolled workload is never displaced: the handoff can only stop
	 * a service this harness positively identified as its own.
	 */

	owner = spv_get_str(remote->checks, "gpu_workload_owner");

	if (sp_streq(owner, "BUSY_BY_OTHER_WORKLOAD") || sp_streq(owner, "BUSY_UNKNOWN")) {
		*refusal = "Fine-tuning not started: assigned GPU is busy by an uncontrolled "
			   "workload.";

		return 0;
	}

	if (sp_streq(spv_get_str(remote->checks, "model_storage_capacity"), "INSUFFICIENT"))
		*refusal = "Fine-tuning not started: model storage capacity is insufficient.";

	return 0;
}

/**
 * @brief Reads an integer metric the way the int constructor does, 0 when absent.
 *
 * @param metrics  Metrics dict.
 * @param key      Metric name.
 * @return The value.
 */

static int64_t metric(const sp_val *metrics, const char *key)
{
	return spv_has(metrics, key) ? spv_as_int(spv_get(metrics, key), 0) : 0;
}

/**
 * @brief Gives a job's stored dict with one field replaced.
 *
 * @param job    Job to copy.
 * @param key    Field to replace.
 * @param value  Its new value.
 * @return The dict, ready for training_job_from_val().
 */

static sp_val *job_with(const struct training_job *job, const char *key, sp_val *value)
{
	sp_val *payload = training_job_to_val(job);

	spv_set(payload, key, value);

	return payload;
}

/**
 * @brief Launches a training job, or says why it was not launched.
 *
 * Checks data and remote readiness, prepares the bundle, records the job,
 * takes the GPU from the inference service, runs the remote preflight and
 * starts the detached process. A refusal or a failed step is reported in the
 * result; whatever was taken is given back.
 *
 * @param self    Controller.
 * @param method  "sft", "kto" or "dpo" in any case; NULL for SFT.
 * @param force   Acknowledges warnings and relaxes thresholds; never the hard
 *                bundle checks.
 * @return The result, with the job once one was recorded; NULL with a pending
 *         error on failure.
 * @exception TrainingControllerError when the method is unknown, execution is
 *            not configured, the bundle fails a hard check or an equivalent
 *            job is already active.
 * @exception TrainingBundleError when the bundle cannot be built or validated.
 * @exception TrainingJobError when the job record cannot be written.
 */

struct training_control_result *training_controller_start(struct training_controller *self,
							  const char *method, bool force)
{
	const char *not_ready = readiness_level_str(READINESS_LEVEL_NOT_READY);
	struct training_control_result *prepared;
	struct training_resource_handoff *handoff = NULL;
	struct training_launcher *launcher;
	struct ssh_training_launcher *ssh;
	struct handoff_result *acquired;
	struct preflight_result *preflight;
	struct start_result *started;
	struct training_job *job;
	enum training_method selected;
	const char *refusal;
	const char *gpu_uuid;
	const char *wrapper;
	const char *failure;
	const char *path;
	char *config_path;
	char *config_checksum = NULL;
	char *job_id;
	char *remote;
	char *bundle_checksum;
	char *now;
	char *reasons;
	sp_val *initial;
	sp_val *initial_stage;
	sp_val *metrics;
	sp_val *manifest;
	sp_val *readiness;
	sp_val *stage;
	sp_val *source;
	sp_val *metadata = spv_dict();
	sp_val *checksums;
	int64_t available;

	if (parse_method(method, &selected) < 0)
		return NULL;

	initial = training_controller_readiness(self);

	if (!initial)
		return NULL;

	initial_stage = method_stage(initial, selected);

	if (sp_err())
		return NULL;

	metrics = spv_has(initial_stage, "metrics") ? spv_get(initial_stage, "metrics")
						     : spv_dict();

	/*
	 * KTO trains on both labels, so its sample count is the two classes
	 * together; the others count only what was auto-approved.
	 */

	if (selected == TRAINING_METHOD_KTO)
		available = metric(metrics, "positive") + metric(metrics, "negative");
	else
		available = metric(metrics, "auto_approved");

	need(initial_stage, "state");
	need(initial_stage, "level");

	if (sp_err())
		return NULL;

	/*
	 * No data at all is refused even under force: the override relaxes
	 * thresholds, and there is no threshold below zero samples.
	 */

	if (available == 0) {
		reasons = sp_join(", ", spv_to_strv(spv_get(initial_stage, "reasons")));

		if (!need(initial, "recommendation") && sp_err())
			return NULL;

		return make_result(false, "start",
				   sp_fmt("Fine-tuning not started. %s readiness: %s / %s. "
					  "Reason: %s. Recommendation: %s.",
					  training_method_str(selected),
					  spv_to_str(spv_get(initial_stage, "state")),
					  spv_to_str(spv_get(initial_stage, "level")),
					  reasons[0] ? reasons : "no_training_samples",
					  spv_to_str(spv_get(initial, "recommendation"))),
				   initial, NULL, NULL, NULL);
	}

	if (spv_eq(spv_get(initial_stage, "level"), spv_str(not_ready)) && !force)
		return make_result(false, "start", "Fine-tuning not started: stage is not ready.",
				   initial, NULL, NULL, NULL);

	/*
	 * A real SSH launch must have a recent operator-triggered remote doctor
	 * result. Fake launchers are intentionally exempt for deterministic tests.
	 */

	if (self->execution) {
		launcher = get_launcher(self);

		if (!launcher)
			return NULL;

		if (sp_streq(launcher_type(launcher), "ssh")) {
			if (remote_gate(self, force, &refusal) < 0)
				return NULL;

			if (refusal)
				return make_result(false, "start", refusal, initial, NULL, NULL,
						   NULL);
		}
	}

	prepared = prepare_method(self, selected, force);

	if (!prepared)
		return NULL;

	path = sp_path_pure(sp_or(prepared->bundle_path, ""));
	manifest = training_bundle_validate_training_bundle(path, self->training_store);

	if (!manifest)
		return NULL;

	config_path = hard_bundle_checks(self, path, manifest, selected, &config_checksum);

	if (!config_path)
		return NULL;

	readiness = spv_truthy(prepared->readiness) ? prepared->readiness : initial;
	stage = method_stage(readiness, selected);

	if (sp_err())
		return NULL;

	if (spv_eq(spv_get(stage, "level"), spv_str(not_ready)))
		return make_result(false, "start",
				   "Fine-tuning not started: stage remains not ready.",
				   readiness, NULL, NULL, NULL);

	launcher = get_launcher(self);

	if (!launcher)
		return NULL;

	if (refuse_duplicate(self, spv_to_str(spv_get(manifest, "bundle_id")),
			     training_method_str(selected), config_checksum) < 0)
		return NULL;

	job_id = training_job_store_new_job_id(NULL);
	ssh = ssh_training_launcher_from_launcher(launcher);

	if (ssh) {
		remote = ssh_training_launcher_remote_directory(ssh, job_id);

		if (!remote)
			return NULL;
	} else {
		remote = sp_cat("fake://jobs/", job_id, NULL);
	}

	/*
	 * The job records everything the run is pinned to, so its provenance
	 * survives independently of the bundle directory.
	 */

	bundle_checksum = digest(sp_path_div(path, "checksums.sha256", NULL));

	if (!bundle_checksum)
		return NULL;

	source = need(manifest, "source_model");
	need(source, "base_model");
	need(source, "revision");
	checksums = need(manifest, "dataset_checksums");

	if (sp_err())
		return NULL;

	job = training_job_new();
	job->job_id = job_id;
	job->method = training_method_str(selected);
	job->bundle_id = spv_to_str(spv_get(manifest, "bundle_id"));
	job->bundle_path = path;
	job->bundle_checksum = bundle_checksum;
	job->training_config_checksum = config_checksum;
	job->source_model = spv_as_str(spv_get(source, "base_model"));
	job->source_model_revision = spv_as_str(spv_get(source, "revision"));
	job->dataset_checksums = spv_deepcopy(checksums);
	job->launcher_type = launcher_type(launcher);
	job->target_host = self->execution ? self->execution->host : "fake";
	job->remote_job_directory = remote;
	job->output_reference = sp_cat(remote, "/output", NULL);
	job->logs_reference = sp_cat(remote, "/logs/train.log", NULL);
	job->readiness_override = force;

	if (training_job_validate(job) < 0 || !training_job_store_create(self->job_store, job))
		return NULL;

	/*
	 * Taking the GPU means stopping the inference service, which is recorded
	 * on the job so it can be restored however the run ends.
	 */

	if (get_handoff(self, &handoff) < 0)
		return NULL;

	if (handoff) {
		gpu_uuid = self->execution ? self->execution->cuda_visible_devices : NULL;

		if (sp_empty(gpu_uuid) && !sp_streq(launcher_type(launcher), "ssh"))
			gpu_uuid = "fake-gpu";

		/*
		 * Without a GPU identity the lease cannot name what it holds, and
		 * a handoff that cannot be named cannot be safely reversed.
		 */

		if (sp_empty(gpu_uuid)) {
			now = training_jobs_utc_now();

			if (!now)
				return NULL;

			job = transition(self, job, TRAINING_JOB_STATUS_FAILED, NULL,
					 spv_dict_of("failure_summary",
						     spv_str("assigned GPU UUID is required for "
							     "handoff"),
						     "completion_time", spv_str(now), NULL));

			if (!job)
				return NULL;

			return make_result(false, "start",
					   "Training handoff refused: GPU identity is missing.",
					   readiness, job->bundle_id, job->bundle_path, job);
		}

		acquired = training_resource_handoff_acquire(handoff, job->job_id, gpu_uuid);

		if (!acquired)
			return NULL;

		now = training_jobs_utc_now();

		if (!now)
			return NULL;

		/* A handoff injected without an execution configuration names no service. */

		wrapper = self->execution ? self->execution->inference_service_wrapper : NULL;
		metadata = spv_dict_of(
			"service_identity", spv_str(wrapper),
			"before_status", spv_str(acquired->was_running ? "RUNNING" : "STOPPED"),
			"stopped_by_job", spv_bool(acquired->stopped_by_job),
			"restart_required", spv_bool(acquired->restart_required),
			"stop_timestamp", acquired->stopped_by_job ? spv_str(now) : NULL, NULL);

		job = training_job_from_val(job_with(job, "inference_handoff", metadata));

		if (!job || !training_job_store_save(self->job_store, job,
						     "finetune_inference_handoff", NULL))
			return NULL;

		if (!acquired->ok) {
			now = training_jobs_utc_now();

			if (!now)
				return NULL;

			job = transition(self, job, TRAINING_JOB_STATUS_FAILED, NULL,
					 spv_dict_of("failure_summary", spv_str(acquired->message),
						     "completion_time", spv_str(now), NULL));

			if (!job)
				return NULL;

			return make_result(false, "start",
					   sp_fmt("Training handoff refused: %s.",
						  acquired->message),
					   readiness, job->bundle_id, job->bundle_path, job);
		}
	}

	job = transition(self, job, TRAINING_JOB_STATUS_PREFLIGHT, "finetune_preflight_started",
			 NULL);

	if (!job)
		return NULL;

	emit(self, "finetune_preflight_started",
	     spv_dict_of("job_id", spv_str(job->job_id), NULL));

	/*
	 * The preflight measures the remote host rather than trusting the
	 * bundle's own hardware table, which is why it runs before starting.
	 */

	preflight = launcher->preflight(launcher->self, job, path, sp_path_name(config_path));

	if (preflight) {
		failure = preflight->summary;
	} else {
		if (!sp_err_is(&Exception))
			return NULL;

		failure = sp_strdup(sp_err_msg());
		sp_err_clear();
	}

	if (!preflight || !preflight->success || !preflight->checksum_verified)
		return launch_failed(self, handoff, job, metadata, "finetune_preflight_failed",
				     failure, sp_fmt("Preflight failed: %s", failure), readiness);

	if (sp_streq(spv_get_str(preflight->hardware, "vram_feasibility"),
		     vram_feasibility_str(VRAM_FEASIBILITY_LIKELY_DOES_NOT_FIT)) && !force)
		return launch_failed(self, handoff, job, metadata, NULL,
				     "remote hardware likely does not fit",
				     "Remote hardware likely does not fit; use --force to "
				     "acknowledge.", readiness);

	job = transition(self, job, TRAINING_JOB_STATUS_STARTING, NULL,
			 spv_dict_of("training_library_metadata",
				     spv_dict_of("axolotl_version",
						 spv_str(sp_empty(preflight->axolotl_version)
								 ? "unknown"
								 : preflight->axolotl_version),
						 NULL),
				     "hardware_metadata", spv_copy(preflight->hardware), NULL));

	if (!job)
		return NULL;

	/*
	 * A raised launch and a launch that reports failure are the same
	 * outcome here: the job failed and the GPU has to go back.
	 */

	started = launcher->start(launcher->self, job, path, sp_path_name(config_path));

	if (!started) {
		if (!sp_err_is(&Exception))
			return NULL;

		failure = sp_strdup(sp_err_msg());
		sp_err_clear();

		return launch_failed(self, handoff, job, metadata, "finetune_job_failed", failure,
				     "Training launch failed.", readiness);
	}

	if (!started->success)
		return launch_failed(self, handoff, job, metadata, "finetune_job_failed",
				     sp_or(started->summary, ""), "Training launch failed.",
				     readiness);

	now = training_jobs_utc_now();

	if (!now)
		return NULL;

	job = transition(self, job, TRAINING_JOB_STATUS_RUNNING, "finetune_job_started",
			 spv_dict_of("remote_process_identity", spv_copy(started->process_identity),
				     "start_time", spv_str(now), NULL));

	if (!job)
		return NULL;

	return make_result(true, "start", sp_fmt("Training job %s is RUNNING.", job->job_id),
			   readiness, job->bundle_id, job->bundle_path, job);
}

/**
 * @brief Finds the job an operator meant, which is only implicit when exactly one fits.
 *
 * @param self         Controller.
 * @param job_id       Identifier; NULL to pick the only candidate.
 * @param active_only  Considers only jobs that are still in flight.
 * @return The job; NULL with a pending error.
 * @exception TrainingControllerError when none or several jobs fit.
 * @exception TrainingJobError when the named job cannot be loaded.
 */

static struct training_job *resolve_job(struct training_controller *self, const char *job_id,
					bool active_only)
{
	struct sp_vec *jobs;
	struct sp_vec *active;
	const struct training_job *job;
	size_t i;

	if (!sp_empty(job_id))
		return training_job_store_load(self->job_store, job_id);

	jobs = training_job_store_list(self->job_store);

	if (!jobs)
		return NULL;

	if (active_only) {
		active = sp_vec_new();

		for (i = 0; i < jobs->len; i++) {
			job = static_cast<const struct training_job*>(jobs->items[i]);

			if (sp_streq(job->status, "PREFLIGHT") ||
			    sp_streq(job->status, "STARTING") ||
			    sp_streq(job->status, "RUNNING") ||
			    sp_streq(job->status, "STOPPING"))
				sp_vec_push(active, (void *)job);
		}

		jobs = active;
	}

	if (jobs->len != 1)
		return static_cast<struct training_job*>(sp_raise(&TrainingControllerError, "%s",
				jobs->len ? "specify a job ID" : "no training job exists"));

	return static_cast<struct training_job*>(jobs->items[0]);
}

/**
 * @brief Gives the GPU back once when a job ends, if this controller holds a handoff.
 *
 * The recorded attempt is what keeps this idempotent.
 *
 * @param self  Controller.
 * @param job   Job that ended.
 * @return The handoff metadata to record; NULL with a pending error.
 */

static sp_val *restore_once(struct training_controller *self, const struct training_job *job)
{
	sp_val *handoff = job->inference_handoff;

	if (self->resource_handoff && spv_truthy(handoff) &&
	    !spv_truthy(spv_get(handoff, "restart_attempted")))
		return training_resource_handoff_restore(self->resource_handoff, job->job_id,
							  handoff);

	return handoff ? handoff : spv_dict();
}

/**
 * @brief Reconciles one job against the remote process that is actually running.
 *
 * @param self  Controller.
 * @param job   Job as last recorded.
 * @return The job, updated and saved when its state changed; NULL with a
 *         pending error on failure.
 * @exception TrainingControllerError when no launcher can be built.
 * @exception TrainingLauncherError when the remote status cannot be read.
 * @exception TrainingJobError when the new state cannot be recorded.
 */

struct training_job *training_controller_refresh(struct training_controller *self,
						 struct training_job *job)
{
	struct training_launcher *launcher;
	struct status_result *result;
	enum training_job_status status;
	enum training_job_status current;
	const char *event;
	char *now;
	sp_val *handoff;

	if (!sp_streq(job->status, "RUNNING") && !sp_streq(job->status, "STOPPING") &&
	    !sp_streq(job->status, "STARTING"))
		return job;

	launcher = get_launcher(self);

	if (!launcher)
		return NULL;

	result = launcher->status(launcher->self, job);

	if (!result)
		return NULL;

	if (result->terminal) {
		/*
		 * A nonzero exit is a failure unless a stop was requested, in
		 * which case it is the stop taking effect.
		 */

		if (result->exit_code && spv_eq(result->exit_code, spv_int(0)))
			status = TRAINING_JOB_STATUS_COMPLETED;
		else if (sp_streq(job->status, "STOPPING"))
			status = TRAINING_JOB_STATUS_STOPPED;
		else
			status = TRAINING_JOB_STATUS_FAILED;

		event = status == TRAINING_JOB_STATUS_COMPLETED ? "finetune_job_completed"
								: "finetune_job_failed";

		/*
		 * However the run ended, the inference service gets its GPU back
		 * -- once.
		 */

		handoff = restore_once(self, job);

		if (!handoff)
			return NULL;

		now = sp_empty(result->completed_at) ? training_jobs_utc_now()
						     : (char *)result->completed_at;

		if (!now)
			return NULL;

		return transition(self, job, status, event,
				  spv_dict_of("exit_code", spv_copy(result->exit_code),
					      "completion_time", spv_str(now),
					      "output_reference",
					      spv_str(sp_empty(result->output_reference)
							      ? job->output_reference
							      : result->output_reference),
					      "inference_handoff", handoff, NULL));
	}

	/*
	 * A running job whose process or ownership marker is gone is LOST, not
	 * failed: what became of it is genuinely unknown from here.
	 */

	if (!result->process_running || !result->identity_valid)
		return transition(self, job, TRAINING_JOB_STATUS_LOST, NULL,
				  spv_dict_of("failure_summary",
					      spv_str("remote process or ownership marker missing"),
					      NULL));

	if (spv_truthy(result->metrics) && !spv_eq(result->metrics, job->progress_metrics)) {
		if (!training_job_status_parse(job->status, &current))
			return static_cast<struct training_job*>(sp_raise(&ValueError, "%s is not a valid TrainingJobStatus",
					sp_repr(job->status)));

		return transition(self, job, current, "finetune_job_status_refreshed",
				  spv_dict_of("progress_metrics", spv_copy(result->metrics), NULL));
	}

	return job;
}

/**
 * @brief Reports data readiness, the cached remote readiness and every job, refreshed.
 *
 * Remote readiness comes from the cache only: status never reaches out over
 * SSH for it.
 *
 * @param self  Controller.
 * @param jobs  Receives a vector of struct training_job *, newest first.
 * @return The readiness dict with a remote_readiness entry; NULL with a
 *         pending error on failure.
 * @exception TrainingLauncherError when a job's remote status cannot be read.
 */

sp_val *training_controller_status(struct training_controller *self, struct sp_vec **jobs)
{
	struct remote_readiness_report *cached;
	struct training_job *job;
	struct sp_vec *listed;
	sp_val *report = training_controller_readiness(self);
	size_t i;

	*jobs = NULL;

	if (!report)
		return NULL;

	report = spv_copy(report);

	/*
	 * Remote readiness is reported from cache only: status must not reach
	 * out over SSH, which is what doctor with remote is for.
	 */

	cached = remote_readiness_load_cached_remote_readiness(self->training_store);

	if (!cached && sp_err())
		return NULL;

	spv_set(report, "remote_readiness",
		cached ? remote_readiness_report_to_val(cached)
		       : spv_dict_of("state",
				     spv_str(remote_readiness_state_str(
					     REMOTE_READINESS_STATE_UNKNOWN)),
				     "reasons",
				     spv_list_of(1, spv_str("remote_readiness_not_checked")),
				     "checked_at", NULL, NULL));

	listed = training_job_store_list(self->job_store);

	if (!listed)
		return NULL;

	*jobs = sp_vec_new();

	for (i = 0; i < listed->len; i++) {
		job = training_controller_refresh(self, static_cast<struct training_job*>(listed->items[i]));

		if (!job)
			return NULL;

		sp_vec_push(*jobs, job);
	}

	return report;
}

/**
 * @brief Lists every job after refreshing it.
 *
 * @param self  Controller.
 * @return Vector of struct training_job *, newest first; NULL with a pending
 *         error on failure.
 * @exception TrainingLauncherError when a job's remote status cannot be read.
 */

struct sp_vec *training_controller_list_jobs(struct training_controller *self)
{
	struct sp_vec *listed = training_job_store_list(self->job_store);
	struct sp_vec *jobs = sp_vec_new();
	struct training_job *job;
	size_t i;

	if (!listed)
		return NULL;

	for (i = 0; i < listed->len; i++) {
		job = training_controller_refresh(self, static_cast<struct training_job*>(listed->items[i]));

		if (!job)
			return NULL;

		sp_vec_push(jobs, job);
	}

	return jobs;
}

/**
 * @brief Loads one job and refreshes it.
 *
 * @param self    Controller.
 * @param job_id  Identifier of the job.
 * @return The job; NULL with a pending error on failure.
 * @exception TrainingJobError when the job is unknown or unrecoverable.
 * @exception TrainingLauncherError when its remote status cannot be read.
 */

struct training_job *training_controller_inspect(struct training_controller *self,
						 const char *job_id)
{
	struct training_job *job = training_job_store_load(self->job_store, job_id);

	return job ? training_controller_refresh(self, job) : NULL;
}

/**
 * @brief Asks a running job to stop.
 *
 * The job stays STOPPING until the remote process is actually gone; a later
 * refresh closes it if the stop takes longer than this call.
 *
 * @param self    Controller.
 * @param job_id  Identifier of the job; NULL when exactly one job is active.
 * @return The job, STOPPED or still STOPPING; NULL with a pending error on failure.
 * @exception TrainingControllerError when no job or several fit, or the job
 *            is not running.
 * @exception TrainingLauncherError when the validated remote stop fails.
 */

struct training_job *training_controller_stop(struct training_controller *self,
					      const char *job_id)
{
	struct training_launcher *launcher;
	struct status_result *result;
	struct training_job *job = resolve_job(self, job_id, true);
	char *now;
	sp_val *handoff;

	if (!job)
		return NULL;

	job = training_controller_refresh(self, job);

	if (!job)
		return NULL;

	if (!sp_streq(job->status, "RUNNING"))
		return static_cast<struct training_job*>(sp_raise(&TrainingControllerError, "job is not running"));

	job = transition(self, job, TRAINING_JOB_STATUS_STOPPING, "finetune_job_stop_requested",
			 NULL);

	if (!job)
		return NULL;

	launcher = get_launcher(self);

	if (!launcher)
		return NULL;

	result = launcher->stop(launcher->self, job);

	if (!result)
		return NULL;

	/*
	 * STOPPING stands until the remote process is actually gone; a later
	 * refresh closes the job if the stop takes longer than this call.
	 */

	if (result->terminal && !result->process_running) {
		handoff = restore_once(self, job);
		now = training_jobs_utc_now();

		if (!handoff || !now)
			return NULL;

		return transition(self, job, TRAINING_JOB_STATUS_STOPPED, "finetune_job_stopped",
				  spv_dict_of("completion_time", spv_str(now),
					      "inference_handoff", handoff, NULL));
	}

	return job;
}

/**
 * @brief Fetches, redacts and caches the tail of a job's training log.
 *
 * @param self    Controller.
 * @param job_id  Identifier of the job; NULL when exactly one job exists.
 * @param lines   Number of lines, 1 to 500; callers normally pass 100.
 * @return The redacted log tail; NULL with a pending error on failure.
 * @exception TrainingControllerError when lines is out of range or the job
 *            cannot be resolved.
 * @exception TrainingLauncherError when the remote log cannot be read.
 */

char *training_controller_logs(struct training_controller *self, const char *job_id,
			       int64_t lines)
{
	struct training_launcher *launcher;
	struct training_job *job;
	char *raw;
	char *content;
	sp_val *metadata = NULL;
	sp_val *redacted;

	if (lines < 1 || lines > 500)
		return static_cast<char*>(sp_raise(&TrainingControllerError,
				"log line count must be between 1 and 500"));

	job = resolve_job(self, job_id, false);

	if (!job)
		return NULL;

	launcher = get_launcher(self);

	if (!launcher)
		return NULL;

	raw = launcher->logs(launcher->self, job, lines);

	if (!raw)
		return NULL;

	/*
	 * Training logs echo the config and the environment, so they are
	 * redacted before being cached or shown.
	 */

	redacted = training_redaction_policy_redact(training_redaction_policy_new(NULL),
						    spv_str(raw), &metadata);
	content = sp_cpslice(spv_to_str(redacted), -65536, SP_END);

	if (training_job_store_cache_logs(self->job_store, job->job_id, content, 65536) < 0)
		return NULL;

	return content;
}
