/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Operator-only control for the configured inference service.
 *
 * The service is found, proven to be ours, stopped and started on the
 * training host through fixed scripts run over SSH. Nothing here accepts a
 * PID or a shell fragment from the command line.
 */

#include <client/models/inference_service.h>

#include <common/sp_re.h>
#include <common/sp_time.h>
#include <client/training/training_launcher.h>

SP_EXC_DEFINE(InferenceServiceError, RuntimeError);

static struct sp_map *values(const char *output);

/**
 * @brief The text value of a service status.
 *
 * @param status  The status.
 * @return The value, e.g. "RUNNING".
 */

const char *inference_service_status_str(enum inference_service_status status)
{
	switch (status) {
	case INFERENCE_SERVICE_STATUS_RUNNING:
		return "RUNNING";
	case INFERENCE_SERVICE_STATUS_STOPPED:
		return "STOPPED";
	case INFERENCE_SERVICE_STATUS_STARTING:
		return "STARTING";
	case INFERENCE_SERVICE_STATUS_STOPPING:
		return "STOPPING";
	case INFERENCE_SERVICE_STATUS_UNKNOWN:
		break;
	}

	return "UNKNOWN";
}

/**
 * @brief The text value of a GPU owner.
 *
 * @param owner  The owner.
 * @return The value, e.g. "AVAILABLE".
 */

const char *gpu_workload_owner_str(enum gpu_workload_owner owner)
{
	switch (owner) {
	case GPU_WORKLOAD_OWNER_AVAILABLE:
		return "AVAILABLE";
	case GPU_WORKLOAD_OWNER_BUSY_BY_MANAGED_INFERENCE:
		return "BUSY_BY_MANAGED_INFERENCE";
	case GPU_WORKLOAD_OWNER_BUSY_BY_OTHER_WORKLOAD:
		return "BUSY_BY_OTHER_WORKLOAD";
	case GPU_WORKLOAD_OWNER_BUSY_UNKNOWN:
		break;
	}

	return "BUSY_UNKNOWN";
}

/**
 * @brief Builds a result.
 *
 * @param status             Service status value.
 * @param health             Health value.
 * @param identity_verified  Whether the process was proven to be ours.
 * @param process_group      Process group id as text, or NULL.
 * @param detail             Explanation; NULL is stored as "".
 * @return The result.
 */

struct inference_service_result *inference_service_result_new(const char *status,
							       const char *health,
							       bool identity_verified,
							       const char *process_group,
							       const char *detail)
{
	struct inference_service_result *self = SP_NEW(struct inference_service_result);

	self->status = status;
	self->health = health;
	self->identity_verified = identity_verified;
	self->process_group = process_group;
	self->detail = detail ? detail : "";

	return self;
}

/**
 * @brief Reports the state of the service.
 *
 * @param self  The controller.
 * @return The result; NULL with a pending error.
 * @exception Whatever the controller raises.
 */

struct inference_service_result *
inference_service_controller_status(struct inference_service_controller *self)
{
	return self->status(self->self);
}

/**
 * @brief Stops the service and waits for it to be gone.
 *
 * @param self  The controller.
 * @return The state after the stop; NULL with a pending error.
 * @exception InferenceServiceError when the stop is refused or fails.
 */

struct inference_service_result *
inference_service_controller_stop(struct inference_service_controller *self)
{
	return self->stop(self->self);
}

/**
 * @brief Starts the service and waits for it to be ready.
 *
 * @param self  The controller.
 * @return The state after the start; NULL with a pending error.
 * @exception InferenceServiceError when the start fails.
 */

struct inference_service_result *
inference_service_controller_start(struct inference_service_controller *self)
{
	return self->start(self->self);
}

/**
 * @brief Waits until the service is stopped, within the controller's bound.
 *
 * @param self  The controller.
 * @return The last state seen; NULL with a pending error.
 * @exception Whatever the controller raises.
 */

struct inference_service_result *
inference_service_controller_wait_stopped(struct inference_service_controller *self)
{
	return self->wait_stopped(self->self);
}

/**
 * @brief Waits until the service answers its health check, within the
 *        controller's bound.
 *
 * @param self  The controller.
 * @return The last state seen; NULL with a pending error.
 * @exception Whatever the controller raises.
 */

struct inference_service_result *
inference_service_controller_wait_ready(struct inference_service_controller *self)
{
	return self->wait_ready(self->self);
}

/**
 * @brief Builds the SSH controller of the configured service.
 *
 * Only a wrapper the harness itself declared may be controlled, and the GPU
 * UUID is what proves a running process is that service and not a lookalike
 * on another card: both must be configured.
 *
 * @param configuration  The validated-on-entry execution configuration.
 * @param runner         Runs the ssh commands; NULL for the real runner.
 * @return The controller; NULL with a pending error.
 * @exception TrainingLauncherError when the configuration is invalid.
 * @exception InferenceServiceError when no manual wrapper or no GPU UUID is
 *            configured.
 */

struct ssh_inference_service_controller *
ssh_inference_service_controller_new(const struct training_execution_configuration *configuration,
				     struct training_launcher_command_runner *runner)
{
	struct ssh_inference_service_controller *self;

	if (training_execution_configuration_validate(configuration) < 0)
		return NULL;

	/*
	 * Only a wrapper this harness itself declared may be controlled: the
	 * whole point is never to stop a process someone else owns.
	 */

	if (!sp_streq(configuration->inference_service_type, "manual_wrapper") ||
	    sp_empty(configuration->inference_service_wrapper))
		return static_cast<struct ssh_inference_service_controller*>(sp_raise(&InferenceServiceError,
				"manual inference wrapper is not configured"));

	/*
	 * The GPU UUID is how a running process is proven to be OUR service
	 * rather than a lookalike on another card.
	 */

	if (sp_empty(configuration->inference_service_gpu_uuid))
		return static_cast<struct ssh_inference_service_controller*>(sp_raise(&InferenceServiceError, "inference GPU UUID is not configured"));

	self = SP_NEW(struct ssh_inference_service_controller);
	self->configuration = configuration;
	self->runner = runner ? runner : training_launcher_command_runner_new();

	return self;
}

/**
 * @brief Runs a fixed script remotely, passing values as arguments only.
 *
 * @param self     The controller.
 * @param script   The script, fed to the remote shell on its standard input.
 * @param args     Positional arguments of the script.
 * @param timeout  Seconds the ssh command may take.
 * @return What the command returned; NULL with a pending error.
 * @exception InferenceServiceError when an argument holds a line break.
 * @exception TimeoutError, OSError from the runner.
 */

static struct training_launcher_command_result *
ssh(struct ssh_inference_service_controller *self, const char *script,
    const struct sp_strv *args, int64_t timeout)
{
	struct sp_strv *argv = sp_strv_of("ssh", NULL);
	size_t i;

	for (i = 0; i < args->len; i++) {
		if (strchr(args->items[i], '\n'))
			return static_cast<struct training_launcher_command_result*>(sp_raise(&InferenceServiceError, "unsafe inference argument"));
	}

	if (!sp_empty(self->configuration->ssh_identity_file)) {
		sp_strv_push(argv, "-i");
		sp_strv_push(argv, self->configuration->ssh_identity_file);
	}

	sp_strv_extend(argv, sp_strv_of("-o", "BatchMode=yes", "-o", "ConnectTimeout=10", "--",
					self->configuration->host, "sh", "-s", "--", NULL));
	sp_strv_extend(argv, args);

	return training_launcher_command_runner_run(self->runner, argv, script, timeout);
}

/**
 * @brief Finds the service and proves it is ours before reporting it as running.
 *
 * The process is matched on binary, model and port, then its GPU is compared
 * with the configured one: a match on the wrong GPU is "UNKNOWN", never our
 * service.
 *
 * @param self  The controller.
 * @return The result; "UNKNOWN" with detail "remote status failed" when the
 *         remote script fails. NULL with a pending error.
 * @exception InferenceServiceError when a configured value is unsafe to pass.
 * @exception TimeoutError, OSError when ssh cannot be run or does not return.
 */

struct inference_service_result *
ssh_inference_service_controller_status(struct ssh_inference_service_controller *self)
{
	const struct training_execution_configuration *c = self->configuration;
	struct training_launcher_command_result *result;
	struct sp_map *found;
	const char *identity;

	/*
	 * The process is matched on binary, model and port, and only then is
	 * its CUDA_VISIBLE_DEVICES compared with the configured card. A match
	 * on the wrong GPU is reported as UNKNOWN, never as our service.
	 */

	static const char script[] =
		"set -u\n"
		"binary=$1; model=$2; port=$3; gpu=$4; health_path=$5\n"
		"found=$(ps -eo pid=,pgid=,args= 2>/dev/null | awk -v b=\"$binary\" -v "
		"m=\"$model\" -v p=\"--port $port\" '$3==b && index($0,m)&&index($0,p){print; "
		"exit}')\n"
		"if test -z \"$found\"; then printf "
		"'status=STOPPED\\nhealth=NOT_READY\\nidentity=absent\\n'; exit 0; fi\n"
		"pid=$(printf '%s\\n' \"$found\" | awk '{print $1}'); pgid=$(printf '%s\\n' "
		"\"$found\" | awk '{print $2}')\n"
		"env_gpu=$(tr '\\0' '\\n' < \"/proc/$pid/environ\" 2>/dev/null | sed -n "
		"'s/^CUDA_VISIBLE_DEVICES=//p' | head -n 1)\n"
		"if test \"$env_gpu\" != \"$gpu\"; then printf "
		"'status=UNKNOWN\\nhealth=UNKNOWN\\nidentity=wrong_gpu\\n'; exit 0; fi\n"
		"code=$(curl -sS -o /dev/null -w '%{http_code}' --max-time 2 "
		"\"http://127.0.0.1:$port$health_path\" 2>/dev/null || printf 000)\n"
		"if test \"$code\" = 200; then health=READY; else health=NOT_READY; fi\n"
		"printf 'status=RUNNING\\nhealth=%s\\nidentity=verified\\npid=%s\\npgid=%s\\n' "
		"\"$health\" \"$pid\" \"$pgid\"\n";

	result = ssh(self, script,
		     sp_strv_of(c->inference_service_binary, c->inference_service_model,
				sp_int_str(c->inference_service_port),
				c->inference_service_gpu_uuid, c->inference_service_health_path,
				NULL),
		     30);

	if (!result)
		return NULL;

	if (result->returncode)
		return inference_service_result_new("UNKNOWN", "UNKNOWN", false, NULL,
						    "remote status failed");

	found = values(result->stdout_text);
	identity = static_cast<const char*>(sp_map_get(found, "identity"));

	return inference_service_result_new(
		static_cast<const char*>(sp_map_has(found, "status") ? sp_map_get(found, "status") : "UNKNOWN"),
		static_cast<const char*>(sp_map_has(found, "health") ? sp_map_get(found, "health") : "UNKNOWN"),
		sp_streq(identity, "verified"), static_cast<const char*>(sp_map_get(found, "pgid")),
		identity ? identity : "");
}

/**
 * @brief Stops the verified service: TERM to its whole process group, then wait.
 *
 * A service already stopped is returned as it is. Nothing is signalled
 * unless status positively identified the process as ours.
 *
 * @param self  The controller.
 * @return The state once stopped, or what it still is; NULL with a pending error.
 * @exception InferenceServiceError when the identity is not verified, the
 *            process group is invalid, or the remote stop fails.
 * @exception TimeoutError, OSError when ssh cannot be run or does not return.
 */

struct inference_service_result *
ssh_inference_service_controller_stop(struct ssh_inference_service_controller *self)
{
	struct inference_service_result *current;
	struct training_launcher_command_result *result;
	const char *pgid;
	int64_t timeout = self->configuration->inference_stop_timeout_seconds;

	/*
	 * TERM to the whole group, then wait: the wrapper spawns children, and
	 * signalling the leader alone would leave them holding the card.
	 */

	static const char script[] =
		"set -eu\n"
		"pgid=$1; timeout=$2\n"
		"case \"$pgid\" in ''|*[!0-9]*) exit 42;; esac\n"
		"kill -TERM -- \"-$pgid\"\n"
		"i=0\n"
		"while kill -0 -- \"-$pgid\" 2>/dev/null && test \"$i\" -lt \"$timeout\"; do "
		"sleep 1; i=$((i+1)); done\n"
		"if kill -0 -- \"-$pgid\" 2>/dev/null; then printf 'status=STOPPING\\n'; else "
		"printf 'status=STOPPED\\n'; fi\n";

	current = ssh_inference_service_controller_status(self);

	if (!current)
		return NULL;

	if (sp_streq(current->status, "STOPPED"))
		return current;

	/*
	 * Nothing is signalled unless status() positively identified the
	 * process as ours; an unverified match is refused, not killed.
	 */

	if (!sp_streq(current->status, "RUNNING") || !current->identity_verified)
		return static_cast<struct inference_service_result*>(sp_raise(&InferenceServiceError,
				"inference identity was not verified; refusing stop"));

	/*
	 * The process group comes back from the remote host, so it is checked
	 * here as well before being interpolated into a kill.
	 */

	pgid = current->process_group ? current->process_group : "";

	if (!sp_re_fullmatch_p("[1-9][0-9]{0,18}", 0, pgid)) {
		if (sp_err())
			return NULL;

		return static_cast<struct inference_service_result*>(sp_raise(&InferenceServiceError, "verified process group is invalid"));
	}

	result = ssh(self, script, sp_strv_of(pgid, sp_int_str(timeout), NULL), timeout + 12);

	if (!result)
		return NULL;

	if (result->returncode)
		return static_cast<struct inference_service_result*>(sp_raise(&InferenceServiceError, "validated inference stop failed"));

	return ssh_inference_service_controller_wait_stopped(self);
}

/**
 * @brief Starts the wrapper detached in its own session and waits for readiness.
 *
 * @param self  The controller.
 * @return The state once ready, or what it still is; NULL with a pending error.
 * @exception InferenceServiceError when the wrapper cannot be started.
 * @exception TimeoutError, OSError when ssh cannot be run or does not return.
 */

struct inference_service_result *
ssh_inference_service_controller_start(struct ssh_inference_service_controller *self)
{
	struct training_launcher_command_result *result;

	/*
	 * setsid detaches the wrapper into its own session, so it survives the
	 * SSH connection closing and gets the process group stop() will use.
	 */

	static const char script[] =
		"set -eu\n"
		"wrapper=$1; test -x \"$wrapper\"\n"
		"nohup setsid \"$wrapper\" </dev/null >/dev/null 2>&1 &\n"
		"printf \"status=STARTING\\n\"\n";

	result = ssh(self, script,
		     sp_strv_of(self->configuration->inference_service_wrapper, NULL), 30);

	if (!result)
		return NULL;

	if (result->returncode)
		return static_cast<struct inference_service_result*>(sp_raise(&InferenceServiceError, "inference wrapper start failed"));

	return ssh_inference_service_controller_wait_ready(self);
}

/**
 * @brief Polls once a second until the service is gone, for at most the
 *        configured stop timeout, then reports whatever it still is.
 *
 * @param self  The controller.
 * @return The last status; NULL with a pending error.
 * @exception The ones of ssh_inference_service_controller_status().
 */

struct inference_service_result *
ssh_inference_service_controller_wait_stopped(struct ssh_inference_service_controller *self)
{
	struct inference_service_result *result;
	int64_t rounds = self->configuration->inference_stop_timeout_seconds;
	int64_t i;

	if (rounds < 1)
		rounds = 1;

	for (i = 0; i < rounds; i++) {
		result = ssh_inference_service_controller_status(self);

		if (!result)
			return NULL;

		if (sp_streq(result->status, "STOPPED"))
			return result;

		if (sp_sleep(1.0) < 0)
			return NULL;
	}

	return ssh_inference_service_controller_status(self);
}

/**
 * @brief Polls once a second, up to 30 times, until the service is running
 *        and its health check answers, then reports whatever it is.
 *
 * @param self  The controller.
 * @return The last status; NULL with a pending error.
 * @exception The ones of ssh_inference_service_controller_status().
 */

struct inference_service_result *
ssh_inference_service_controller_wait_ready(struct ssh_inference_service_controller *self)
{
	struct inference_service_result *result;
	int i;

	/*
	 * Running is not enough: the model has to be loaded before the service
	 * is of any use, which is what the health check reports.
	 */

	for (i = 0; i < 30; i++) {
		result = ssh_inference_service_controller_status(self);

		if (!result)
			return NULL;

		if (sp_streq(result->status, "RUNNING") && sp_streq(result->health, "READY"))
			return result;

		if (sp_sleep(1.0) < 0)
			return NULL;
	}

	return ssh_inference_service_controller_status(self);
}

/**
 * @brief Reads the script's key=value lines; anything else is ignored.
 *
 * @param output  What the remote script printed.
 * @return Map of key to value (const char *), both stripped.
 */

static struct sp_map *values(const char *output)
{
	struct sp_map *result = sp_map_new();
	struct sp_strv *lines = sp_splitlines(output, false);
	char *key, *value;
	size_t i;

	for (i = 0; i < lines->len; i++) {
		if (sp_partition(lines->items[i], "=", &key, &value))
			sp_map_set(result, sp_strip(key), sp_strip(value));
	}

	return result;
}

/**
 * @brief Entry of the generic handle: status of the SSH controller.
 *
 * @param self  The struct ssh_inference_service_controller.
 * @return The result; NULL with a pending error.
 */

static struct inference_service_result *ssh_entry_status(void *self)
{
	return ssh_inference_service_controller_status(static_cast<struct ssh_inference_service_controller*>(self));
}

/**
 * @brief Entry of the generic handle: stop of the SSH controller.
 *
 * @param self  The struct ssh_inference_service_controller.
 * @return The result; NULL with a pending error.
 */

static struct inference_service_result *ssh_entry_stop(void *self)
{
	return ssh_inference_service_controller_stop(static_cast<struct ssh_inference_service_controller*>(self));
}

/**
 * @brief Entry of the generic handle: start of the SSH controller.
 *
 * @param self  The struct ssh_inference_service_controller.
 * @return The result; NULL with a pending error.
 */

static struct inference_service_result *ssh_entry_start(void *self)
{
	return ssh_inference_service_controller_start(static_cast<struct ssh_inference_service_controller*>(self));
}

/**
 * @brief Entry of the generic handle: wait_stopped of the SSH controller.
 *
 * @param self  The struct ssh_inference_service_controller.
 * @return The result; NULL with a pending error.
 */

static struct inference_service_result *ssh_entry_wait_stopped(void *self)
{
	return ssh_inference_service_controller_wait_stopped(static_cast<struct ssh_inference_service_controller*>(self));
}

/**
 * @brief Entry of the generic handle: wait_ready of the SSH controller.
 *
 * @param self  The struct ssh_inference_service_controller.
 * @return The result; NULL with a pending error.
 */

static struct inference_service_result *ssh_entry_wait_ready(void *self)
{
	return ssh_inference_service_controller_wait_ready(static_cast<struct ssh_inference_service_controller*>(self));
}

/**
 * @brief The controller as the generic handle.
 *
 * @param self  The controller.
 * @return A handle without an owner whose entries call the functions above.
 */

struct inference_service_controller *
ssh_inference_service_controller_as_controller(struct ssh_inference_service_controller *self)
{
	struct inference_service_controller *view = SP_NEW(struct inference_service_controller);

	view->self = self;
	view->status = ssh_entry_status;
	view->stop = ssh_entry_stop;
	view->start = ssh_entry_start;
	view->wait_stopped = ssh_entry_wait_stopped;
	view->wait_ready = ssh_entry_wait_ready;

	return view;
}

/**
 * @brief Builds the double.
 *
 * @param opts  Settings; NULL for FAKE_INFERENCE_SERVICE_CONTROLLER_OPTS_INIT.
 * @return The double.
 */

struct fake_inference_service_controller *
fake_inference_service_controller_new(const struct fake_inference_service_controller_opts *opts)
{
	static const struct fake_inference_service_controller_opts defaults =
		FAKE_INFERENCE_SERVICE_CONTROLLER_OPTS_INIT;
	struct fake_inference_service_controller *self =
		SP_NEW(struct fake_inference_service_controller);

	if (!opts)
		opts = &defaults;

	self->running = opts->running;
	self->owner = opts->owner;

	/*
	 * The three flags drive the failure paths a test wants to exercise:
	 * a stop that raises, a start that raises, and -- release_ok -- a stop
	 * that reports success without actually freeing the card.
	 */

	self->stop_ok = opts->stop_ok;
	self->start_ok = opts->start_ok;
	self->release_ok = opts->release_ok;

	return self;
}

/**
 * @brief RUNNING and READY with process group "1" while running, else STOPPED.
 *
 * @param self  The double.
 * @return The result, identity always verified.
 */

struct inference_service_result *
fake_inference_service_controller_status(struct fake_inference_service_controller *self)
{
	if (self->running)
		return inference_service_result_new("RUNNING", "READY", true, "1", NULL);

	return inference_service_result_new("STOPPED", "NOT_READY", true, NULL, NULL);
}

/**
 * @brief Counts the call and stops, unless told to fail or not to release.
 *
 * @param self  The double.
 * @return The status afterwards; NULL with a pending error.
 * @exception InferenceServiceError when stop_ok is false.
 */

struct inference_service_result *
fake_inference_service_controller_stop(struct fake_inference_service_controller *self)
{
	self->stop_calls++;

	if (!self->stop_ok)
		return static_cast<struct inference_service_result*>(sp_raise(&InferenceServiceError, "fake stop failed"));

	if (self->release_ok)
		self->running = false;

	return fake_inference_service_controller_status(self);
}

/**
 * @brief Counts the call and starts, unless told to fail.
 *
 * @param self  The double.
 * @return The status afterwards; NULL with a pending error.
 * @exception InferenceServiceError when start_ok is false.
 */

struct inference_service_result *
fake_inference_service_controller_start(struct fake_inference_service_controller *self)
{
	self->start_calls++;

	if (!self->start_ok)
		return static_cast<struct inference_service_result*>(sp_raise(&InferenceServiceError, "fake start failed"));

	self->running = true;

	return fake_inference_service_controller_status(self);
}

/**
 * @brief The current status, at once.
 *
 * @param self  The double.
 * @return The result.
 */

struct inference_service_result *
fake_inference_service_controller_wait_stopped(struct fake_inference_service_controller *self)
{
	return fake_inference_service_controller_status(self);
}

/**
 * @brief The current status, at once.
 *
 * @param self  The double.
 * @return The result.
 */

struct inference_service_result *
fake_inference_service_controller_wait_ready(struct fake_inference_service_controller *self)
{
	return fake_inference_service_controller_status(self);
}

/**
 * @brief Entry of the generic handle: status of the double.
 *
 * @param self  The struct fake_inference_service_controller.
 * @return The result.
 */

static struct inference_service_result *fake_entry_status(void *self)
{
	return fake_inference_service_controller_status(static_cast<struct fake_inference_service_controller*>(self));
}

/**
 * @brief Entry of the generic handle: stop of the double.
 *
 * @param self  The struct fake_inference_service_controller.
 * @return The result; NULL with a pending error.
 */

static struct inference_service_result *fake_entry_stop(void *self)
{
	return fake_inference_service_controller_stop(static_cast<struct fake_inference_service_controller*>(self));
}

/**
 * @brief Entry of the generic handle: start of the double.
 *
 * @param self  The struct fake_inference_service_controller.
 * @return The result; NULL with a pending error.
 */

static struct inference_service_result *fake_entry_start(void *self)
{
	return fake_inference_service_controller_start(static_cast<struct fake_inference_service_controller*>(self));
}

/**
 * @brief The double as the generic handle.
 *
 * @param self  The double.
 * @return A handle whose owner points at the double's owner field.
 */

struct inference_service_controller *
fake_inference_service_controller_as_controller(struct fake_inference_service_controller *self)
{
	struct inference_service_controller *view = SP_NEW(struct inference_service_controller);

	view->self = self;
	view->owner = &self->owner;
	view->status = fake_entry_status;
	view->stop = fake_entry_stop;
	view->start = fake_entry_start;
	view->wait_stopped = fake_entry_status;
	view->wait_ready = fake_entry_status;

	return view;
}
