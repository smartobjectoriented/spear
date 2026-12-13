/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Controlled training launchers. No launcher is visible to the model: they
 * are driven only by the operator's control plane.
 */

#ifndef TRAINING_TRAINING_LAUNCHER_H
#define TRAINING_TRAINING_LAUNCHER_H

#include <common/sp.h>

class PreflightResult;
class SshTrainingLauncher;
class StartResult;
class StatusResult;
class TrainingExecutionConfiguration;
class TrainingJob;
class TrainingLauncher;
class TrainingLauncherCommandRunner;

SP_EXC_DECLARE(TrainingLauncherError);

/**
 * @brief Operator's description of the training host and of what runs on it.
 *
 * Host and remote root have no default: an operator who configured nothing is
 * told so instead of launching against somebody else's machine. Every field
 * is stored in the configuration file under its own name, except
 * interpreter_executable, whose key in the file is the historical one.
 */

class TrainingExecutionConfiguration {
public:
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

	/**
	 * @brief Allocates a configuration with the default values.
	 *
	 * The defaults do not validate: host and remote root are empty.
	 *
	 * @return The new configuration.
	 */

	static TrainingExecutionConfiguration *create();

	/**
	 * @brief Checks that every setting is safe to hand to ssh and to the remote scripts.
	 *
	 * @return 0 when it is usable, -1 with a pending error otherwise.
	 * @exception TrainingLauncherError naming the first setting that is missing,
	 *            unsafe or out of range.
	 */

	int validate() const;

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

	static TrainingExecutionConfiguration *load(const char *path);
};

/**
 * @brief Outcome of the checks made on the training host before a run.
 */

class PreflightResult {
public:
	bool success;
	const char *summary;
	const char *axolotl_version;   /**< May be NULL. */
	sp_val *hardware;              /**< Dict measured on the host. */
	bool checksum_verified;
	const char *output;            /**< Bounded tail of what the host printed. */

	/**
	 * @brief Allocates a failed preflight result with an empty hardware dict and no output.
	 *
	 * @return The new result.
	 */

	static PreflightResult *create();
};

/**
 * @brief Outcome of launching the detached training process.
 */

class StartResult {
public:
	bool success;
	sp_val *process_identity;   /**< Dict: pid, pgid, marker. */
	const char *summary;

	/**
	 * @brief Allocates a failed start result with an empty identity and summary.
	 *
	 * @return The new result.
	 */

	static StartResult *create();
};

/**
 * @brief What the training host reports about a job's process.
 */

class StatusResult {
public:
	bool process_running;
	bool terminal;
	sp_val *exit_code;              /**< Int, or NULL while unknown. */
	const char *started_at;         /**< May be NULL. */
	const char *completed_at;       /**< May be NULL. */
	const char *output_reference;   /**< May be NULL. */
	sp_val *metrics;                /**< Dict of progress figures. */
	bool identity_valid;            /**< false when the remote marker names another job. */

	/**
	 * @brief Allocates a status result: not running, not terminal, identity valid, no metrics.
	 *
	 * @return The new result.
	 */

	static StatusResult *create();

	/**
	 * @brief Gives a status result as a dict of its fields.
	 *
	 * @return A dict holding every field under its own name.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Interface every training launcher offers to the control plane.
 *
 * Each function receives self as first argument and fails with its sentinel
 * (NULL) and a pending error. bundle is the local bundle directory and
 * config_name the file to run inside its configs directory.
 */

class TrainingLauncher : public Object {
public:
	const char *launcher_type;   /**< "ssh" for a real launch; NULL reads as "ssh". */

	/**
	 * @brief Checks that a job can run on the launcher's host.
	 *
	 * @param job          The job.
	 * @param bundle       Path of its bundle.
	 * @param config_name  Name of its training configuration in the bundle.
	 * @return The verdict; NULL with a pending error.
	 */

	virtual PreflightResult *preflight(const TrainingJob *job, const char *bundle,
					   const char *config_name) = 0;

	/**
	 * @brief Starts a job.
	 *
	 * @param job          The job.
	 * @param bundle       Path of its bundle.
	 * @param config_name  Name of its training configuration in the bundle.
	 * @return What was started; NULL with a pending error.
	 */

	virtual StartResult *start(const TrainingJob *job, const char *bundle,
				   const char *config_name) = 0;

	/**
	 * @brief Reads the remote state of a job.
	 *
	 * @param job  The job.
	 * @return The state; NULL with a pending error.
	 */

	virtual StatusResult *status(const TrainingJob *job) = 0;

	/**
	 * @brief Stops a job.
	 *
	 * @param job  The job.
	 * @return The state after the stop; NULL with a pending error.
	 */

	virtual StatusResult *stop(const TrainingJob *job) = 0;

	/**
	 * @brief Reads the tail of a job's training log.
	 *
	 * @param job    The job.
	 * @param lines  Lines wanted.
	 * @return The text; NULL with a pending error.
	 */

	virtual char *logs(const TrainingJob *job, int64_t lines) = 0;

	/**
	 * @brief Describes what the launcher knows of a job.
	 *
	 * @param job  The job.
	 * @return A dict; NULL with a pending error.
	 */

	virtual sp_val *inspect(const TrainingJob *job) = 0;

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

	static const char *validate_source_model_revision(const char *revision);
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

class TrainingLauncherCommandRunner {
public:
	struct training_launcher_command_result *(*run)(void *self, const Strv *argv,
							const char *input_text, int64_t timeout);
	void *self;

	/**
	 * @brief Allocates the runner that really executes commands on this host.
	 *
	 * @return The new runner.
	 */

	static TrainingLauncherCommandRunner *create();
};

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
training_launcher_command_runner_run(TrainingLauncherCommandRunner *self,
				     const Strv *argv, const char *input_text,
				     int64_t timeout);

/**
 * @brief A narrow SSH transport using trusted scripts and validated positional arguments.
 *
 * The remote scripts are constants; values reach them as positional
 * arguments, never by interpolation, so nothing a job carries can become
 * remote shell code.
 */

class SshTrainingLauncher : public TrainingLauncher {
public:
	TrainingExecutionConfiguration *configuration;
	TrainingLauncherCommandRunner *runner;

	/**
	 * @brief Gives the launcher interface bound to an SSH launcher.
	 *
	 * @return The interface whose functions act on self.
	 */

	TrainingLauncher *as_launcher();

	/**
	 * @brief Gives the remote directory of a job, confined to the configured root.
	 *
	 * @param job_id  Identifier of the job.
	 * @return The absolute remote path; NULL with a pending error on failure.
	 * @exception TrainingLauncherError when the identifier is unsafe or the path
	 *            would leave the jobs directory.
	 */

	char *remote_directory(const char *job_id) const;

	/**
	 * @brief Checks the host can run training at all, before anything is transferred.
	 *
	 * @return The result, with the host's version and hardware when it answered;
	 *         NULL with a pending error on failure.
	 * @exception OSError when ssh cannot be started.
	 * @exception TimeoutExpired when the host does not answer in time.
	 */

	PreflightResult *probe();

	/**
	 * @brief Probes, transfers the bundle, verifies checksums and preprocesses the data remotely.
	 *
	 * Nothing trains here. The point is to fail on the host, with a readable
	 * reason, rather than partway into a run that has already taken the GPU.
	 *
	 * @param job          Job being launched.
	 * @param bundle       Local bundle directory.
	 * @param config_name  One of the three training configuration file names.
	 * @return The result; NULL with a pending error on failure.
	 * @exception TrainingLauncherError when config_name is not a known one, the
	 *            local bundle is invalid or a remote argument is unsafe.
	 * @exception OSError when ssh or rsync cannot be started.
	 * @exception TimeoutExpired when a remote step runs past its bound.
	 */

	PreflightResult *preflight(const TrainingJob *job, const char *bundle,
					   const char *config_name) override;

	/**
	 * @brief Starts the detached training process on the host.
	 *
	 * @param job          Job being launched.
	 * @param bundle       Local bundle directory.
	 * @param config_name  Training configuration file name.
	 * @return The result, with the remote process identity on success; NULL with a
	 *         pending error on failure.
	 * @exception TrainingLauncherError when the identifier or an argument is unsafe.
	 * @exception OSError when ssh cannot be started.
	 * @exception TimeoutExpired when the host does not answer in time.
	 */

	StartResult *start(const TrainingJob *job, const char *bundle,
				   const char *config_name) override;

	/**
	 * @brief Asks the host what became of a job's process.
	 *
	 * @param job   Job to look up.
	 * @return The status; NULL with a pending error on failure.
	 * @exception TrainingLauncherError when the stored process identity is invalid
	 *            or the remote script fails.
	 * @exception OSError when ssh cannot be started.
	 * @exception TimeoutExpired when the host does not answer in time.
	 */

	StatusResult *status(const TrainingJob *job) override;

	/**
	 * @brief Signals the recorded process group, and only after proving it is the job's.
	 *
	 * The group is checked here and again remotely against the marker and the
	 * recorded identity: a signal sent to the wrong group would kill somebody
	 * else's work.
	 *
	 * @param job   Job to stop.
	 * @return The status after the stop; NULL with a pending error on failure.
	 * @exception TrainingLauncherError when the job has no validated process
	 *            group or the remote stop fails.
	 * @exception OSError when ssh cannot be started.
	 * @exception TimeoutExpired when the host does not answer in time.
	 */

	StatusResult *stop(const TrainingJob *job) override;

	/**
	 * @brief Fetches the tail of a job's training log.
	 *
	 * @param job    Job whose log is wanted.
	 * @param lines  Number of lines, 1 to 500.
	 * @return At most the last 65536 code points of the log; NULL with a pending
	 *         error on failure.
	 * @exception TrainingLauncherError when lines is out of range or the remote
	 *            script fails.
	 * @exception OSError when ssh cannot be started.
	 * @exception TimeoutExpired when the host does not answer in time.
	 */

	char *logs(const TrainingJob *job, int64_t lines) override;

	/**
	 * @brief Gives a job's remote status and directory as one dict.
	 *
	 * @param job   Job to inspect.
	 * @return A dict with status and remote_directory; NULL with a pending error on failure.
	 * @exception TrainingLauncherError as SshTrainingLauncher::status().
	 */

	sp_val *inspect(const TrainingJob *job) override;
};

/**
 * @brief Builds an SSH launcher over a validated configuration.
 *
 * @param configuration  Where and how to train.
 * @param runner         Command runner; NULL for the real one.
 * @return The launcher; NULL with a pending error on failure.
 * @exception TrainingLauncherError when the configuration does not validate.
 */

SshTrainingLauncher *
ssh_training_launcher_new(TrainingExecutionConfiguration *configuration,
			  TrainingLauncherCommandRunner *runner);

/**
 * @brief Recovers the SSH launcher behind a launcher interface.
 *
 * @param launcher  Any launcher interface; may be NULL.
 * @return The SSH launcher, or NULL when the interface belongs to another kind
 *         of launcher, whatever launcher_type it declares.
 */

SshTrainingLauncher *
ssh_training_launcher_from_launcher(const TrainingLauncher *launcher);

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
