/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Durable execution records for operator-started training experiments.
 */

#ifndef TRAINING_TRAINING_JOBS_H
#define TRAINING_TRAINING_JOBS_H

#include <common/sp.h>

class TrainingJob;
class TrainingJobStore;

#define TRAINING_JOBS_JOB_SCHEMA_VERSION 1
#define TRAINING_JOBS_EVENT_SCHEMA_VERSION 1

SP_EXC_DECLARE(TrainingJobError);

/**
 * @brief Training method a job runs.
 */

enum training_method {
	TRAINING_METHOD_SFT,
	TRAINING_METHOD_KTO,
	TRAINING_METHOD_DPO,
};

/**
 * @brief Gives the stored text of a training method.
 *
 * @param method  Method to name.
 * @return "SFT", "KTO" or "DPO".
 */

const char *training_method_str(enum training_method method);

/**
 * @brief Reads a training method from its stored text.
 *
 * @param text    Candidate value, upper case; NULL matches nothing.
 * @param method  Receives the method on success; may be NULL.
 * @return true when text names a method.
 */

bool training_method_parse(const char *text, enum training_method *method);

/**
 * @brief Life cycle of a training job.
 */

enum training_job_status {
	TRAINING_JOB_STATUS_PREPARED,
	TRAINING_JOB_STATUS_PREFLIGHT,
	TRAINING_JOB_STATUS_STARTING,
	TRAINING_JOB_STATUS_RUNNING,
	TRAINING_JOB_STATUS_COMPLETED,
	TRAINING_JOB_STATUS_FAILED,
	TRAINING_JOB_STATUS_STOPPING,
	TRAINING_JOB_STATUS_STOPPED,
	TRAINING_JOB_STATUS_LOST,
};

/**
 * @brief Gives the current UTC time in ISO 8601 form, microseconds and "+00:00" included.
 *
 * @return The timestamp.
 */

char *training_jobs_utc_now(void);

/**
 * @brief One training run and everything it is pinned to.
 */

class TrainingJob {
public:
	const char *job_id;
	const char *method;                    /**< A training method value. */
	const char *bundle_id;
	const char *bundle_path;
	const char *bundle_checksum;
	const char *training_config_checksum;
	const char *source_model;
	const char *source_model_revision;     /**< May be NULL. */
	sp_val *dataset_checksums;             /**< Dict: relative path to SHA-256. */
	const char *launcher_type;
	const char *target_host;
	const char *remote_job_directory;
	int64_t schema_version;
	const char *created_at;
	const char *status;                    /**< A job status value. */
	sp_val *remote_process_identity;       /**< Dict: pid, pgid, marker. */
	const char *start_time;                /**< May be NULL. */
	const char *completion_time;           /**< May be NULL. */
	sp_val *exit_code;                     /**< Int, or NULL while unknown. */
	const char *output_reference;          /**< May be NULL. */
	Strv *artifact_references;
	const char *logs_reference;            /**< May be NULL. */
	const char *failure_summary;           /**< May be NULL. */
	sp_val *training_library_metadata;     /**< Dict. */
	sp_val *hardware_metadata;             /**< Dict. */
	sp_val *progress_metrics;              /**< Dict. */
	bool readiness_override;
	sp_val *inference_handoff;             /**< Dict; empty for jobs with no GPU handoff. */

	/**
	 * @brief Gives the stored text of a job status.
	 *
	 * @param status  Status to name.
	 * @return The value written in job files, e.g. "RUNNING".
	 */

	static const char *status_str(enum training_job_status status);

	/**
	 * @brief Reads a job status from its stored text.
	 *
	 * @param text    Candidate value; NULL matches nothing.
	 * @param status  Receives the status on success; may be NULL.
	 * @return true when text names a status.
	 */

	static bool status_parse(const char *text, enum training_job_status *status);

	/**
	 * @brief Allocates a job with the default optional fields.
	 *
	 * The schema version is the current one, the status PREPARED, the creation
	 * time now, every dict and list empty. The lineage fields are left NULL for
	 * the caller to fill before TrainingJob::validate().
	 *
	 * @return The new job.
	 */

	static TrainingJob *create();

	/**
	 * @brief Applies the checks a job must pass once its fields are set.
	 *
	 * @return 0 when the job is well formed, -1 with a pending error otherwise.
	 * @exception TrainingJobError when the identifier is unsafe, the schema
	 *            unsupported, the method or status unknown, or the bundle
	 *            lineage incomplete.
	 */

	int validate() const;

	/**
	 * @brief Gives the job as the dict stored in job.json.
	 *
	 * @return A dict holding every field under its own name.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Builds a validated job from a stored dict.
	 *
	 * @param value  Dict as written by TrainingJob::to_val().
	 * @return The job; NULL with a pending error on failure.
	 * @exception TrainingJobError when a field is unknown, a required one is
	 *            missing or mistyped, or the job fails validation.
	 */

	static TrainingJob *from_val(const sp_val *value);
};

/**
 * @brief Filesystem job state with atomic snapshots and a recovery journal.
 */

class TrainingJobStore {
public:
	const char *root;   /**< Resolved absolute path; one directory per job below it. */

	/**
	 * @brief Opens a job store, creating its root with owner-only access.
	 *
	 * @param root  Directory of the store.
	 * @return The store; NULL with a pending error on failure.
	 * @exception OSError when the directory cannot be created.
	 */

	static TrainingJobStore *create_(const char *root);

	/**
	 * @brief Refuses anything that is not an opaque job identifier.
	 *
	 * @param job_id  Candidate, "ftjob_" followed by 24 lower-case hex digits.
	 * @return job_id itself; NULL with a pending error when it is unsafe.
	 * @exception TrainingJobError when the identifier has another shape.
	 */

	static const char *validate_job_id(const char *job_id);

	/**
	 * @brief Makes a job identifier.
	 *
	 * @param seed  Text the identifier is derived from; NULL draws a random one.
	 * @return The identifier.
	 */

	static char *new_job_id(const char *seed);

	/**
	 * @brief Records a new job: its directory, its snapshot and its first event.
	 *
	 * @param job   Job to record.
	 * @return job; NULL with a pending error on failure.
	 * @exception TrainingJobError when the identifier is unsafe.
	 * @exception FileExistsError when the job is already recorded.
	 * @exception OSError on another filesystem failure.
	 */

	TrainingJob *create(TrainingJob *job);

	/**
	 * @brief Appends an event to the job's journal, carrying a whole snapshot of the job.
	 *
	 * The snapshot is what makes the journal a recovery source: the job file can
	 * be rebuilt from the last complete record without replaying anything.
	 *
	 * @param job      Job the event is about.
	 * @param event    Event name.
	 * @param details  Dict of details; NULL for none.
	 * @return 0 on success, -1 with a pending error on failure.
	 * @exception TrainingJobError when the identifier is unsafe.
	 * @exception OSError when the journal cannot be written.
	 */

	int append_event(const TrainingJob *job, const char *event, const sp_val *details);

	/**
	 * @brief Rewrites the snapshot of an existing job and journals the change.
	 *
	 * @param job      Job to save.
	 * @param event    Event name; NULL for "finetune_job_updated".
	 * @param details  Dict of details; NULL for none.
	 * @return job; NULL with a pending error on failure.
	 * @exception TrainingJobError when the job was never created.
	 * @exception OSError on a filesystem failure.
	 */

	TrainingJob *save(TrainingJob *job, const char *event,
				  const sp_val *details);

	/**
	 * @brief Moves a job to a new status, refusing a transition the life cycle forbids.
	 *
	 * Re-entering the current status is allowed: a refresh that only updates
	 * progress metrics is not a transition.
	 *
	 * @param job      Job as it stands; left untouched.
	 * @param status   Status to reach.
	 * @param event    Event name; NULL for "finetune_job_" followed by the
	 *                 lower-case status.
	 * @param updates  Dict of job fields to change along the way; NULL for none.
	 * @return The changed job, saved; NULL with a pending error on failure.
	 * @exception TrainingJobError when the transition is invalid or the updated
	 *            job is malformed.
	 * @exception OSError on a filesystem failure.
	 */

	TrainingJob *transition(const TrainingJob *job,
					enum training_job_status status, const char *event,
					const sp_val *updates);

	/**
	 * @brief Loads a job, falling back on its journal when the snapshot is unusable.
	 *
	 * @param job_id  Identifier of the job.
	 * @return The job; NULL with a pending error on failure.
	 * @exception TrainingJobError when the identifier is unsafe or neither the
	 *            snapshot nor the journal yields a valid job.
	 */

	TrainingJob *load(const char *job_id);

	/**
	 * @brief Lists every recoverable job, newest first.
	 *
	 * One unrecoverable job does not make the others unlistable: it is skipped.
	 *
	 * @return Vector of TrainingJob *; NULL with a pending error on failure.
	 * @exception OSError when the root cannot be read.
	 */

	Vec *list();

	/**
	 * @brief Writes what is known of the remote side of a job, atomically.
	 *
	 * @param job_id  Identifier of the job.
	 * @param value   Dict to store as remote.json.
	 * @return 0 on success, -1 with a pending error on failure.
	 * @exception TrainingJobError when the identifier is unsafe.
	 * @exception OSError when the file cannot be written.
	 */

	int write_remote(const char *job_id, const sp_val *value);

	/**
	 * @brief Keeps the tail of a job's training log beside its record.
	 *
	 * @param job_id         Identifier of the job.
	 * @param content        Log text, already redacted.
	 * @param maximum_bytes  Size of the tail kept; callers normally pass 65536.
	 * @return 0 on success, -1 with a pending error on failure.
	 * @exception TrainingJobError when the identifier is unsafe.
	 * @exception OSError when the file cannot be written.
	 */

	int cache_logs(const char *job_id, const char *content, int64_t maximum_bytes);
};

#endif
