/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Single-GPU inference handoff and filesystem resource ownership. */

#include <client/training/training_handoff.h>

#include <fcntl.h>

#include <client/models/inference_service.h>
#include <common/sp_fs.h>

SP_EXC_DEFINE(TrainingResourceError, RuntimeError);

/**
 * @brief Names a lease file, creating its parent directory with owner-only access.
 *
 * @param path  Lease file; it is not created here.
 * @return The lease; NULL with a pending error on failure.
 * @exception OSError when the parent directory cannot be created.
 */

TrainingResourceLease *TrainingResourceLease::create(const char *path)
{
	TrainingResourceLease *self = SP_NEW(TrainingResourceLease);

	self->path = sp_path_resolve(path, false);

	if (!self->path)
		return NULL;

	if (sp_fs_mkdir(sp_path_parent(self->path), 0700, true, true) < 0)
		return NULL;

	return self;
}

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

int TrainingResourceLease::acquire(const char *job_id, const char *gpu_uuid)
{
	struct sp_err_state *state;
	char *payload;
	int fd;
	int rc = 0;

	if (sp_empty(job_id) || sp_empty(gpu_uuid))
		return SP_RAISE_INT(&TrainingResourceError, "lease identity incomplete");

	payload = sp_cat(sp_json_dumps_ex(spv_dict_of("job_id", spv_str(job_id),
						      "gpu_uuid", spv_str(gpu_uuid), NULL),
					  SP_JSON_SORT_KEYS, -1),
			 "\n", NULL);

	/*
	 * O_EXCL is the whole mechanism: the create either wins or fails, so
	 * two jobs cannot both believe they hold the card.
	 */

	fd = sp_fd_open(this->path, O_WRONLY | O_CREAT | O_EXCL, 0600);

	if (fd < 0) {
		if (sp_err_is(&FileExistsError)) {
			sp_err_clear();

			return SP_RAISE_INT(&TrainingResourceError,
					    "assigned GPU lease is already owned");
		}

		return -1;
	}

	if (sp_fd_write_all(fd, payload, strlen(payload)) < 0 || sp_fd_fsync(fd) < 0)
		rc = -1;

	state = sp_err_fetch();
	sp_fd_close(fd);

	if (state) {
		sp_err_clear();
		sp_err_restore(state);
	} else if (sp_err()) {
		rc = -1;
	}

	return rc;
}

/**
 * @brief Names the kind of a value the way an attribute error reports it.
 *
 * @param value  Any value.
 * @return The type name.
 */

static const char *kind_name(const sp_val *value)
{
	switch (spv_kind(value)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	default:
		return "object";
	}
}

/**
 * @brief Gives the lease back; only its holder may.
 *
 * @param job_id  Job releasing the GPU.
 * @return 0 on success, -1 with a pending error on failure.
 * @exception TrainingResourceError when the lease is unreadable or held by
 *            another job.
 * @exception OSError when the file cannot be removed.
 */

int TrainingResourceLease::release(const char *job_id)
{
	char *text = sp_fs_read_text(this->path);
	sp_val *value = NULL;

	if (text)
		value = sp_json_loads(text);

	if (sp_err()) {
		if (sp_err_is(&OSError) || sp_err_is(&JSONDecodeError)) {
			sp_err_clear();

			return SP_RAISE_INT(&TrainingResourceError, "resource lease is corrupt");
		}

		return -1;
	}

	if (!spv_is_dict(value))
		return SP_RAISE_INT(&AttributeError, "'%s' object has no attribute 'get'",
				    kind_name(value));

	/*
	 * Only the holder may release: dropping someone else's lease would let
	 * a second job take a GPU that is still in use.
	 */

	if (!spv_eq(spv_get(value, "job_id"), job_id ? spv_str(job_id) : NULL))
		return SP_RAISE_INT(&TrainingResourceError, "lease owner mismatch");

	return sp_fs_unlink(this->path, false);
}

/**
 * @brief Tells who holds the lease.
 *
 * @return The dict stored in the lease (job_id, gpu_uuid), or NULL when it is
 *         free or unreadable. Never leaves an error pending.
 */

sp_val *TrainingResourceLease::owner() const
{
	char *text = sp_fs_read_text(this->path);
	sp_val *value = NULL;

	if (text)
		value = sp_json_loads(text);

	if (sp_err()) {
		sp_err_clear();

		return NULL;
	}

	return value;
}

/**
 * @brief Allocates a refused handoff result with no message.
 *
 * @return The new result.
 */

HandoffResult *HandoffResult::create()
{
	HandoffResult *self = SP_NEW(HandoffResult);

	self->message = "";

	return self;
}

/**
 * @brief Builds a handoff result.
 *
 * @param ok                The GPU is ours to use.
 * @param was_running       The inference service was running.
 * @param stopped_by_job    This job stopped it.
 * @param restart_required  It has to be started again afterwards.
 * @param message           Explanation for the operator.
 * @return The result.
 */

static HandoffResult *make_result(bool ok, bool was_running, bool stopped_by_job,
					  bool restart_required, const char *message)
{
	HandoffResult *result = HandoffResult::create();

	result->ok = ok;
	result->was_running = was_running;
	result->stopped_by_job = stopped_by_job;
	result->restart_required = restart_required;
	result->message = message;

	return result;
}

/**
 * @brief Binds a handoff to the service it stops and to the lease it takes.
 *
 * @param controller  Controller of the inference service.
 * @param lease       Lease on the GPU; may be NULL.
 * @return The new handoff.
 */

TrainingResourceHandoff *TrainingResourceHandoff::create(InferenceServiceController *controller,
			      TrainingResourceLease *lease)
{
	TrainingResourceHandoff *self = SP_NEW(TrainingResourceHandoff);

	self->controller = controller;
	self->lease = lease;

	return self;
}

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

HandoffResult *TrainingResourceHandoff::acquire(const char *job_id, const char *gpu_uuid)
{
	InferenceServiceResult *result =
		this->controller->status();
	InferenceServiceResult *stopped;
	enum gpu_workload_owner owner = GPU_WORKLOAD_OWNER_BUSY_BY_MANAGED_INFERENCE;

	if (!result)
		return NULL;

	if (this->controller->workload_owner())
		owner = *this->controller->workload_owner();

	/*
	 * Two refusals before anything is touched: a workload that is not ours
	 * is never displaced, and neither is one we cannot positively identify.
	 */

	if (owner == GPU_WORKLOAD_OWNER_BUSY_BY_OTHER_WORKLOAD)
		return make_result(false, false, false, false,
				   "assigned GPU is busy by another workload");

	if (sp_streq(result->status, "UNKNOWN") || !result->identity_verified)
		return make_result(false, false, false, false,
				   "inference service identity is not verified");

	if (this->lease && this->lease->acquire(job_id, gpu_uuid) < 0)
		return NULL;

	/*
	 * Already stopped: the lease is held, but there is nothing to restart
	 * afterwards, so restart_required stays false.
	 */

	if (sp_streq(result->status, "STOPPED"))
		return make_result(true, false, false, false, "inference was already stopped");

	stopped = this->controller->stop();

	if (stopped && !sp_streq(stopped->status, "STOPPED"))
		sp_raise(&InferenceServiceError, "inference did not stop");

	if (sp_err()) {
		if (!sp_err_is(&Exception))
			return NULL;

		sp_err_clear();

		/*
		 * The service is still up, so the lease must not be left held:
		 * it would block every later job from a card nothing handed over.
		 */

		if (this->lease && this->lease->release(job_id) < 0) {
			if (!sp_err_is(&Exception))
				return NULL;

			sp_err_clear();
		}

		return make_result(false, true, false, false, "inference stop failed");
	}

	return make_result(true, true, true, true, "inference stopped and GPU handoff acquired");
}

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

sp_val *TrainingResourceHandoff::restore(const char *job_id, const sp_val *handoff)
{
	InferenceServiceResult *result;
	sp_val *updated = spv_copy(handoff);

	if (!spv_is_dict(updated))
		updated = spv_dict();

	/*
	 * Nothing to undo unless this job is the one that stopped the service.
	 */

	if (!spv_truthy(spv_get(handoff, "restart_required")) ||
	    !spv_truthy(spv_get(handoff, "stopped_by_job"))) {
		spv_set_bool(updated, "restart_attempted", false);
		spv_set_str(updated, "restart_result", "NOT_REQUIRED");

		return updated;
	}

	/*
	 * Marked as attempted before the attempt, so a crash mid-restart is not
	 * mistaken later for a restart that was never tried.
	 */

	spv_set_bool(updated, "restart_attempted", true);
	result = this->controller->start();

	if (result) {
		spv_set_str(updated, "restart_result",
			    sp_streq(result->health, "READY") ? "READY" : "FAILED");
	} else {
		if (!sp_err_is(&Exception))
			return NULL;

		spv_set_str(updated, "restart_result", "FAILED");
		spv_set_str(updated, "restart_error", sp_err_type()->name);
		sp_err_clear();
	}

	/*
	 * The lease is released whatever the restart did: this job is finished
	 * with the card either way.
	 */

	if (this->lease && this->lease->release(job_id) < 0) {
		if (!sp_err_is(&Exception))
			return NULL;

		sp_err_clear();
		spv_set_str(updated, "lease_release", "FAILED");
	}

	return updated;
}
