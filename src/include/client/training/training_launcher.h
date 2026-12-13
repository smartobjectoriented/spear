/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Controlled training launchers. No launcher is visible to the model: they
 * are driven only by the operator's control plane.
 */

#ifndef TRAINING_TRAINING_LAUNCHER_H
#define TRAINING_TRAINING_LAUNCHER_H

#include <common/sp.h>

struct training_job;

SP_EXC_DECLARE(TrainingLauncherError);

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

const char *training_launcher_validate_source_model_revision(const char *revision);

/**
 * @brief Operator's description of the training host and of what runs on it.
 *
 * Host and remote root have no default: an operator who configured nothing is
 * told so instead of launching against somebody else's machine. Every field
 * is stored in the configuration file under its own name, except
 * interpreter_executable, whose key in the file is the historical one.
 */

struct training_execution_configuration {
	const char *launcher;
	const char *host;
	const char *ssh_identity_file;              /**< May be NULL. */
	const char *remote_root;
	const char *axolotl_executable;
	const char *interpreter_executable;         /**< Interpreter of the training host. */
	const char *tokenizer_cache_root;           /**< May be NULL. */
	const char *hf_cache_root;                  /**< May be NULL. */
	const char *cuda_visibility_policy;
	const char *cuda_visible_devices;           /**< May be NULL. */
	sp_val *minimum_free_vram_gib;              /**< Float, or NULL for no floor. */
	sp_val *minimum_model_storage_gib;          /**< Float, or NULL for no floor. */
	const char *inference_service_type;
	const char *inference_service_wrapper;      /**< May be NULL. */
	const char *inference_service_binary;       /**< May be NULL. */
	const char *inference_service_model;        /**< May be NULL. */
	int64_t inference_service_port;
	const char *inference_service_health_path;
	const char *inference_service_gpu_uuid;     /**< May be NULL. */
	bool restart_inference_after_training;
	int64_t inference_stop_timeout_seconds;
	const char *source_model_revision;          /**< May be NULL. */
	int64_t preprocess_examples;
	int64_t stop_timeout_seconds;
};

/**
 * @brief Allocates a configuration with the default values.
 *
 * The defaults do not validate: host and remote root are empty.
 *
 * @return The new configuration.
 */

struct training_execution_configuration *training_execution_configuration_new(void);

/**
 * @brief Checks that every setting is safe to hand to ssh and to the remote scripts.
 *
 * @param self  Configuration to check.
 * @return 0 when it is usable, -1 with a pending error otherwise.
 * @exception TrainingLauncherError naming the first setting that is missing,
 *            unsafe or out of range.
 */

int training_execution_configuration_validate(const struct training_execution_configuration *self);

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

struct training_execution_configuration *training_execution_configuration_load(const char *path);

/**
 * @brief Outcome of the checks made on the training host before a run.
 */

struct preflight_result {
	bool success;
	const char *summary;
	const char *axolotl_version;   /**< May be NULL. */
	sp_val *hardware;              /**< Dict measured on the host. */
	bool checksum_verified;
	const char *output;            /**< Bounded tail of what the host printed. */
};

/**
 * @brief Allocates a failed preflight result with an empty hardware dict and no output.
 *
 * @return The new result.
 */

struct preflight_result *preflight_result_new(void);

/**
 * @brief Outcome of launching the detached training process.
 */

struct start_result {
	bool success;
	sp_val *process_identity;   /**< Dict: pid, pgid, marker. */
	const char *summary;
};

/**
 * @brief Allocates a failed start result with an empty identity and summary.
 *
 * @return The new result.
 */

struct start_result *start_result_new(void);

/**
 * @brief What the training host reports about a job's process.
 */

struct status_result {
	bool process_running;
	bool terminal;
	sp_val *exit_code;              /**< Int, or NULL while unknown. */
	const char *started_at;         /**< May be NULL. */
	const char *completed_at;       /**< May be NULL. */
	const char *output_reference;   /**< May be NULL. */
	sp_val *metrics;                /**< Dict of progress figures. */
	bool identity_valid;            /**< false when the remote marker names another job. */
};

/**
 * @brief Allocates a status result: not running, not terminal, identity valid, no metrics.
 *
 * @return The new result.
 */

struct status_result *status_result_new(void);

/**
 * @brief Gives a status result as a dict of its fields.
 *
 * @param self  Result to serialise.
 * @return A dict holding every field under its own name.
 */

sp_val *status_result_to_val(const struct status_result *self);

/**
 * @brief Interface every training launcher offers to the control plane.
 *
 * Each function receives self as first argument and fails with its sentinel
 * (NULL) and a pending error. bundle is the local bundle directory and
 * config_name the file to run inside its configs directory.
 */

struct training_launcher {
	const char *launcher_type;   /**< "ssh" for a real launch; NULL reads as "ssh". */
	void *self;
	struct preflight_result *(*preflight)(void *self, const struct training_job *job,
					      const char *bundle, const char *config_name);
	struct start_result *(*start)(void *self, const struct training_job *job,
				      const char *bundle, const char *config_name);
	struct status_result *(*status)(void *self, const struct training_job *job);
	struct status_result *(*stop)(void *self, const struct training_job *job);
	char *(*logs)(void *self, const struct training_job *job, int64_t lines);
	sp_val *(*inspect)(void *self, const struct training_job *job);
};

/**
 * @brief What a finished command left behind.
 */

struct training_launcher_command_result {
	int64_t returncode;
	const char *stdout_text;   /**< Standard output, decoded; never NULL. */
	const char *stderr_text;   /**< Standard error, decoded; never NULL. */
};

/**
 * @brief Runs local commands for the launchers; replaceable to observe or fake them.
 *
 * run starts argv without a shell, feeds input_text (may be NULL) to its
 * standard input, captures both outputs and waits at most timeout seconds.
 */

struct training_launcher_command_runner {
	struct training_launcher_command_result *(*run)(void *self, const struct sp_strv *argv,
							const char *input_text, int64_t timeout);
	void *self;
};

/**
 * @brief Allocates the runner that really executes commands on this host.
 *
 * @return The new runner.
 */

struct training_launcher_command_runner *training_launcher_command_runner_new(void);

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
				     int64_t timeout);

/**
 * @brief A narrow SSH transport using trusted scripts and validated positional arguments.
 *
 * The remote scripts are constants; values reach them as positional
 * arguments, never by interpolation, so nothing a job carries can become
 * remote shell code.
 */

struct ssh_training_launcher {
	const char *launcher_type;          /**< Always "ssh". */
	struct training_execution_configuration *configuration;
	struct training_launcher_command_runner *runner;
	struct training_launcher *view;     /**< Interface bound to this launcher. */
};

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
			  struct training_launcher_command_runner *runner);

/**
 * @brief Gives the launcher interface bound to an SSH launcher.
 *
 * @param self  SSH launcher.
 * @return The interface whose functions act on self.
 */

struct training_launcher *ssh_training_launcher_as_launcher(struct ssh_training_launcher *self);

/**
 * @brief Recovers the SSH launcher behind a launcher interface.
 *
 * @param launcher  Any launcher interface; may be NULL.
 * @return The SSH launcher, or NULL when the interface belongs to another kind
 *         of launcher, whatever launcher_type it declares.
 */

struct ssh_training_launcher *
ssh_training_launcher_from_launcher(const struct training_launcher *launcher);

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
					     const char *job_id);

/**
 * @brief Checks the host can run training at all, before anything is transferred.
 *
 * @param self  SSH launcher.
 * @return The result, with the host's version and hardware when it answered;
 *         NULL with a pending error on failure.
 * @exception OSError when ssh cannot be started.
 * @exception TimeoutExpired when the host does not answer in time.
 */

struct preflight_result *ssh_training_launcher_probe(struct ssh_training_launcher *self);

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
							 const char *config_name);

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
						 const char *bundle, const char *config_name);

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
						   const struct training_job *job);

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
						 const struct training_job *job);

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
				 const struct training_job *job, int64_t lines);

/**
 * @brief Gives a job's remote status and directory as one dict.
 *
 * @param self  SSH launcher.
 * @param job   Job to inspect.
 * @return A dict with status and remote_directory; NULL with a pending error on failure.
 * @exception TrainingLauncherError as ssh_training_launcher_status().
 */

sp_val *ssh_training_launcher_inspect(struct ssh_training_launcher *self,
				      const struct training_job *job);

/**
 * @brief Refuses anything that is not an opaque job identifier.
 *
 * The same format the job store accepts, checked here without depending on it.
 *
 * @param job_id  Candidate; may be NULL.
 * @return job_id itself; NULL with a pending error when it is unsafe.
 * @exception TrainingLauncherError when the identifier has another shape.
 */

const char *training_job_store_shim_validate_job_id(const char *job_id);

#endif
