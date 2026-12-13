/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Append-only resumable task sessions with atomic derived snapshots.
 *
 * Session records are authoritative for continuation, not for task truth:
 * the working state remains the reducer-owned authority embedded in each
 * snapshot.
 */

#ifndef STATE_SESSION_STORE_H
#define STATE_SESSION_STORE_H

#include <pthread.h>

#include <common/sp.h>

class CompactionArtifact;
class ContextItem;
class ConversationMessage;
class FileSessionStore;
class InFlightOperation;
class SessionConfiguration;
class SessionEvent;
class SessionHandle;
class SessionSnapshot;
class SessionStore;
class StandardStore;
class WorkingState;

/** @brief Version of the event and snapshot formats this module reads and writes. */

#define SESSION_STORE_SESSION_SCHEMA_VERSION 1

/**
 * @brief A session cannot be recorded, read or resumed (a RuntimeError).
 */

SP_EXC_DECLARE(SessionError);

/**
 * @brief The stored session belongs to another configuration (a SessionError).
 */

SP_EXC_DECLARE(SessionCompatibilityError);

/**
 * @brief What a session event records; the string form is the JSONL value.
 */

enum session_event_type {
	SESSION_EVENT_TYPE_SESSION_STARTED,
	SESSION_EVENT_TYPE_SESSION_RESUMED,
	SESSION_EVENT_TYPE_TASK_STARTED,
	SESSION_EVENT_TYPE_WORKING_STATE_TRANSITION,
	SESSION_EVENT_TYPE_MODEL_TURN_STARTED,
	SESSION_EVENT_TYPE_MODEL_TURN_COMPLETED,
	SESSION_EVENT_TYPE_TOOL_ACTION_STARTED,
	SESSION_EVENT_TYPE_TOOL_ACTION_COMPLETED,
	SESSION_EVENT_TYPE_COMPACTION_COMPLETED,
	SESSION_EVENT_TYPE_VERIFICATION_RECORDED,
	SESSION_EVENT_TYPE_CHECKPOINT_RECORDED,
	SESSION_EVENT_TYPE_ROLLBACK_RECORDED,
	SESSION_EVENT_TYPE_EXPLORATION_COMPLETED,
	SESSION_EVENT_TYPE_REVIEW_COMPLETED,
	SESSION_EVENT_TYPE_PLAN_RECORDED,
	SESSION_EVENT_TYPE_DELEGATION_COMPLETED,
	SESSION_EVENT_TYPE_BUDGET_UPDATED,
	SESSION_EVENT_TYPE_TASK_INTERRUPTED,
	SESSION_EVENT_TYPE_TASK_FAILED,
	SESSION_EVENT_TYPE_TASK_COMPLETED,
	SESSION_EVENT_TYPE_SESSION_CLOSED,
	SESSION_EVENT_TYPE_STANDARD_BINDING_SET,
	SESSION_EVENT_TYPE_STANDARD_BINDING_CLEARED,
	SESSION_EVENT_TYPE_STANDARD_SEARCH_COMPLETED,
	SESSION_EVENT_TYPE_STANDARD_SOURCE_FETCHED,
	SESSION_EVENT_TYPE_STANDARD_INDEX_CHANGED,
	SESSION_EVENT_TYPE_STANDARD_RETRIEVAL_CHANGED,
	SESSION_EVENT_TYPE_STANDARD_BINDING_MISMATCH,
};

/**
 * @brief What a session ran under; a resume must find the same.
 */

class SessionConfiguration {
public:
	const char *workspace;
	const char *project;
	const char *execution_mode;
	const char *context_policy_version; /**< "context-v1" by default. */
	const char *tool_registry_version;  /**< "tools-v1" by default. */
	const char *provider;               /**< Informational; may be NULL. */
	const char *model;                  /**< Informational; may be NULL. */

	/**
	 * @brief Creates a configuration with the default policy and registry versions.
	 *
	 * @param workspace       Workspace root.
	 * @param project         Project name.
	 * @param execution_mode  Execution mode of the runtime.
	 * @return The configuration, without provider or model.
	 */

	static SessionConfiguration *create(const char *workspace, const char *project,
						    const char *execution_mode);

	/**
	 * @brief Tells whether a session stored under this configuration may resume under another.
	 *
	 * Provider and model are informational and intentionally resume-compatible.
	 *
	 * @param current  The configuration of the resuming process.
	 * @return true when workspace, project, execution mode and both versions match.
	 */

	bool compatible_with(const SessionConfiguration *current) const;

	/**
	 * @brief The configuration as a dict of its seven fields.
	 *
	 * @return The dict.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Reads a configuration back from its dict.
	 *
	 * @param raw  A dict as SessionConfiguration::to_val() makes it.
	 * @return The configuration; NULL with a pending error.
	 * @exception TypeError when a required field is missing, a field is unknown
	 *            or raw is not a dict.
	 */

	static SessionConfiguration *from_val(const sp_val *raw);
};

/**
 * @brief A model or tool operation that had started when the session was saved.
 */

class InFlightOperation {
public:
	const char *kind;         /**< "tool" or "model". */
	const char *operation_id;
	const char *name;
	bool mutating;

	/**
	 * @brief Creates an in-flight operation.
	 *
	 * @param kind          "tool" or "model".
	 * @param operation_id  Tool call id, or id of the model turn's event.
	 * @param name          Tool name, or "model_complete".
	 * @param mutating      Whether the operation could change the workspace.
	 * @return The operation.
	 */

	static InFlightOperation *create(const char *kind, const char *operation_id,
						  const char *name, bool mutating);

	/**
	 * @brief The operation as a dict of its four fields.
	 *
	 * @return The dict.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Reads an operation back from its dict.
	 *
	 * @param raw  A dict as InFlightOperation::to_val() makes it; "mutating" may
	 *             be missing.
	 * @return The operation; NULL with a pending error.
	 * @exception TypeError when a required field is missing, a field is unknown
	 *            or raw is not a dict.
	 */

	static InFlightOperation *from_val(const sp_val *raw);
};

/**
 * @brief One line of a session's append-only log.
 */

class SessionEvent {
public:
	enum session_event_type event_type;
	const char *session_id;
	const char *task_id;
	int64_t sequence;       /**< Positive and increasing within a session. */
	sp_val *payload;        /**< A dict, redacted and JSON-compatible. */
	const char *event_id;
	const char *timestamp;  /**< UTC, ISO 8601 with milliseconds. */
	int64_t schema_version;

	/**
	 * @brief The string value of a session event type, e.g. "session_started".
	 *
	 * @param type  The event type.
	 * @return The value written in the event log; NULL for a value out of range.
	 */

	static const char *type_str(enum session_event_type type);

	/**
	 * @brief Finds the session event type that has this string value.
	 *
	 * @param value  A value such as "task_started".
	 * @param out    Receives the event type.
	 * @return false when no event type has this value; *out is then untouched.
	 */

	static bool type_parse(const char *value, enum session_event_type *out);

	/**
	 * @brief Creates an event stamped with a new id and the current time.
	 *
	 * The payload is copied with its credentials redacted.
	 *
	 * @param event_type  What the event records.
	 * @param session_id  Session the event belongs to.
	 * @param task_id     Task the event belongs to.
	 * @param sequence    Position in the session's log, at least 1.
	 * @param payload     A dict, or NULL for an empty one.
	 * @return The event; NULL with a pending error.
	 * @exception SessionError for an invalid id, sequence or event type, or a
	 *            payload that is not JSON-compatible.
	 */

	static SessionEvent *create(enum session_event_type event_type,
					    const char *session_id, const char *task_id,
					    int64_t sequence, const sp_val *payload);

	/**
	 * @brief The event as the dict written in the log.
	 *
	 * @return The dict; NULL with a pending error.
	 * @exception SessionError when the payload is not JSON-compatible.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Reads an event back from a log line.
	 *
	 * @param raw  The parsed line.
	 * @return The event; NULL with a pending error.
	 * @exception SessionError when raw is not a dict of the supported schema or
	 *            a field is missing or invalid.
	 */

	static SessionEvent *from_val(const sp_val *raw);
};

/**
 * @brief Everything needed to continue a task where it stopped.
 */

class SessionSnapshot {
public:
	const char *session_id;
	const char *task_id;
	int64_t sequence;
	SessionConfiguration *configuration;
	WorkingState *working_state;
	Vec *conversation;     /**< ConversationMessage *. */
	Vec *context_items;    /**< ContextItem *. */
	CompactionArtifact *compaction_artifact; /**< May be NULL. */
	Strv *result_references;
	InFlightOperation *in_flight;           /**< May be NULL. */
	Strv *tool_log;
	sp_val *trajectory;              /**< A list of dicts. */
	sp_val *progress_state;          /**< A dict. */
	const char *checkpoint_id;       /**< May be NULL. */
	const char *checkpoint_status;   /**< May be NULL. */
	Strv *checkpoint_paths;
	sp_val *exploration_reports;     /**< A list of dicts. */
	sp_val *review_results;          /**< A list of dicts. */
	sp_val *budget_state;            /**< A dict. */
	sp_val *delegation_results;      /**< A list of dicts. */
	sp_val *tool_exposure;           /**< A dict. */
	int64_t schema_version;
	sp_val *standard_binding;        /**< A dict, or NULL when no standard is bound. */
	Strv *standard_source_ids_used;
	const char *standard_retrieval_cache_fingerprint; /**< May be NULL. */

	/**
	 * @brief Creates a snapshot whose other fields are empty.
	 *
	 * The collections are empty, never NULL; the caller fills in what it has.
	 *
	 * @param session_id     Session the snapshot belongs to.
	 * @param task_id        Task the snapshot belongs to.
	 * @param sequence       Sequence of the last event the snapshot reflects.
	 * @param configuration  What the session runs under.
	 * @param working_state  The task's working state; must be this task's.
	 * @param conversation   The conversation so far (ConversationMessage *).
	 * @return The snapshot; NULL with a pending error.
	 * @exception SessionError for an invalid id or a working state of another task.
	 */

	static SessionSnapshot *create(const char *session_id, const char *task_id,
					       int64_t sequence,
					       SessionConfiguration *configuration,
					       WorkingState *working_state,
					       Vec *conversation);

	/**
	 * @brief The snapshot as the dict written in snapshot.json.
	 *
	 * Context items of the working-state layer are left out: the working state
	 * is stored once. Credentials are redacted.
	 *
	 * @return The dict; NULL with a pending error.
	 * @exception SessionError for a conversation block of an unknown type or a
	 *            value that is not JSON-compatible.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Reads a snapshot back, re-validating every field.
	 *
	 * A stale or malformed compaction artifact is expendable and dropped; any
	 * other damage refuses the snapshot.
	 *
	 * @param raw  The parsed snapshot.json.
	 * @return The snapshot; NULL with a pending error.
	 * @exception SessionError when raw is not a dict of the supported schema or
	 *            a field is missing or malformed.
	 */

	static SessionSnapshot *from_val(const sp_val *raw);
};

/**
 * @brief Anything that can keep a session's events and snapshot.
 *
 * Each function returns its sentinel (-1 or NULL) with a pending error on
 * failure.
 */

class SessionStore {
public:
	int (*append)(void *self, const SessionEvent *event);

	/** Returns the events (SessionEvent *) after a sequence. */

	Vec *(*events)(void *self, const char *session_id, int64_t after_sequence);
	int (*save_snapshot)(void *self, const SessionSnapshot *snapshot);
	SessionSnapshot *(*load_snapshot)(void *self, const char *session_id);
	void *self; /**< The store object, passed back to the functions. */

	/**
	 * @brief Returns a new opaque session identifier.
	 *
	 * @return "session_" followed by 32 hexadecimal digits.
	 */

	static char *new_session_id();

	/**
	 * @brief Appends one event to a store.
	 *
	 * @param event  The event.
	 * @return 0, or -1 with the store's pending error.
	 */

	int get_append(const SessionEvent *event);

	/**
	 * @brief Reads a session's events from a store.
	 *
	 * @param session_id      Session to read.
	 * @param after_sequence  Only events with a greater sequence; 0 for all.
	 * @return The events (SessionEvent *); NULL with the store's pending error.
	 */

	Vec *get_events(const char *session_id, int64_t after_sequence);

	/**
	 * @brief Saves a snapshot in a store.
	 *
	 * @param snapshot  The snapshot.
	 * @return 0, or -1 with the store's pending error.
	 */

	int get_save_snapshot(const SessionSnapshot *snapshot);

	/**
	 * @brief Loads a session's snapshot from a store.
	 *
	 * @param session_id  Session to load.
	 * @return The snapshot; NULL with the store's pending error.
	 */

	SessionSnapshot *get_load_snapshot(const char *session_id);

	/**
	 * @brief Restores a snapshot and replays the durable reducer events after it.
	 *
	 * An unmatched tool start becomes a cancelled grounded action and a
	 * synthetic error result; it is deliberately never re-executed. Tool calls
	 * left without a result by a crash are cancelled the same way. The resume is
	 * appended to the log and the restored snapshot is saved.
	 *
	 * When a standard is bound and a standard store is given, the bound source
	 * must still be the one the store holds; an index that changed underneath
	 * is recorded and invalidates the cached retrieval.
	 *
	 * @param session_id      Session to restore.
	 * @param current         Configuration of the resuming process.
	 * @param standard_store  The normative-standard store, or NULL to skip the
	 *                        check of the bound standard.
	 * @param handle          Receives the handle of the resumed session.
	 * @param snapshot        Receives the restored snapshot.
	 * @return 0, or -1 with a pending error.
	 * @exception SessionCompatibilityError when the configuration differs or the
	 *            bound standard is unavailable or has changed.
	 * @exception SessionError when the snapshot or the log cannot be read, or
	 *            the resume cannot be recorded.
	 */

	int restore_session(const char *session_id, SessionConfiguration *current,
			    StandardStore *standard_store, SessionHandle **handle,
			    SessionSnapshot **snapshot);
};

/**
 * @brief One private directory per opaque session: events JSONL and an atomic JSON snapshot.
 */

class FileSessionStore {
public:
	SessionStore base;     /**< The store interface of this object. */
	const char *root;
	pthread_mutex_t lock;          /**< Recursive; serializes appends and saves. */
	Map *last_sequence;  /**< Private: last sequence per session
					*   (int values held in sp_val *). */

	/**
	 * @brief Opens a store, creating its directory (mode 0700) when missing.
	 *
	 * @param root  Directory of the store.
	 * @return The store; NULL with a pending error.
	 * @exception OSError when the directory cannot be created.
	 */

	static FileSessionStore *create(const char *root);

	/**
	 * @brief Appends one event, repairing a crash-torn tail first.
	 *
	 * The line is flushed to disk before the call returns, and the log is kept
	 * private (mode 0600).
	 *
	 * @param self   The store.
	 * @param event  The event; its sequence must exceed the session's last one.
	 * @return 0, or -1 with a pending error.
	 * @exception SessionError for an invalid session id, a sequence that does
	 *            not increase, or a log that cannot be trusted.
	 * @exception OSError when the log cannot be written.
	 */

	static int append(FileSessionStore *self, const SessionEvent *event);

	/**
	 * @brief Reads the log, tolerating only a torn final line.
	 *
	 * @param session_id      Session to read.
	 * @param after_sequence  Only events with a greater sequence; 0 for all.
	 * @return The events (SessionEvent *), empty when there is no log;
	 *         NULL with a pending error.
	 * @exception SessionError for an invalid session id, a malformed line that
	 *            is not the torn last one, an event of another session, or a
	 *            sequence that does not increase.
	 */

	Vec *events(const char *session_id, int64_t after_sequence);

	/**
	 * @brief Replaces the snapshot atomically; a resume never reads a partial one.
	 *
	 * @param self      The store.
	 * @param snapshot  The snapshot.
	 * @return 0, or -1 with a pending error.
	 * @exception SessionError for an invalid session id or a snapshot that
	 *            cannot be serialized.
	 * @exception OSError when the file cannot be written.
	 */

	static int save_snapshot(FileSessionStore *self,
				 const SessionSnapshot *snapshot);

	/**
	 * @brief Loads and validates a session's snapshot.
	 *
	 * @param session_id  Session to load.
	 * @return The snapshot; NULL with a pending error.
	 * @exception SessionError when the snapshot is missing, malformed or of
	 *            another session.
	 */

	SessionSnapshot *load_snapshot(const char *session_id);
};

/**
 * @brief A live session: where it is stored and how far its log has got.
 */

class SessionHandle {
public:
	SessionStore *store;
	const char *session_id;
	SessionConfiguration *configuration;
	int64_t sequence; /**< Sequence of the last appended event; 0 before the first. */

	/**
	 * @brief Creates a handle.
	 *
	 * @param store          Where the session is kept.
	 * @param session_id     The session's identifier.
	 * @param configuration  What the session runs under.
	 * @param sequence       Sequence of the last event already in the log; 0 for
	 *                       a new session.
	 * @return The handle.
	 */

	static SessionHandle *create(SessionStore *store, const char *session_id,
					     SessionConfiguration *configuration,
					     int64_t sequence);

	/**
	 * @brief Appends the session's next event.
	 *
	 * The sequence advances only when the store accepted the event.
	 *
	 * @param event_type  What the event records.
	 * @param task_id     Task the event belongs to.
	 * @param payload     A dict, or NULL for an empty one.
	 * @return The appended event; NULL with a pending error.
	 * @exception SessionError for an invalid event, or when the store fails
	 *            ("could not append session event: ...").
	 */

	SessionEvent *append(enum session_event_type event_type, const char *task_id,
				     const sp_val *payload);

	/**
	 * @brief Saves a snapshot of the session at its current sequence.
	 *
	 * @param snapshot  The snapshot; its session and sequence must be the handle's.
	 * @return 0, or -1 with a pending error.
	 * @exception SessionError for a snapshot that does not match the handle, or
	 *            when the store fails ("could not save session snapshot: ...").
	 */

	int save(const SessionSnapshot *snapshot);

	/**
	 * @brief Refuses a stored configuration the session cannot resume under.
	 *
	 * @param stored  The configuration found in the store.
	 * @return 0, or -1 with a pending error.
	 * @exception SessionCompatibilityError when workspace, project or runtime
	 *            configuration differ.
	 */

	int assert_compatible(const SessionConfiguration *stored) const;
};

#endif
