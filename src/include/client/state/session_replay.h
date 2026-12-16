/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Record what the model said once, and hand it back for free ever after.
 *
 * Most of what breaks in a long turn is not the model but the harness
 * around it, and all of that is deterministic. So the model's side of a
 * session is recorded once and replayed afterwards. The harness runs for
 * real: real tools, real files, real gates, real guards. Only the provider
 * is a recording.
 *
 *   SPEAR_RECORD_TURNS=/path/run.jsonl   spear-chat ...   # once, live
 *   SPEAR_REPLAY_TURNS=/path/run.jsonl   spear-chat ...   # as often as needed
 *
 * Replay answers "what does the harness do with this transcript", not "what
 * would the model do now": it is a fast filter in front of the slow test,
 * never a replacement for it. When the harness inserts rounds the recording
 * does not have, the recording runs out; that is reported as an ordinary end
 * of turn carrying a marker, not as an error.
 */

#ifndef STATE_SESSION_REPLAY_H
#define STATE_SESSION_REPLAY_H

#include <pthread.h>

#include <client/models/model_backend.h>
#include <common/sp.h>

class ModelBackend;
class ModelTurn;
class RawTurn;
class RecordingBackend;
class ReplayBackend;
class ResultComparison;
class ThinkingPolicy;
class ToolRecord;

/** @brief Environment variable naming the file a live session is recorded to. */

#define SESSION_REPLAY_RECORD_ENV "SPEAR_RECORD_TURNS"

/** @brief Environment variable naming the recording to replay. */

#define SESSION_REPLAY_REPLAY_ENV "SPEAR_REPLAY_TURNS"

/**
 * @brief Environment variable restating the conditions of an older coding recording.
 *
 * Its value is a JSON object with the same field names as the header: one
 * vocabulary, no implied value.
 */

#define SESSION_REPLAY_REPLAY_CONDITIONS_ENV "SPEAR_REPLAY_CONDITIONS"

/** @brief Header field: the context window the session planned against. */

#define SESSION_REPLAY_CONTEXT_WINDOW_FIELD "context_window"

/** @brief Header field: the per-response token cap. */

#define SESSION_REPLAY_RESPONSE_CAP_FIELD "response_cap"

/** @brief Header field: the thinking profile. */

#define SESSION_REPLAY_THINKING_PROFILE_FIELD "thinking_profile"

/** @brief Header field: the reasoning budget of the bounded profile. */

#define SESSION_REPLAY_THINKING_BUDGET_FIELD "thinking_budget"

/**
 * @brief The recording's conditions are missing, invalid or incomplete (a ValueError).
 *
 * Refuses the replay rather than falling back: a replay under a guessed
 * window answers a different question than the one that was recorded.
 */

SP_EXC_DECLARE(ReplayConditionsError);

/**
 * @brief Environment variable handing the process the result verification key.
 *
 * The key lives in the process only: it is never written into a recording,
 * a trace or a report.
 */

#define SESSION_REPLAY_RESULT_KEY_ENV "SPEAR_REPLAY_RESULT_KEY"

/** @brief Field of a recorded expectation that holds its content fingerprint. */

#define SESSION_REPLAY_CONTENT_FIELD "content_ref"

/** @brief Characters of a content fingerprint one expectation holds. */

#define SESSION_REPLAY_CONTENT_CHARS 64

/** @brief Characters of one divergence's detail a report keeps. */

#define SESSION_REPLAY_DIVERGENCE_DETAIL_CHARS 240

/**
 * @brief One bounded fingerprint of a result.
 *
 * The fingerprint is a keyed digest (HMAC-SHA-256), so it cannot confirm a
 * guess about the content offline; without a key there is no reference at
 * all.
 *
 * @param text  The result text; NULL reads as "".
 * @param key   The operator's verification key; NULL or "" for none.
 * @return The fingerprint, or NULL without a key.
 */

char *session_replay_result_content(const char *text, const char *key);

/**
 * @brief Appends one tool result as an expectation a replay can check against.
 *
 * No result text and no argument ever enters the line: what is kept is the
 * call id, the tool name, the structured verdict (ok, refused, exit code)
 * and, with a key, the content fingerprint.
 *
 * @param path  The recording.
 * @param item  What the call produced.
 * @param key   The operator's verification key; NULL for none.
 * @param lock  Held while the line is written; NULL to write without one.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the recording cannot be written.
 */

int session_replay_record_tool_result_line(const char *path, const ToolRecord *item,
					   const char *key, pthread_mutex_t *lock);

/**
 * @brief One replay's tool results, checked against its recording.
 *
 * Structure (position, call id, tool name, verdict) answers from the
 * recording alone. Content answers only with a verification key and a
 * recorded fingerprint; without them the answer is an explicit
 * unavailability, never counted as a match. Divergences are collected, not
 * raised.
 */

class ResultComparison {
public:
	sp_val *expected;         /**< A list of the recorded expectations (dicts). */
	const char *key;          /**< The verification key, or NULL. */
	sp_val *divergences;      /**< A list of evidence dicts, first one first. */
	sp_val *notices;          /**< A list of unavailability evidence dicts. */
	int64_t checked;          /**< Results compared so far. */
	int64_t content_compared; /**< Results whose content matched its fingerprint. */

	/**
	 * @brief Creates a comparison against a recording's expectations.
	 *
	 * @param expected_results  A list of expectation dicts, copied; NULL for none.
	 * @param key               The verification key, or NULL.
	 * @return The comparison.
	 */

	static ResultComparison *create(const sp_val *expected_results, const char *key);

	/**
	 * @brief Tells whether the content pass could run: a key, and a fingerprint.
	 *
	 * @return true when there is a key and at least one expectation has a fingerprint.
	 */

	bool content_checkable() const;

	/**
	 * @brief Compares one arrived result against the expectation at its position.
	 *
	 * @param item  What the call produced.
	 * @return The first structured evidence produced, a divergence or an
	 *         unavailability, as a dict with "category", "position", "call_id",
	 *         "name" and "detail"; NULL when the result agrees or the
	 *         unavailability was already reported.
	 */

	sp_val *check(const ToolRecord *item);

	/**
	 * @brief What the comparison has to say once the replay is over.
	 *
	 * "agreement" is true only when every expectation was met, content included,
	 * and nothing diverged or remained unavailable.
	 *
	 * @return A dict with "checked", "expected", "divergences",
	 *         "first_divergence", "content_checked", "content_unavailable" and
	 *         "agreement".
	 */

	sp_val *report() const;
};

/**
 * @brief Reads the conditions restated in SPEAR_REPLAY_CONDITIONS.
 *
 * This is the only way an older coding recording may run. Partial or invalid
 * values are refused: there is no implied value.
 *
 * @param environment  Variables to read (values are `const char *`); NULL for
 *                     the process environment.
 * @return The validated conditions as a dict, or NULL when the variable is
 *         unset or blank; test sp_err() to tell a failure from none.
 * @exception ReplayConditionsError when the value is not a JSON object, or
 *            states unknown, missing or invalid fields.
 */

sp_val *session_replay_conditions_from_env(const Map *environment);

/**
 * @brief What a replayed turn says once the recording is spent.
 *
 * Plain text with no tool call: the harness must end the turn, not loop on it.
 */

#define SESSION_REPLAY_EXHAUSTED_TEXT                                        \
	"[replay] the recording ends here; this turn asked for more "        \
	"rounds than the recorded session had"

/**
 * @brief A real backend that also writes down every turn it produces.
 *
 * Appended per turn rather than written at the end: a session that is
 * interrupted still leaves everything it got up to that point.
 */

class RecordingBackend : public ModelBackend {
public:
	ModelBackend *inner;   /**< The live backend. */
	const char *path;              /**< The recording. */
	sp_val *expected;              /**< A list; kept empty. */
	sp_val *divergences;           /**< A list; kept empty. */
	const char *result_key;        /**< The verification key read at open, or NULL. */
	pthread_mutex_t lock;          /**< Serializes the writes to the recording. */
	int64_t result_index;          /**< Private. */

	/**
	 * @brief Opens a recording in front of a live backend and writes its header.
	 *
	 * The header states the model and, when they are all known, the conditions
	 * the session runs under. The directory is created when missing and an
	 * existing file is replaced.
	 *
	 * @param inner  The live backend.
	 * @param path   The recording to write.
	 * @return The recording backend; NULL with a pending error.
	 * @exception OSError when the file cannot be created.
	 */

	static RecordingBackend *create(ModelBackend *inner, const char *path);

	/**
	 * @brief The recording backend behind a model backend, if it is one.
	 *
	 * @param backend  Any model backend, NULL included.
	 * @return The recording backend, or NULL when backend is something else.
	 */

	static RecordingBackend *cast(ModelBackend *backend);

	/**
	 * @brief Asks the live backend for the name of its model.
	 *
	 * @return The name, possibly NULL; a failure of the live backend stays pending.
	 */

	const char *discover_model_name() override;

	/**
	 * @brief Runs one raw completion on the live backend and records it.
	 *
	 * @param self          The recording backend.
	 * @param messages      The caller's own message history (a list of dicts).
	 * @param tools         The tool definitions (a list of dicts).
	 * @param max_tokens    Token cap of the call.
	 * @param on_token      Called as tokens arrive; may be NULL.
	 * @param on_token_ctx  Passed to on_token.
	 * @param stop          Polled while streaming, true closes the stream; may be NULL.
	 * @param stop_ctx      Passed to stop.
	 * @return The turn as the wire returned it; NULL with a pending error.
	 * @exception OSError when the recording cannot be written; the live
	 *            backend's own errors are propagated.
	 */

	RawTurn *complete_messages(const sp_val *messages, const sp_val *tools, int64_t max_tokens, void (*on_token)(void *ctx), void *on_token_ctx, bool (*stop)(void *ctx), void *stop_ctx) override;

	/**
	 * @brief Keeps what one core call produced, beside the turn that asked it.
	 *
	 * An unwritable file does not cost the session: the failure is dropped.
	 *
	 * @param self  The recording backend.
	 * @param item  What the call produced.
	 */

	static void record_tool_result(RecordingBackend *self,
				       const ToolRecord *item);

	/**
	 * @brief The live backend's reply budget.
	 *
	 * @return An int, or NULL when the live backend states none.
	 */

	sp_val *max_tokens() const;

	/**
	 * @brief Tells whether the live backend's streams can be cancelled.
	 *
	 * @return The live backend's answer; false when it states none.
	 */

	bool streams_cancellably() const;

	/**
	 * @brief The live backend's description of its thinking profile.
	 *
	 * @return The label, or NULL when the live backend states none.
	 */

	const char *thinking_label() const;

	/**
	 * @brief Runs one completion on the live backend and records it.
	 *
	 * A recording that cannot be written does not cost the session: the failure
	 * is dropped.
	 *
	 * @param self          The recording backend.
	 * @param system        The system prompt.
	 * @param conversation  The conversation (ConversationMessage *).
	 * @param tools         The tools offered (ToolDefinition *).
	 * @param use_tools     Whether the model may call tools.
	 * @param on_token      Called as tokens arrive; may be NULL.
	 * @param on_token_ctx  Passed to on_token.
	 * @return The turn; NULL with the live backend's pending error.
	 */

	ModelTurn *complete(const char *system, const Vec *conversation, const Vec *tools, bool use_tools, void (*on_token)(void *ctx), void *on_token_ctx) override;

	/**
	 * @brief Completes the header with the window the process settled on.
	 *
	 * The backend exists before the window is resolved. While the file holds
	 * nothing but the header, the header is rewritten with the full condition
	 * set; once turns are recorded the file is append-only evidence and the
	 * header is kept as it is. Failures are dropped.
	 *
	 * @param self    The recording backend.
	 * @param window  The resolved context window; ignored unless positive.
	 */

	static void note_context_window(RecordingBackend *self, int64_t window);

	/**
	 * @brief The attributes a recording backend answers.
	 *
	 * @param name  "max_tokens", "streams_cancellably", "thinking_label" or "path".
	 * @return The value, or NULL for any other name.
	 */

	sp_val *attr(const char *name) override;

	/**
	 * @brief Names the implementation.
	 *
	 * @return "recording_backend".
	 */

	const char *kind() const override;
};

/**
 * @brief The recorded turns, in order, at no cost.
 *
 * Whether the harness allows tools in a round is not consulted: the
 * recording holds what the model actually did.
 */

class ReplayBackend : public ModelBackend {
public:
	const char *path;
	const char *model;          /**< From the header; "" when it states none. */
	sp_val *conditions;         /**< A dict of the four condition fields; empty
				     *   when the recording states none. */
	Vec *turns;       /**< ModelTurn *. */
	int64_t index;              /**< Next turn to hand back. */
	sp_val *calls;              /**< A list of {"use_tools", "messages"}, one a call. */
	Vec *raw_turns;   /**< RawTurn *; a sequence of its own. */
	int64_t raw_index;          /**< Next raw turn to hand back. */
	sp_val *expected_results;   /**< A list of the recorded expectations (dicts). */
	const char *result_key;     /**< The verification key read at open, or NULL. */
	ResultComparison *comparison;
	pthread_mutex_t lock;

	/**
	 * @brief Opens a recording and validates its conditions.
	 *
	 * Restated conditions fill in a recording that states none; they may repeat
	 * the recording's own, never replace them.
	 *
	 * @param path        The recording.
	 * @param conditions  Restated conditions as a dict, or NULL.
	 * @return The replay backend; NULL with a pending error.
	 * @exception OSError when the recording cannot be read.
	 * @exception JSONDecodeError for a line that is not JSON.
	 * @exception KeyError for a recorded tool call without id or name.
	 * @exception ReplayConditionsError when the conditions are incomplete,
	 *            invalid, unknown, or contradict the recording's own.
	 */

	static ReplayBackend *create(const char *path, const sp_val *conditions);

	/**
	 * @brief The replay backend behind a model backend, if it is one.
	 *
	 * @param backend  Any model backend, NULL included.
	 * @return The replay backend, or NULL when backend is something else.
	 */

	static ReplayBackend *cast(ModelBackend *backend);

	/**
	 * @brief The context window the recording was made with.
	 *
	 * @return An int, or NULL when the recording states no conditions.
	 */

	sp_val *context_window() const;

	/**
	 * @brief The per-response cap the recording was made with.
	 *
	 * @return An int, or NULL when the recording states no conditions.
	 */

	sp_val *response_cap() const;

	/**
	 * @brief The recording's thinking profile and budget as a thinking policy.
	 *
	 * @return The policy, or NULL when the recording states no conditions.
	 */

	ThinkingPolicy *thinking() const;

	/**
	 * @brief The description of the recording's thinking policy.
	 *
	 * @return The label, or NULL when the recording states no conditions.
	 */

	const char *thinking_label() const;

	/**
	 * @brief Sets the runtime's planning window from the recording.
	 *
	 * The planning window, its stated source and SPEAR_CTX are set from the
	 * recorded context window. The per-call cap is not applied here: the core
	 * reads it off this backend, so the process-wide default is left alone.
	 *
	 * @return false when the recording states no conditions, and nothing is changed.
	 */

	bool apply_runtime_conditions();

	/**
	 * @brief The model the recording was made with.
	 *
	 * @return The recorded name, or "replay" when the header states none.
	 */

	const char *discover_model_name() override;

	/**
	 * @brief The result divergences seen so far, first one first.
	 *
	 * @return The comparison's list of evidence dicts.
	 */

	sp_val *divergences() const;

	/**
	 * @brief What the result comparison has to say, once the replay is over.
	 *
	 * @return The report of ResultComparison::report().
	 */

	sp_val *result_report() const;

	/**
	 * @brief Tells whether every recorded turn was handed back.
	 *
	 * @return true once the turns are spent.
	 */

	bool exhausted() const;

	/**
	 * @brief Tells whether every recorded raw turn was handed back.
	 *
	 * @return true once the raw turns are spent.
	 */

	bool raw_exhausted() const;

	/**
	 * @brief Hands back the next recorded turn.
	 *
	 * Once the recording is spent the turn is SESSION_REPLAY_EXHAUSTED_TEXT with
	 * no tool call, ending the turn.
	 *
	 * @param system        Ignored.
	 * @param conversation  The conversation (ConversationMessage *); only counted.
	 * @param tools         Ignored.
	 * @param use_tools     Noted, not consulted.
	 * @param on_token      Called once when the turn has text; may be NULL.
	 * @param on_token_ctx  Passed to on_token.
	 * @return The turn.
	 */

	ModelTurn *complete(const char *system, const Vec *conversation,
				    const Vec *tools, bool use_tools,
				    void (*on_token)(void *ctx), void *on_token_ctx) override;

	/**
	 * @brief Hands back the next recorded raw turn.
	 *
	 * Once the raw turns are spent the turn is SESSION_REPLAY_EXHAUSTED_TEXT
	 * with the finish reason "end_turn".
	 *
	 * @param messages      Ignored.
	 * @param tools         Ignored.
	 * @param max_tokens    Ignored.
	 * @param on_token      Called once when the turn has text; may be NULL.
	 * @param on_token_ctx  Passed to on_token.
	 * @param stop          Ignored.
	 * @param stop_ctx      Ignored.
	 * @return The turn.
	 */

	RawTurn *complete_messages(const sp_val *messages, const sp_val *tools,
					   int64_t max_tokens, void (*on_token)(void *ctx),
					   void *on_token_ctx, bool (*stop)(void *ctx),
					   void *stop_ctx) override;

	/**
	 * @brief The attributes a replay backend answers.
	 *
	 * @param name  The attribute name.
	 * @return The value, or NULL for a name the replay backend does not have.
	 */

	sp_val *attr(const char *name) override;

	/**
	 * @brief Names the implementation.
	 *
	 * @return "replay_backend".
	 */

	const char *kind() const override;
};

/**
 * @brief Refuses a coding replay whose recording states no conditions.
 *
 * The error names the fix: restating the conditions, or replaying the
 * recording as a non-coding session. There is no implied fallback window.
 *
 * @param backend  The replay backend that was opened.
 * @return Always -1, with the error pending.
 * @exception ReplayConditionsError always.
 */

int session_replay_refuse_without_conditions(const ReplayBackend *backend);

/**
 * @brief The backend this process should actually use, per the environment.
 *
 * Replay wins over record: asked for both, the intent is to replay. A coding
 * replay whose recording states no conditions is refused here, before any
 * provider is touched; the conditions may be restated in the environment,
 * which never rewrites the recording.
 *
 * @param backend  The live backend; may be NULL when a replay is expected.
 * @param coding   The session runs the agent core.
 * @return A replay backend's or a recording backend's model backend, else
 *         backend itself; test sp_err() when it is NULL.
 * @exception ReplayConditionsError when the replay's conditions are refused.
 * @exception OSError, JSONDecodeError when a recording cannot be opened.
 */

ModelBackend *session_replay_wrap(ModelBackend *backend, bool coding);

#endif
