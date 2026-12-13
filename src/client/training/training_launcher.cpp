/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Controlled training launchers. No launcher is visible to the model: the
 * SSH launcher runs constant scripts on the training host and passes every
 * value as a validated positional argument.
 */

#include <client/training/training_launcher.h>

#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <client/training/training_jobs.h>

SP_EXC_DEFINE(TrainingLauncherError, RuntimeError);

#define SAFE_HOST "[A-Za-z0-9][A-Za-z0-9_.@-]{0,254}\\Z"
#define SAFE_EXECUTABLE "(?:/[A-Za-z0-9_.+-]+)+|[A-Za-z0-9][A-Za-z0-9_.+-]*\\Z"
#define SAFE_REMOTE_ROOT "(?:/[A-Za-z0-9_.+-]+)+\\Z"
#define SAFE_LOCAL_PATH "(?:/[A-Za-z0-9_.+-]+)+\\Z"
#define SAFE_PROCESS "[1-9][0-9]{0,18}\\Z"
#define IMMUTABLE_REVISION "[0-9a-fA-F]{40,64}\\Z"
#define GPU_SELECTOR "(?:GPU-[0-9a-fA-F-]{8,}|[0-9]+(?:,[0-9]+)*)\\Z"

/* Remote scripts: constants, fed to "sh -s" with validated positional arguments. */

static const char PROBE_SCRIPT[] =
	"set -eu\n"
	"printf 'hostname=%s\\n' \"$(hostname)\"\n"
	"if command -v \"$1\" >/dev/null 2>&1; then\n"
	"  printf 'axolotl_path=%s\\n' \"$(command -v \"$1\")\"\n"
	"  version=$(\"$1\" --version 2>&1 | head -n 1 || true)\n"
	"  test -n \"$version\" && printf 'axolotl_version=%s\\n' \"$version\" || true\n"
	"else\n"
	"  printf 'axolotl_missing=1\\n'; exit 20\n"
	"fi\n"
	"command -v setsid >/dev/null 2>&1 || { printf 'setsid_missing=1\\n'; exit 21; }\n"
	"if command -v nvidia-smi >/dev/null 2>&1; then\n"
	"  if test -n \"$3\"; then\n"
	"    export CUDA_VISIBLE_DEVICES=\"$3\"\n"
	"    nvidia-smi --id=\"$3\" --query-gpu=name,memory.total,memory.free "
		"--format=csv,noheader,nounits || true\n"
	"  else\n"
	"    nvidia-smi --query-gpu=name,memory.total,memory.free --format=csv,noheader,nounits "
		"|| true\n"
	"  fi\n"
	"else printf 'cuda_unknown=1\\n'; fi\n"
	"df -Pk \"$2\" 2>/dev/null | tail -n 1 || df -Pk \"$(dirname \"$2\")\" 2>/dev/null | "
		"tail -n 1 || true\n";

static const char PREPARE_REMOTE_SCRIPT[] =
	"set -eu\n"
	"root=$1; job=$2; remote=$3\n"
	"case \"$remote\" in \"$root\"/jobs/\"$job\") ;; *) exit 41;; esac\n"
	"umask 077\n"
	"mkdir -p \"$remote/bundle\" \"$remote/output\" \"$remote/logs\" \"$remote/state\"\n"
	"printf '%s\\n' \"$job\" > \"$remote/.spear-training-job\"\n";

static const char PREFLIGHT_SCRIPT[] =
	"set -eu\n"
	"root=$1; job=$2; remote=$3; ax=$4; config=$5; examples=$6; bundle_sum=$7; visible=$8\n"
	"case \"$remote\" in \"$root\"/jobs/\"$job\") ;; *) exit 41;; esac\n"
	"test \"$(cat \"$remote/.spear-training-job\")\" = \"$job\"\n"
	"cd \"$remote/bundle\"\n"
	"if test -n \"$visible\"; then export CUDA_VISIBLE_DEVICES=\"$visible\"; fi\n"
	"actual=$(sha256sum checksums.sha256 | awk '{print $1}')\n"
	"test \"$actual\" = \"$bundle_sum\"\n"
	"sha256sum -c checksums.sha256\n"
	"\"$ax\" preprocess \"configs/$config\" --debug --debug-num-examples \"$examples\"\n";

static const char START_SCRIPT[] =
	"set -eu\n"
	"        root=$1; job=$2; remote=$3; ax=$4; config=$5; visible=$6\n"
	"case \"$remote\" in \"$root\"/jobs/\"$job\") ;; *) exit 41;; esac\n"
	"test \"$(cat \"$remote/.spear-training-job\")\" = \"$job\"\n"
	"cat > \"$remote/run.sh\" <<'SPEAR_RUN'\n"
	"#!/bin/sh\n"
	"set -u\n"
	"remote=$1; ax=$2; config=$3\n"
	"cd \"$remote\" || exit 90\n"
	"umask 077\n"
	"visible=$4\n"
	"if test -n \"$visible\"; then export CUDA_VISIBLE_DEVICES=\"$visible\"; fi\n"
	"date -u +%Y-%m-%dT%H:%M:%SZ > state/started_at\n"
	"printf '%s\\n' \"$$\" > state/pid\n"
	"ps -o pgid= -p \"$$\" | tr -d ' ' > state/pgid\n"
	"\"$ax\" train \"bundle/configs/$config\" > logs/train.log 2>&1\n"
	"code=$?\n"
	"printf '%s\\n' \"$code\" > \"state/.exit_code.$$\"\n"
	"mv \"state/.exit_code.$$\" state/exit_code\n"
	"date -u +%Y-%m-%dT%H:%M:%SZ > state/completed_at\n"
	"exit \"$code\"\n"
	"SPEAR_RUN\n"
	"chmod 700 \"$remote/run.sh\"\n"
	"nohup setsid \"$remote/run.sh\" \"$remote\" \"$ax\" \"$config\" \"$visible\" </dev/null "
		">/dev/null 2>&1 &\n"
	"pid=$!\n"
	"printf 'pid=%s\\npgid=%s\\n' \"$pid\" \"$pid\"\n";

static const char STATUS_SCRIPT[] =
	"set -eu\n"
	"root=$1; job=$2; remote=$3; expected=$4\n"
	"case \"$remote\" in \"$root\"/jobs/\"$job\") ;; *) exit 41;; esac\n"
	"test \"$(cat \"$remote/.spear-training-job\" 2>/dev/null || true)\" = \"$job\" || { "
		"printf 'identity=invalid\\n'; exit 0; }\n"
	"test -f \"$remote/state/started_at\" && printf 'started_at=%s\\n' \"$(cat "
		"\"$remote/state/started_at\")\"\n"
	"if test -f \"$remote/state/exit_code\"; then\n"
	" printf 'terminal=1\\nexit_code=%s\\n' \"$(cat \"$remote/state/exit_code\")\"\n"
	" test -f \"$remote/state/completed_at\" && printf 'completed_at=%s\\n' \"$(cat "
		"\"$remote/state/completed_at\")\"\n"
	"elif test -n \"$expected\" && test \"$(cat \"$remote/state/pgid\" 2>/dev/null || "
		"true)\" = \"$expected\" && kill -0 -- \"-$expected\" 2>/dev/null; then\n"
	" printf 'running=1\\n'\n"
	"else printf 'lost=1\\n'; fi\n"
	"tail -n 50 \"$remote/logs/train.log\" 2>/dev/null | sed 's/^/SPEAR_LOG:/' || true\n";

static const char STOP_SCRIPT[] =
	"set -eu\n"
	"root=$1; job=$2; remote=$3; expected=$4; timeout=$5\n"
	"case \"$remote\" in \"$root\"/jobs/\"$job\") ;; *) exit 41;; esac\n"
	"test \"$(cat \"$remote/.spear-training-job\")\" = \"$job\"\n"
	"actual=$(cat \"$remote/state/pgid\")\n"
	"test \"$actual\" = \"$expected\"\n"
	"case \"$actual\" in ''|*[!0-9]*) exit 42;; esac\n"
	"kill -TERM -- \"-$actual\"\n"
	"i=0\n"
	"while kill -0 -- \"-$actual\" 2>/dev/null && test \"$i\" -lt \"$timeout\"; do sleep 1; "
		"i=$((i+1)); done\n"
	"if kill -0 -- \"-$actual\" 2>/dev/null; then printf 'running=1\\n'; else printf "
		"'stopped=1\\n'; fi\n";

static const char LOGS_SCRIPT[] =
	"set -eu\n"
	"root=$1; job=$2; remote=$3; lines=$4\n"
	"case \"$remote\" in \"$root\"/jobs/\"$job\") ;; *) exit 41;; esac\n"
	"test \"$(cat \"$remote/.spear-training-job\")\" = \"$job\"\n"
	"tail -n \"$lines\" \"$remote/logs/train.log\" 2>/dev/null || true\n";

/**
 * @brief Tells whether a pattern matches the whole of a text.
 *
 * @param pattern  Regular expression.
 * @param text     Text to test; NULL never matches.
 * @return true on a full match.
 */

static bool fullmatch(const char *pattern, const char *text)
{
	return text && sp_re_fullmatch_p(pattern, 0, text) != NULL;
}

/**
 * @brief Refuses anything but an immutable commit hash as source model revision.
 *
 * A branch or tag would let the same bundle train against different weights
 * on different days, which is exactly what a training run must not do.
 *
 * @param revision  Candidate revision; may be NULL.
 * @return revision itself; NULL with a pending error when it is refused.
 * @exception TrainingLauncherError when revision is not 40 to 64 hex digits.
 */

const char *training_launcher_validate_source_model_revision(const char *revision)
{
	if (!fullmatch(IMMUTABLE_REVISION, revision))
		return static_cast<const char*>(sp_raise(&TrainingLauncherError,
				"source model revision must be an immutable 40-64 character "
				"commit hash"));

	return revision;
}

/**
 * @brief Allocates a configuration with the default values.
 *
 * The defaults do not validate: host and remote root are empty.
 *
 * @return The new configuration.
 */

struct training_execution_configuration *training_execution_configuration_new(void)
{
	struct training_execution_configuration *self =
		SP_NEW(struct training_execution_configuration);

	self->launcher = "ssh";
	self->host = "";
	self->remote_root = "";
	self->axolotl_executable = "axolotl";
	self->interpreter_executable = "python3";
	self->cuda_visibility_policy = "operator_default";

	/* Planning floors: the card verdict's MAY_FIT line, and room for the shards. */

	self->minimum_free_vram_gib = spv_float(48.0);
	self->minimum_model_storage_gib = spv_float(64.0);
	self->inference_service_type = "manual_wrapper";
	self->inference_service_port = 8010;
	self->inference_service_health_path = "/health";
	self->restart_inference_after_training = true;
	self->inference_stop_timeout_seconds = 30;
	self->preprocess_examples = 3;
	self->stop_timeout_seconds = 10;

	return self;
}

/**
 * @brief Tells whether a path has a ".." component.
 *
 * @param path  Path to inspect.
 * @return true when one of its components is "..".
 */

static bool has_parent_part(const char *path)
{
	struct sp_strv *parts = sp_path_parts(path);

	return sp_strv_contains(parts, "..");
}

/**
 * @brief Checks a remote directory setting: absolute, no "..", plain characters.
 *
 * @param value  Setting; NULL is accepted.
 * @return true when it is acceptable.
 */

static bool safe_remote_tree(const char *value)
{
	return !value || (sp_path_isabs(value) && !has_parent_part(value) &&
			  fullmatch(SAFE_REMOTE_ROOT, value));
}

/**
 * @brief Checks that every setting is safe to hand to ssh and to the remote scripts.
 *
 * @param self  Configuration to check.
 * @return 0 when it is usable, -1 with a pending error otherwise.
 * @exception TrainingLauncherError naming the first setting that is missing,
 *            unsafe or out of range.
 */

int training_execution_configuration_validate(const struct training_execution_configuration *self)
{
	const char *names[3];
	const char *values[3];
	size_t i;

	if (!sp_streq(self->launcher, "ssh"))
		return SP_RAISE_INT(&TrainingLauncherError,
				    "only the ssh training launcher is configured");

	/*
	 * "not configured" and "configured badly" are different operator
	 * errors and get different sentences.
	 */

	if (sp_empty(self->host))
		return SP_RAISE_INT(&TrainingLauncherError,
				    "no SSH host configured for training (set \"host\" in the "
				    "training execution configuration)");

	if (!fullmatch(SAFE_HOST, self->host))
		return SP_RAISE_INT(&TrainingLauncherError, "unsafe SSH host");

	if (self->ssh_identity_file &&
	    (!sp_path_isabs(self->ssh_identity_file) ||
	     !fullmatch(SAFE_LOCAL_PATH, self->ssh_identity_file)))
		return SP_RAISE_INT(&TrainingLauncherError, "unsafe SSH identity-file path");

	if (sp_empty(self->remote_root))
		return SP_RAISE_INT(&TrainingLauncherError,
				    "no remote training root configured (set \"remote_root\" in "
				    "the training execution configuration)");

	if (!sp_path_isabs(self->remote_root) || has_parent_part(self->remote_root) ||
	    strcmp(self->remote_root, "/") == 0 || !fullmatch(SAFE_REMOTE_ROOT, self->remote_root))
		return SP_RAISE_INT(&TrainingLauncherError, "unsafe remote training root");

	if (!fullmatch(SAFE_EXECUTABLE, self->axolotl_executable))
		return SP_RAISE_INT(&TrainingLauncherError, "unsafe Axolotl executable");

	if (!fullmatch(SAFE_EXECUTABLE, self->interpreter_executable))
		return SP_RAISE_INT(&TrainingLauncherError, "unsafe Python executable");

	if (!safe_remote_tree(self->tokenizer_cache_root))
		return SP_RAISE_INT(&TrainingLauncherError, "unsafe tokenizer cache root");

	if (!safe_remote_tree(self->hf_cache_root))
		return SP_RAISE_INT(&TrainingLauncherError, "unsafe HF cache root");

	if (!sp_streq(self->cuda_visibility_policy, "operator_default") &&
	    !sp_streq(self->cuda_visibility_policy, "all") &&
	    !sp_streq(self->cuda_visibility_policy, "configured"))
		return SP_RAISE_INT(&TrainingLauncherError, "unknown CUDA visibility policy");

	if (self->cuda_visible_devices && !fullmatch(GPU_SELECTOR, self->cuda_visible_devices))
		return SP_RAISE_INT(&TrainingLauncherError, "unsafe CUDA visible-device selector");

	if (self->minimum_free_vram_gib && spv_as_float(self->minimum_free_vram_gib, 0) < 0)
		return SP_RAISE_INT(&TrainingLauncherError, "minimum free VRAM cannot be negative");

	if (self->minimum_model_storage_gib &&
	    spv_as_float(self->minimum_model_storage_gib, 0) < 0)
		return SP_RAISE_INT(&TrainingLauncherError,
				    "minimum model storage cannot be negative");

	if (!sp_streq(self->inference_service_type, "manual_wrapper") &&
	    !sp_streq(self->inference_service_type, "systemd") &&
	    !sp_streq(self->inference_service_type, "disabled"))
		return SP_RAISE_INT(&TrainingLauncherError, "unknown inference service type");

	names[0] = "inference service wrapper";
	values[0] = self->inference_service_wrapper;
	names[1] = "inference service binary";
	values[1] = self->inference_service_binary;
	names[2] = "inference service model";
	values[2] = self->inference_service_model;

	for (i = 0; i < 3; i++) {
		if (values[i] && (!sp_path_isabs(values[i]) ||
				  !fullmatch(SAFE_REMOTE_ROOT, values[i])))
			return SP_RAISE_INT(&TrainingLauncherError, "unsafe %s path", names[i]);
	}

	/*
	 * The controller matches the running process on binary AND model, so a
	 * service it is expected to manage cannot be identified without both.
	 * Refused here rather than at the far end of an ssh call.
	 */

	if (!sp_streq(self->inference_service_type, "disabled")) {
		if (sp_empty(self->inference_service_binary))
			return SP_RAISE_INT(&TrainingLauncherError,
					    "inference service binary path is not configured "
					    "(required unless inference_service_type is "
					    "\"disabled\")");

		if (sp_empty(self->inference_service_model))
			return SP_RAISE_INT(&TrainingLauncherError,
					    "inference service model path is not configured "
					    "(required unless inference_service_type is "
					    "\"disabled\")");
	}

	if (self->inference_service_port < 1 || self->inference_service_port > 65535)
		return SP_RAISE_INT(&TrainingLauncherError, "invalid inference service port");

	if (!fullmatch("/[A-Za-z0-9_.-]+", self->inference_service_health_path))
		return SP_RAISE_INT(&TrainingLauncherError, "unsafe inference health path");

	if (self->inference_service_gpu_uuid &&
	    !fullmatch(GPU_SELECTOR, self->inference_service_gpu_uuid))
		return SP_RAISE_INT(&TrainingLauncherError, "unsafe inference GPU selector");

	if (self->inference_stop_timeout_seconds < 1 || self->inference_stop_timeout_seconds > 300)
		return SP_RAISE_INT(&TrainingLauncherError, "invalid inference stop timeout");

	if (self->preprocess_examples < 1 || self->preprocess_examples > 20)
		return SP_RAISE_INT(&TrainingLauncherError,
				    "preprocess example count must be between 1 and 20");

	if (self->stop_timeout_seconds < 1 || self->stop_timeout_seconds > 60)
		return SP_RAISE_INT(&TrainingLauncherError,
				    "stop timeout must be between 1 and 60 seconds");

	if (self->source_model_revision &&
	    !training_launcher_validate_source_model_revision(self->source_model_revision))
		return -1;

	return 0;
}

/* Keys of a configuration file, in field order. */

static const char *const configuration_keys[] = {
	"launcher", "host", "ssh_identity_file", "remote_root", "axolotl_executable",
	"python_executable", "tokenizer_cache_root", "hf_cache_root", "cuda_visibility_policy",
	"cuda_visible_devices", "minimum_free_vram_gib", "minimum_model_storage_gib",
	"inference_service_type", "inference_service_wrapper", "inference_service_binary",
	"inference_service_model", "inference_service_port", "inference_service_health_path",
	"inference_service_gpu_uuid", "restart_inference_after_training",
	"inference_stop_timeout_seconds", "source_model_revision", "preprocess_examples",
	"stop_timeout_seconds",
};

/**
 * @brief Reads a text setting of a configuration file.
 *
 * @param value     Settings object.
 * @param key       Setting name.
 * @param nullable  Whether null is accepted (stored as NULL).
 * @param out       Receives the text; left alone when the setting is absent.
 * @return 0 on success, -1 with a pending error.
 * @exception TypeError when the setting is not text.
 */

static int text_setting(const sp_val *value, const char *key, bool nullable, const char **out)
{
	const sp_val *item;

	if (!spv_has(value, key))
		return 0;

	item = spv_get(value, key);

	if (spv_is_str(item) || (nullable && !item)) {
		*out = spv_as_str(item);

		return 0;
	}

	return SP_RAISE_INT(&TypeError, "training execution setting %s must be a string, not %s",
			    key, spv_repr(item));
}

/**
 * @brief Reads an integer setting of a configuration file.
 *
 * @param value  Settings object.
 * @param key    Setting name.
 * @param out    Receives the integer; left alone when the setting is absent.
 * @return 0 on success, -1 with a pending error.
 * @exception TypeError when the setting is not a whole number.
 */

static int int_setting(const sp_val *value, const char *key, int64_t *out)
{
	const sp_val *item;
	double number;

	if (!spv_has(value, key))
		return 0;

	item = spv_get(value, key);

	if (spv_is_int(item) || spv_is_bool(item)) {
		*out = spv_as_int(item, 0);

		return 0;
	}

	number = spv_as_float(item, 0.5);

	if (spv_is_float(item) && number == (double)(int64_t)number) {
		*out = (int64_t)number;

		return 0;
	}

	return SP_RAISE_INT(&TypeError, "training execution setting %s must be an integer, not %s",
			    key, spv_repr(item));
}

/**
 * @brief Reads an optional number setting of a configuration file.
 *
 * @param value  Settings object.
 * @param key    Setting name.
 * @param out    Receives a float, or NULL for null; left alone when absent.
 * @return 0 on success, -1 with a pending error.
 * @exception TypeError when the setting is neither a number nor null.
 */

static int number_setting(const sp_val *value, const char *key, sp_val **out)
{
	const sp_val *item;

	if (!spv_has(value, key))
		return 0;

	item = spv_get(value, key);

	if (!item) {
		*out = NULL;

		return 0;
	}

	if (spv_is_number(item)) {
		*out = spv_float(spv_as_float(item, 0));

		return 0;
	}

	return SP_RAISE_INT(&TypeError, "training execution setting %s must be a number, not %s",
			    key, spv_repr(item));
}

/**
 * @brief Reads and validates a configuration file.
 *
 * @param path  JSON file holding an object of settings.
 * @return The configuration; NULL with a pending error on failure.
 * @exception OSError when the file cannot be read.
 * @exception JSONDecodeError when it is not JSON.
 * @exception TrainingLauncherError when it is not an object, names an unknown
 *            setting, or fails validation.
 * @exception TypeError when a setting has a value of the wrong kind.
 */

struct training_execution_configuration *training_execution_configuration_load(const char *path)
{
	struct training_execution_configuration *config;
	char *text = sp_fs_read_text(path);
	sp_val *value;
	const char *key;
	sp_val *item;
	size_t i;
	bool known;

	if (!text)
		return NULL;

	value = sp_json_loads(text);

	if (sp_err())
		return NULL;

	if (!spv_is_dict(value))
		return static_cast<struct training_execution_configuration*>(sp_raise(&TrainingLauncherError,
				"training execution config must be an object"));

	SPV_DICT_FOREACH(value, key, item) {
		(void)item;
		known = false;

		for (i = 0; i < SP_ARRAY_LEN(configuration_keys); i++)
			known = known || strcmp(key, configuration_keys[i]) == 0;

		if (!known)
			return static_cast<struct training_execution_configuration*>(sp_raise(&TrainingLauncherError,
					"unknown training execution configuration fields"));
	}

	/*
	 * Unknown fields were already refused above, so this cannot silently
	 * ignore a setting the operator believed they had set.
	 */

	config = training_execution_configuration_new();

	if (text_setting(value, "launcher", false, &config->launcher) < 0 ||
	    text_setting(value, "host", false, &config->host) < 0 ||
	    text_setting(value, "ssh_identity_file", true, &config->ssh_identity_file) < 0 ||
	    text_setting(value, "remote_root", false, &config->remote_root) < 0 ||
	    text_setting(value, "axolotl_executable", false, &config->axolotl_executable) < 0 ||
	    text_setting(value, "python_executable", false, &config->interpreter_executable) < 0 ||
	    text_setting(value, "tokenizer_cache_root", true, &config->tokenizer_cache_root) < 0 ||
	    text_setting(value, "hf_cache_root", true, &config->hf_cache_root) < 0 ||
	    text_setting(value, "cuda_visibility_policy", false,
			 &config->cuda_visibility_policy) < 0 ||
	    text_setting(value, "cuda_visible_devices", true, &config->cuda_visible_devices) < 0 ||
	    number_setting(value, "minimum_free_vram_gib", &config->minimum_free_vram_gib) < 0 ||
	    number_setting(value, "minimum_model_storage_gib",
			   &config->minimum_model_storage_gib) < 0 ||
	    text_setting(value, "inference_service_type", false,
			 &config->inference_service_type) < 0 ||
	    text_setting(value, "inference_service_wrapper", true,
			 &config->inference_service_wrapper) < 0 ||
	    text_setting(value, "inference_service_binary", true,
			 &config->inference_service_binary) < 0 ||
	    text_setting(value, "inference_service_model", true,
			 &config->inference_service_model) < 0 ||
	    int_setting(value, "inference_service_port", &config->inference_service_port) < 0 ||
	    text_setting(value, "inference_service_health_path", false,
			 &config->inference_service_health_path) < 0 ||
	    text_setting(value, "inference_service_gpu_uuid", true,
			 &config->inference_service_gpu_uuid) < 0 ||
	    int_setting(value, "inference_stop_timeout_seconds",
			&config->inference_stop_timeout_seconds) < 0 ||
	    text_setting(value, "source_model_revision", true,
			 &config->source_model_revision) < 0 ||
	    int_setting(value, "preprocess_examples", &config->preprocess_examples) < 0 ||
	    int_setting(value, "stop_timeout_seconds", &config->stop_timeout_seconds) < 0)
		return NULL;

	if (spv_has(value, "restart_inference_after_training"))
		config->restart_inference_after_training =
			spv_truthy(spv_get(value, "restart_inference_after_training"));

	if (training_execution_configuration_validate(config) < 0)
		return NULL;

	return config;
}

/**
 * @brief Allocates a failed preflight result with an empty hardware dict and no output.
 *
 * @return The new result.
 */

struct preflight_result *preflight_result_new(void)
{
	struct preflight_result *self = SP_NEW(struct preflight_result);

	self->summary = "";
	self->hardware = spv_dict();
	self->output = "";

	return self;
}

/**
 * @brief Builds a preflight result.
 *
 * @param success            The host is usable.
 * @param summary            One line for the operator.
 * @param axolotl_version    Version reported by the host; may be NULL.
 * @param hardware           Hardware dict; NULL for an empty one.
 * @param checksum_verified  The bundle checksums were verified remotely.
 * @param output             Bounded output of the host.
 * @return The result.
 */

static struct preflight_result *make_preflight(bool success, const char *summary,
					       const char *axolotl_version, sp_val *hardware,
					       bool checksum_verified, const char *output)
{
	struct preflight_result *result = preflight_result_new();

	result->success = success;
	result->summary = summary;
	result->axolotl_version = axolotl_version;
	result->hardware = hardware ? hardware : spv_dict();
	result->checksum_verified = checksum_verified;
	result->output = output;

	return result;
}

/**
 * @brief Allocates a failed start result with an empty identity and summary.
 *
 * @return The new result.
 */

struct start_result *start_result_new(void)
{
	struct start_result *self = SP_NEW(struct start_result);

	self->process_identity = spv_dict();
	self->summary = "";

	return self;
}

/**
 * @brief Allocates a status result: not running, not terminal, identity valid, no metrics.
 *
 * @return The new result.
 */

struct status_result *status_result_new(void)
{
	struct status_result *self = SP_NEW(struct status_result);

	self->metrics = spv_dict();
	self->identity_valid = true;

	return self;
}

/**
 * @brief Gives a status result as a dict of its fields.
 *
 * @param self  Result to serialise.
 * @return A dict holding every field under its own name.
 */

sp_val *status_result_to_val(const struct status_result *self)
{
	return spv_dict_of("process_running", spv_bool(self->process_running),
			   "terminal", spv_bool(self->terminal),
			   "exit_code", spv_copy(self->exit_code),
			   "started_at", spv_str(self->started_at),
			   "completed_at", spv_str(self->completed_at),
			   "output_reference", spv_str(self->output_reference),
			   "metrics", self->metrics ? self->metrics : spv_dict(),
			   "identity_valid", spv_bool(self->identity_valid), NULL);
}

/**
 * @brief Runs a command on this host, capturing its outputs as text.
 *
 * @param self        Unused.
 * @param argv        Program and arguments.
 * @param input_text  Standard input; NULL leaves it inherited.
 * @param timeout     Seconds before the command is killed.
 * @return The result; NULL with a pending error.
 * @exception OSError when the program cannot be started.
 * @exception TimeoutExpired when it runs past timeout.
 * @exception UnicodeDecodeError when an output is not UTF-8.
 */

static struct training_launcher_command_result *run_locally(void *self,
							    const struct sp_strv *argv,
							    const char *input_text,
							    int64_t timeout)
{
	struct sp_proc_opts opts = { 0 };
	struct training_launcher_command_result *result;
	struct sp_proc_result *done;

	opts.input = input_text;
	opts.text = true;
	opts.capture_output = true;
	opts.timeout = (double)timeout;
	opts.raise_timeout = true;
	done = sp_proc_run(argv, &opts);

	if (!done)
		return NULL;

	result = SP_NEW(struct training_launcher_command_result);
	result->returncode = done->returncode;
	result->stdout_text = done->out ? done->out : "";
	result->stderr_text = done->err ? done->err : "";

	return result;
}

/**
 * @brief Allocates the runner that really executes commands on this host.
 *
 * @return The new runner.
 */

struct training_launcher_command_runner *training_launcher_command_runner_new(void)
{
	struct training_launcher_command_runner *self =
		SP_NEW(struct training_launcher_command_runner);

	self->run = run_locally;

	return self;
}

/**
 * @brief Runs one command through a runner.
 *
 * @param self        Runner.
 * @param argv        Program and arguments.
 * @param input_text  Text for the standard input; NULL for none.
 * @param timeout     Seconds to wait; callers normally pass 30.
 * @return The result; NULL with a pending error on failure.
 * @exception OSError when the program cannot be started.
 * @exception TimeoutExpired when it runs past timeout.
 */

struct training_launcher_command_result *
training_launcher_command_runner_run(struct training_launcher_command_runner *self,
				     const struct sp_strv *argv, const char *input_text,
				     int64_t timeout)
{
	return self->run(self->self, argv, input_text, timeout);
}

/**
 * @brief Interface adapter for ssh_training_launcher_preflight().
 *
 * @param self         SSH launcher.
 * @param job          Job being launched.
 * @param bundle       Local bundle directory.
 * @param config_name  Training configuration file name.
 * @return As ssh_training_launcher_preflight().
 */

static struct preflight_result *view_preflight(void *self, const struct training_job *job,
					       const char *bundle, const char *config_name)
{
	return ssh_training_launcher_preflight(static_cast<struct ssh_training_launcher*>(self), job, bundle, config_name);
}

/**
 * @brief Interface adapter for ssh_training_launcher_start().
 *
 * @param self         SSH launcher.
 * @param job          Job being launched.
 * @param bundle       Local bundle directory.
 * @param config_name  Training configuration file name.
 * @return As ssh_training_launcher_start().
 */

static struct start_result *view_start(void *self, const struct training_job *job,
				       const char *bundle, const char *config_name)
{
	return ssh_training_launcher_start(static_cast<struct ssh_training_launcher*>(self), job, bundle, config_name);
}

/**
 * @brief Interface adapter for ssh_training_launcher_status().
 *
 * @param self  SSH launcher.
 * @param job   Job to look up.
 * @return As ssh_training_launcher_status().
 */

static struct status_result *view_status(void *self, const struct training_job *job)
{
	return ssh_training_launcher_status(static_cast<struct ssh_training_launcher*>(self), job);
}

/**
 * @brief Interface adapter for ssh_training_launcher_stop().
 *
 * @param self  SSH launcher.
 * @param job   Job to stop.
 * @return As ssh_training_launcher_stop().
 */

static struct status_result *view_stop(void *self, const struct training_job *job)
{
	return ssh_training_launcher_stop(static_cast<struct ssh_training_launcher*>(self), job);
}

/**
 * @brief Interface adapter for ssh_training_launcher_logs().
 *
 * @param self   SSH launcher.
 * @param job    Job whose log is wanted.
 * @param lines  Number of lines.
 * @return As ssh_training_launcher_logs().
 */

static char *view_logs(void *self, const struct training_job *job, int64_t lines)
{
	return ssh_training_launcher_logs(static_cast<struct ssh_training_launcher*>(self), job, lines);
}

/**
 * @brief Interface adapter for ssh_training_launcher_inspect().
 *
 * @param self  SSH launcher.
 * @param job   Job to inspect.
 * @return As ssh_training_launcher_inspect().
 */

static sp_val *view_inspect(void *self, const struct training_job *job)
{
	return ssh_training_launcher_inspect(static_cast<struct ssh_training_launcher*>(self), job);
}

/**
 * @brief Builds an SSH launcher over a validated configuration.
 *
 * @param configuration  Where and how to train.
 * @param runner         Command runner; NULL for the real one.
 * @return The launcher; NULL with a pending error on failure.
 * @exception TrainingLauncherError when the configuration does not validate.
 */

struct ssh_training_launcher *
ssh_training_launcher_new(struct training_execution_configuration *configuration,
			  struct training_launcher_command_runner *runner)
{
	struct ssh_training_launcher *self;
	struct training_launcher *view;

	if (training_execution_configuration_validate(configuration) < 0)
		return NULL;

	self = SP_NEW(struct ssh_training_launcher);
	self->launcher_type = "ssh";
	self->configuration = configuration;
	self->runner = runner ? runner : training_launcher_command_runner_new();

	view = SP_NEW(struct training_launcher);
	view->launcher_type = "ssh";
	view->self = self;
	view->preflight = view_preflight;
	view->start = view_start;
	view->status = view_status;
	view->stop = view_stop;
	view->logs = view_logs;
	view->inspect = view_inspect;
	self->view = view;

	return self;
}

/**
 * @brief Gives the launcher interface bound to an SSH launcher.
 *
 * @param self  SSH launcher.
 * @return The interface whose functions act on self.
 */

struct training_launcher *ssh_training_launcher_as_launcher(struct ssh_training_launcher *self)
{
	return self->view;
}

/**
 * @brief Recovers the SSH launcher behind a launcher interface.
 *
 * @param launcher  Any launcher interface; may be NULL.
 * @return The SSH launcher, or NULL when the interface belongs to another kind
 *         of launcher, whatever launcher_type it declares.
 */

struct ssh_training_launcher *
ssh_training_launcher_from_launcher(const struct training_launcher *launcher)
{
	if (!launcher || launcher->preflight != view_preflight)
		return NULL;

	return static_cast<struct ssh_training_launcher*>(launcher->self);
}

/**
 * @brief Gives the ssh options that select the configured identity file.
 *
 * @param self  SSH launcher.
 * @return "-i" and the file, or nothing when none is configured.
 */

static struct sp_strv *ssh_options(const struct ssh_training_launcher *self)
{
	if (!sp_empty(self->configuration->ssh_identity_file))
		return sp_strv_of("-i", self->configuration->ssh_identity_file, NULL);

	return sp_strv_new();
}

/**
 * @brief Gives the remote directory of a job, confined to the configured root.
 *
 * @param self    SSH launcher.
 * @param job_id  Identifier of the job.
 * @return The absolute remote path; NULL with a pending error on failure.
 * @exception TrainingLauncherError when the identifier is unsafe or the path
 *            would leave the jobs directory.
 */

char *ssh_training_launcher_remote_directory(const struct ssh_training_launcher *self,
					     const char *job_id)
{
	char *jobs;
	char *path;

	/* The job record's own validation supplies the opaque-id check. */

	if (!training_job_store_shim_validate_job_id(job_id))
		return NULL;

	jobs = sp_path_div(self->configuration->remote_root, "jobs", NULL);
	path = sp_path_div(jobs, job_id, NULL);

	/*
	 * Belt and braces against a traversal that survived the id check:
	 * every remote script re-checks this same shape before touching
	 * anything.
	 */

	if (strcmp(sp_path_parent(path), jobs) != 0)
		return static_cast<char*>(sp_raise(&TrainingLauncherError, "remote job path escaped configured root"));

	return path;
}

/**
 * @brief Runs a trusted script on the host; only its positional arguments vary.
 *
 * The scripts are constants in this file. Values reach them as positional
 * arguments, never by interpolation, so nothing a job carries can become
 * remote shell code.
 *
 * @param self     SSH launcher.
 * @param script   Script fed to the remote shell.
 * @param args     Positional arguments.
 * @param timeout  Seconds to wait.
 * @return The result; NULL with a pending error.
 * @exception TrainingLauncherError when an argument holds a newline.
 * @exception OSError, TimeoutExpired from the runner.
 */

static struct training_launcher_command_result *
remote_run(struct ssh_training_launcher *self, const char *script, const struct sp_strv *args,
	   int64_t timeout)
{
	struct sp_strv *argv;
	size_t i;

	for (i = 0; i < args->len; i++) {
		if (strchr(args->items[i], '\n'))
			return static_cast<struct training_launcher_command_result*>(sp_raise(&TrainingLauncherError, "unsafe remote argument"));
	}

	argv = sp_strv_of("ssh", NULL);
	sp_strv_extend(argv, ssh_options(self));
	sp_strv_push(argv, "--");
	sp_strv_push(argv, self->configuration->host);
	sp_strv_push(argv, "sh");
	sp_strv_push(argv, "-s");
	sp_strv_push(argv, "--");
	sp_strv_extend(argv, args);

	return training_launcher_command_runner_run(self->runner, argv, script, timeout);
}

/**
 * @brief Gives the tail of what a command printed, both outputs together.
 *
 * @param result  Finished command.
 * @param limit   Number of code points kept.
 * @return The last limit code points of stdout followed by stderr.
 */

static char *bounded(const struct training_launcher_command_result *result, int64_t limit)
{
	char *text = sp_cat(sp_or(result->stdout_text, ""), sp_or(result->stderr_text, ""), NULL);

	return sp_cpslice(text, -limit, SP_END);
}

/**
 * @brief Finds the training library version the probe printed.
 *
 * @param output  Probe output.
 * @return The version, or NULL when absent, empty or overlong.
 */

static const char *probe_version(const char *output)
{
	struct sp_strv *lines = sp_splitlines(output, false);
	char *head;
	char *tail;
	char *version;
	size_t i;

	for (i = 0; i < lines->len; i++) {
		if (sp_startswith(lines->items[i], "axolotl_version=") &&
		    sp_cplen(lines->items[i]) <= 220) {
			sp_partition(lines->items[i], "=", &head, &tail);
			version = sp_strip(tail);

			return version[0] ? version : NULL;
		}
	}

	return NULL;
}

/**
 * @brief Tells whether a line holds at least one digit.
 *
 * @param line  Line to inspect.
 * @return true when a decimal digit appears.
 */

static bool has_digit(const char *line)
{
	for (; *line; line++) {
		if (*line >= '0' && *line <= '9')
			return true;
	}

	return false;
}

/**
 * @brief Sums the GPU lines of the probe output into a hardware estimate.
 *
 * @param output  Probe output.
 * @return Dict with gpu_models, gpu_count, total and available VRAM in GiB,
 *         vram_feasibility, source and warning.
 */

static sp_val *probe_hardware(const char *output)
{
	struct sp_strv *lines = sp_splitlines(output, false);
	struct sp_strv *gpu_lines = sp_strv_new();
	struct sp_strv *models = sp_strv_new();
	struct sp_strv *fields;
	struct sp_strv *parts;
	const char *feasibility;
	double total_mib = 0.0;
	double free_mib = 0.0;
	double number;
	double total_gib = 0.0;
	size_t i;
	size_t j;

	for (i = 0; i < lines->len; i++) {
		if (strchr(lines->items[i], ',') && has_digit(lines->items[i]))
			sp_strv_push(gpu_lines, sp_strip(lines->items[i]));
	}

	for (i = 0; i < gpu_lines->len && i < 16; i++) {
		parts = sp_split(gpu_lines->items[i], ",");
		fields = sp_strv_new();

		for (j = 0; j < parts->len; j++)
			sp_strv_push(fields, sp_strip(parts->items[j]));

		if (fields->len < 3)
			continue;

		/* The total is added before the free figure is read, as it was measured. */

		if (!sp_parse_float(fields->items[fields->len - 2], &number))
			continue;

		total_mib += number;

		if (!sp_parse_float(fields->items[fields->len - 1], &number))
			continue;

		free_mib += number;
		sp_strv_push(models, sp_join(",", sp_strv_slice(fields, 0,
								 (int64_t)fields->len - 2)));
	}

	if (total_mib)
		total_gib = total_mib / 1024;

	if (!total_mib)
		feasibility = "UNKNOWN";
	else if (total_gib >= 160)
		feasibility = "LIKELY_FITS";
	else if (total_gib >= 96)
		feasibility = "MAY_FIT";
	else if (total_gib < 48)
		feasibility = "LIKELY_DOES_NOT_FIT";
	else
		feasibility = "UNKNOWN";

	return spv_dict_of("gpu_models", spv_from_strv(models),
			   "gpu_count", spv_int((int64_t)models->len),
			   "total_vram_gib", total_mib ? spv_float(total_gib) : NULL,
			   "available_vram_gib", free_mib ? spv_float(free_mib / 1024) : NULL,
			   "vram_feasibility", spv_str(feasibility),
			   "source", spv_str("remote_preflight"),
			   "warning", spv_str("Peak memory depends on sequence length, batch size, "
					      "LoRA targets, optimizer, checkpointing, packing, "
					      "and versions."),
			   NULL);
}

/**
 * @brief Checks the host can run training at all, before anything is transferred.
 *
 * @param self  SSH launcher.
 * @return The result, with the host's version and hardware when it answered;
 *         NULL with a pending error on failure.
 * @exception OSError when ssh cannot be started.
 * @exception TimeoutExpired when the host does not answer in time.
 */

struct preflight_result *ssh_training_launcher_probe(struct ssh_training_launcher *self)
{
	const struct training_execution_configuration *config = self->configuration;
	struct training_launcher_command_result *result;
	char *output;

	result = remote_run(self, PROBE_SCRIPT,
			    sp_strv_of(config->axolotl_executable, config->remote_root,
				       sp_or(config->cuda_visible_devices, ""), NULL),
			    30);

	if (!result)
		return NULL;

	output = bounded(result, 16000);

	return make_preflight(result->returncode == 0,
			      result->returncode == 0 ? "remote environment available"
						      : "remote environment preflight failed",
			      probe_version(output), probe_hardware(output), false, output);
}

/**
 * @brief Creates the job's directories on the host and marks them as the job's.
 *
 * @param self  SSH launcher.
 * @param job   Job being launched.
 * @return The result; NULL with a pending error.
 * @exception TrainingLauncherError, OSError, TimeoutExpired as remote_run().
 */

static struct training_launcher_command_result *prepare_remote(struct ssh_training_launcher *self,
							       const struct training_job *job)
{
	char *remote = ssh_training_launcher_remote_directory(self, job->job_id);

	if (!remote)
		return NULL;

	return remote_run(self, PREPARE_REMOTE_SCRIPT,
			  sp_strv_of(self->configuration->remote_root, job->job_id, remote, NULL),
			  30);
}

/**
 * @brief Copies the local bundle to the job's directory on the host.
 *
 * Copies by checksum rather than size and time: a re-transfer must be decided
 * by content, and the remote side verifies checksums.sha256 afterwards.
 *
 * @param self    SSH launcher.
 * @param bundle  Local bundle directory.
 * @param remote  Remote job directory.
 * @return The result; NULL with a pending error.
 * @exception TrainingLauncherError when the bundle is not a sealed directory.
 * @exception OSError, TimeoutExpired from the runner.
 */

static struct training_launcher_command_result *transfer(struct ssh_training_launcher *self,
							 const char *bundle, const char *remote)
{
	const struct training_execution_configuration *config = self->configuration;
	char *destination;
	char *rsh;
	char *source;

	if (!sp_fs_is_dir(bundle) ||
	    !sp_fs_is_file(sp_path_div(bundle, "checksums.sha256", NULL)))
		return static_cast<struct training_launcher_command_result*>(sp_raise(&TrainingLauncherError, "invalid local training bundle"));

	destination = sp_fmt("%s:%s/bundle/", config->host, remote);
	rsh = !sp_empty(config->ssh_identity_file)
		      ? sp_fmt("ssh -i %s", config->ssh_identity_file) : sp_strdup("ssh");
	source = sp_path_resolve(bundle, false);

	if (!source)
		return NULL;

	return training_launcher_command_runner_run(
		self->runner,
		sp_strv_of("rsync", "--archive", "--checksum", "--protect-args", "--rsh", rsh, "--",
			   sp_cat(source, "/", NULL), destination, NULL),
		NULL, 600);
}

/**
 * @brief Probes, transfers the bundle, verifies checksums and preprocesses the data remotely.
 *
 * Nothing trains here. The point is to fail on the host, with a readable
 * reason, rather than partway into a run that has already taken the GPU.
 *
 * @param self         SSH launcher.
 * @param job          Job being launched.
 * @param bundle       Local bundle directory.
 * @param config_name  One of the three training configuration file names.
 * @return The result; NULL with a pending error on failure.
 * @exception TrainingLauncherError when config_name is not a known one, the
 *            local bundle is invalid or a remote argument is unsafe.
 * @exception OSError when ssh or rsync cannot be started.
 * @exception TimeoutExpired when a remote step runs past its bound.
 */

struct preflight_result *ssh_training_launcher_preflight(struct ssh_training_launcher *self,
							 const struct training_job *job,
							 const char *bundle,
							 const char *config_name)
{
	const struct training_execution_configuration *config = self->configuration;
	struct training_launcher_command_result *created;
	struct training_launcher_command_result *transferred;
	struct training_launcher_command_result *result;
	struct preflight_result *probe;
	char *remote;
	char *output;

	/*
	 * The name goes into a remote path, so it is chosen from a fixed set
	 * rather than merely sanitized.
	 */

	if (!sp_streq(config_name, "axolotl-sft.yml") &&
	    !sp_streq(config_name, "axolotl-kto.yml") &&
	    !sp_streq(config_name, "axolotl-dpo.yml"))
		return static_cast<struct preflight_result*>(sp_raise(&TrainingLauncherError, "invalid training config name"));

	probe = ssh_training_launcher_probe(self);

	if (!probe || !probe->success)
		return probe;

	created = prepare_remote(self, job);

	if (!created)
		return NULL;

	if (created->returncode)
		return make_preflight(false, "remote job directory creation failed",
				      probe->axolotl_version, probe->hardware, false,
				      bounded(created, 16000));

	remote = ssh_training_launcher_remote_directory(self, job->job_id);

	if (!remote)
		return NULL;

	transferred = transfer(self, bundle, remote);

	if (!transferred)
		return NULL;

	if (transferred->returncode)
		return make_preflight(false, "bundle transfer failed", probe->axolotl_version,
				      probe->hardware, false, bounded(transferred, 16000));

	result = remote_run(self, PREFLIGHT_SCRIPT,
			    sp_strv_of(config->remote_root, job->job_id, remote,
				       config->axolotl_executable, config_name,
				       sp_int_str(config->preprocess_examples),
				       sp_or(job->bundle_checksum, ""),
				       sp_or(config->cuda_visible_devices, ""), NULL),
			    1800);

	if (!result)
		return NULL;

	output = bounded(result, 16000);

	return make_preflight(result->returncode == 0,
			      result->returncode == 0 ? "preprocessing validation passed"
						      : "preprocessing validation failed",
			      probe->axolotl_version, probe->hardware, result->returncode == 0,
			      output);
}

/**
 * @brief Reads the key=value lines of a script's output.
 *
 * @param output  Script output.
 * @return Dict of stripped keys to stripped values; a later line wins.
 */

static sp_val *key_values(const char *output)
{
	struct sp_strv *lines = sp_splitlines(output, false);
	sp_val *values = spv_dict();
	char *key;
	char *value;
	size_t i;

	for (i = 0; i < lines->len; i++) {
		if (sp_partition(lines->items[i], "=", &key, &value))
			spv_set_str(values, sp_strip(key), sp_strip(value));
	}

	return values;
}

/**
 * @brief Reads a decimal integer the way the int constructor does.
 *
 * @param text  Text to convert.
 * @param out   Receives the value.
 * @return 0 on success, -1 with a pending error.
 * @exception ValueError when text is not an integer.
 */

static int to_int(const char *text, int64_t *out)
{
	if (!sp_parse_int(text, out))
		return SP_RAISE_INT(&ValueError, "invalid literal for int() with base 10: %s",
				    sp_repr(text));

	return 0;
}

/**
 * @brief Starts the detached training process on the host.
 *
 * @param self         SSH launcher.
 * @param job          Job being launched.
 * @param bundle       Local bundle directory.
 * @param config_name  Training configuration file name.
 * @return The result, with the remote process identity on success; NULL with a
 *         pending error on failure.
 * @exception TrainingLauncherError when the identifier or an argument is unsafe.
 * @exception OSError when ssh cannot be started.
 * @exception TimeoutExpired when the host does not answer in time.
 */

struct start_result *ssh_training_launcher_start(struct ssh_training_launcher *self,
						 const struct training_job *job,
						 const char *bundle, const char *config_name)
{
	const struct training_execution_configuration *config = self->configuration;
	struct training_launcher_command_result *result;
	struct start_result *started = start_result_new();
	char *remote = ssh_training_launcher_remote_directory(self, job->job_id);
	sp_val *values;
	const char *pid;
	int64_t pid_value;
	int64_t pgid_value;

	if (!remote)
		return NULL;

	result = remote_run(self, START_SCRIPT,
			    sp_strv_of(config->remote_root, job->job_id, remote,
				       config->axolotl_executable, config_name,
				       sp_or(config->cuda_visible_devices, ""), NULL),
			    30);

	if (!result)
		return NULL;

	if (result->returncode) {
		started->summary = bounded(result, 16000);

		return started;
	}

	values = key_values(result->stdout_text);
	pid = spv_str_or(spv_get(values, "pid"), "");

	if (!fullmatch(SAFE_PROCESS, pid)) {
		started->summary = "launcher returned invalid process identity";

		return started;
	}

	if (to_int(pid, &pid_value) < 0 ||
	    to_int(spv_str_or(spv_get(values, "pgid"), pid), &pgid_value) < 0)
		return NULL;

	started->success = true;
	started->process_identity = spv_dict_of("pid", spv_int(pid_value),
						"pgid", spv_int(pgid_value),
						"marker", spv_str(job->job_id), NULL);
	started->summary = "detached training process started";

	return started;
}

/**
 * @brief Gives the recorded process group of a job as text.
 *
 * @param job  Job whose identity is read.
 * @return The text of the stored pgid; "" when none is stored.
 */

static char *expected_group(const struct training_job *job)
{
	if (!spv_has(job->remote_process_identity, "pgid"))
		return (char*)"";

	return spv_to_str(spv_get(job->remote_process_identity, "pgid"));
}

/**
 * @brief Scrapes best-effort progress figures from the tail of the training log.
 *
 * Trainers print these in several shapes and none of it is a contract, so an
 * unreadable value is dropped rather than reported wrongly. The last
 * occurrence is the most recent progress reported.
 *
 * @param output  Status script output, log lines prefixed with SPEAR_LOG:.
 * @return Dict of the figures found among loss, step, epoch and learning_rate.
 */

static sp_val *parse_metrics(const char *output)
{
	static const char *const names[] = { "loss", "step", "epoch", "learning_rate" };
	static const char *const patterns[] = {
		"(?:['\"]?loss['\"]?)\\s*[:=]\\s*(-?[0-9]+(?:\\.[0-9]+)?)",
		"(?:['\"]?step['\"]?)\\s*[:=/]\\s*([0-9]+)",
		"(?:['\"]?epoch['\"]?)\\s*[:=]\\s*([0-9]+(?:\\.[0-9]+)?)",
		"(?:learning_rate|lr)['\"]?\\s*[:=]\\s*([0-9.eE+-]+)",
	};
	struct sp_strv *lines = sp_splitlines(output, false);
	struct sp_strv *log = sp_strv_new();
	struct sp_strv *matches;
	sp_val *metrics = spv_dict();
	const char *raw;
	char *text;
	int64_t integer;
	double number;
	size_t i;

	for (i = 0; i < lines->len; i++) {
		if (sp_startswith(lines->items[i], "SPEAR_LOG:"))
			sp_strv_push(log, lines->items[i] + strlen("SPEAR_LOG:"));
	}

	text = sp_cpslice(sp_join("\n", log), -16000, SP_END);

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		matches = sp_re_findall_p(patterns[i], SP_RE_I, text);

		if (!matches || !matches->len)
			continue;

		raw = matches->items[matches->len - 1];

		if (i == 1) {
			if (sp_parse_int(raw, &integer))
				spv_set_int(metrics, names[i], integer);
		} else if (sp_parse_float(raw, &number)) {
			spv_set_float(metrics, names[i], number);
		}
	}

	return metrics;
}

/**
 * @brief Asks the host what became of a job's process.
 *
 * @param self  SSH launcher.
 * @param job   Job to look up.
 * @return The status; NULL with a pending error on failure.
 * @exception TrainingLauncherError when the stored process identity is invalid
 *            or the remote script fails.
 * @exception OSError when ssh cannot be started.
 * @exception TimeoutExpired when the host does not answer in time.
 */

struct status_result *ssh_training_launcher_status(struct ssh_training_launcher *self,
						   const struct training_job *job)
{
	struct training_launcher_command_result *result;
	struct status_result *status = status_result_new();
	char *remote = ssh_training_launcher_remote_directory(self, job->job_id);
	const char *expected;
	const char *raw_exit;
	sp_val *values;
	int64_t exit_code;

	if (!remote)
		return NULL;

	expected = expected_group(job);

	if (expected[0] && !fullmatch(SAFE_PROCESS, expected))
		return static_cast<struct status_result*>(sp_raise(&TrainingLauncherError, "invalid stored process identity"));

	result = remote_run(self, STATUS_SCRIPT,
			    sp_strv_of(self->configuration->remote_root, job->job_id, remote,
				       expected, NULL),
			    30);

	if (!result)
		return NULL;

	if (result->returncode)
		return static_cast<struct status_result*>(sp_raise(&TrainingLauncherError, "remote status failed"));

	values = key_values(result->stdout_text);

	/*
	 * The marker file no longer names this job, so whatever is in that
	 * directory is not ours to report on -- or to stop.
	 */

	if (sp_streq(spv_get_str(values, "identity"), "invalid")) {
		status->identity_valid = false;

		return status;
	}

	raw_exit = spv_str_or(spv_get(values, "exit_code"), "");

	/* A value that only looks numeric (several signs) is unknown, not a crash. */

	if (sp_isdigit(sp_lstrip_chars(raw_exit, "-")) && sp_parse_int(raw_exit, &exit_code))
		status->exit_code = spv_int(exit_code);

	status->process_running = sp_streq(spv_get_str(values, "running"), "1");
	status->terminal = sp_streq(spv_get_str(values, "terminal"), "1");
	status->started_at = spv_get_str(values, "started_at");
	status->completed_at = spv_get_str(values, "completed_at");
	status->output_reference = sp_cat(remote, "/output", NULL);
	status->metrics = parse_metrics(result->stdout_text);

	return status;
}

/**
 * @brief Signals the recorded process group, and only after proving it is the job's.
 *
 * The group is checked here and again remotely against the marker and the
 * recorded identity: a signal sent to the wrong group would kill somebody
 * else's work.
 *
 * @param self  SSH launcher.
 * @param job   Job to stop.
 * @return The status after the stop; NULL with a pending error on failure.
 * @exception TrainingLauncherError when the job has no validated process
 *            group or the remote stop fails.
 * @exception OSError when ssh cannot be started.
 * @exception TimeoutExpired when the host does not answer in time.
 */

struct status_result *ssh_training_launcher_stop(struct ssh_training_launcher *self,
						 const struct training_job *job)
{
	struct training_launcher_command_result *result;
	struct status_result *status;
	char *remote = ssh_training_launcher_remote_directory(self, job->job_id);
	const char *expected;
	sp_val *values;

	if (!remote)
		return NULL;

	/*
	 * Checked here AND again remotely against the marker and the recorded
	 * pgid: a signal sent to the wrong group would kill somebody else's work.
	 */

	expected = expected_group(job);

	if (!fullmatch(SAFE_PROCESS, expected))
		return static_cast<struct status_result*>(sp_raise(&TrainingLauncherError,
				"cannot stop job without validated process group"));

	result = remote_run(self, STOP_SCRIPT,
			    sp_strv_of(self->configuration->remote_root, job->job_id, remote,
				       expected,
				       sp_int_str(self->configuration->stop_timeout_seconds),
				       NULL),
			    self->configuration->stop_timeout_seconds + 10);

	if (!result)
		return NULL;

	if (result->returncode)
		return static_cast<struct status_result*>(sp_raise(&TrainingLauncherError, "validated remote stop failed"));

	values = key_values(result->stdout_text);
	status = status_result_new();
	status->process_running = sp_streq(spv_get_str(values, "running"), "1");
	status->terminal = sp_streq(spv_get_str(values, "stopped"), "1");

	return status;
}

/**
 * @brief Fetches the tail of a job's training log.
 *
 * @param self   SSH launcher.
 * @param job    Job whose log is wanted.
 * @param lines  Number of lines, 1 to 500.
 * @return At most the last 65536 code points of the log; NULL with a pending
 *         error on failure.
 * @exception TrainingLauncherError when lines is out of range or the remote
 *            script fails.
 * @exception OSError when ssh cannot be started.
 * @exception TimeoutExpired when the host does not answer in time.
 */

char *ssh_training_launcher_logs(struct ssh_training_launcher *self,
				 const struct training_job *job, int64_t lines)
{
	struct training_launcher_command_result *result;
	char *remote;

	if (lines < 1 || lines > 500)
		return static_cast<char*>(sp_raise(&TrainingLauncherError, "log line count must be between 1 and 500"));

	remote = ssh_training_launcher_remote_directory(self, job->job_id);

	if (!remote)
		return NULL;

	result = remote_run(self, LOGS_SCRIPT,
			    sp_strv_of(self->configuration->remote_root, job->job_id, remote,
				       sp_int_str(lines), NULL),
			    30);

	if (!result)
		return NULL;

	if (result->returncode)
		return static_cast<char*>(sp_raise(&TrainingLauncherError, "remote logs failed"));

	return sp_cpslice(result->stdout_text, -65536, SP_END);
}

/**
 * @brief Gives a job's remote status and directory as one dict.
 *
 * @param self  SSH launcher.
 * @param job   Job to inspect.
 * @return A dict with status and remote_directory; NULL with a pending error on failure.
 * @exception TrainingLauncherError as ssh_training_launcher_status().
 */

sp_val *ssh_training_launcher_inspect(struct ssh_training_launcher *self,
				      const struct training_job *job)
{
	struct status_result *status = ssh_training_launcher_status(self, job);
	char *remote;

	if (!status)
		return NULL;

	remote = ssh_training_launcher_remote_directory(self, job->job_id);

	if (!remote)
		return NULL;

	return spv_dict_of("status", status_result_to_val(status),
			   "remote_directory", spv_str(remote), NULL);
}

/**
 * @brief Refuses anything that is not an opaque job identifier.
 *
 * The same format the job store accepts, checked here without depending on it.
 *
 * @param job_id  Candidate; may be NULL.
 * @return job_id itself; NULL with a pending error when it is unsafe.
 * @exception TrainingLauncherError when the identifier has another shape.
 */

const char *training_job_store_shim_validate_job_id(const char *job_id)
{
	/* Avoids depending on the job store while keeping exactly one visible format. */

	if (!sp_re_fullmatch_p("ftjob_[0-9a-f]{24}", 0, job_id ? job_id : ""))
		return static_cast<const char*>(sp_raise(&TrainingLauncherError, "unsafe training job id"));

	return job_id;
}
