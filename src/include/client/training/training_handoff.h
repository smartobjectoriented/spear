/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Single-GPU inference handoff and filesystem resource ownership.
 */

#ifndef TRAINING_TRAINING_HANDOFF_H
#define TRAINING_TRAINING_HANDOFF_H

#include <common/sp.h>

class HandoffResult;
class InferenceServiceController;
class TrainingResourceHandoff;
class TrainingResourceLease;

SP_EXC_DECLARE(TrainingResourceError);

/**
 * @brief An exclusive on-disk claim on the assigned GPU, held by one job.
 */

class TrainingResourceLease {
public:
	const char *path;   /**< Resolved absolute path of the lease file. */

	/**
	 * @brief Names a lease file, creating its parent directory with owner-only access.
	 *
	 * @param path  Lease file; it is not created here.
	 * @return The lease; NULL with a pending error on failure.
	 * @exception OSError when the parent directory cannot be created.
	 */

	static TrainingResourceLease *create(const char *path);

	/**
	 * @brief Takes the lease for a job.
	 *
	 * The file is created exclusively: the create either wins or fails, so two
	 * jobs cannot both believe they hold the card.
	 *
	 * @param job_id    Job taking the GPU.
	 * @param gpu_uuid  Identity of the GPU taken.
	 * @return 0 on success, -1 with a pending error on failure.
	 * @exception TrainingResourceError when an identity is empty or the lease is
	 *            already owned.
	 * @exception OSError on another filesystem failure.
	 */

	int acquire(const char *job_id, const char *gpu_uuid);

	/**
	 * @brief Gives the lease back; only its holder may.
	 *
	 * @param job_id  Job releasing the GPU.
	 * @return 0 on success, -1 with a pending error on failure.
	 * @exception TrainingResourceError when the lease is unreadable or held by
	 *            another job.
	 * @exception OSError when the file cannot be removed.
	 */

	int release(const char *job_id);

	/**
	 * @brief Tells who holds the lease.
	 *
	 * @return The dict stored in the lease (job_id, gpu_uuid), or NULL when it is
	 *         free or unreadable. Never leaves an error pending.
	 */

	sp_val *owner() const;
};

/**
 * @brief What taking the GPU from the inference service amounted to.
 */

class HandoffResult {
public:
	bool ok;
	bool was_running;
	bool stopped_by_job;
	bool restart_required;
	const char *message;

	/**
	 * @brief Allocates a refused handoff result with no message.
	 *
	 * @return The new result.
	 */

	static HandoffResult *create();
};

/**
 * @brief Takes the GPU from the inference service for a training run, and gives it back.
 */

class TrainingResourceHandoff {
public:
	InferenceServiceController *controller;
	TrainingResourceLease *lease;   /**< May be NULL: no lease is kept. */

	/**
	 * @brief Stops the managed inference service, or refuses and changes nothing.
	 *
	 * A workload that is not the harness's own is never displaced, and neither is
	 * one that cannot be positively identified. A stop that fails releases the
	 * lease again and is reported in the result, not raised.
	 *
	 * @param job_id    Job asking for the GPU.
	 * @param gpu_uuid  Identity of the GPU.
	 * @return The result; NULL with a pending error on failure.
	 * @exception InferenceServiceError when the service status cannot be read.
	 * @exception TrainingResourceError when the lease cannot be taken.
	 */

	HandoffResult *acquire(const char *job_id, const char *gpu_uuid);

	/**
	 * @brief Gives the GPU back, recording what happened instead of failing.
	 *
	 * Called from job cleanup paths that must complete: a failed restart or lease
	 * release is reported in the returned metadata so the job still closes.
	 *
	 * @param job_id   Job that held the GPU.
	 * @param handoff  Handoff metadata recorded on the job, a dict.
	 * @return A new dict: handoff plus restart_attempted, restart_result and, on
	 *         failure, restart_error or lease_release. Never leaves an error pending.
	 */

	sp_val *restore(const char *job_id, const sp_val *handoff);

	/**
	 * @brief Binds a handoff to the service it stops and to the lease it takes.
	 *
	 * @param controller  Controller of the inference service.
	 * @param lease       Lease on the GPU; may be NULL.
	 * @return The new handoff.
	 */

	static TrainingResourceHandoff *create(InferenceServiceController *controller,
					       TrainingResourceLease *lease);
};

#endif
