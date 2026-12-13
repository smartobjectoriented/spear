/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The supervisor's own durable state: the state document, the step journal
 * and the two locks that guard them.
 *
 * One JSON document holds the whole state and is replaced atomically after
 * every change; one journal file records every step as an appended JSON line
 * for the operator to read. An flock held on the state directory keeps a
 * second controller out of it, and a per-worker lease keeps a second
 * controller on this machine from dispatching to the same bridge worker. The
 * lease does not exclude a manual bridge send, and does not span two URLs
 * that name the same bridge.
 *
 * The journal records ids, states and counts only: no token, no plan content
 * and no console text.
 */

#ifndef SUPERVISOR_LOCAL_SUPERVISOR_STORE_H
#define SUPERVISOR_LOCAL_SUPERVISOR_STORE_H

#include <common/sp.h>

/**
 * @brief Version of the state document; a document of another version is refused.
 */

#define LOCAL_SUPERVISOR_STORE_SCHEMA_VERSION 1

/**
 * @brief Number of journal steps journal_read_journal() returns when the caller has no bound.
 */

#define LOCAL_SUPERVISOR_STORE_JOURNAL_LIMIT 1000

/**
 * @brief Another controller already holds the lock, or the state is not usable.
 *
 * Derives from RuntimeError.
 */

SP_EXC_DECLARE(SupervisorLockError);

/**
 * @brief Source of the timestamps written in the journal.
 *
 * @param ctx  The pointer registered with the function.
 * @return Seconds since the epoch.
 */

typedef double (*local_supervisor_store_clock_fn)(void *ctx);

/**
 * @brief The per-worker lease: one controller per bridge worker.
 *
 * The lock file is named by a hash of the (bridge URL, session) pair and
 * lives under a root shared by every controller of this machine, not under
 * the controller's own state directory.
 */

struct worker_lease {
	const char *root; /**< Directory holding every lease of this machine. */
	const char *path; /**< Lock file of this (URL, session) pair. */
	int stream;       /**< Descriptor holding the lease, -1 while not held. */
};

/**
 * @brief Names the lease of one worker, without taking it.
 *
 * @param root     Directory the lease files live in.
 * @param url      Bridge URL the controller dispatches to.
 * @param session  Worker session of the plan.
 * @return The lease, not yet acquired.
 */

struct worker_lease *worker_lease_new(const char *root, const char *url, const char *session);

/**
 * @brief Takes the lease for this process and writes its pid in the lock file.
 *
 * @param self  The lease.
 * @return 0, or -1 with a pending error.
 * @exception SupervisorLockError when another supervisor holds the lease.
 * @exception OSError when the root or the lock file cannot be created.
 */

int worker_lease_acquire(struct worker_lease *self);

/**
 * @brief Gives the lease back; does nothing when it is not held.
 *
 * @param self  The lease.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the unlock fails; the descriptor is closed all the same.
 */

int worker_lease_release(struct worker_lease *self);

/**
 * @brief The state document and the step journal, in one directory.
 */

struct journal {
	const char *root;         /**< The state directory, mode 0700. */
	const char *state_path;   /**< root/state.json */
	const char *journal_path; /**< root/journal.jsonl */
	const char *lock_path;    /**< root/controller.lock */
	local_supervisor_store_clock_fn clock; /**< NULL reads the wall clock. */
	void *clock_ctx;
	int lock_stream; /**< Descriptor holding the controller lock, -1 while not held. */
};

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
			    void *clock_ctx);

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

int journal_acquire(struct journal *self);

/**
 * @brief Gives the controller lock back; does nothing when it is not held.
 *
 * @param self  The journal.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the unlock fails; the descriptor is closed all the same.
 */

int journal_release(struct journal *self);

/**
 * @brief Reads the persisted state.
 *
 * @param self  The journal.
 * @return The state dict; NULL without a pending error when none was written yet (test
 *         sp_err()), NULL with one on failure.
 * @exception SupervisorLockError when the document is unreadable, is not JSON, or is not of
 *            this schema version.
 */

sp_val *journal_load(struct journal *self);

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

int journal_save(struct journal *self, const sp_val *state);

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

int journal_record(struct journal *self, const sp_val *event);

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

sp_val *journal_read_journal(struct journal *self, int64_t limit);

#endif
