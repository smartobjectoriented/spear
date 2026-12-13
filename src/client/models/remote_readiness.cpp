/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Fail-closed local and remote training-host diagnostics.
 *
 * The training host is probed over SSH with fixed scripts whose only inputs
 * are validated positional arguments; the verdict is cached in the training
 * store so the launch gate can consult it.
 */

#include <client/models/remote_readiness.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <common/sp_proc.h>
#include <common/sp_time.h>
#include <client/training/training_launcher.h>
#include <client/training/training_store.h>

static const char safe_value_re[] = "^[A-Za-z0-9_.+:/ -]{0,240}$";

/**
 * @brief The text value of a readiness state, as stored in reports.
 *
 * @param state  The state.
 * @return The value, e.g. "READY".
 */

const char *remote_readiness_state_str(enum remote_readiness_state state)
{
	switch (state) {
	case REMOTE_READINESS_STATE_READY:
		return "READY";
	case REMOTE_READINESS_STATE_WARNING:
		return "WARNING";
	case REMOTE_READINESS_STATE_BLOCKED:
		return "BLOCKED";
	case REMOTE_READINESS_STATE_UNKNOWN:
		break;
	}

	return "UNKNOWN";
}

/**
 * @brief The text value of a diagnosis, as stored in reports.
 *
 * @param diagnosis  The diagnosis.
 * @return The value, e.g. "host_key_failure".
 */

const char *ssh_diagnosis_str(enum ssh_diagnosis diagnosis)
{
	switch (diagnosis) {
	case SSH_DIAGNOSIS_OK:
		return "ok";
	case SSH_DIAGNOSIS_ALIAS_MISSING:
		return "host_alias_missing";
	case SSH_DIAGNOSIS_CONNECTIVITY_FAILURE:
		return "dns_or_connectivity_failure";
	case SSH_DIAGNOSIS_HOST_KEY_FAILURE:
		return "host_key_failure";
	case SSH_DIAGNOSIS_AUTHENTICATION_FAILURE:
		return "authentication_unavailable";
	case SSH_DIAGNOSIS_REMOTE_SHELL_FAILURE:
		return "remote_shell_unavailable";
	case SSH_DIAGNOSIS_TIMEOUT:
		return "timeout";
	case SSH_DIAGNOSIS_CONFIGURATION_FAILURE:
		break;
	}

	return "ssh_configuration_failure";
}

/**
 * @brief Builds an environment with the optional fields at their defaults.
 *
 * @param host                    SSH host alias.
 * @param remote_root             Training root on the host.
 * @param interpreter_executable  Interpreter of the training tools.
 * @param axolotl_executable      The axolotl program.
 * @return The environment.
 */

struct remote_training_environment *
remote_training_environment_new(const char *host, const char *remote_root,
				const char *interpreter_executable,
				const char *axolotl_executable)
{
	struct remote_training_environment *self = SP_NEW(struct remote_training_environment);

	self->host = host;
	self->remote_root = remote_root;
	self->interpreter_executable = interpreter_executable;
	self->axolotl_executable = axolotl_executable;
	self->cuda_visibility_policy = "operator_default";

	return self;
}

/**
 * @brief Takes the environment out of an execution configuration.
 *
 * @param value  The execution configuration.
 * @return The environment, all eight fields copied.
 */

struct remote_training_environment *
remote_training_environment_from_configuration(
	const struct training_execution_configuration *value)
{
	struct remote_training_environment *self =
		remote_training_environment_new(value->host, value->remote_root,
						value->interpreter_executable,
						value->axolotl_executable);

	self->tokenizer_cache_root = value->tokenizer_cache_root;
	self->hf_cache_root = value->hf_cache_root;
	self->cuda_visibility_policy = value->cuda_visibility_policy;
	self->cuda_visible_devices = value->cuda_visible_devices;

	return self;
}

/**
 * @brief Builds a report at the current schema version.
 *
 * @param state       Readiness state value.
 * @param reasons     Reasons; kept, not copied. NULL for none.
 * @param checks      Dict of checks; kept, not copied.
 * @param host        The host probed.
 * @param checked_at  When, ISO 8601.
 * @return The report.
 */

struct remote_readiness_report *remote_readiness_report_new(const char *state,
							    struct sp_strv *reasons,
							    sp_val *checks, const char *host,
							    const char *checked_at)
{
	struct remote_readiness_report *self = SP_NEW(struct remote_readiness_report);

	self->state = state;
	self->reasons = reasons ? reasons : sp_strv_new();
	self->checks = checks;
	self->host = host;
	self->checked_at = checked_at;
	self->schema_version = REMOTE_READINESS_REMOTE_READINESS_SCHEMA_VERSION;

	return self;
}

/**
 * @brief The report as a JSON-ready dict.
 *
 * @param self  The report.
 * @return A fresh dict with the keys state, reasons, checks, host,
 *         checked_at, schema_version, in that order; checks is copied deeply.
 */

sp_val *remote_readiness_report_to_val(const struct remote_readiness_report *self)
{
	return spv_dict_of("state", spv_str(self->state),
			   "reasons", spv_from_strv(self->reasons),
			   "checks", spv_deepcopy(self->checks),
			   "host", spv_str(self->host),
			   "checked_at", spv_str(self->checked_at),
			   "schema_version", spv_int(self->schema_version), NULL);
}

/**
 * @brief Reads a schema version as int() would.
 *
 * @param value  The stored value, or NULL when absent (read as 0).
 * @param out    Receives the number.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when a string is not an integer.
 * @exception TypeError when the value is neither a number nor a string.
 */

static int schema_int(const sp_val *value, int64_t *out)
{
	if (!value) {
		*out = 0;

		return 0;
	}

	if (spv_is_bool(value) || spv_is_int(value)) {
		*out = spv_as_int(value, 0);

		return 0;
	}

	if (spv_is_float(value)) {
		*out = (int64_t)value->u.f;

		return 0;
	}

	if (spv_is_str(value)) {
		if (!sp_parse_int(value->u.s, out))
			return SP_RAISE_INT(&ValueError,
					    "invalid literal for int() with base 10: %s",
					    sp_repr(value->u.s));

		return 0;
	}

	return SP_RAISE_INT(&TypeError, "int() argument must be a string, a bytes-like object "
			    "or a real number");
}

/**
 * @brief Reads a report back from its dict form.
 *
 * @param value  The dict, as remote_readiness_report_to_val() wrote it.
 * @return The report; NULL with a pending error.
 * @exception ValueError when the schema version is not the current one, or
 *            is not a number.
 * @exception KeyError when state, host or checked_at is absent.
 * @exception TypeError when reasons or checks has the wrong shape.
 */

struct remote_readiness_report *remote_readiness_report_from_val(const sp_val *value)
{
	struct sp_strv *reasons = sp_strv_new();
	sp_val *raw_reasons, *raw_checks, *item;
	int64_t version;
	size_t i, n;

	if (schema_int(spv_get(value, "schema_version"), &version) < 0)
		return NULL;

	if (version != REMOTE_READINESS_REMOTE_READINESS_SCHEMA_VERSION)
		return static_cast<struct remote_readiness_report*>(sp_raise(&ValueError, "unsupported remote readiness schema"));

	if (!spv_has(value, "state"))
		return static_cast<struct remote_readiness_report*>(sp_raise(&KeyError, "'state'"));

	raw_reasons = spv_has(value, "reasons") ? spv_get(value, "reasons") : spv_list();

	if (spv_is_list(raw_reasons)) {
		SPV_LIST_FOREACH(raw_reasons, item)
			sp_strv_push(reasons, spv_to_str(item));
	} else if (spv_is_str(raw_reasons)) {
		n = sp_cplen(raw_reasons->u.s);

		for (i = 0; i < n; i++)
			sp_strv_push(reasons, sp_cpslice(raw_reasons->u.s, (int64_t)i,
							 (int64_t)i + 1));
	} else if (spv_is_dict(raw_reasons)) {
		reasons = spv_keys(raw_reasons);
	} else {
		return static_cast<struct remote_readiness_report*>(sp_raise(&TypeError, "reasons is not iterable"));
	}

	raw_checks = spv_has(value, "checks") ? spv_get(value, "checks") : spv_dict();

	if (!spv_is_dict(raw_checks))
		return static_cast<struct remote_readiness_report*>(sp_raise(&TypeError, "checks is not a mapping"));

	if (!spv_has(value, "host"))
		return static_cast<struct remote_readiness_report*>(sp_raise(&KeyError, "'host'"));

	if (!spv_has(value, "checked_at"))
		return static_cast<struct remote_readiness_report*>(sp_raise(&KeyError, "'checked_at'"));

	return remote_readiness_report_new(spv_to_str(spv_get(value, "state")), reasons,
					   spv_copy(raw_checks),
					   spv_to_str(spv_get(value, "host")),
					   spv_to_str(spv_get(value, "checked_at")));
}

/**
 * @brief Builds a local report.
 *
 * @param checks   Dict of checks; kept, not copied.
 * @param state    Readiness state value.
 * @param reasons  Reasons; kept, not copied. NULL for none.
 * @return The report.
 */

struct local_doctor_report *local_doctor_report_new(sp_val *checks, const char *state,
						    struct sp_strv *reasons)
{
	struct local_doctor_report *self = SP_NEW(struct local_doctor_report);

	self->checks = checks;
	self->state = state;
	self->reasons = reasons ? reasons : sp_strv_new();

	return self;
}

/**
 * @brief The report as a JSON-ready dict.
 *
 * @param self  The report.
 * @return A fresh dict with the keys checks, state, reasons, in that order;
 *         checks is copied deeply.
 */

sp_val *local_doctor_report_to_val(const struct local_doctor_report *self)
{
	return spv_dict_of("checks", spv_deepcopy(self->checks),
			   "state", spv_str(self->state),
			   "reasons", spv_from_strv(self->reasons), NULL);
}

/**
 * @brief The current UTC time in ISO 8601, microseconds included when non-zero.
 *
 * @return E.g. "2026-12-13T10:00:00.123456+00:00".
 */

static char *now(void)
{
	return sp_datetime_now_iso(true, "auto");
}

/**
 * @brief Writes a dict as compact sorted JSON, atomically and durably.
 *
 * Durable before the rename: a cached verdict is either the whole previous
 * one or the whole new one, never a truncated file.
 *
 * @param path   Destination.
 * @param value  The dict.
 * @return 0, or -1 with a pending error.
 * @exception OSError when a step fails.
 */

static int atomic_json(const char *path, const sp_val *value)
{
	struct sp_atomic_opts opts = { 0 };
	char *text;

	if (sp_fs_mkdir(sp_path_dirname(path), 0700, true, true) < 0)
		return -1;

	text = sp_json_dumps_ex(value, SP_JSON_SORT_KEYS | SP_JSON_COMPACT, -1);

	if (!text)
		return -1;

	opts.prefix = sp_fmt(".%s.", sp_path_basename(path));
	opts.mode = 0600;

	return sp_fs_write_text_atomic(path, sp_cat(text, "\n", NULL), &opts);
}

/**
 * @brief Turns ssh's stderr into a cause an operator can act on.
 *
 * @param stderr_text  What ssh printed on its standard error; NULL reads as "".
 * @param returncode   Its exit status.
 * @return The diagnosis.
 */

static enum ssh_diagnosis diagnose_error(const char *stderr_text, int64_t returncode)
{
	char *text = sp_lower(stderr_text ? stderr_text : "");

	if (sp_contains(text, "permission denied") || sp_contains(text, "too many authentication"))
		return SSH_DIAGNOSIS_AUTHENTICATION_FAILURE;

	if (sp_contains(text, "host key") || sp_contains(text, "known_hosts") ||
	    sp_contains(text, "authenticity of host"))
		return SSH_DIAGNOSIS_HOST_KEY_FAILURE;

	if (sp_contains(text, "could not resolve") ||
	    sp_contains(text, "name or service not known"))
		return SSH_DIAGNOSIS_CONNECTIVITY_FAILURE;

	if (sp_contains(text, "connection timed out") || sp_contains(text, "connecttimeout"))
		return SSH_DIAGNOSIS_TIMEOUT;

	if (sp_contains(text, "connection refused") || sp_contains(text, "no route to host"))
		return SSH_DIAGNOSIS_CONNECTIVITY_FAILURE;

	/*
	 * Nothing recognised: a nonzero exit means the remote shell itself
	 * failed, while a zero exit means ssh is fine.
	 */

	return returncode ? SSH_DIAGNOSIS_REMOTE_SHELL_FAILURE : SSH_DIAGNOSIS_OK;
}

/**
 * @brief Builds a probe of the configured training host.
 *
 * @param configuration  The execution configuration; validated here.
 * @param runner         Runs the ssh commands; NULL for the real runner.
 * @param timeout        Connection bound in seconds, clamped to [2, 30] so a
 *                       diagnostic never hangs the terminal; pass
 *                       REMOTE_READINESS_SSH_REMOTE_PROBE_TIMEOUT by default.
 * @return The probe; NULL with a pending error.
 * @exception TrainingLauncherError when the configuration is invalid.
 */

struct ssh_remote_probe *
ssh_remote_probe_new(const struct training_execution_configuration *configuration,
		     struct training_launcher_command_runner *runner, int64_t timeout)
{
	struct ssh_remote_probe *self;

	if (training_execution_configuration_validate(configuration) < 0)
		return NULL;

	self = SP_NEW(struct ssh_remote_probe);
	self->configuration = configuration;
	self->environment = remote_training_environment_from_configuration(configuration);
	self->runner = runner ? runner : training_launcher_command_runner_new();

	/*
	 * A diagnostic must never hang the operator's terminal, so the bound
	 * is clamped rather than taken on trust.
	 */

	self->timeout = timeout > 30 ? 30 : timeout;

	if (self->timeout < 2)
		self->timeout = 2;

	return self;
}

/**
 * @brief The start of every ssh command line: the program and the identity.
 *
 * @param self  The probe.
 * @return A fresh vector.
 */

static struct sp_strv *ssh_argv(const struct ssh_remote_probe *self)
{
	struct sp_strv *argv = sp_strv_of("ssh", NULL);

	if (!sp_empty(self->configuration->ssh_identity_file)) {
		sp_strv_push(argv, "-i");
		sp_strv_push(argv, self->configuration->ssh_identity_file);
	}

	return argv;
}

/**
 * @brief Runs the fixed probe script remotely, passing values as arguments only.
 *
 * The script is a constant; only these arguments vary, and each is checked
 * so nothing can be spliced into the remote shell.
 *
 * @param self    The probe.
 * @param script  The script, fed to the remote shell on its standard input.
 * @param args    Its positional arguments.
 * @return The command's result; NULL with a pending error.
 * @exception TrainingLauncherError when an argument is unsafe.
 * @exception TimeoutError, TimeoutExpired, OSError from the runner.
 */

static struct training_launcher_command_result *
ssh(struct ssh_remote_probe *self, const char *script, const struct sp_strv *args)
{
	struct sp_strv *argv;
	size_t i;

	for (i = 0; i < args->len; i++) {
		struct sp_match *m;

		if (strchr(args->items[i], '\n'))
			return static_cast<struct training_launcher_command_result*>(sp_raise(&TrainingLauncherError, "unsafe remote probe argument"));

		m = sp_re_fullmatch_p(safe_value_re, 0, args->items[i]);

		if (!m) {
			SP_PROPAGATE(NULL);

			return static_cast<struct training_launcher_command_result*>(sp_raise(&TrainingLauncherError, "unsafe remote probe argument"));
		}
	}

	argv = ssh_argv(self);
	sp_strv_extend(argv, sp_strv_of("-o", "BatchMode=yes", "-o",
					sp_fmt("ConnectTimeout=%lld", (long long)self->timeout),
					"--", self->configuration->host, "sh", "-s", "--", NULL));
	sp_strv_extend(argv, args);

	return training_launcher_command_runner_run(self->runner, argv, script, self->timeout + 5);
}

/**
 * @brief Stores a diagnosis detail for the caller.
 *
 * @param detail  Where the caller wants it, or NULL.
 * @param text    The detail.
 */

static void set_detail(sp_val **detail, const char *text)
{
	if (detail)
		*detail = spv_dict_of("detail", spv_str(text), NULL);
}

/**
 * @brief Tells why SSH works or not, without running anything remote but `true`.
 *
 * The alias is first resolved without connecting, which separates a host
 * that is not configured from one that is unreachable.
 *
 * @param self    The probe.
 * @param detail  Receives a dict {"detail": text} explaining the diagnosis;
 *                may be NULL.
 * @return The diagnosis; SSH_DIAGNOSIS_CONFIGURATION_FAILURE with a pending
 *         error on an unexpected failure, so test sp_err().
 * @exception Whatever the runner raises besides TimeoutError and OSError,
 *            which are diagnoses.
 */

enum ssh_diagnosis ssh_remote_probe_diagnose_ssh(struct ssh_remote_probe *self, sp_val **detail)
{
	struct training_launcher_command_result *config, *result = NULL;
	struct sp_strv *argv;
	enum ssh_diagnosis diagnosis;

	/*
	 * `ssh -G` resolves the alias without connecting, which separates "this
	 * host is not configured" from "this host is unreachable".
	 */

	argv = ssh_argv(self);
	sp_strv_extend(argv, sp_strv_of("-G", "--", self->configuration->host, NULL));
	config = training_launcher_command_runner_run(self->runner, argv, NULL, self->timeout);

	if (config && config->returncode) {
		diagnosis = diagnose_error(config->stderr_text, config->returncode);

		if (diagnosis == SSH_DIAGNOSIS_REMOTE_SHELL_FAILURE)
			diagnosis = SSH_DIAGNOSIS_ALIAS_MISSING;

		set_detail(detail, "ssh configuration rejected host alias");

		return diagnosis;
	}

	if (config) {
		argv = ssh_argv(self);
		sp_strv_extend(argv, sp_strv_of("-o", "BatchMode=yes", "-o",
						sp_fmt("ConnectTimeout=%lld",
						       (long long)self->timeout),
						"--", self->configuration->host, "true", NULL));
		result = training_launcher_command_runner_run(self->runner, argv, NULL,
							      self->timeout + 2);
	}

	if (!result) {
		if (sp_err_is(&TimeoutError) || sp_err_is(&TimeoutExpired)) {
			sp_err_clear();
			set_detail(detail, "SSH connection timed out");

			return SSH_DIAGNOSIS_TIMEOUT;
		}

		if (sp_err_is(&OSError)) {
			const char *name = sp_err_type()->name;

			sp_err_clear();
			set_detail(detail, name);

			return SSH_DIAGNOSIS_CONFIGURATION_FAILURE;
		}

		return SSH_DIAGNOSIS_CONFIGURATION_FAILURE;
	}

	if (result->returncode) {
		diagnosis = diagnose_error(result->stderr_text, result->returncode);
		set_detail(detail, ssh_diagnosis_str(diagnosis));

		return diagnosis;
	}

	set_detail(detail, "non-interactive SSH succeeded");

	return SSH_DIAGNOSIS_OK;
}

/*
 * A single fixed POSIX-sh script: one round trip, no remote state, and
 * nothing the caller can influence but its four arguments.
 */

static const char inspect_script[] =
	"set -u\n"
	"root=$1; py=$2; ax=$3; visible=$4\n"
	"if test -n \"$visible\"; then export CUDA_VISIBLE_DEVICES=\"$visible\"; fi\n"
	"printf 'hostname=%s\\n' \"$(hostname 2>/dev/null || printf unknown)\"\n"
	"printf 'uname=%s\\n' \"$(uname -sr 2>/dev/null || printf unknown)\"\n"
	"printf 'python=%s\\n' \"$($py --version 2>&1 | head -n 1 || printf missing)\"\n"
	"if command -v \"$ax\" >/dev/null 2>&1; then\n"
	"  printf 'axolotl_available=yes\\n'\n"
	"  printf 'axolotl_version=%s\\n' \"$(\"$ax\" --version 2>&1 | head -n 1 || printf "
	"unknown)\"\n"
	"else printf 'axolotl_available=no\\naxolotl_version=missing\\n'; fi\n"
	"if command -v nvidia-smi >/dev/null 2>&1; then\n"
	"  printf 'cuda=available\\n'\n"
	"  if test -n \"$visible\"; then\n"
	"    nvidia-smi --id=\"$visible\" "
	"--query-gpu=name,memory.total,memory.used,memory.free,utilization.gpu,driver_version "
	"--format=csv,noheader,nounits 2>/dev/null \\\n"
	"      | head -n 16 | while IFS= read -r line; do printf 'gpu=%s\\n' \"$line\"; done\n"
	"  else\n"
	"    nvidia-smi "
	"--query-gpu=name,memory.total,memory.used,memory.free,utilization.gpu,driver_version "
	"--format=csv,noheader,nounits 2>/dev/null \\\n"
	"      | head -n 16 | while IFS= read -r line; do printf 'gpu=%s\\n' \"$line\"; done\n"
	"  fi\n"
	"  if test -n \"$visible\"; then\n"
	"    nvidia-smi --id=\"$visible\" --query-compute-apps=pid,process_name,used_memory "
	"--format=csv,noheader,nounits 2>/dev/null \\\n"
	"      | head -n 16 | while IFS= read -r line; do printf 'gpu_process=%s\\n' \"$line\"; "
	"done\n"
	"  fi\n"
	"else printf 'cuda=unavailable\\n'; fi\n"
	"if test -d \"$root\" && test -r \"$root\" && test -x \"$root\"; then printf "
	"'training_root=usable\\n';\n"
	"else printf 'training_root=unavailable\\n'; fi\n"
	"disk=$(df -Pk \"$root\" 2>/dev/null | awk 'NR==2 {print $4}'); total_disk=$(df -Pk "
	"\"$root\" 2>/dev/null | awk 'NR==2 {print $2}')\n"
	"printf 'disk_available_kib=%s\\n' \"${disk:-unknown}\"; printf 'disk_total_kib=%s\\n' "
	"\"${total_disk:-unknown}\"\n"
	"if find \"$root/models\" -maxdepth 3 -type f \\( -name '*.safetensors' -o -name '*.bin' "
	"\\) 2>/dev/null | head -n 1 | grep -q .; then\n"
	"  printf 'model_snapshot_status=READY\\n'\n"
	"else printf 'model_snapshot_status=NOT_PRESENT\\n'; fi\n"
	"ram=$(awk '/MemTotal:/ {print $2}' /proc/meminfo 2>/dev/null || true); printf "
	"'ram_kib=%s\\n' \"${ram:-unknown}\"\n"
	"for module in torch transformers peft bitsandbytes; do\n"
	"  \"$py\" - \"$module\" <<'PY' 2>/dev/null || true\n"
	"import importlib, sys\n"
	"name = sys.argv[1]\n"
	"try:\n"
	"    module = importlib.import_module(name)\n"
	"    print(\"package=%s:%s\" % (name, getattr(module, \"__version__\", \"available\")))\n"
	"except Exception:\n"
	"    print(\"package=%s:missing\" % name)\n"
	"PY\n"
	"done\n";

/**
 * @brief Reads the probe's key=value output; every value is bounded on the way in.
 *
 * gpu and package repeat, one line per card or module; every other key
 * appears once and simply overwrites.
 *
 * @param output  What the remote script printed.
 * @return Dict with "gpu" (list of str), "package" (dict name -> version)
 *         and the other keys as str.
 */

static sp_val *parse(const char *output)
{
	sp_val *result = spv_dict_of("gpu", spv_list(), "package", spv_dict(), NULL);
	struct sp_strv *lines = sp_splitlines(output ? output : "", false);
	char *key, *value, *name, *version;
	size_t i;

	for (i = 0; i < lines->len && i < 300; i++) {
		if (!sp_partition(lines->items[i], "=", &key, &value))
			continue;

		if (sp_streq(key, "gpu")) {
			spv_append(spv_get(result, "gpu"), spv_str(sp_cpslice(value, 0, 240)));
		} else if (sp_streq(key, "package") && strchr(value, ':')) {
			sp_partition(value, ":", &name, &version);
			spv_set_str(spv_get(result, "package"), name, sp_cpslice(version, 0, 120));
		} else {
			spv_set_str(result, key, sp_cpslice(value, 0, 240));
		}
	}

	return result;
}

/**
 * @brief Major and minor from an interpreter's version line.
 *
 * @param value  The first line the interpreter printed for --version.
 * @param major  Receives the major number.
 * @param minor  Receives the minor number.
 * @return false when the interpreter did not answer with a version.
 */

static bool interpreter_version(const char *value, int64_t *major, int64_t *minor)
{
	struct sp_match *m = sp_re_search_p("Python\\s+(\\d+)\\.(\\d+)", 0, value);

	if (!m)
		return false;

	*major = sp_to_int(sp_match_group(m, 1));
	*minor = sp_to_int(sp_match_group(m, 2));

	return true;
}

/**
 * @brief Major and minor of a package version; the rest of the string is ignored.
 *
 * @param value  The version value, or NULL.
 * @param major  Receives the major number.
 * @param minor  Receives the minor number.
 * @return false when the value does not start with a version.
 */

static bool package_version(const sp_val *value, int64_t *major, int64_t *minor)
{
	struct sp_match *m = sp_re_match_p("(\\d+)\\.(\\d+)", 0,
					   spv_truthy(value) ? spv_to_str(value) : "");

	if (!m)
		return false;

	*major = sp_to_int(sp_match_group(m, 1));
	*minor = sp_to_int(sp_match_group(m, 2));

	return true;
}

/**
 * @brief The comma-separated fields of one GPU row, stripped.
 *
 * @param value  The row.
 * @return The fields.
 */

static struct sp_strv *gpu_fields(const sp_val *value)
{
	struct sp_strv *fields = sp_split(spv_to_str(value), ",");
	size_t i;

	for (i = 0; i < fields->len; i++)
		fields->items[i] = sp_strip(fields->items[i]);

	return fields;
}

/**
 * @brief Free VRAM in GiB across the visible cards.
 *
 * Rows are name,total,used,free,utilization,driver; older name,total,free
 * and name,total,free,driver rows are read too. An unparsable row is skipped
 * rather than failing the probe.
 *
 * @param values  The "gpu" list.
 * @param out     Receives the total.
 * @return false when nothing could be read (or the total is zero).
 */

static bool free_vram(const sp_val *values, double *out)
{
	double total = 0.0, value;
	struct sp_strv *fields;
	sp_val *row;
	int64_t index;

	if (!spv_is_list(values))
		return false;

	SPV_LIST_FOREACH(values, row) {
		fields = gpu_fields(row);

		if (fields->len < 3)
			continue;

		index = fields->len >= 6 ? 3 : (fields->len >= 4 ? -2 : -1);

		if (sp_parse_float(sp_strv_at(fields, index), &value))
			total += value / 1024;
	}

	*out = total;

	return total != 0.0;
}

/**
 * @brief Whether the biggest card could ever hold the run, ignoring current load.
 *
 * @param values       The "gpu" list.
 * @param requirement  Float GiB needed, or NULL for no floor.
 * @return "READY", "INSUFFICIENT" or "UNKNOWN".
 */

static const char *hardware_capacity(const sp_val *values, const sp_val *requirement)
{
	struct sp_strv *fields;
	double value, largest = 0.0;
	bool any = false;
	sp_val *row;

	if (!spv_is_list(values) || !spv_len(values))
		return "UNKNOWN";

	SPV_LIST_FOREACH(values, row) {
		fields = gpu_fields(row);

		if (fields->len < 2 || !sp_parse_float(fields->items[1], &value))
			continue;

		value /= 1024;

		if (!any || value > largest)
			largest = value;

		any = true;
	}

	if (!any || !requirement)
		return !any ? "UNKNOWN" : "READY";

	/* The largest single card, not the sum: the model has to fit on one. */

	return largest >= spv_as_float(requirement, 0.0) ? "READY" : "INSUFFICIENT";
}

/**
 * @brief Whether the card is free right now, unlike the capacity check.
 *
 * A named compute process settles it without arithmetic.
 *
 * @param parsed       The parsed probe output.
 * @param requirement  Float GiB needed, or NULL for no floor.
 * @return "AVAILABLE", "BUSY" or "UNKNOWN".
 */

static const char *availability(const sp_val *parsed, const sp_val *requirement)
{
	sp_val *values = spv_get(parsed, "gpu");
	double free;

	if (!spv_is_list(values) || !spv_len(values))
		return "UNKNOWN";

	if (spv_truthy(spv_get(parsed, "gpu_process")))
		return "BUSY";

	if (!free_vram(values, &free))
		return "UNKNOWN";

	return !requirement || free >= spv_as_float(requirement, 0.0) ? "AVAILABLE" : "BUSY";
}

/**
 * @brief Identifies the environment a run was launched against.
 *
 * Only what could change a training outcome: hostname and free memory move
 * on their own and would make every probe look like a new host.
 *
 * @param parsed  The parsed probe output.
 * @return The SHA-256 of the relevant keys as sorted compact JSON, in hex.
 */

static char *fingerprint(const sp_val *parsed)
{
	static const char *const keys[] = { "python", "axolotl_version", "cuda", "package",
					    "gpu" };
	sp_val *relevant = spv_dict();
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(keys); i++)
		spv_set(relevant, keys[i], spv_get(parsed, keys[i]));

	return sp_sha256_hex(sp_json_dumps_ex(relevant, SP_JSON_SORT_KEYS | SP_JSON_COMPACT, -1));
}

/**
 * @brief Whether the training root has room for the model snapshot.
 *
 * @param value        The free KiB reported, or NULL.
 * @param requirement  Float GiB needed, or NULL for no floor.
 * @return "READY", "INSUFFICIENT" or "UNKNOWN".
 */

static const char *disk_capacity(const sp_val *value, const sp_val *requirement)
{
	double available;

	if (!sp_parse_float(spv_to_str(value), &available))
		return "UNKNOWN";

	available /= 1024 * 1024;

	if (!requirement)
		return "READY";

	return available >= spv_as_float(requirement, 0.0) ? "READY" : "INSUFFICIENT";
}

/**
 * @brief An UNKNOWN report naming one reason.
 *
 * @param self    The probe.
 * @param reason  The reason.
 * @param checks  What was established.
 * @return The report.
 */

static struct remote_readiness_report *unknown_report(struct ssh_remote_probe *self,
						      const char *reason, sp_val *checks)
{
	return remote_readiness_report_new(remote_readiness_state_str(REMOTE_READINESS_STATE_UNKNOWN),
					   sp_strv_of(reason, NULL), checks,
					   self->configuration->host, now());
}

/**
 * @brief One bounded probe of the training host, returning a fail-closed verdict.
 *
 * Without SSH the verdict is UNKNOWN rather than BLOCKED: the host was never
 * examined. Otherwise every reason is collected before the verdict is
 * formed, and only the reasons that make a launch impossible block it.
 *
 * @param self  The probe.
 * @return The report; NULL with a pending error.
 * @exception TrainingLauncherError when a configured value is unsafe to pass
 *            to the remote script.
 */

struct remote_readiness_report *ssh_remote_probe_inspect(struct ssh_remote_probe *self)
{
	static const char *const modules[] = { "torch", "transformers", "peft", "bitsandbytes" };
	static const char *const hard[] = {
		"python_too_old", "python_unavailable", "axolotl_missing", "cuda_unavailable",
		"no_gpu", "training_root_unavailable", "torch_missing", "pytorch_too_old",
		"transformers_missing", "peft_missing", "bitsandbytes_missing",
		"model_revision_missing", "hardware_capacity_insufficient",
	};
	const struct training_execution_configuration *c = self->configuration;
	const char *remote_shell = ssh_diagnosis_str(SSH_DIAGNOSIS_REMOTE_SHELL_FAILURE);
	struct training_launcher_command_result *result;
	struct sp_strv *reasons = sp_strv_new();
	enum ssh_diagnosis diagnosis;
	sp_val *ssh_check = NULL, *checks, *ssh_entry, *parsed, *packages, *version;
	const char *capacity, *state;
	int64_t major, minor;
	bool have_version, blocked = false;
	double vram;
	size_t i;

	/*
	 * Without SSH nothing else can be established, so the verdict is
	 * UNKNOWN rather than BLOCKED: the host was never actually examined.
	 */

	diagnosis = ssh_remote_probe_diagnose_ssh(self, &ssh_check);
	SP_PROPAGATE(NULL);

	ssh_entry = spv_dict_of("status", spv_str(ssh_diagnosis_str(diagnosis)), NULL);
	spv_update(ssh_entry, ssh_check);
	checks = spv_dict_of("ssh", ssh_entry, NULL);

	if (diagnosis != SSH_DIAGNOSIS_OK)
		return unknown_report(self, ssh_diagnosis_str(diagnosis), checks);

	result = ssh(self, inspect_script,
		     sp_strv_of(c->remote_root, c->interpreter_executable, c->axolotl_executable,
				c->cuda_visible_devices ? c->cuda_visible_devices : "", NULL));

	if (!result) {
		if (sp_err_is(&TimeoutError) || sp_err_is(&TimeoutExpired)) {
			sp_err_clear();

			return unknown_report(self, ssh_diagnosis_str(SSH_DIAGNOSIS_TIMEOUT),
					      checks);
		}

		if (sp_err_is(&OSError)) {
			spv_set(checks, "ssh", spv_dict_of("status", spv_str(remote_shell),
							   "detail",
							   spv_str(sp_err_type()->name), NULL));
			sp_err_clear();

			return unknown_report(self, remote_shell, checks);
		}

		return NULL;
	}

	parsed = parse(result->stdout_text);
	spv_update(checks, parsed);

	if (result->returncode) {
		spv_set(checks, "ssh", spv_dict_of("status", spv_str(remote_shell), "detail",
						   spv_str("remote inspection exited nonzero"),
						   NULL));

		return unknown_report(self, remote_shell, checks);
	}

	/*
	 * Every reason is collected before any verdict is formed, so the report
	 * names all that is wrong rather than only the first thing.
	 */

	have_version = interpreter_version(spv_to_str(spv_has(parsed, "python")
						      ? spv_get(parsed, "python") : spv_str("")),
					   &major, &minor);

	if (!have_version || major < 3 || (major == 3 && minor < 11))
		sp_strv_push(reasons, have_version ? "python_too_old" : "python_unavailable");

	if (!sp_streq(spv_get_str(parsed, "axolotl_available"), "yes"))
		sp_strv_push(reasons, "axolotl_missing");

	if (!sp_streq(spv_get_str(parsed, "cuda"), "available"))
		sp_strv_push(reasons, "cuda_unavailable");

	if (!spv_truthy(spv_get(parsed, "gpu")))
		sp_strv_push(reasons, "no_gpu");

	if (!sp_streq(spv_get_str(parsed, "training_root"), "usable"))
		sp_strv_push(reasons, "training_root_unavailable");

	packages = spv_get(parsed, "package");

	for (i = 0; i < SP_ARRAY_LEN(modules); i++) {
		version = spv_get(packages, modules[i]);

		if (!version || sp_streq(spv_to_str(version), "missing"))
			sp_strv_push(reasons, sp_fmt("%s_missing", modules[i]));
	}

	if (package_version(spv_get(packages, "torch"), &major, &minor) &&
	    (major < 2 || (major == 2 && minor < 11)))
		sp_strv_push(reasons, "pytorch_too_old");

	/*
	 * Free VRAM says whether the card is usable NOW; total VRAM says
	 * whether it could ever hold this model. They are separate verdicts.
	 */

	if (c->minimum_free_vram_gib && free_vram(spv_get(parsed, "gpu"), &vram) &&
	    vram < spv_as_float(c->minimum_free_vram_gib, 0.0))
		sp_strv_push(reasons, "insufficient_current_free_vram");

	capacity = hardware_capacity(spv_get(parsed, "gpu"), c->minimum_free_vram_gib);
	spv_set_str(checks, "hardware_capacity", capacity);
	spv_set_str(checks, "current_gpu_availability",
		    availability(parsed, c->minimum_free_vram_gib));
	spv_set_str(checks, "model_storage_capacity",
		    disk_capacity(spv_get(parsed, "disk_available_kib"),
				  c->minimum_model_storage_gib));

	/*
	 * Only insufficient CAPACITY blocks: a busy card frees up, a card too
	 * small for the model never will.
	 */

	if (sp_streq(capacity, "INSUFFICIENT"))
		sp_strv_push(reasons, "hardware_capacity_insufficient");

	spv_set_str(checks, "source_model_revision",
		    !sp_empty(c->source_model_revision) ? "PINNED" : "MISSING");

	if (sp_empty(c->source_model_revision))
		sp_strv_push(reasons, "model_revision_missing");

	spv_set_str(checks, "environment_fingerprint", fingerprint(parsed));

	/*
	 * The reasons that make a launch impossible rather than merely
	 * inadvisable; anything outside this set leaves the host READY.
	 */

	for (i = 0; i < SP_ARRAY_LEN(hard); i++) {
		if (sp_strv_contains(reasons, hard[i]))
			blocked = true;
	}

	state = remote_readiness_state_str(blocked ? REMOTE_READINESS_STATE_BLOCKED
						   : REMOTE_READINESS_STATE_READY);
	spv_set_str(checks, "environment_readiness", state);

	return remote_readiness_report_new(state, sp_strv_unique(reasons), checks, c->host, now());
}

/**
 * @brief What can be established without leaving this machine.
 *
 * A store that has never been used is reported as not yet created rather
 * than missing: its absence blocks nothing.
 *
 * @param store           The training store.
 * @param training_root   Root holding the bundles and jobs directories.
 * @param configuration   The execution configuration, or NULL to report on
 *                        the defaults.
 * @param model_revision  Pinned model revision overriding the configured
 *                        one, or NULL.
 * @return The report. An invalid configuration is reported in it, not raised.
 */

struct local_doctor_report *
remote_readiness_local_doctor(struct training_store *store, const char *training_root,
			      const struct training_execution_configuration *configuration,
			      const char *model_revision)
{
	const struct training_execution_configuration *config;
	struct sp_strv *reasons = sp_strv_new();
	sp_val *checks;
	char *root;
	bool pinned;

	root = sp_path_resolve(training_root, false);

	if (!root)
		return NULL;

	/*
	 * A store that has never been used is reported as not-yet-created
	 * rather than missing: it is created on first use.
	 */

	checks = spv_dict_of(
		"training_store", spv_dict_of("status", spv_str("OK"),
					      "path", spv_str(store->root), NULL),
		"training_bundle", spv_dict_of("status",
					       spv_str(sp_fs_is_dir(sp_path_join(root, "bundles",
										 NULL))
						       ? "OK" : "NOT_YET_CREATED"), NULL),
		"job_store", spv_dict_of("status",
					 spv_str(sp_fs_is_dir(sp_path_join(root, "jobs", NULL))
						 ? "OK" : "NOT_YET_CREATED"), NULL),
		NULL);

	config = configuration ? configuration : training_execution_configuration_new();
	pinned = !sp_empty(model_revision) || !sp_empty(config->source_model_revision);

	spv_set_str(checks, "launcher", "ssh");
	spv_set_str(checks, "host", config->host);
	spv_set_str(checks, "ssh_identity",
		    !sp_empty(config->ssh_identity_file) ? "CONFIGURED" : "SYSTEM_DEFAULT");
	spv_set_str(checks, "model_source", "Qwen/Qwen4-35B-A3B");
	spv_set_str(checks, "model_revision", pinned ? "PINNED" : "MISSING");

	if (!pinned)
		sp_strv_push(reasons, "model_revision_missing");

	if (!configuration)
		spv_set_str(checks, "configuration", "DEFAULTS_ONLY");

	if (training_execution_configuration_validate(config) == 0) {
		spv_set_str(checks, "configuration_validation", "OK");
	} else if (sp_err_is(&TrainingLauncherError)) {
		spv_set_str(checks, "configuration_validation", "BLOCKED");
		spv_set_str(checks, "configuration_detail", sp_err_msg());
		sp_err_clear();
		sp_strv_push(reasons, "invalid_execution_configuration");
	} else {
		return NULL;
	}

	return local_doctor_report_new(
		checks,
		remote_readiness_state_str(reasons->len ? REMOTE_READINESS_STATE_BLOCKED
							: REMOTE_READINESS_STATE_READY),
		reasons);
}

/**
 * @brief Reads the cached verdict of the store.
 *
 * @param store  The training store.
 * @return The report; NULL, with no error pending, when the file is absent,
 *         unreadable, malformed or of another schema: no verdict is
 *         available and the launch gate stays closed.
 */

struct remote_readiness_report *
remote_readiness_load_cached_remote_readiness(struct training_store *store)
{
	struct remote_readiness_report *report;
	const char *text;
	sp_val *value;

	/*
	 * Absent, unreadable or of an older schema all mean the same thing to
	 * the caller: no verdict is available, so the launch gate stays closed.
	 */

	text = sp_fs_read_text(sp_path_join(store->root, "remote-readiness.json", NULL));
	value = text ? sp_json_loads(text) : NULL;
	report = value ? remote_readiness_report_from_val(value) : NULL;

	if (!report && (sp_err_is(&OSError) || sp_err_is(&JSONDecodeError) ||
			sp_err_is(&KeyError) || sp_err_is(&TypeError) || sp_err_is(&ValueError)))
		sp_err_clear();

	return report;
}

/**
 * @brief Reads the cached verdict of the store rooted at a directory.
 *
 * Same as remote_readiness_load_cached_remote_readiness() for a caller that
 * holds the store's path and not the store; nothing is created.
 *
 * @param root  The store's root directory; resolved to an absolute path.
 * @return The report, or NULL with no error pending.
 */

struct remote_readiness_report *remote_readiness_load_cached_remote_readiness_at(const char *root)
{
	struct training_store shim = { 0 };

	shim.root = sp_path_resolve(root, false);

	if (!shim.root)
		return NULL;

	return remote_readiness_load_cached_remote_readiness(&shim);
}

/**
 * @brief Writes the verdict to the store, atomically and durably.
 *
 * The file is remote-readiness.json under the store's root: compact JSON
 * with sorted keys and a final newline, mode 0600, written to a temporary
 * file, synced, then renamed, so a reader sees the whole previous verdict or
 * the whole new one.
 *
 * @param store   The training store.
 * @param report  The verdict.
 * @return The path written; NULL with a pending error.
 * @exception OSError when the file cannot be written.
 */

char *remote_readiness_save_remote_readiness(struct training_store *store,
					     const struct remote_readiness_report *report)
{
	return remote_readiness_save_remote_readiness_at(store->root, report);
}

/**
 * @brief Writes the verdict under a store root given as a path.
 *
 * Same as remote_readiness_save_remote_readiness() for a caller that holds
 * the store's path and not the store.
 *
 * @param root    The store's root directory; resolved to an absolute path.
 * @param report  The verdict.
 * @return The path written; NULL with a pending error.
 * @exception OSError when the file cannot be written.
 */

char *remote_readiness_save_remote_readiness_at(const char *root,
						const struct remote_readiness_report *report)
{
	char *resolved = sp_path_resolve(root, false);
	char *path;

	if (!resolved)
		return NULL;

	path = sp_path_join(resolved, "remote-readiness.json", NULL);

	if (atomic_json(path, remote_readiness_report_to_val(report)) < 0)
		return NULL;

	return path;
}
