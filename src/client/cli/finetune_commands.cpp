/* SPDX-License-Identifier: Apache-2.0 */
/* Strict parser and presenter for the operator-only `/finetune` command. */

#include <client/cli/finetune_commands.h>

#include <client/models/remote_readiness.h>
#include <common/sp_fs.h>
#include <common/sp_shlex.h>
#include <client/training/training_bundle.h>
#include <client/training/training_controller.h>
#include <client/training/training_jobs.h>
#include <client/training/training_launcher.h>

SP_EXC_DEFINE(FinetuneCommandError, ValueError);

/**
 * @brief Tells where the trajectory recorder writes, resolved as it resolves it.
 *
 * @return SPEAR_TRAJECTORY_FILE, else trajectories.jsonl under
 *         SPEAR_STATE_DIR, else NULL: the command then asks for the path.
 */

const char *finetune_commands_default_trajectory_file(void)
{
	const char *named = sp_env_get("SPEAR_TRAJECTORY_FILE", NULL);
	const char *state;

	if (!sp_empty(named))
		return named;

	state = sp_env_get("SPEAR_STATE_DIR", NULL);

	return sp_empty(state) ? NULL : sp_path_join(state, "trajectories.jsonl", NULL);
}

/**
 * @brief Creates a command with the defaults.
 *
 * Method "sft", no force, no job, 100 lines, local only.
 *
 * @param action  The action.
 * @return The command.
 */

struct finetune_command *finetune_command_new(const char *action)
{
	struct finetune_command *command = SP_NEW(struct finetune_command);

	command->action = action;
	command->method = "sft";
	command->force = false;
	command->job_id = NULL;
	command->lines = 100;
	command->remote = false;

	return command;
}

/**
 * @brief Tells whether a word names a training method, whatever its case.
 *
 * @param item   The word.
 * @param lower  Receives the word in lower case.
 * @return Whether it is "sft", "kto" or "dpo".
 */

static bool is_method(const char *item, const char **lower)
{
	*lower = sp_lower(item);

	return sp_streq(*lower, "sft") || sp_streq(*lower, "kto") || sp_streq(*lower, "dpo");
}

/**
 * @brief Reads a line count made of digits.
 *
 * A count too long for the integer type is far beyond the accepted range and
 * is returned as the largest value, so the range check refuses it.
 *
 * @param text  The digits.
 * @return The count; 0 with a pending error when the digits are not decimal ones.
 * @exception ValueError when the text is not a decimal integer.
 */

static int64_t line_count(const char *text)
{
	int64_t value;

	if (sp_parse_int(text, &value))
		return value;

	if (sp_isascii(text))
		return INT64_MAX;

	return sp_to_int(text);
}

/**
 * @brief Parses one /finetune line.
 *
 * The line is split as a shell would. Unknown actions, surplus or repeated
 * arguments and a line count outside 1..500 are refused.
 *
 * @param text  The line, starting with "/finetune".
 * @return The command; NULL with a pending error on failure.
 * @exception FinetuneCommandError when the line is not a valid command.
 */

struct finetune_command *finetune_commands_parse_finetune_command(const char *text)
{
	struct sp_strv *parts = sp_shlex_split(text);
	struct sp_strv *args;
	struct finetune_command *command;
	const char *action;

	if (!parts) {
		if (sp_err_is(&ValueError)) {
			const char *why = sp_strdup(sp_err_msg());

			sp_err_clear();

			return static_cast<struct finetune_command*>(sp_raise(&FinetuneCommandError, "invalid /finetune syntax: %s", why));
		}

		return NULL;
	}

	if (parts->len == 0 || !sp_streq(parts->items[0], "/finetune"))
		return static_cast<struct finetune_command*>(sp_raise(&FinetuneCommandError, "not a /finetune command"));

	if (parts->len == 1 || sp_streq(parts->items[1], "help") ||
	    sp_streq(parts->items[1], "--help"))
		return finetune_command_new("help");

	action = parts->items[1];
	args = sp_strv_slice(parts, 2, SP_END);

	if (sp_streq(action, "ingest")) {
		if (args->len > 1)
			return static_cast<struct finetune_command*>(sp_raise(&FinetuneCommandError, "usage: /finetune ingest [path]"));

		/*
		 * The path travels in job_id: it is the same kind of single
		 * optional argument, and the command keeps its closed shape.
		 */

		command = finetune_command_new(action);
		command->job_id = args->len ? args->items[0] : NULL;

		return command;
	}

	if (sp_streq(action, "status") || sp_streq(action, "list")) {
		if (args->len)
			return static_cast<struct finetune_command*>(sp_raise(&FinetuneCommandError, "/%s accepts no arguments", action));

		return finetune_command_new(action);
	}

	if (sp_streq(action, "doctor")) {
		if (args->len > 1 || (args->len && !sp_streq(args->items[0], "--remote")))
			return static_cast<struct finetune_command*>(sp_raise(&FinetuneCommandError,
					"usage: /finetune doctor [--remote]"));

		command = finetune_command_new(action);
		command->remote = args->len > 0;

		return command;
	}

	if (sp_streq(action, "prepare") || sp_streq(action, "start")) {
		/*
		 * The method and --force may come in either order, but neither
		 * may be given twice: a repeated argument is a mistake worth
		 * reporting.
		 */

		const char *method = "sft";
		bool force = false;
		bool method_seen = false;

		for (size_t i = 0; i < args->len; i++) {
			const char *item = args->items[i];
			const char *lower;

			if (sp_streq(item, "--force") && sp_streq(action, "start") && !force) {
				force = true;
			} else if (is_method(item, &lower) && !method_seen) {
				method = lower;
				method_seen = true;
			} else {
				return static_cast<struct finetune_command*>(sp_raise(&FinetuneCommandError, "unknown %s argument: %s",
						action, item));
			}
		}

		command = finetune_command_new(action);
		command->method = method;
		command->force = force;

		return command;
	}

	if (sp_streq(action, "inspect")) {
		if (args->len != 1)
			return static_cast<struct finetune_command*>(sp_raise(&FinetuneCommandError,
					"usage: /finetune inspect <job-id>"));

		command = finetune_command_new(action);
		command->job_id = args->items[0];

		return command;
	}

	if (sp_streq(action, "stop")) {
		if (args->len > 1)
			return static_cast<struct finetune_command*>(sp_raise(&FinetuneCommandError, "usage: /finetune stop [job-id]"));

		command = finetune_command_new(action);
		command->job_id = args->len ? args->items[0] : NULL;

		return command;
	}

	if (sp_streq(action, "logs")) {
		const char *job_id;
		int64_t lines = 100;

		if (args->len > 2)
			return static_cast<struct finetune_command*>(sp_raise(&FinetuneCommandError,
					"usage: /finetune logs [job-id] [lines]"));

		job_id = args->len ? args->items[0] : NULL;

		/*
		 * Both arguments are optional, so a trailing number is the line
		 * count and a job id is only present if something precedes it.
		 */

		if (args->len && sp_isdigit(args->items[args->len - 1])) {
			lines = line_count(args->items[args->len - 1]);
			SP_PROPAGATE(NULL);
			job_id = args->len == 2 ? args->items[0] : NULL;
		}

		if (lines < 1 || lines > 500)
			return static_cast<struct finetune_command*>(sp_raise(&FinetuneCommandError,
					"log line count must be between 1 and 500"));

		command = finetune_command_new(action);
		command->job_id = job_id;
		command->lines = lines;

		return command;
	}

	return static_cast<struct finetune_command*>(sp_raise(&FinetuneCommandError, "unknown /finetune action: %s", action));
}

/**
 * @brief Reads a dict entry that must be there.
 *
 * @param d    The dict.
 * @param key  The key.
 * @param out  Receives the value, which may be None.
 * @return 0, or -1 with a pending error.
 * @exception KeyError when the key is absent.
 */

static int require(const sp_val *d, const char *key, sp_val **out)
{
	if (!spv_has(d, key))
		return SP_RAISE_INT(&KeyError, "%s", sp_repr(key));

	*out = spv_get(d, key);

	return 0;
}

/**
 * @brief Formats a dict entry, or a default text when the key is absent.
 *
 * @param d     The dict; anything else reads as an empty one.
 * @param key   The key.
 * @param dflt  Text used when the key is absent.
 * @return The entry as text.
 */

static const char *text_or(const sp_val *d, const char *key, const char *dflt)
{
	return spv_has(d, key) ? spv_to_str(spv_get(d, key)) : dflt;
}

/**
 * @brief Joins the strings of a list with ", ".
 *
 * @param list  The list; anything else reads as an empty one.
 * @return The joined text, or "none" when there is nothing to join.
 */

static const char *joined_or_none(const sp_val *list)
{
	const char *joined = spv_is_list(list) ? sp_join(", ", spv_to_strv(list)) : "";

	return sp_empty(joined) ? "none" : joined;
}

/**
 * @brief Converts a metric to an integer.
 *
 * @param v  An int, a float, a bool or a decimal string.
 * @return The integer; 0 with a pending error on failure.
 * @exception ValueError when a string is not a decimal integer.
 * @exception TypeError when the value is of another kind.
 */

static int64_t metric_int(const sp_val *v)
{
	if (spv_is_float(v))
		return (int64_t)spv_as_float(v, 0.0);

	if (spv_is_int(v) || spv_is_bool(v))
		return spv_as_int(v, 0);

	if (spv_is_str(v))
		return sp_to_int(sp_strip(spv_as_str(v)));

	sp_raise(&TypeError,
		 "int() argument must be a string, a bytes-like object or a real number, not '%s'",
		 spv_is_none(v) ? "NoneType" : spv_is_list(v) ? "list" : "dict");

	return 0;
}

/**
 * @brief Formats one readiness stage as a single operator-readable line.
 *
 * @param name   The stage's label.
 * @param value  The stage: "state", "level", "metrics", "reasons".
 * @return The line; NULL with a pending error on failure.
 * @exception KeyError when the stage has no "state" or no "level".
 */

static char *stage_line(const char *name, const sp_val *value)
{
	const sp_val *metrics = spv_has(value, "metrics") ? spv_get(value, "metrics") : NULL;
	const char *count = NULL;
	const char *suffix;
	sp_val *state;
	sp_val *level;

	if (spv_get(metrics, "auto_approved"))
		count = spv_to_str(spv_get(metrics, "auto_approved"));

	/*
	 * The unpaired stage counts two classes rather than one approved set,
	 * so its total has to be assembled here.
	 */

	if (!count && sp_streq(name, "Unpaired")) {
		int64_t positive = 0;
		int64_t negative = 0;

		if (spv_has(metrics, "positive")) {
			positive = metric_int(spv_get(metrics, "positive"));
			SP_PROPAGATE(NULL);
		}

		if (spv_has(metrics, "negative")) {
			negative = metric_int(spv_get(metrics, "negative"));
			SP_PROPAGATE(NULL);
		}

		count = sp_int_str(positive + negative);
	}

	suffix = count ? sp_fmt(", %s AUTO_APPROVED", count) : "";

	if (require(value, "state", &state) < 0 || require(value, "level", &level) < 0)
		return NULL;

	return sp_fmt("%s: %s / %s%s (reasons: %s)", name, spv_to_str(state), spv_to_str(level),
		      suffix, joined_or_none(spv_get(value, "reasons")));
}

/**
 * @brief Renders a string field that may be unset.
 *
 * @param s  The field.
 * @return The field, or "None" when it is unset.
 */

static const char *shown(const char *s)
{
	return s ? s : "None";
}

/**
 * @brief Formats one job as a line of the job table.
 *
 * @param job  The job.
 * @return The line: id, method, status, bundle, host, start time, then the
 *         progress metrics sorted by name.
 */

static char *job_line(const struct training_job *job)
{
	const char *started = sp_empty(job->start_time) ? "not started" : job->start_time;
	const char *progress = "";

	if (spv_truthy(job->progress_metrics)) {
		struct sp_strv *keys = sp_strv_sorted(spv_keys(job->progress_metrics));
		struct sp_strv *items = sp_strv_new();

		for (size_t i = 0; i < keys->len; i++)
			sp_strv_push(items,
				     sp_fmt("%s=%s", keys->items[i],
					    spv_to_str(spv_get(job->progress_metrics,
							       keys->items[i]))));

		progress = sp_cat("  ", sp_join(" ", items), NULL);
	}

	return sp_fmt("%s  %s  %s  %s  %s  %s%s", shown(job->job_id),
		      sp_ljust(shown(job->method), 3, ' '), sp_ljust(shown(job->status), 9, ' '),
		      shown(job->bundle_id), shown(job->target_host), started, progress);
}

/**
 * @brief Tells whether a job is still on its way.
 *
 * @param job  The job.
 * @return Whether its status is PREFLIGHT, STARTING, RUNNING or STOPPING.
 */

static bool job_active(const struct training_job *job)
{
	return sp_streq(job->status, "PREFLIGHT") || sp_streq(job->status, "STARTING") ||
	       sp_streq(job->status, "RUNNING") || sp_streq(job->status, "STOPPING");
}

/**
 * @brief Formats the readiness report and the active jobs.
 *
 * @param report  The readiness dict, with its remote_readiness entry.
 * @param jobs    Every job: struct training_job *.
 * @return The text; NULL with a pending error on failure.
 * @exception KeyError when a stage or the recommendation is missing.
 */

static char *format_status(const sp_val *report, const struct sp_vec *jobs)
{
	struct sp_strv *lines = sp_strv_of("Fine-tuning readiness", "", NULL);
	static const char *const stages[][2] = {
		{ "SFT", "sft" },
		{ "Unpaired", "unpaired_preference" },
		{ "Paired", "paired_preference" },
	};
	const sp_val *remote = spv_has(report, "remote_readiness") ?
				       spv_get(report, "remote_readiness") : NULL;
	const sp_val *checks = spv_has(remote, "checks") ? spv_get(remote, "checks") : NULL;
	sp_val *recommendation;
	size_t active = 0;

	for (size_t i = 0; i < SP_ARRAY_LEN(stages); i++) {
		sp_val *stage;
		char *line;

		if (require(report, stages[i][1], &stage) < 0)
			return NULL;

		line = stage_line(stages[i][0], stage);

		if (!line)
			return NULL;

		sp_strv_push(lines, line);
	}

	if (require(report, "recommendation", &recommendation) < 0)
		return NULL;

	sp_strv_push(lines, "");
	sp_strv_push(lines, sp_cat("Recommendation: ", spv_to_str(recommendation), NULL));

	/*
	 * The GPU owner is the more informative of the two, so the plain
	 * availability is only shown when nothing identified the workload.
	 */

	sp_strv_push(lines, "");
	sp_strv_push(lines, sp_fmt("Remote readiness: %s", text_or(remote, "state", "UNKNOWN")));
	sp_strv_push(lines,
		     sp_fmt("Remote reason: %s", joined_or_none(spv_get(remote, "reasons"))));
	sp_strv_push(lines, sp_fmt("Training environment: %s",
				   text_or(checks, "environment_readiness",
					   text_or(remote, "state", "UNKNOWN"))));
	sp_strv_push(lines, sp_fmt("Hardware capacity: %s",
				   text_or(checks, "hardware_capacity", "UNKNOWN")));
	sp_strv_push(lines, sp_fmt("GPU availability: %s",
				   text_or(checks, "gpu_workload_owner",
					   text_or(checks, "current_gpu_availability",
						   "UNKNOWN"))));
	sp_strv_push(lines, sp_fmt("Last checked: %s",
				   spv_truthy(spv_get(remote, "checked_at")) ?
					   spv_to_str(spv_get(remote, "checked_at")) : "never"));

	for (size_t i = 0; jobs && i < jobs->len && active < 5; i++) {
		const struct training_job *job = SP_VEC_AT(const struct training_job, jobs, i);

		if (!job_active(job))
			continue;

		if (!active) {
			sp_strv_push(lines, "");
			sp_strv_push(lines, "Active jobs:");
		}

		sp_strv_push(lines, job_line(job));
		active++;
	}

	return sp_join("\n", lines);
}

/**
 * @brief Turns a check name into a label: underscores to spaces, words capitalised.
 *
 * @param key  The check's key.
 * @return The label.
 */

static char *check_label(const char *key)
{
	return sp_title(sp_replace(key, "_", " "));
}

/**
 * @brief Formats the local doctor report and, when there is one, the remote verdict.
 *
 * @param local   The local report.
 * @param remote  The remote verdict, or NULL when the host was never probed.
 * @return The text; NULL with a pending error on failure.
 * @exception KeyError when the data readiness lacks one of its three stages.
 */

static char *format_doctor(const struct local_doctor_report *local,
			   const struct remote_readiness_report *remote)
{
	struct sp_strv *lines = sp_strv_of("Fine-tuning doctor", "", "LOCAL", NULL);
	static const char *const data_stages[] = { "sft", "unpaired", "paired" };
	static const char *const remote_keys[] = {
		"hostname", "python", "cuda", "gpu", "gpu_process",
		"hardware_capacity", "current_gpu_availability",
		"model_storage_capacity", "environment_readiness",
		"model_snapshot_status",
		"inference_service", "gpu_workload_owner",
		"source_model_revision", "environment_fingerprint",
		"axolotl_available",
		"axolotl_version", "package", "disk_available_kib",
		"training_root",
	};
	const char *reasons;
	const char *key;
	sp_val *value;

	SPV_DICT_FOREACH (local->checks, key, value) {
		const char *text;

		if (sp_streq(key, "data_readiness") && spv_is_dict(value)) {
			struct sp_strv *items = sp_strv_new();

			for (size_t i = 0; i < SP_ARRAY_LEN(data_stages); i++) {
				sp_val *stage;

				if (require(value, data_stages[i], &stage) < 0)
					return NULL;

				sp_strv_push(items, sp_fmt("%s=%s", data_stages[i],
							   spv_to_str(stage)));
			}

			sp_strv_push(lines,
				     sp_cat("  Data readiness: ", sp_join(", ", items), NULL));
			sp_strv_push(lines, sp_fmt("  Data recommendation: %s",
						   text_or(value, "recommendation", "UNKNOWN")));

			continue;
		}

		if (spv_is_dict(value))
			text = text_or(value, "status", text_or(value, "state", "unknown"));
		else
			text = spv_to_str(value);

		sp_strv_push(lines, sp_fmt("  %s: %s", check_label(key), text));
	}

	reasons = sp_join(", ", local->reasons);
	sp_strv_push(lines, sp_fmt("  Local control state: %s", shown(local->state)));
	sp_strv_push(lines, sp_fmt("  Local reasons: %s", sp_empty(reasons) ? "none" : reasons));
	sp_strv_push(lines, "");
	sp_strv_push(lines, "REMOTE");

	if (!remote) {
		sp_strv_push(lines, "  SSH: NOT CHECKED");
		sp_strv_push(lines, "  Remote readiness: UNKNOWN");
		sp_strv_push(lines, "  Reason: remote_probe_not_requested");
	} else {
		const sp_val *checks = remote->checks;
		const sp_val *ssh = spv_get(checks, "ssh");

		if (!spv_has(checks, "ssh"))
			sp_strv_push(lines, "  SSH: unknown");
		else if (spv_is_dict(ssh))
			sp_strv_push(lines,
				     sp_fmt("  SSH: %s", text_or(ssh, "status", "unknown")));
		else
			sp_strv_push(lines, sp_fmt("  SSH: %s", spv_to_str(ssh)));

		for (size_t i = 0; i < SP_ARRAY_LEN(remote_keys); i++) {
			const char *text;

			key = remote_keys[i];

			if (!spv_has(checks, key))
				continue;

			value = spv_get(checks, key);

			if (sp_streq(key, "package") && spv_is_dict(value)) {
				struct sp_strv *names = sp_strv_sorted(spv_keys(value));
				struct sp_strv *items = sp_strv_new();

				for (size_t j = 0; j < names->len; j++)
					sp_strv_push(items,
						     sp_fmt("%s=%s", names->items[j],
							    spv_to_str(spv_get(value,
									       names->items[j]))));

				text = sp_join(", ", items);
			} else {
				text = spv_to_str(value);
			}

			sp_strv_push(lines, sp_fmt("  %s: %s", check_label(key), text));
		}

		reasons = sp_join(", ", remote->reasons);
		sp_strv_push(lines, sp_fmt("  Training environment: %s", shown(remote->state)));
		sp_strv_push(lines, sp_fmt("  Hardware capacity: %s",
					   text_or(checks, "hardware_capacity", "UNKNOWN")));
		sp_strv_push(lines, sp_fmt("  Current GPU availability: %s",
					   text_or(checks, "current_gpu_availability",
						   "UNKNOWN")));
		sp_strv_push(lines, sp_fmt("  Remote readiness: %s", shown(remote->state)));
		sp_strv_push(lines, sp_fmt("  Reasons: %s", sp_empty(reasons) ? "none" : reasons));
		sp_strv_push(lines, sp_fmt("  Last checked: %s", shown(remote->checked_at)));
	}

	return sp_join("\n", lines);
}

/**
 * @brief Formats a job as JSON for the operator.
 *
 * The bundle path is a local filesystem location and is left out: the job's
 * identity is its id and checksums.
 *
 * @param job  The job.
 * @return The JSON text, keys sorted, indented by two.
 */

static char *format_inspect(const struct training_job *job)
{
	sp_val *safe = training_job_to_val(job);

	spv_pop_key(safe, "bundle_path");

	return sp_json_dumps_ex(safe, SP_JSON_SORT_KEYS, 2);
}

/**
 * @brief Runs a parsed command on the controller.
 *
 * @param command     The command.
 * @param controller  The training controller.
 * @return The text to show; NULL with a pending error on failure.
 * @exception FinetuneCommandError when ingest has no path and none can be assumed.
 * @exception AssertionError when the action is not one the parser produces.
 */

static char *run_command(const struct finetune_command *command,
			 struct training_controller *controller)
{
	const char *action = command->action;

	if (sp_streq(action, "help"))
		return sp_strdup(FINETUNE_COMMANDS_FINETUNE_HELP);

	if (sp_streq(action, "status")) {
		struct sp_vec *jobs = NULL;
		sp_val *report = training_controller_status(controller, &jobs);

		if (!report)
			return NULL;

		return format_status(report, jobs);
	}

	if (sp_streq(action, "doctor")) {
		struct remote_readiness_report *remote = NULL;
		struct local_doctor_report *local =
			training_controller_doctor(controller, command->remote, &remote);

		if (!local)
			return NULL;

		return format_doctor(local, remote);
	}

	if (sp_streq(action, "ingest")) {
		const char *source = !sp_empty(command->job_id) ?
					     command->job_id :
					     finetune_commands_default_trajectory_file();
		struct training_control_result *result;

		if (sp_empty(source))
			return static_cast<char*>(sp_raise(&FinetuneCommandError,
					"usage: /finetune ingest <path> — no "
					"SPEAR_TRAJECTORY_FILE or SPEAR_STATE_DIR is set, so "
					"there is no file to assume"));

		result = training_controller_ingest(controller, source);

		return result ? sp_strdup(shown(result->message)) : NULL;
	}

	if (sp_streq(action, "prepare")) {
		struct training_control_result *result =
			training_controller_prepare(controller, command->method, false);

		return result ? sp_strdup(shown(result->message)) : NULL;
	}

	if (sp_streq(action, "start")) {
		struct training_control_result *result =
			training_controller_start(controller, command->method, command->force);

		if (!result)
			return NULL;

		return sp_cat(shown(result->message),
			      command->force && result->job ? " Readiness override recorded." : "",
			      NULL);
	}

	if (sp_streq(action, "stop")) {
		struct training_job *job = training_controller_stop(controller, command->job_id);

		return job ? sp_fmt("%s: %s", shown(job->job_id), shown(job->status)) : NULL;
	}

	if (sp_streq(action, "logs")) {
		char *logs = training_controller_logs(controller, command->job_id, command->lines);

		if (!logs)
			return NULL;

		return sp_empty(logs) ? sp_strdup("(no training logs)") : logs;
	}

	if (sp_streq(action, "list")) {
		struct sp_vec *jobs = training_controller_list_jobs(controller);
		struct sp_strv *lines;

		if (!jobs)
			return NULL;

		if (!jobs->len)
			return sp_strdup("No fine-tuning jobs.");

		lines = sp_strv_new();

		for (size_t i = 0; i < jobs->len; i++)
			sp_strv_push(lines, job_line(SP_VEC_AT(const struct training_job, jobs, i)));

		return sp_cat("JOB  METHOD  STATUS  BUNDLE  HOST  STARTED\n", sp_join("\n", lines),
			      NULL);
	}

	if (sp_streq(action, "inspect")) {
		struct training_job *job =
			training_controller_inspect(controller, sp_or(command->job_id, ""));

		return job ? format_inspect(job) : NULL;
	}

	return static_cast<char*>(sp_raise(&AssertionError, "unhandled fine-tuning command"));
}

/**
 * @brief Runs one /finetune line and formats its outcome for the operator.
 *
 * A refusal by the training layer or a system error is answered as text
 * ("Fine-tuning command refused: ..."), not raised.
 *
 * @param text        The line, starting with "/finetune".
 * @param controller  The training controller the action is run on.
 * @return The text to show; NULL with a pending error on failure.
 * @exception FinetuneCommandError when the line is not a valid command, or
 *            ingest has no path and none can be assumed.
 */

char *finetune_commands_handle_finetune_command(const char *text,
						struct training_controller *controller)
{
	struct finetune_command *command = finetune_commands_parse_finetune_command(text);
	char *result;

	if (!command)
		return NULL;

	result = run_command(command, controller);

	if (!result &&
	    (sp_err_is(&TrainingControllerError) || sp_err_is(&TrainingBundleError) ||
	     sp_err_is(&TrainingJobError) || sp_err_is(&TrainingLauncherError) ||
	     sp_err_is(&OSError))) {
		result = sp_fmt("Fine-tuning command refused: %s", sp_err_msg());
		sp_err_clear();
	}

	return result;
}
