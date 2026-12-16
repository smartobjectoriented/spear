/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Operator-only training control plane over frozen bundles and launchers.
 */

#ifndef TRAINING_TRAINING_CONTROLLER_H
#define TRAINING_TRAINING_CONTROLLER_H

#include <common/sp.h>

class LocalDoctorReport;
class RemoteReadinessReport;
class SshRemoteProbe;
class TrainingBundleConfiguration;
class TrainingControlResult;
class TrainingController;
class TrainingExecutionConfiguration;
class TrainingJob;
class TrainingJobStore;
class TrainingLauncher;
class TrainingResourceHandoff;
class TrainingStore;

/**
 * @brief Receives the events the controller emits.
 *
 * @param ctx      Context given with the callback.
 * @param event    Event name, e.g. "finetune_prepare_started".
 * @param details  Dict of details.
 */

typedef void (*training_controller_event_fn)(void *ctx, const char *event, const sp_val *details);

SP_EXC_DECLARE(TrainingControllerError);

/**
 * @brief What an operator command did, in a form the command line can print.
 */

class TrainingControlResult {
public:
	bool ok;
	const char *action;         /**< "ingest", "prepare" or "start". */
	const char *message;
	sp_val *readiness;          /**< Readiness report dict; may be NULL. */
	const char *bundle_id;      /**< May be NULL. */
	const char *bundle_path;    /**< May be NULL. */
	TrainingJob *job;   /**< May be NULL. */

	/**
	 * @brief Allocates a result with every field unset.
	 *
	 * @return The new result.
	 */

	static TrainingControlResult *create();
};

/**
 * @brief Options of TrainingController::create(); NULL stands for all defaults.
 */

struct training_controller_new_opts {
	TrainingExecutionConfiguration *execution;   /**< NULL: not configured. */
	TrainingLauncher *launcher;                   /**< NULL: SSH, on first use. */
	SshRemoteProbe *remote_probe;                /**< NULL: built when probing. */
	TrainingResourceHandoff *resource_handoff;   /**< NULL: built on first use. */
	TrainingBundleConfiguration *bundle_configuration;   /**< NULL: defaults. */
	training_controller_event_fn event_sink;              /**< NULL: events are dropped. */
	void *event_sink_ctx;
};

/**
 * @brief Deterministic orchestration called only by explicit operator commands.
 */

class TrainingController {
public:
	TrainingStore *training_store;
	const char *training_root;                            /**< Resolved absolute path. */
	TrainingJobStore *job_store;                 /**< training_root/jobs */
	TrainingExecutionConfiguration *execution;   /**< May be NULL. */
	TrainingLauncher *launcher;                   /**< NULL until first needed. */
	SshRemoteProbe *remote_probe;                /**< May be NULL. */
	TrainingResourceHandoff *resource_handoff;   /**< NULL until first needed. */
	TrainingBundleConfiguration *bundle_configuration;
	training_controller_event_fn event_sink;              /**< May be NULL. */
	void *event_sink_ctx;

	/**
	 * @brief Evaluates the readiness of the training store.
	 *
	 * @return The readiness report as a dict; NULL with a pending error on failure.
	 * @exception TrainingStoreError when an indexed episode cannot be loaded.
	 */

	sp_val *readiness();

	/**
	 * @brief Turns what usage recorded into episodes the dataset builders can read.
	 *
	 * Nothing here judges anything: the verdict was decided when the turn ran.
	 * Each row is scrubbed and promoted before it reaches the store. Converting
	 * twice is safe: an episode's identifier comes from its content.
	 *
	 * @param path  Trajectory file, one JSON row per line.
	 * @return The result, whose message counts what was stored, refused and
	 *         skipped; NULL with a pending error on failure.
	 * @exception TrainingControllerError when path is not a file.
	 * @exception TrainingStoreError when an episode cannot be saved.
	 */

	TrainingControlResult *ingest(const char *path);

	/**
	 * @brief Freezes and validates a bundle, and reports whether a method can run on it.
	 *
	 * @param method  "sft", "kto" or "dpo" in any case; NULL for SFT.
	 * @param force   Relaxes the readiness thresholds, and only those.
	 * @return The result, with the bundle and its readiness; NULL with a pending
	 *         error on failure.
	 * @exception TrainingControllerError when the method is unknown.
	 * @exception TrainingBundleError when the bundle cannot be built or validated.
	 */

	TrainingControlResult *prepare(const char *method, bool force);

	/**
	 * @brief Launches a training job, or says why it was not launched.
	 *
	 * Checks data and remote readiness, prepares the bundle, records the job,
	 * takes the GPU from the inference service, runs the remote preflight and
	 * starts the detached process. A refusal or a failed step is reported in the
	 * result; whatever was taken is given back.
	 *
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

	TrainingControlResult *start(const char *method, bool force);

	/**
	 * @brief Reconciles one job against the remote process that is actually running.
	 *
	 * @param job   Job as last recorded.
	 * @return The job, updated and saved when its state changed; NULL with a
	 *         pending error on failure.
	 * @exception TrainingControllerError when no launcher can be built.
	 * @exception TrainingLauncherError when the remote status cannot be read.
	 * @exception TrainingJobError when the new state cannot be recorded.
	 */

	TrainingJob *refresh(TrainingJob *job);

	/**
	 * @brief Reports data readiness, the cached remote readiness and every job, refreshed.
	 *
	 * Remote readiness comes from the cache only: status never reaches out over
	 * SSH for it.
	 *
	 * @param jobs  Receives a vector of TrainingJob *, newest first.
	 * @return The readiness dict with a remote_readiness entry; NULL with a
	 *         pending error on failure.
	 * @exception TrainingLauncherError when a job's remote status cannot be read.
	 */

	sp_val *status(Vec **jobs);

	/**
	 * @brief Lists every job after refreshing it.
	 *
	 * @return Vector of TrainingJob *, newest first; NULL with a pending
	 *         error on failure.
	 * @exception TrainingLauncherError when a job's remote status cannot be read.
	 */

	Vec *list_jobs();

	/**
	 * @brief Loads one job and refreshes it.
	 *
	 * @param job_id  Identifier of the job.
	 * @return The job; NULL with a pending error on failure.
	 * @exception TrainingJobError when the job is unknown or unrecoverable.
	 * @exception TrainingLauncherError when its remote status cannot be read.
	 */

	TrainingJob *inspect(const char *job_id);

	/**
	 * @brief Asks a running job to stop.
	 *
	 * The job stays STOPPING until the remote process is actually gone; a later
	 * refresh closes it if the stop takes longer than this call.
	 *
	 * @param job_id  Identifier of the job; NULL when exactly one job is active.
	 * @return The job, STOPPED or still STOPPING; NULL with a pending error on failure.
	 * @exception TrainingControllerError when no job or several fit, or the job
	 *            is not running.
	 * @exception TrainingLauncherError when the validated remote stop fails.
	 */

	TrainingJob *stop(const char *job_id);

	/**
	 * @brief Fetches, redacts and caches the tail of a job's training log.
	 *
	 * @param job_id  Identifier of the job; NULL when exactly one job exists.
	 * @param lines   Number of lines, 1 to 500; callers normally pass 100.
	 * @return The redacted log tail; NULL with a pending error on failure.
	 * @exception TrainingControllerError when lines is out of range or the job
	 *            cannot be resolved.
	 * @exception TrainingLauncherError when the remote log cannot be read.
	 */

	char *logs(const char *job_id, int64_t lines);

	/**
	 * @brief Runs the local checks, and optionally one bounded fresh remote probe.
	 *
	 * Probing the remote host is never implicit: without remote the last cached
	 * verdict is returned, however old it is. A fresh probe also asks a reachable
	 * host who holds the GPU, and is cached.
	 *
	 * @param remote         Probes the training host over SSH.
	 * @param remote_report  Receives the remote verdict, or NULL when none was
	 *                       ever cached; may itself be NULL.
	 * @return The local report, data readiness included; NULL with a pending
	 *         error on failure.
	 * @exception TrainingLauncherError when the execution configuration does not
	 *            validate for a remote probe.
	 * @exception OSError when the verdict cannot be cached.
	 */

	LocalDoctorReport *doctor(bool remote, RemoteReadinessReport **remote_report);

	/**
	 * @brief Builds a controller over a training store and a training root.
	 *
	 * @param training_store  Store of sealed episodes.
	 * @param training_root   Directory holding bundles, jobs and the GPU lease.
	 * @param opts            Options; NULL for the defaults.
	 * @return The controller; NULL with a pending error on failure.
	 * @exception OSError when the job store cannot be created.
	 */

	static TrainingController *create(TrainingStore *training_store, const char *training_root,
					  const struct training_controller_new_opts *opts);
};

#endif
