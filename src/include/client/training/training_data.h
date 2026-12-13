/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Canonical, provider-neutral training trajectory capture.
 *
 * The records declared here are evidence for later dataset construction.
 * They are deliberately not trainer-specific examples and never contain
 * private provider reasoning or wire payloads.
 */

#ifndef TRAINING_TRAINING_DATA_H
#define TRAINING_TRAINING_DATA_H

#include <common/sp.h>

struct model_turn;
struct tool_result_envelope;
struct training_store;
struct working_state;

/**
 * @brief Schema version every stored episode and draft carries.
 */

#define TRAINING_DATA_TRAINING_SCHEMA_VERSION 1

/**
 * @brief Version of the eligibility policy, the VERSION of training_eligibility_policy.
 */

#define TRAINING_ELIGIBILITY_POLICY_VERSION 1

/**
 * @brief A training record that is malformed or of an unsupported schema.
 *
 * Derives from ValueError.
 */

SP_EXC_DECLARE(TrainingDataError);

/**
 * @brief What an episode may be used for.
 */

enum training_eligibility {
	TRAINING_ELIGIBILITY_POSITIVE_CANDIDATE, /**< "positive_candidate" */
	TRAINING_ELIGIBILITY_FAILURE_TRAJECTORY, /**< "failure_trajectory" */
	TRAINING_ELIGIBILITY_INCOMPLETE,         /**< "incomplete" */
	TRAINING_ELIGIBILITY_EXCLUDED,           /**< "excluded" */
};

/**
 * @brief Gives the stored text of an eligibility.
 *
 * @param value  The eligibility.
 * @return Its text, as written in episodes and manifests.
 */

const char *training_eligibility_str(enum training_eligibility value);

/**
 * @brief Where the content of a turn came from.
 */

enum training_provenance {
	TRAINING_PROVENANCE_LOCAL_USER,        /**< "local_user" */
	TRAINING_PROVENANCE_LOCAL_WORKSPACE,   /**< "local_workspace" */
	TRAINING_PROVENANCE_DURABLE_MEMORY,    /**< "durable_memory" */
	TRAINING_PROVENANCE_GENERATED,         /**< "generated" */
	TRAINING_PROVENANCE_EXTERNAL_WEB,      /**< "external_web" */
	TRAINING_PROVENANCE_TOOL_OUTPUT,       /**< "tool_output" */
	TRAINING_PROVENANCE_LICENSED_STANDARD, /**< "licensed_standard" */
};

/**
 * @brief Gives the stored text of a provenance class.
 *
 * @param value  The provenance class.
 * @return Its text, as written in a turn's provenance list.
 */

const char *training_provenance_str(enum training_provenance value);

/**
 * @brief One tool call a turn made, and what was observed of it.
 */

struct training_tool_call {
	const char *tool_call_id;
	const char *name;
	sp_val *arguments;            /**< Dict of the call's arguments. */
	const char *action_id;        /**< NULL until a result was recorded. */
	const char *status;           /**< Observed status text; NULL when none. */
	const char *model_content;    /**< Result as the model saw it; NULL when none. */
	const char *result_reference; /**< NULL when none. */
	const char *provenance;       /**< A training_provenance text, "tool_output" by default. */
};

/**
 * @brief Allocates a tool call with the default field values.
 *
 * @return The call: every text NULL but provenance, arguments an empty dict.
 */

struct training_tool_call *training_tool_call_new(void);

/**
 * @brief Gives a tool call as a dict, field by field.
 *
 * @param self  The call.
 * @return A fresh dict with one key per field.
 */

sp_val *training_tool_call_to_val(const struct training_tool_call *self);

/**
 * @brief Builds a tool call from its dict form.
 *
 * @param raw  Dict with the fields of a call; the optional ones may be absent.
 * @return The call; NULL with a pending error.
 * @exception TypeError when raw is not a dict, omits tool_call_id, name or
 *            arguments, or holds a key that is not a field.
 */

struct training_tool_call *training_tool_call_from_val(const sp_val *raw);

/**
 * @brief One model emission, with the context exactly as the model saw it.
 */

struct training_turn {
	const char *turn_id;
	const char *episode_id;
	const char *task_id;
	const char *session_id;              /**< NULL when the task has no session. */
	int64_t turn_index;
	const char *role;
	const char *purpose;
	bool primary_candidate;              /**< The main agent's own turn. */
	const char *system;
	sp_val *messages;                    /**< List of {"role", "content": [blocks]}. */
	const char *tool_view_hash;          /**< Key into the episode's tool_views. */
	struct sp_strv *tool_names;
	bool tools_enabled;
	const char *assistant_output;        /**< "" by default. */
	const char *stop_reason;             /**< NULL until the turn completed. */
	struct sp_vec *tool_calls;           /**< struct training_tool_call * */
	struct sp_strv *labels;
	struct sp_strv *recovers_turn_ids;
	int64_t mutation_generation_before;
	int64_t mutation_generation_after;
	sp_val *verification_generation;     /**< Int, or NULL when nothing was verified. */
	const char *model_action_id;         /**< NULL when none. */
	sp_val *usage;                       /**< Dict of token counts; NULL when unknown. */
	const char *error;                   /**< NULL unless the model call failed. */
	struct sp_strv *provenance;          /**< training_provenance texts. */
	struct sp_strv *memory_provenance_ids;
};

/**
 * @brief Allocates a turn with the default field values.
 *
 * @return The turn: empty lists, zero generations, "" output, NULL optionals.
 */

struct training_turn *training_turn_new(void);

/**
 * @brief Gives a turn as a dict, field by field, tool calls included.
 *
 * @param self  The turn.
 * @return A fresh, deep dict with one key per field.
 */

sp_val *training_turn_to_val(const struct training_turn *self);

/**
 * @brief Builds a turn from its dict form.
 *
 * Keys that are not fields are dropped, so a turn written by a newer harness
 * stays readable.
 *
 * @param raw  Dict with the fields of a turn; defaulted ones may be absent.
 * @return The turn; NULL with a pending error.
 * @exception AttributeError when raw is not a dict.
 * @exception TypeError when a required field is absent or a tool call is malformed.
 */

struct training_turn *training_turn_from_val(const sp_val *raw);

/**
 * @brief One finalized task: its turns, the tools they saw and how it ended.
 */

struct training_episode {
	int64_t schema_version;
	const char *episode_id;
	const char *task_id;
	const char *session_id;   /**< NULL when the task has no session. */
	const char *timestamp;
	sp_val *provenance;       /**< Dict. */
	sp_val *task;             /**< Dict. */
	struct sp_vec *turns;     /**< struct training_turn * */
	sp_val *tool_views;       /**< Dict: tool view hash -> schema snapshot. */
	sp_val *execution;        /**< Dict. */
	sp_val *outcome;          /**< Dict. */
	sp_val *training_metadata; /**< Dict. */
};

/**
 * @brief Allocates an empty episode.
 *
 * @return The episode: no turns, empty dicts, NULL texts.
 */

struct training_episode *training_episode_new(void);

/**
 * @brief Gives an episode as a dict, the form that is stored.
 *
 * @param self  The episode.
 * @return A fresh, deep dict with one key per field.
 */

sp_val *training_episode_to_val(const struct training_episode *self);

/**
 * @brief Builds an episode from its stored dict form.
 *
 * Unknown turn keys are dropped rather than refused: an episode written by a
 * newer harness stays readable as long as its schema version matches.
 *
 * @param raw  The stored dict.
 * @return The episode; NULL with a pending error.
 * @exception TrainingDataError when raw is not a dict, its schema version is
 *            not supported, a required key is absent or a value is malformed.
 * @exception AttributeError when an item of "turns" is not a dict.
 */

struct training_episode *training_episode_from_val(const sp_val *raw);

/**
 * @brief Best-effort export hygiene; never a runtime security authority.
 */

struct training_redaction_policy {
	struct sp_strv *sensitive_values; /**< Literal secrets, longest first. */
};

/**
 * @brief Creates a redaction policy over literal secrets.
 *
 * Values under eight characters are ignored: they match ordinary text far
 * too often. The others are kept longest first, so a secret that contains
 * another is replaced whole.
 *
 * @param sensitive_values  The literals to redact; NULL for none.
 * @return The policy.
 */

struct training_redaction_policy *training_redaction_policy_new(
	const struct sp_strv *sensitive_values);

/**
 * @brief Creates a policy from the values of credential-looking variables.
 *
 * @param environment  Dict of name -> value; NULL for the process environment.
 * @return The policy.
 */

struct training_redaction_policy *training_redaction_policy_from_environment(
	const sp_val *environment);

/**
 * @brief Walks a structure, redacting text and whole fields.
 *
 * A dict entry whose key looks like a credential is replaced whole; every
 * other string has the known secrets and the secret-shaped patterns replaced
 * by "[REDACTED:<kind>]". Numbers, booleans and None pass through.
 *
 * @param self      The policy.
 * @param value     Any value; it is not modified.
 * @param metadata  Receives {"policy_version", "redaction_count",
 *                  "categories"}; may be NULL.
 * @return The redacted copy; NULL when value is None, never an error.
 */

sp_val *training_redaction_policy_redact(const struct training_redaction_policy *self,
					 const sp_val *value, sp_val **metadata);

/**
 * @brief Decides what a finished episode may be used for.
 */

struct training_eligibility_policy {
	int64_t version; /**< TRAINING_ELIGIBILITY_POLICY_VERSION */
};

/**
 * @brief Creates the eligibility policy.
 *
 * @return The policy.
 */

struct training_eligibility_policy *training_eligibility_policy_new(void);

/**
 * @brief Classifies an episode and says every reason it is not a positive example.
 *
 * Nothing here throws data away: an episode that fails a check becomes a
 * failure trajectory, which is kept but not imitated.
 *
 * @param self                 The policy.
 * @param state                Authoritative working state of the task.
 * @param task_status          Terminal status of the task.
 * @param terminal_reason      Why the task ended.
 * @param verification_status  Completion verification status text.
 * @param checkpoint_status    Checkpoint status text; NULL when there is none.
 * @param complete             False for an episode that was never finalized.
 * @param excluded             True when policy excludes the episode outright.
 * @param reasons              Receives the reasons, empty for a positive candidate.
 * @return The eligibility.
 */

enum training_eligibility training_eligibility_policy_classify(
	struct training_eligibility_policy *self, const struct working_state *state,
	const char *task_status, const char *terminal_reason, const char *verification_status,
	const char *checkpoint_status, bool complete, bool excluded, struct sp_strv **reasons);

/**
 * @brief Finds the turn that answered: the last primary turn that called no tool.
 *
 * Not simply the last turn: a normative repair comes after it, from a prompt
 * the conversation never held.
 *
 * @param episode  The episode.
 * @return The turn, one of episode->turns; NULL when no turn answered.
 */

struct training_turn *training_data_answer_turn(const struct training_episode *episode);

/**
 * @brief Reads the HEAD commit of a workspace, so an episode records its code.
 *
 * Best-effort and quick: a workspace need not be a Git checkout, and capture
 * never waits more than a second on one.
 *
 * @param workspace  Directory inside the checkout.
 * @return The 40 to 64 hex digit commit; NULL when there is none. Never an error.
 */

const char *training_data_discover_git_commit(const char *workspace);

/**
 * @brief Optional arguments of training_recorder_new().
 */

struct training_recorder_opts {
	const char *project;          /**< NULL when unknown. */
	const char *data_origin;      /**< NULL for "NORMAL_USAGE". */
	const char *provider;         /**< NULL when unknown. */
	const char *model;            /**< NULL when unknown. */
	const sp_val *generation_config; /**< Dict; NULL for an empty one. */
	const char *harness_commit;   /**< NULL when unknown. */
	const char *conversation;     /**< NULL when unnamed. */
	struct training_redaction_policy *redaction_policy; /**< NULL: from the environment. */
	const sp_val *standard_binding; /**< Dict; NULL or empty when no standard is bound. */
};

/**
 * @brief Task-scoped observer: it projects authoritative state, it does not own it.
 */

struct training_recorder {
	struct training_store *store;
	const char *task_id;
	const char *session_id;       /**< NULL when the task has no session. */
	const char *episode_id;       /**< Opaque, derived from task and session. */
	const char *objective;
	const char *workspace;        /**< Resolved path. */
	const char *project;
	const char *data_origin;
	const char *provider;
	const char *model;
	sp_val *generation_config;    /**< Dict. */
	const char *harness_commit;
	const char *conversation;
	struct training_redaction_policy *redaction_policy;
	sp_val *standard_binding;     /**< Dict; NULL when no standard is bound. */
	struct sp_vec *turns;         /**< struct training_turn * */
	sp_val *tool_views;           /**< Dict: tool view hash -> schema snapshot. */
	sp_val *auxiliary_calls;      /**< List of dicts. */
	struct sp_map *redaction_counts; /**< Private: category -> sp_val int. */
	struct training_turn *open_turn; /**< Private: turn awaiting its completion. */
	struct sp_strv *failed_turn_ids; /**< Private: failures not yet recovered from. */
	struct training_episode *final_episode; /**< Private: set once finalized. */
};

/**
 * @brief Starts recording a task, resuming its draft when one exists.
 *
 * A draft from an interrupted run is reloaded so a resumed task keeps its
 * earlier turns; the draft is then saved again.
 *
 * @param store       Store the draft and the episode go to.
 * @param task_id     Task identifier.
 * @param session_id  Session identifier; NULL when none.
 * @param objective   What the user asked for.
 * @param workspace   Workspace directory.
 * @param opts        Optional arguments; NULL for the defaults.
 * @return The recorder; NULL with a pending error.
 * @exception TrainingDataError when the stored draft is malformed.
 * @exception TrainingStoreError when the draft cannot be read or written.
 */

struct training_recorder *training_recorder_new(struct training_store *store,
						const char *task_id, const char *session_id,
						const char *objective, const char *workspace,
						const struct training_recorder_opts *opts);

/**
 * @brief Opens a turn with what the model is about to be shown.
 *
 * @param self                   The recorder.
 * @param system                 System prompt.
 * @param conversation           struct conversation_message *, as sent.
 * @param tools                  struct tool_definition *, as offered.
 * @param role                   Agent role.
 * @param purpose                Purpose of the call.
 * @param mutation_generation    Mutation generation before the call.
 * @param memory_provenance_ids  Durable memory items in the context; NULL for none.
 * @param external_context       True when the context holds external web content.
 * @param tools_enabled          False when the call was made without tools.
 * @return 0; -1 with a pending error.
 */

int training_recorder_begin_model_turn(struct training_recorder *self, const char *system,
				       const struct sp_vec *conversation,
				       const struct sp_vec *tools, const char *role,
				       const char *purpose, int64_t mutation_generation,
				       const struct sp_strv *memory_provenance_ids,
				       bool external_context, bool tools_enabled);

/**
 * @brief Closes the open turn with the model's answer and saves the draft.
 *
 * Does nothing when no turn is open.
 *
 * @param self                 The recorder.
 * @param turn                 What the model returned.
 * @param model_action_id      Action identifier of the model call.
 * @param mutation_generation  Mutation generation after the call.
 * @return 0; -1 with a pending error.
 * @exception TrainingStoreError when the draft cannot be written.
 */

int training_recorder_complete_model_turn(struct training_recorder *self,
					  const struct model_turn *turn,
					  const char *model_action_id,
					  int64_t mutation_generation);

/**
 * @brief Closes the open turn as a failed model call and saves the draft.
 *
 * Does nothing when no turn is open.
 *
 * @param self                 The recorder.
 * @param error                Message of the failure; its first 240 characters are kept.
 * @param model_action_id      Action identifier of the model call.
 * @param mutation_generation  Mutation generation after the call.
 * @return 0; -1 with a pending error.
 * @exception TrainingStoreError when the draft cannot be written.
 */

int training_recorder_fail_model_turn(struct training_recorder *self, const char *error,
				      const char *model_action_id, int64_t mutation_generation);

/**
 * @brief Attaches an observed tool result to the turn that asked for it.
 *
 * Does nothing when no recorded turn made that call.
 *
 * @param self                        The recorder.
 * @param envelope                    The tool result.
 * @param mutation_generation_before  Mutation generation before the tool ran.
 * @param mutation_generation_after   Mutation generation after it ran.
 * @param verification_generation     Int generation the result verified; NULL when
 *                                    it verified nothing.
 * @return 0; -1 with a pending error.
 * @exception TrainingStoreError when the draft cannot be written.
 */

int training_recorder_record_tool_result(struct training_recorder *self,
					 const struct tool_result_envelope *envelope,
					 int64_t mutation_generation_before,
					 int64_t mutation_generation_after,
					 const sp_val *verification_generation);

/**
 * @brief Closes the episode: classifies it, projects the state and stores it once.
 *
 * Finalizing twice returns the first episode instead of writing a second one.
 *
 * @param self                 The recorder.
 * @param state                Authoritative working state of the task.
 * @param task_status          Terminal status of the task.
 * @param terminal_reason      Why the task ended.
 * @param verification_status  Completion verification status text.
 * @param checkpoint_status    Checkpoint status text; NULL when there is none.
 * @param final_response       The answer the user saw.
 * @param review_status        Review status text; NULL when not reviewed.
 * @param budget               Dict of the budget status; NULL for an empty one.
 * @param standard_source_ids  Standard sources the task used; NULL for none.
 * @return The stored episode; NULL with a pending error.
 * @exception TrainingDataError when the projected episode is malformed.
 * @exception TrainingStoreError when the episode cannot be stored.
 */

struct training_episode *training_recorder_finalize(struct training_recorder *self,
						    const struct working_state *state,
						    const char *task_status,
						    const char *terminal_reason,
						    const char *verification_status,
						    const char *checkpoint_status,
						    const char *final_response,
						    const char *review_status, const sp_val *budget,
						    const struct sp_strv *standard_source_ids);

#endif
