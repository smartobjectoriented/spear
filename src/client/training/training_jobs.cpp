/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Durable execution records for operator-started training experiments: one
 * directory per job holding an atomic snapshot and a journal of events, each
 * event carrying a whole snapshot so that the job can be recovered from it.
 */

#include <client/training/training_jobs.h>

#include <fcntl.h>
#include <sys/file.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <common/sp_time.h>

SP_EXC_DEFINE(TrainingJobError, RuntimeError);

#define SAFE_JOB_ID "ftjob_[0-9a-f]{24}\\Z"

static const char *const training_method_values[] = {
	"SFT", /* TRAINING_METHOD_SFT */
	"KTO", /* TRAINING_METHOD_KTO */
	"DPO", /* TRAINING_METHOD_DPO */
};
static_assert(TRAINING_METHOD_SFT == 0 && TRAINING_METHOD_KTO == 1 &&
	      TRAINING_METHOD_DPO == 2,
	      "the table follows the order of its enum");

static const char *const training_job_status_values[] = {
	"PREPARED", /* TRAINING_JOB_STATUS_PREPARED */
	"PREFLIGHT", /* TRAINING_JOB_STATUS_PREFLIGHT */
	"STARTING", /* TRAINING_JOB_STATUS_STARTING */
	"RUNNING", /* TRAINING_JOB_STATUS_RUNNING */
	"COMPLETED", /* TRAINING_JOB_STATUS_COMPLETED */
	"FAILED", /* TRAINING_JOB_STATUS_FAILED */
	"STOPPING", /* TRAINING_JOB_STATUS_STOPPING */
	"STOPPED", /* TRAINING_JOB_STATUS_STOPPED */
	"LOST", /* TRAINING_JOB_STATUS_LOST */
};
static_assert(TRAINING_JOB_STATUS_PREPARED == 0 && TRAINING_JOB_STATUS_PREFLIGHT == 1 &&
	      TRAINING_JOB_STATUS_STARTING == 2 && TRAINING_JOB_STATUS_RUNNING == 3 &&
	      TRAINING_JOB_STATUS_COMPLETED == 4 && TRAINING_JOB_STATUS_FAILED == 5 &&
	      TRAINING_JOB_STATUS_STOPPING == 6 && TRAINING_JOB_STATUS_STOPPED == 7 &&
	      TRAINING_JOB_STATUS_LOST == 8,
	      "the table follows the order of its enum");

#define BIT(status) (1u << (status))

/* Statuses reachable from each status; the terminal ones lead nowhere. */

static const unsigned transitions[] = {
	/* TRAINING_JOB_STATUS_PREPARED */
	BIT(TRAINING_JOB_STATUS_PREFLIGHT) | BIT(TRAINING_JOB_STATUS_FAILED),
	/* TRAINING_JOB_STATUS_PREFLIGHT */
	BIT(TRAINING_JOB_STATUS_STARTING) | BIT(TRAINING_JOB_STATUS_FAILED),
	/* TRAINING_JOB_STATUS_STARTING */
	BIT(TRAINING_JOB_STATUS_RUNNING) | BIT(TRAINING_JOB_STATUS_FAILED),
	/* TRAINING_JOB_STATUS_RUNNING */
	BIT(TRAINING_JOB_STATUS_COMPLETED) | BIT(TRAINING_JOB_STATUS_FAILED) |
		BIT(TRAINING_JOB_STATUS_STOPPING) | BIT(TRAINING_JOB_STATUS_LOST),
	0, /* TRAINING_JOB_STATUS_COMPLETED */
	0, /* TRAINING_JOB_STATUS_FAILED */
	/* TRAINING_JOB_STATUS_STOPPING */
	BIT(TRAINING_JOB_STATUS_STOPPED) | BIT(TRAINING_JOB_STATUS_FAILED) |
		BIT(TRAINING_JOB_STATUS_LOST),
	0, /* TRAINING_JOB_STATUS_STOPPED */
	0, /* TRAINING_JOB_STATUS_LOST */
};
static_assert(TRAINING_JOB_STATUS_PREPARED == 0 && TRAINING_JOB_STATUS_RUNNING == 3 &&
	      TRAINING_JOB_STATUS_COMPLETED == 4 && TRAINING_JOB_STATUS_STOPPING == 6 &&
	      TRAINING_JOB_STATUS_LOST == 8,
	      "the table follows the order of its enum");

/**
 * @brief Gives the stored text of a training method.
 *
 * @param method  Method to name.
 * @return "SFT", "KTO" or "DPO".
 */

const char *training_method_str(enum training_method method)
{
	return training_method_values[method];
}

/**
 * @brief Reads a training method from its stored text.
 *
 * @param text    Candidate value, upper case; NULL matches nothing.
 * @param method  Receives the method on success; may be NULL.
 * @return true when text names a method.
 */

bool training_method_parse(const char *text, enum training_method *method)
{
	size_t i;

	if (!text)
		return false;

	for (i = 0; i < SP_ARRAY_LEN(training_method_values); i++) {
		if (strcmp(text, training_method_values[i]) == 0) {
			if (method)
				*method = (enum training_method)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Gives the stored text of a job status.
 *
 * @param status  Status to name.
 * @return The value written in job files, e.g. "RUNNING".
 */

const char *TrainingJob::status_str(enum training_job_status status)
{
	return training_job_status_values[status];
}

/**
 * @brief Reads a job status from its stored text.
 *
 * @param text    Candidate value; NULL matches nothing.
 * @param status  Receives the status on success; may be NULL.
 * @return true when text names a status.
 */

bool TrainingJob::status_parse(const char *text, enum training_job_status *status)
{
	size_t i;

	if (!text)
		return false;

	for (i = 0; i < SP_ARRAY_LEN(training_job_status_values); i++) {
		if (strcmp(text, training_job_status_values[i]) == 0) {
			if (status)
				*status = (enum training_job_status)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Gives the current UTC time in ISO 8601 form, microseconds and "+00:00" included.
 *
 * @return The timestamp.
 */

char *training_jobs_utc_now(void)
{
	return Datetime::now_iso(true, NULL);
}

/**
 * @brief Allocates a job with the default optional fields.
 *
 * The schema version is the current one, the status PREPARED, the creation
 * time now, every dict and list empty. The lineage fields are left NULL for
 * the caller to fill before TrainingJob::validate().
 *
 * @return The new job.
 */

TrainingJob *TrainingJob::create()
{
	TrainingJob *self = SP_NEW(TrainingJob);

	self->dataset_checksums = spv_dict();
	self->schema_version = TRAINING_JOBS_JOB_SCHEMA_VERSION;
	self->created_at = training_jobs_utc_now();
	self->status = TrainingJob::status_str(TRAINING_JOB_STATUS_PREPARED);
	self->remote_process_identity = spv_dict();
	self->artifact_references = Strv::create();
	self->training_library_metadata = spv_dict();
	self->hardware_metadata = spv_dict();
	self->progress_metrics = spv_dict();
	self->inference_handoff = spv_dict();

	return self;
}

/**
 * @brief Applies the checks a job must pass once its fields are set.
 *
 * @return 0 when the job is well formed, -1 with a pending error otherwise.
 * @exception TrainingJobError when the identifier is unsafe, the schema
 *            unsupported, the method or status unknown, or the bundle
 *            lineage incomplete.
 */

int TrainingJob::validate() const
{
	if (!TrainingJobStore::validate_job_id(this->job_id))
		return -1;

	if (this->schema_version != TRAINING_JOBS_JOB_SCHEMA_VERSION)
		return SP_RAISE_INT(&TrainingJobError, "unsupported training job schema");

	if (!training_method_parse(this->method, NULL))
		return SP_RAISE_INT(&TrainingJobError, "invalid training method");

	if (!TrainingJob::status_parse(this->status, NULL))
		return SP_RAISE_INT(&TrainingJobError, "invalid training job status");

	if (sp_empty(this->bundle_id) || sp_empty(this->bundle_checksum) ||
	    sp_empty(this->training_config_checksum))
		return SP_RAISE_INT(&TrainingJobError, "training job lineage is incomplete");

	return 0;
}

/**
 * @brief Gives the job as the dict stored in job.json.
 *
 * @return A dict holding every field under its own name.
 */

sp_val *TrainingJob::to_val() const
{
	return spv_dict_of(
		"job_id", spv_str(this->job_id),
		"method", spv_str(this->method),
		"bundle_id", spv_str(this->bundle_id),
		"bundle_path", spv_str(this->bundle_path),
		"bundle_checksum", spv_str(this->bundle_checksum),
		"training_config_checksum", spv_str(this->training_config_checksum),
		"source_model", spv_str(this->source_model),
		"source_model_revision", spv_str(this->source_model_revision),
		"dataset_checksums", spv_deepcopy(this->dataset_checksums),
		"launcher_type", spv_str(this->launcher_type),
		"target_host", spv_str(this->target_host),
		"remote_job_directory", spv_str(this->remote_job_directory),
		"schema_version", spv_int(this->schema_version),
		"created_at", spv_str(this->created_at),
		"status", spv_str(this->status),
		"remote_process_identity", spv_deepcopy(this->remote_process_identity),
		"start_time", spv_str(this->start_time),
		"completion_time", spv_str(this->completion_time),
		"exit_code", spv_deepcopy(this->exit_code),
		"output_reference", spv_str(this->output_reference),
		"artifact_references", spv_from_strv(this->artifact_references),
		"logs_reference", spv_str(this->logs_reference),
		"failure_summary", spv_str(this->failure_summary),
		"training_library_metadata", spv_deepcopy(this->training_library_metadata),
		"hardware_metadata", spv_deepcopy(this->hardware_metadata),
		"progress_metrics", spv_deepcopy(this->progress_metrics),
		"readiness_override", spv_bool(this->readiness_override),
		"inference_handoff", spv_deepcopy(this->inference_handoff),
		NULL);
}

/* Every field of a job, in declaration order; the first twelve are required. */

static const char *const job_fields[] = {
	"job_id", "method", "bundle_id", "bundle_path", "bundle_checksum",
	"training_config_checksum", "source_model", "source_model_revision",
	"dataset_checksums", "launcher_type", "target_host", "remote_job_directory",
	"schema_version", "created_at", "status", "remote_process_identity", "start_time",
	"completion_time", "exit_code", "output_reference", "artifact_references",
	"logs_reference", "failure_summary", "training_library_metadata",
	"hardware_metadata", "progress_metrics", "readiness_override", "inference_handoff",
};

#define REQUIRED_JOB_FIELDS 12

/**
 * @brief Reads a text field of a stored job.
 *
 * @param value  Stored dict.
 * @param key    Field name.
 * @param out    Receives the text, or NULL for None; left alone when absent.
 * @return 0 on success, -1 with a pending error when the value is not text.
 * @exception TrainingJobError when the field holds another kind of value.
 */

static int text_field(const sp_val *value, const char *key, const char **out)
{
	const sp_val *item;

	if (!spv_has(value, key))
		return 0;

	item = spv_get(value, key);

	if (item && !spv_is_str(item))
		return SP_RAISE_INT(&TrainingJobError,
				    "malformed training job: %s must be a string, not %s", key,
				    spv_repr(item));

	*out = spv_as_str(item);

	return 0;
}

/**
 * @brief Reads a free-form field of a stored job.
 *
 * @param value  Stored dict.
 * @param key    Field name.
 * @param out    Receives a copy of the value; left alone when absent.
 */

static void val_field(const sp_val *value, const char *key, sp_val **out)
{
	if (spv_has(value, key))
		*out = spv_deepcopy(spv_get(value, key));
}

/**
 * @brief Raises the error a constructor call reports for missing arguments.
 *
 * @param missing  Names of the missing fields, in declaration order.
 * @return NULL, with TrainingJobError pending.
 */

static void *missing_fields(const Strv *missing)
{
	Buf *names = Buf::create();
	size_t i;

	for (i = 0; i < missing->len; i++) {
		if (i && missing->len > 2)
			names->add(", ");

		if (i && i == missing->len - 1)
			names->add(missing->len > 2 ? "and " : " and ");

		names->add(sp_repr(missing->items[i]));
	}

	return sp_raise(&TrainingJobError,
			"malformed training job: TrainingJob.__init__() missing %zu required "
			"positional argument%s: %s", missing->len, missing->len == 1 ? "" : "s",
			names->str());
}

/**
 * @brief Builds a validated job from a stored dict.
 *
 * @param value  Dict as written by TrainingJob::to_val().
 * @return The job; NULL with a pending error on failure.
 * @exception TrainingJobError when a field is unknown, a required one is
 *            missing or mistyped, or the job fails validation.
 */

TrainingJob *TrainingJob::from_val(const sp_val *value)
{
	TrainingJob *job;
	Strv *unknown = Strv::create();
	Strv *missing = Strv::create();
	Buf *listing;
	const char *key;
	const sp_val *item;
	sp_val *field;
	size_t i;
	bool known;

	if (!spv_is_dict(value))
		return static_cast<TrainingJob*>(sp_raise(&TrainingJobError, "malformed training job: %s",
				"argument after ** must be a mapping"));

	SPV_DICT_FOREACH(value, key, field) {
		known = false;

		for (i = 0; i < SP_ARRAY_LEN(job_fields); i++)
			known = known || strcmp(key, job_fields[i]) == 0;

		if (!known)
			unknown->push(key);
	}

	if (unknown->len) {
		unknown->sort();
		listing = Buf::create();

		for (i = 0; i < unknown->len; i++) {
			if (i)
				listing->add(", ");

			listing->add(sp_repr(unknown->items[i]));
		}

		return static_cast<TrainingJob*>(sp_raise(&TrainingJobError, "unknown training job fields: [%s]",
				listing->str()));
	}

	for (i = 0; i < REQUIRED_JOB_FIELDS; i++) {
		if (!spv_has(value, job_fields[i]))
			missing->push(job_fields[i]);
	}

	if (missing->len)
		return static_cast<TrainingJob*>(missing_fields(missing));

	job = TrainingJob::create();

	if (text_field(value, "job_id", &job->job_id) < 0 ||
	    text_field(value, "method", &job->method) < 0 ||
	    text_field(value, "bundle_id", &job->bundle_id) < 0 ||
	    text_field(value, "bundle_path", &job->bundle_path) < 0 ||
	    text_field(value, "bundle_checksum", &job->bundle_checksum) < 0 ||
	    text_field(value, "training_config_checksum", &job->training_config_checksum) < 0 ||
	    text_field(value, "source_model", &job->source_model) < 0 ||
	    text_field(value, "source_model_revision", &job->source_model_revision) < 0 ||
	    text_field(value, "launcher_type", &job->launcher_type) < 0 ||
	    text_field(value, "target_host", &job->target_host) < 0 ||
	    text_field(value, "remote_job_directory", &job->remote_job_directory) < 0 ||
	    text_field(value, "created_at", &job->created_at) < 0 ||
	    text_field(value, "status", &job->status) < 0 ||
	    text_field(value, "start_time", &job->start_time) < 0 ||
	    text_field(value, "completion_time", &job->completion_time) < 0 ||
	    text_field(value, "output_reference", &job->output_reference) < 0 ||
	    text_field(value, "logs_reference", &job->logs_reference) < 0 ||
	    text_field(value, "failure_summary", &job->failure_summary) < 0)
		return NULL;

	val_field(value, "dataset_checksums", &job->dataset_checksums);
	val_field(value, "remote_process_identity", &job->remote_process_identity);
	val_field(value, "exit_code", &job->exit_code);
	val_field(value, "training_library_metadata", &job->training_library_metadata);
	val_field(value, "hardware_metadata", &job->hardware_metadata);
	val_field(value, "progress_metrics", &job->progress_metrics);
	val_field(value, "inference_handoff", &job->inference_handoff);

	if (spv_has(value, "schema_version")) {
		item = spv_get(value, "schema_version");

		/* Any other value fails validation as an unsupported schema. */

		job->schema_version = spv_is_number(item) && !spv_is_bool(item) &&
					      spv_as_float(item, 0) ==
						      TRAINING_JOBS_JOB_SCHEMA_VERSION
					      ? TRAINING_JOBS_JOB_SCHEMA_VERSION : -1;
	}

	if (spv_has(value, "readiness_override"))
		job->readiness_override = spv_truthy(spv_get(value, "readiness_override"));

	item = spv_get(value, "artifact_references");

	if (spv_is_list(item)) {
		SPV_LIST_FOREACH(item, field) {
			if (!spv_is_str(field))
				return static_cast<TrainingJob*>(sp_raise(&TrainingJobError,
						"malformed training job: artifact reference %s "
						"is not a string", spv_repr(field)));

			job->artifact_references->push(field->u.s);
		}
	} else if (item) {
		return static_cast<TrainingJob*>(sp_raise(&TrainingJobError, "malformed training job: '%s' object is "
				"not iterable", spv_is_str(item) ? "str" : spv_repr(item)));
	}

	if (job->validate() < 0)
		return NULL;

	return job;
}

/**
 * @brief Opens a job store, creating its root with owner-only access.
 *
 * @param root  Directory of the store.
 * @return The store; NULL with a pending error on failure.
 * @exception OSError when the directory cannot be created.
 */

TrainingJobStore *TrainingJobStore::create_(const char *root)
{
	TrainingJobStore *self = SP_NEW(TrainingJobStore);

	self->root = sp_path_resolve(root, false);

	if (!self->root)
		return NULL;

	if (sp_fs_mkdir(self->root, 0700, true, true) < 0)
		return NULL;

	return self;
}

/**
 * @brief Refuses anything that is not an opaque job identifier.
 *
 * @param job_id  Candidate, "ftjob_" followed by 24 lower-case hex digits.
 * @return job_id itself; NULL with a pending error when it is unsafe.
 * @exception TrainingJobError when the identifier has another shape.
 */

const char *TrainingJobStore::validate_job_id(const char *job_id)
{
	if (!job_id || !Re::fullmatch_p(SAFE_JOB_ID, 0, job_id))
		return static_cast<const char*>(sp_raise(&TrainingJobError, "unsafe training job id"));

	return job_id;
}

/**
 * @brief Makes a job identifier.
 *
 * @param seed  Text the identifier is derived from; NULL draws a random one.
 * @return The identifier.
 */

char *TrainingJobStore::new_job_id(const char *seed)
{
	uint8_t material[32];
	char *digest;

	if (seed) {
		digest = sp_sha256_hex(seed);
	} else {
		sp_urandom(material, sizeof(material));
		digest = sp_sha256_hex_bytes(material, sizeof(material));
	}

	return sp_cat("ftjob_", sp_slice(digest, 0, 24), NULL);
}

/**
 * @brief Gives the directory of a job, confined to the store.
 *
 * @param self    Store.
 * @param job_id  Identifier of the job.
 * @return The resolved path; NULL with a pending error on failure.
 * @exception TrainingJobError when the identifier is unsafe or the path
 *            would leave the store.
 */

static char *job_directory(TrainingJobStore *self, const char *job_id)
{
	char *path;

	if (!TrainingJobStore::validate_job_id(job_id))
		return NULL;

	path = sp_path_resolve(sp_path_div(self->root, job_id, NULL), false);

	if (!path)
		return NULL;

	if (strcmp(sp_path_parent(path), self->root) != 0)
		return static_cast<char*>(sp_raise(&TrainingJobError, "training job path escaped store"));

	return path;
}

/**
 * @brief Serialises a value as one canonical JSON line.
 *
 * @param value  Value to write.
 * @return Compact JSON with sorted keys, ASCII only, and a newline.
 */

static char *serialize(const sp_val *value)
{
	return sp_cat(sp_json_dumps_ex(value, SP_JSON_SORT_KEYS | SP_JSON_COMPACT, -1), "\n",
		      NULL);
}

/**
 * @brief Replaces a file by new content, creating its directory when needed.
 *
 * @param path     Destination.
 * @param content  Bytes to write.
 * @param len      Number of bytes.
 * @return 0 on success, -1 with a pending error on failure.
 * @exception OSError from any step.
 */

static int atomic_write(const char *path, const void *content, size_t len)
{
	struct sp_atomic_opts opts = { .prefix = ".tmp-", .mode = 0600 };

	if (sp_fs_mkdir(sp_path_parent(path), 0700, true, true) < 0)
		return -1;

	return sp_fs_write_atomic(path, content, len, &opts);
}

/**
 * @brief Writes the snapshot of a job as job.json in its directory.
 *
 * @param directory  Directory of the job.
 * @param job        Job to write.
 * @return 0 on success, -1 with a pending error on failure.
 * @exception OSError from any step.
 */

static int write_snapshot(const char *directory, const TrainingJob *job)
{
	char *content = serialize(job->to_val());

	return atomic_write(sp_path_div(directory, "job.json", NULL), content, strlen(content));
}

/**
 * @brief Records a new job: its directory, its snapshot and its first event.
 *
 * @param job   Job to record.
 * @return job; NULL with a pending error on failure.
 * @exception TrainingJobError when the identifier is unsafe.
 * @exception FileExistsError when the job is already recorded.
 * @exception OSError on another filesystem failure.
 */

TrainingJob *TrainingJobStore::create(TrainingJob *job)
{
	char *directory = job_directory(this, job->job_id);

	if (!directory)
		return NULL;

	if (sp_fs_mkdir(directory, 0700, false, false) < 0)
		return NULL;

	if (write_snapshot(directory, job) < 0)
		return NULL;

	if (this->append_event(job, "finetune_job_prepared", NULL) < 0)
		return NULL;

	return job;
}

/**
 * @brief Appends one record to the journal and flushes it; the journal lock is held.
 *
 * @param path    Journal file.
 * @param record  Line to append.
 * @return 0 on success, -1 with a pending error on failure.
 * @exception OSError from open(), write() or fsync().
 */

static int append_record(const char *path, const char *record)
{
	struct sp_err_state *state;
	int fd = sp_fd_open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
	int rc = 0;

	if (fd < 0)
		return -1;

	if (sp_fd_write_all(fd, record, strlen(record)) < 0 || sp_fd_fsync(fd) < 0)
		rc = -1;

	state = sp_err_fetch();
	sp_fd_close(fd);
	sp_err_clear();
	sp_err_restore(state);

	return rc;
}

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

int TrainingJobStore::append_event(const TrainingJob *job, const char *event,
				   const sp_val *details)
{
	char *directory = job_directory(this, job->job_id);
	struct sp_err_state *state;
	char *timestamp;
	sp_val *record;
	int lock_fd;
	int rc;

	if (!directory)
		return -1;

	if (sp_fs_mkdir(directory, 0700, true, true) < 0)
		return -1;

	timestamp = training_jobs_utc_now();

	if (!timestamp)
		return -1;

	record = spv_dict_of("schema_version", spv_int(TRAINING_JOBS_EVENT_SCHEMA_VERSION),
			     "timestamp", spv_str(timestamp),
			     "event", spv_str(event),
			     "details", spv_is_dict(details) ? spv_copy(details) : spv_dict(),
			     "job_snapshot", job->to_val(), NULL);
	lock_fd = sp_fd_open(sp_path_div(directory, ".events.lock", NULL), O_RDWR | O_CREAT,
			     0600);

	if (lock_fd < 0)
		return -1;

	rc = sp_fd_flock(lock_fd, LOCK_EX);

	if (rc == 0)
		rc = append_record(sp_path_div(directory, "events.jsonl", NULL),
				   serialize(record));

	state = sp_err_fetch();
	sp_fd_flock(lock_fd, LOCK_UN);
	sp_fd_close(lock_fd);
	sp_err_clear();
	sp_err_restore(state);

	return rc;
}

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

TrainingJob *TrainingJobStore::save(TrainingJob *job, const char *event,
					    const sp_val *details)
{
	char *directory = job_directory(this, job->job_id);

	if (!directory)
		return NULL;

	if (!sp_fs_is_dir(directory))
		return static_cast<TrainingJob*>(sp_raise(&TrainingJobError, "training job does not exist"));

	if (write_snapshot(directory, job) < 0)
		return NULL;

	if (this->append_event(job, event ? event : "finetune_job_updated",
					    details) < 0)
		return NULL;

	return job;
}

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

TrainingJob *TrainingJobStore::transition(const TrainingJob *job,
						  enum training_job_status status,
						  const char *event, const sp_val *updates)
{
	enum training_job_status current;
	TrainingJob *changed;
	sp_val *payload;

	if (!TrainingJob::status_parse(job->status, &current))
		return static_cast<TrainingJob*>(sp_raise(&ValueError, "%s is not a valid TrainingJobStatus",
				sp_repr(job->status ? job->status : "None")));

	/*
	 * Re-entering the same status is allowed: a refresh that only updates
	 * progress metrics is not a transition.
	 */

	if (status != current && !(transitions[current] & BIT(status)))
		return static_cast<TrainingJob*>(sp_raise(&TrainingJobError, "invalid training job transition: %s -> %s",
				TrainingJob::status_str(current), TrainingJob::status_str(status)));

	payload = job->to_val();

	if (spv_is_dict(updates))
		spv_update(payload, updates);

	spv_set_str(payload, "status", TrainingJob::status_str(status));

	/*
	 * Round-tripped rather than mutated in place, so an invalid update is
	 * refused before it can be written.
	 */

	changed = TrainingJob::from_val(payload);

	if (!changed)
		return NULL;

	return this->save(changed,
				       event ? event
					     : sp_cat("finetune_job_",
						      sp_lower(TrainingJob::status_str(status)),
						      NULL),
				       NULL);
}

/**
 * @brief Rebuilds job.json from the last usable journal record.
 *
 * Every line is tried and the last valid one wins, so a crash-torn tail
 * costs the most recent event rather than the whole job.
 *
 * @param directory  Directory of the job.
 * @return The recovered job; NULL with a pending error on failure.
 * @exception TrainingJobError when the journal is unreadable or holds no
 *            valid snapshot.
 */

static TrainingJob *recover(const char *directory)
{
	char *text = sp_fs_read_text(sp_path_div(directory, "events.jsonl", NULL));
	TrainingJob *latest = NULL;
	TrainingJob *job;
	Strv *lines;
	sp_val *item;
	size_t i;

	if (!text) {
		if (sp_err_is(&OSError)) {
			char *message = sp_strdup(sp_err_msg());

			sp_err_clear();

			return static_cast<TrainingJob*>(sp_raise(&TrainingJobError, "training job is unrecoverable: %s",
					message));
		}

		return NULL;
	}

	lines = sp_splitlines(text, false);

	for (i = 0; i < lines->len; i++) {
		item = sp_json_loads(lines->items[i]);

		if (!item && sp_err()) {
			if (!sp_err_is(&JSONDecodeError))
				return NULL;

			sp_err_clear();
			continue;
		}

		/* A line that is valid JSON but not a record is as unusable as a torn one. */

		if (!spv_is_dict(item))
			continue;

		if (!spv_eq(spv_get(item, "schema_version"),
			    spv_int(TRAINING_JOBS_EVENT_SCHEMA_VERSION)))
			continue;

		if (!spv_has(item, "job_snapshot"))
			continue;

		job = TrainingJob::from_val(spv_get(item, "job_snapshot"));

		if (!job) {
			if (!sp_err_is(&TrainingJobError))
				return NULL;

			sp_err_clear();
			continue;
		}

		latest = job;
	}

	if (!latest)
		return static_cast<TrainingJob*>(sp_raise(&TrainingJobError, "training job is unrecoverable"));

	if (write_snapshot(directory, latest) < 0)
		return NULL;

	return latest;
}

/**
 * @brief Loads a job, falling back on its journal when the snapshot is unusable.
 *
 * @param job_id  Identifier of the job.
 * @return The job; NULL with a pending error on failure.
 * @exception TrainingJobError when the identifier is unsafe or neither the
 *            snapshot nor the journal yields a valid job.
 */

TrainingJob *TrainingJobStore::load(const char *job_id)
{
	char *directory = job_directory(this, job_id);
	TrainingJob *job = NULL;
	char *text;
	sp_val *value;

	if (!directory)
		return NULL;

	/*
	 * job.json is the fast path; the journal is the fallback whenever it is
	 * missing, truncated or no longer parses.
	 */

	text = sp_fs_read_text(sp_path_div(directory, "job.json", NULL));

	if (text) {
		value = sp_json_loads(text);

		if (!sp_err())
			job = TrainingJob::from_val(value);
	}

	if (job)
		return job;

	if (!sp_err_is(&OSError) && !sp_err_is(&JSONDecodeError) &&
	    !sp_err_is(&TrainingJobError))
		return NULL;

	sp_err_clear();

	return recover(directory);
}

/**
 * @brief Orders jobs newest first, by creation time then identifier.
 *
 * @param a    First job.
 * @param b    Second job.
 * @param ctx  Unused.
 * @return Negative when a comes first.
 */

static int newest_first(const void *a, const void *b, void *ctx)
{
	const TrainingJob *left = static_cast<const TrainingJob*>(a);
	const TrainingJob *right = static_cast<const TrainingJob*>(b);
	int cmp = strcmp(sp_or(right->created_at, ""), sp_or(left->created_at, ""));

	if (cmp)
		return cmp;

	return strcmp(sp_or(right->job_id, ""), sp_or(left->job_id, ""));
}

/**
 * @brief Lists every recoverable job, newest first.
 *
 * One unrecoverable job does not make the others unlistable: it is skipped.
 *
 * @return Vector of TrainingJob *; NULL with a pending error on failure.
 * @exception OSError when the root cannot be read.
 */

Vec *TrainingJobStore::list()
{
	Vec *result = Vec::create();
	Strv *entries;
	TrainingJob *job;
	const char *name;
	size_t i;

	if (!sp_fs_exists(this->root))
		return result;

	entries = sp_fs_iterdir(this->root);

	if (!entries)
		return NULL;

	sp_path_sort(entries);

	/* One unrecoverable job must not make every other job unlistable. */

	for (i = 0; i < entries->len; i++) {
		name = sp_path_name(entries->items[i]);

		if (!sp_fs_is_dir(entries->items[i]) || !Re::fullmatch_p(SAFE_JOB_ID, 0, name))
			continue;

		job = this->load(name);

		if (!job) {
			if (!sp_err_is(&TrainingJobError))
				return NULL;

			sp_err_clear();
			continue;
		}

		result->push(job);
	}

	result->sort(newest_first, NULL);

	return result;
}

/**
 * @brief Writes what is known of the remote side of a job, atomically.
 *
 * @param job_id  Identifier of the job.
 * @param value   Dict to store as remote.json.
 * @return 0 on success, -1 with a pending error on failure.
 * @exception TrainingJobError when the identifier is unsafe.
 * @exception OSError when the file cannot be written.
 */

int TrainingJobStore::write_remote(const char *job_id, const sp_val *value)
{
	char *directory = job_directory(this, job_id);
	char *content;

	if (!directory)
		return -1;

	content = serialize(value);

	return atomic_write(sp_path_div(directory, "remote.json", NULL), content,
			    strlen(content));
}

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

int TrainingJobStore::cache_logs(const char *job_id, const char *content, int64_t maximum_bytes)
{
	char *directory = job_directory(this, job_id);
	size_t len = strlen(content ? content : "");
	size_t start = 0;

	if (!directory)
		return -1;

	/* The tail, because that is where a training run says what went wrong. */

	if (maximum_bytes <= 0)
		start = (size_t)-maximum_bytes < len ? (size_t)-maximum_bytes : len;
	else if ((size_t)maximum_bytes < len)
		start = len - (size_t)maximum_bytes;

	if (maximum_bytes == 0)
		start = 0;

	return atomic_write(sp_path_div(directory, "logs-cache.txt", NULL),
			    (content ? content : "") + start, len - start);
}
