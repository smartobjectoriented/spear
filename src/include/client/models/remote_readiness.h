/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Fail-closed local and remote training-host diagnostics.
 *
 * The remote host is examined by one fixed script run over SSH, and the
 * verdict is cached in the training store. Whatever cannot be established
 * leaves the launch gate closed.
 */

#ifndef MODELS_REMOTE_READINESS_H
#define MODELS_REMOTE_READINESS_H

#include <common/sp.h>

struct training_execution_configuration;
struct training_launcher_command_runner;
struct training_store;

/** @brief Version of the cached report's layout; another version is not read. */

#define REMOTE_READINESS_REMOTE_READINESS_SCHEMA_VERSION 1

/** @brief The probe timeout, in seconds, of a probe built without a preference. */

#define REMOTE_READINESS_SSH_REMOTE_PROBE_TIMEOUT 20

/**
 * @brief The verdict on the training host.
 */

enum remote_readiness_state {
	REMOTE_READINESS_STATE_UNKNOWN, /**< "UNKNOWN" */
	REMOTE_READINESS_STATE_READY,   /**< "READY" */
	REMOTE_READINESS_STATE_WARNING, /**< "WARNING" */
	REMOTE_READINESS_STATE_BLOCKED, /**< "BLOCKED" */
};

/**
 * @brief The text value of a readiness state, as stored in reports.
 *
 * @param state  The state.
 * @return The value, e.g. "READY".
 */

const char *remote_readiness_state_str(enum remote_readiness_state state);

/**
 * @brief Why non-interactive SSH to the training host works or does not.
 */

enum ssh_diagnosis {
	SSH_DIAGNOSIS_OK,                     /**< "ok" */
	SSH_DIAGNOSIS_ALIAS_MISSING,          /**< "host_alias_missing" */
	SSH_DIAGNOSIS_CONNECTIVITY_FAILURE,   /**< "dns_or_connectivity_failure" */
	SSH_DIAGNOSIS_HOST_KEY_FAILURE,       /**< "host_key_failure" */
	SSH_DIAGNOSIS_AUTHENTICATION_FAILURE, /**< "authentication_unavailable" */
	SSH_DIAGNOSIS_REMOTE_SHELL_FAILURE,   /**< "remote_shell_unavailable" */
	SSH_DIAGNOSIS_TIMEOUT,                /**< "timeout" */
	SSH_DIAGNOSIS_CONFIGURATION_FAILURE,  /**< "ssh_configuration_failure" */
};

/**
 * @brief The text value of a diagnosis, as stored in reports.
 *
 * @param diagnosis  The diagnosis.
 * @return The value, e.g. "host_key_failure".
 */

const char *ssh_diagnosis_str(enum ssh_diagnosis diagnosis);

/**
 * @brief Operator-managed environment contract; no shell fragments.
 */

struct remote_training_environment {
	const char *host;
	const char *remote_root;
	const char *interpreter_executable; /**< The interpreter the training tools run under. */
	const char *axolotl_executable;
	const char *tokenizer_cache_root;   /**< NULL when not configured. */
	const char *hf_cache_root;          /**< NULL when not configured. */
	const char *cuda_visibility_policy; /**< "operator_default" unless configured. */
	const char *cuda_visible_devices;   /**< NULL when not configured. */
};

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
				const char *axolotl_executable);

/**
 * @brief Takes the environment out of an execution configuration.
 *
 * @param value  The execution configuration.
 * @return The environment, all eight fields copied.
 */

struct remote_training_environment *
remote_training_environment_from_configuration(
	const struct training_execution_configuration *value);

/**
 * @brief The cached verdict of one probe of the training host.
 */

struct remote_readiness_report {
	const char *state;        /**< A readiness state value. */
	struct sp_strv *reasons;  /**< What is wrong, each named once, in order found. */
	sp_val *checks;           /**< Dict of everything the probe established. */
	const char *host;
	const char *checked_at;   /**< UTC time of the probe, ISO 8601. */
	int64_t schema_version;
};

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
							    const char *checked_at);

/**
 * @brief The report as a JSON-ready dict.
 *
 * @param self  The report.
 * @return A fresh dict with the keys state, reasons, checks, host,
 *         checked_at, schema_version, in that order; checks is copied deeply.
 */

sp_val *remote_readiness_report_to_val(const struct remote_readiness_report *self);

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

struct remote_readiness_report *remote_readiness_report_from_val(const sp_val *value);

/**
 * @brief What can be established without leaving this machine.
 */

struct local_doctor_report {
	sp_val *checks;          /**< Dict of the local checks. */
	const char *state;       /**< "READY" or "BLOCKED". */
	struct sp_strv *reasons; /**< What blocks, in order found. */
};

/**
 * @brief Builds a local report.
 *
 * @param checks   Dict of checks; kept, not copied.
 * @param state    Readiness state value.
 * @param reasons  Reasons; kept, not copied. NULL for none.
 * @return The report.
 */

struct local_doctor_report *local_doctor_report_new(sp_val *checks, const char *state,
						    struct sp_strv *reasons);

/**
 * @brief The report as a JSON-ready dict.
 *
 * @param self  The report.
 * @return A fresh dict with the keys checks, state, reasons, in that order;
 *         checks is copied deeply.
 */

sp_val *local_doctor_report_to_val(const struct local_doctor_report *self);

/**
 * @brief Fixed SSH diagnostics; this is not a general-purpose remote shell.
 */

struct ssh_remote_probe {
	const struct training_execution_configuration *configuration;
	struct remote_training_environment *environment;
	struct training_launcher_command_runner *runner;
	int64_t timeout; /**< Seconds, clamped to [2, 30]. */
};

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
		     struct training_launcher_command_runner *runner, int64_t timeout);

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

enum ssh_diagnosis ssh_remote_probe_diagnose_ssh(struct ssh_remote_probe *self, sp_val **detail);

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

struct remote_readiness_report *ssh_remote_probe_inspect(struct ssh_remote_probe *self);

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
			      const char *model_revision);

/**
 * @brief Reads the cached verdict of the store.
 *
 * @param store  The training store.
 * @return The report; NULL, with no error pending, when the file is absent,
 *         unreadable, malformed or of another schema: no verdict is
 *         available and the launch gate stays closed.
 */

struct remote_readiness_report *
remote_readiness_load_cached_remote_readiness(struct training_store *store);

/**
 * @brief Reads the cached verdict of the store rooted at a directory.
 *
 * Same as remote_readiness_load_cached_remote_readiness() for a caller that
 * holds the store's path and not the store; nothing is created.
 *
 * @param root  The store's root directory; resolved to an absolute path.
 * @return The report, or NULL with no error pending.
 */

struct remote_readiness_report *remote_readiness_load_cached_remote_readiness_at(const char *root);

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
					     const struct remote_readiness_report *report);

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
						const struct remote_readiness_report *report);

#endif
