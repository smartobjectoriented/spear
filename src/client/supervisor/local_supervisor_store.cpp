/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The supervisor's own durable state: the state document, the step journal
 * and the two locks that guard them.
 *
 * One JSON document holds the whole state, replaced atomically (temporary
 * file, fsync, rename, fsync of the directory) after every change, and one
 * journal file records every step as an appended JSON line. An flock held
 * for the life of the process on the state directory keeps a second
 * controller out, and a per-worker lease keeps a second controller of this
 * machine from dispatching to the same bridge worker.
 */

#include <fcntl.h>
#include <sys/file.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_time.h>
#include <client/supervisor/local_supervisor_store.h>

SP_EXC_DEFINE(SupervisorLockError, RuntimeError);

/**
 * @brief Takes an exclusive lock on a lock file and writes this process's pid in it.
 *
 * @param path  The lock file, created with mode 0600 when missing.
 * @param held  Text that names what is already held, for the error.
 * @return The descriptor holding the lock, or -1 with a pending error.
 * @exception SupervisorLockError when the lock is held elsewhere.
 * @exception OSError when the file cannot be opened or written.
 */

static int lock_file(const char *path, const char *held)
{
	const char *pid;
	int descriptor;

	descriptor = sp_fd_open(path, O_RDWR | O_CREAT, 0600);

	if (descriptor < 0)
		return -1;

	if (sp_fd_flock(descriptor, LOCK_EX | LOCK_NB) < 0) {
		if (!sp_err_is(&OSError)) {
			struct sp_err_state *pending = sp_err_fetch();

			sp_fd_close(descriptor);
			sp_err_clear();
			sp_err_restore(pending);

			return -1;
		}

		sp_err_clear();
		sp_fd_close(descriptor);
		sp_err_clear();
		sp_raise(&SupervisorLockError, "%s", held);

		return -1;
	}

	pid = sp_int_str(sp_os_getpid());

	if (sp_fd_write_all(descriptor, pid, strlen(pid)) < 0 ||
	    sp_fd_truncate(descriptor, (int64_t)strlen(pid)) < 0)
		return -1;

	return descriptor;
}

/**
 * @brief Releases a lock taken by lock_file() and closes its descriptor.
 *
 * @param stream  The descriptor; set to -1 once closed. Nothing is done when it is -1.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the unlock or the close fails.
 */

static int unlock_file(int *stream)
{
	struct sp_err_state *pending;

	if (*stream < 0)
		return 0;

	sp_fd_flock(*stream, LOCK_UN);
	pending = sp_err_fetch();

	if (sp_fd_close(*stream) < 0)
		return -1;

	*stream = -1;

	if (pending) {
		sp_err_restore(pending);

		return -1;
	}

	return 0;
}

/**
 * @brief Names the lease of one worker, without taking it.
 *
 * @param root     Directory the lease files live in.
 * @param url      Bridge URL the controller dispatches to.
 * @param session  Worker session of the plan.
 * @return The lease, not yet acquired.
 */

struct worker_lease *worker_lease_new(const char *root, const char *url, const char *session)
{
	struct worker_lease *self = SP_NEW(struct worker_lease);
	char *key;

	key = sp_slice(sp_sha256_hex(sp_fmt("%s\n%s", sp_or(url, ""), sp_or(session, ""))), 0, 32);
	self->root = sp_path_pure(root);
	self->path = sp_path_div(self->root, sp_fmt("worker-%s.lock", key), NULL);
	self->stream = -1;

	return self;
}

/**
 * @brief Takes the lease for this process and writes its pid in the lock file.
 *
 * @param self  The lease.
 * @return 0, or -1 with a pending error.
 * @exception SupervisorLockError when another supervisor holds the lease.
 * @exception OSError when the root or the lock file cannot be created.
 */

int worker_lease_acquire(struct worker_lease *self)
{
	int descriptor;

	if (sp_fs_mkdir(self->root, 0700, true, true) < 0)
		return -1;

	if (sp_fs_chmod(self->root, 0700) < 0)
		return -1;

	descriptor = lock_file(self->path,
			       sp_fmt("another supervisor already holds the lease on the worker "
				      "at %s", sp_path_parent(self->path)));

	if (descriptor < 0)
		return -1;

	self->stream = descriptor;

	return 0;
}

/**
 * @brief Gives the lease back; does nothing when it is not held.
 *
 * @param self  The lease.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the unlock fails; the descriptor is closed all the same.
 */

int worker_lease_release(struct worker_lease *self)
{
	return unlock_file(&self->stream);
}

/**
 * @brief Replaces a file by new content, all or nothing, mode 0600.
 *
 * The directory is synced too: without it the rename itself can be lost in
 * a crash, leaving the state written but not present.
 *
 * @param path  Destination.
 * @param data  Content.
 * @param len   Number of bytes.
 * @return 0, or -1 with a pending error.
 * @exception OSError from any of the steps.
 */

static int atomic_write(const char *path, const char *data, size_t len)
{
	struct sp_err_state *pending;
	const char *parent = sp_path_parent(path);
	char *temporary = NULL;
	int descriptor;
	int rc = -1;

	descriptor = sp_fs_mkstemp(".sup-", NULL, parent, &temporary);

	if (descriptor < 0)
		return -1;

	if (sp_fd_chmod(descriptor, 0600) < 0 || sp_fd_write_all(descriptor, data, len) < 0 ||
	    sp_fd_fsync(descriptor) < 0) {
		pending = sp_err_fetch();
		sp_fd_close(descriptor);
		sp_err_clear();
		sp_err_restore(pending);
	} else if (sp_fd_close(descriptor) == 0 && sp_fs_replace(temporary, path) == 0 &&
		   sp_fs_fsync_dir(parent) == 0) {
		rc = 0;
	}

	pending = sp_err_fetch();

	if (sp_fs_exists(temporary) && sp_fs_unlink(temporary, false) < 0)
		return -1;

	if (pending)
		sp_err_restore(pending);

	return rc;
}

/**
 * @brief Opens the state directory, creating it with mode 0700.
 *
 * @param directory  The state directory.
 * @param clock      Timestamp source of the journal; NULL for the wall clock.
 * @param clock_ctx  Passed to clock.
 * @return The journal; NULL with a pending error.
 * @exception OSError when the directory cannot be created or restricted.
 */

struct journal *journal_new(const char *directory, local_supervisor_store_clock_fn clock,
			    void *clock_ctx)
{
	struct journal *self = SP_NEW(struct journal);

	self->root = sp_path_pure(directory);

	if (sp_fs_mkdir(self->root, 0700, true, true) < 0)
		return NULL;

	if (sp_fs_chmod(self->root, 0700) < 0)
		return NULL;

	self->state_path = sp_path_div(self->root, "state.json", NULL);
	self->journal_path = sp_path_div(self->root, "journal.jsonl", NULL);
	self->lock_path = sp_path_div(self->root, "controller.lock", NULL);
	self->clock = clock;
	self->clock_ctx = clock_ctx;
	self->lock_stream = -1;

	return self;
}

/**
 * @brief Takes the one controller lock of the directory for this process.
 *
 * The lock file is created, never replaced: a controller that recreated it
 * would lock another inode than the one the first controller holds.
 *
 * @param self  The journal.
 * @return 0, or -1 with a pending error.
 * @exception SupervisorLockError when a supervisor already runs against the directory.
 * @exception OSError when the lock file cannot be opened.
 */

int journal_acquire(struct journal *self)
{
	int descriptor;

	descriptor = lock_file(self->lock_path,
			       sp_fmt("a supervisor already runs against %s", self->root));

	if (descriptor < 0)
		return -1;

	self->lock_stream = descriptor;

	return 0;
}

/**
 * @brief Gives the controller lock back; does nothing when it is not held.
 *
 * @param self  The journal.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the unlock fails; the descriptor is closed all the same.
 */

int journal_release(struct journal *self)
{
	return unlock_file(&self->lock_stream);
}

/**
 * @brief Reads the persisted state.
 *
 * @param self  The journal.
 * @return The state dict; NULL without a pending error when none was written yet (test
 *         sp_err()), NULL with one on failure.
 * @exception SupervisorLockError when the document is unreadable, is not JSON, or is not of
 *            this schema version.
 */

sp_val *journal_load(struct journal *self)
{
	sp_val *data = NULL;
	char *text;

	text = sp_fs_read_text(self->state_path);

	if (text)
		data = sp_json_loads(text);

	if (sp_err()) {
		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();

			return NULL;
		}

		if (sp_err_is(&OSError) || sp_err_is(&ValueError)) {
			const char *why = sp_strdup(sp_err_msg());

			sp_err_clear();

			return static_cast<sp_val*>(sp_raise(&SupervisorLockError, "unreadable supervisor state %s: %s",
					self->state_path, why));
		}

		return NULL;
	}

	if (!spv_is_dict(data) ||
	    !spv_eq(spv_get(data, "schema_version"),
		    spv_int(LOCAL_SUPERVISOR_STORE_SCHEMA_VERSION)))
		return static_cast<sp_val*>(sp_raise(&SupervisorLockError, "supervisor state %s is not this schema",
				self->state_path));

	return data;
}

/**
 * @brief Replaces the state document atomically.
 *
 * The document is written to a temporary file, synced, renamed over the
 * state file, and the directory is synced too, so a crash leaves either the
 * old state or the new one.
 *
 * @param self   The journal.
 * @param state  The whole state.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the document cannot be written.
 */

int journal_save(struct journal *self, const sp_val *state)
{
	char *data;

	data = sp_json_dumps_ex(state, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, 1);

	if (!data)
		return -1;

	return atomic_write(self->state_path, data, strlen(data));
}

/**
 * @brief Appends one step to the journal and syncs it.
 *
 * The line carries the clock's time under "at" unless the event names its
 * own.
 *
 * @param self   The journal.
 * @param event  Dict describing the step.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the journal cannot be appended.
 */

int journal_record(struct journal *self, const sp_val *event)
{
	struct sp_err_state *pending;
	sp_val *stamped = spv_dict();
	char *line;
	int descriptor;
	int rc = 0;

	spv_set_float(stamped, "at", self->clock ? self->clock(self->clock_ctx) : sp_time_now());
	SP_PROPAGATE(-1);
	spv_update(stamped, event);
	line = sp_json_dumps_ex(stamped, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);

	if (!line)
		return -1;

	line = sp_cat(line, "\n", NULL);
	descriptor = sp_fd_open(self->journal_path, O_WRONLY | O_CREAT | O_APPEND, 0666);

	if (descriptor < 0)
		return -1;

	if (sp_fd_write_all(descriptor, line, strlen(line)) < 0 || sp_fd_fsync(descriptor) < 0)
		rc = -1;

	pending = sp_err_fetch();

	if (sp_fd_close(descriptor) < 0)
		return -1;

	if (pending)
		sp_err_restore(pending);

	return rc;
}

/**
 * @brief Reads the recorded steps, oldest first.
 *
 * A torn last line, left by a crash in the middle of an append, is dropped.
 *
 * @param self   The journal.
 * @param limit  Keeps the last limit steps (LOCAL_SUPERVISOR_STORE_JOURNAL_LIMIT by default).
 * @return A list of event dicts, empty when there is no journal; NULL with a pending error.
 * @exception JSONDecodeError when a line other than the last does not parse.
 * @exception OSError when the journal exists and cannot be read.
 */

sp_val *journal_read_journal(struct journal *self, int64_t limit)
{
	struct sp_strv *lines;
	sp_val *found = spv_list();
	char *raw;

	raw = sp_fs_read_text(self->journal_path);

	if (!raw) {
		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();

			return found;
		}

		return NULL;
	}

	lines = sp_splitlines(raw, false);

	for (size_t i = 0; i < lines->len; i++) {
		const char *line = lines->items[i];
		sp_val *event;

		if (!*line)
			continue;

		event = sp_json_loads(line);

		if (sp_err()) {
			if (!sp_err_is(&ValueError))
				return NULL;

			/*
			 * Only the last line may be torn; anything before it that does
			 * not parse means the journal was tampered with.
			 */

			if (i == lines->len - 1) {
				sp_err_clear();
				break;
			}

			return NULL;
		}

		spv_append(found, event);
	}

	return spv_slice(found, -limit, SP_END);
}
