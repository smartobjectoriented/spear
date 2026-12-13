/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Transactional, provider-neutral semantic context compaction.
 *
 * The working state remains authoritative. This module derives a validated
 * compact projection from it and lets a summarizer add only non-authoritative
 * conversation continuity. Raw context is replaceable only after validation.
 */

#ifndef RUNTIME_COMPACTION_H
#define RUNTIME_COMPACTION_H

#include <common/sp.h>

struct budget_manager;
struct context_engine;
struct context_item;
struct context_request;
struct model_backend;
struct trace_emitter;
struct working_state;

/** Version of the structured projection; any other one is refused on reading. */

#define COMPACTION_COMPACTION_SCHEMA_VERSION 1

/** Any refusal of this module; derives from ValueError. */

SP_EXC_DECLARE(CompactionError);

/**
 * @brief When compaction runs.
 */

enum compaction_mode {
	COMPACTION_MODE_MANUAL,		/**< On request, whenever something is eligible. */
	COMPACTION_MODE_AUTOMATIC,	/**< Under context pressure. */
};

/**
 * @brief Gives the serialized name of a compaction mode.
 *
 * @param mode  Compaction mode.
 * @return "manual" or "automatic".
 */

const char *compaction_mode_str(enum compaction_mode mode);

/**
 * @brief Reads a compaction mode from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the mode when the name is known.
 * @return true for "manual" and "automatic".
 */

bool compaction_mode_parse(const char *text, enum compaction_mode *out);

/**
 * @brief A plan step as the projection carries it.
 */

struct compact_plan_step {
	const char *step_id;
	const char *description;
	const char *status;
	struct sp_strv *evidence_action_ids;
	struct sp_strv *dependencies;
	struct sp_strv *completion_criteria;
	bool requires_evidence;
};

/**
 * @brief An action as the projection carries it.
 */

struct compact_action {
	const char *action_id;
	const char *kind;
	const char *name;
	const char *status;
	const char *summary;	/**< May be NULL. */
	sp_val *exit_code;	/**< Int; NULL when the action has none. */
};

/**
 * @brief An unresolved failure as the projection carries it.
 */

struct compact_failure {
	const char *failure_id;
	const char *action_id;	/**< May be NULL. */
	const char *category;
	const char *summary;
};

/**
 * @brief A verification as the projection carries it.
 */

struct compact_verification {
	const char *verification_id;
	const char *kind;
	bool executed;
	const char *outcome;
	const char *action_id;	/**< May be NULL. */
	const char *summary;	/**< May be NULL. */
	const char *category;	/**< "unknown" when not recorded. */
	const char *coverage;	/**< "unknown" when not recorded. */
	int64_t mutation_generation;
	bool project_bench;
};

/**
 * @brief Something the projection cites: an action, or context compacted away.
 */

struct evidence_reference {
	const char *reference_id;
	const char *kind;	/**< "working_state_action" or "compacted_context". */
	bool available;		/**< The cited action is still in the working state. */
};

/**
 * @brief Model-context projection of a working state; never a second mutable
 *        task state.
 */

struct structured_compaction_state {
	int64_t schema_version;
	const char *task_id;
	const char *objective;
	struct sp_strv *user_constraints;
	struct sp_strv *acceptance_criteria;
	struct sp_vec *plan;			/**< struct compact_plan_step *. */
	sp_val *discoveries;			/**< List of [summary, file_path, symbol,
						 *   action_id]; all but the first may be
						 *   None. */
	sp_val *decisions;			/**< List of [summary, rationale,
						 *   action_id]; all but the first may be
						 *   None. */
	struct sp_vec *important_actions;	/**< struct compact_action *. */
	struct sp_vec *unresolved_failures;	/**< struct compact_failure *. */
	struct sp_vec *verifications;		/**< struct compact_verification *. */
	struct sp_strv *files_read;		/**< Sorted. */
	struct sp_strv *files_modified;		/**< Sorted. */
	struct sp_strv *files_created;		/**< Sorted. */
	struct sp_strv *files_deleted;		/**< Sorted. */
	struct sp_strv *open_work;
	struct sp_vec *evidence;		/**< struct evidence_reference *. */
	const char *terminal_status;
};

/**
 * @brief Projects a working state.
 *
 * Every action that did not succeed is kept whatever its age, plus the twelve
 * most recent ones. Every action identifier something still points at
 * survives as an evidence reference.
 *
 * @param state  Working state of the task.
 * @return The projection; NULL with a pending error on failure.
 * @exception CompactionError when there is no working state.
 */

struct structured_compaction_state *structured_compaction_state_from_working_state(
	const struct working_state *state);

/**
 * @brief Renders the projection as the dict shown to the model and persisted.
 *
 * Discoveries and decisions are written with named fields.
 *
 * @param self  Projection.
 * @return A dict with one entry per field, in field order.
 */

sp_val *structured_compaction_state_to_val(const struct structured_compaction_state *self);

/**
 * @brief Reads back a projection a model claimed or a session stored.
 *
 * Every field is re-typed, not trusted.
 *
 * @param raw  Dict written by structured_compaction_state_to_val().
 * @return The projection; NULL with a pending error on failure.
 * @exception CompactionError when raw is not a dict, the schema version is
 *            another one, or a field is missing or of the wrong type.
 * @exception ValueError when a verification's mutation generation is not a number.
 */

struct structured_compaction_state *structured_compaction_state_from_val(const sp_val *raw);

/**
 * @brief Narrative continuity a summarizer wrote; never authoritative.
 */

struct conversation_summary {
	int64_t generation;	/**< Number of compactions folded into this summary. */
	const char *content;
	int64_t token_estimate;
	bool summary_derived;
};

/**
 * @brief Creates a conversation summary.
 *
 * @param generation       Number of compactions it stands for.
 * @param content          Narrative text.
 * @param token_estimate   Estimated cost of the text in the context.
 * @param summary_derived  Callers without a preference pass true.
 * @return The summary.
 */

struct conversation_summary *conversation_summary_new(int64_t generation, const char *content,
						       int64_t token_estimate,
						       bool summary_derived);

/**
 * @brief A validated compaction, ready to replace the context it summarizes.
 */

struct compaction_artifact {
	struct structured_compaction_state *structured_state;
	struct conversation_summary *conversation_summary;
	struct sp_set *compacted_item_ids;	/**< Context items this and earlier passes
						 *   replaced. */
	int64_t messages_compacted;
	int64_t tool_evidence_compacted;
	int64_t tokens_before;
	int64_t tokens_after;
	const char *trigger_reason;
	int64_t retries;
};

/**
 * @brief Creates a compaction artifact.
 *
 * @param structured_state         Validated projection.
 * @param conversation_summary     Narrative continuity.
 * @param compacted_item_ids       Identifiers of the context items replaced.
 * @param messages_compacted       Conversation items replaced by this pass.
 * @param tool_evidence_compacted  Tool evidence items replaced by this pass.
 * @param tokens_before            Estimated context size before.
 * @param tokens_after             Estimated context size after.
 * @param trigger_reason           Why the pass ran.
 * @param retries                  Attempts that failed before this one.
 * @return The artifact.
 */

struct compaction_artifact *compaction_artifact_new(
	struct structured_compaction_state *structured_state,
	struct conversation_summary *conversation_summary, struct sp_set *compacted_item_ids,
	int64_t messages_compacted, int64_t tool_evidence_compacted, int64_t tokens_before,
	int64_t tokens_after, const char *trigger_reason, int64_t retries);

/**
 * @brief Builds the context item that carries the summary.
 *
 * @param self  Artifact.
 * @return A protected conversation-summary item named after the task.
 */

struct context_item *compaction_artifact_summary_context_item(
	const struct compaction_artifact *self);

/**
 * @brief Outcome of one compaction request.
 */

struct compaction_result {
	bool attempted;				/**< false when the policy did not trigger. */
	bool succeeded;
	struct compaction_artifact *artifact;	/**< NULL unless succeeded. */
	const char *error_category;		/**< Error type name; NULL unless failed. */
	const char *error_summary;		/**< NULL unless failed. */
	int64_t retries;
};

/**
 * @brief When to compact and how hard to try.
 */

struct compaction_policy {
	enum compaction_mode mode;
	double pressure_threshold;		/**< Fraction of the input budget, in (0, 1]. */
	int64_t recent_tail_groups;		/**< Most recent groups left verbatim. */
	int64_t minimum_compactable_tokens;
	int64_t max_summary_chars;		/**< Bound of the summary, in characters. */
	int64_t max_retries;
};

/** Initializer holding the default policy; start from it to change single fields. */

#define COMPACTION_POLICY_DEFAULT                                               \
	{                                                                       \
		.mode = COMPACTION_MODE_AUTOMATIC, .pressure_threshold = 0.80,  \
		.recent_tail_groups = 3, .minimum_compactable_tokens = 128,     \
		.max_summary_chars = 2048, .max_retries = 2,                    \
	}

/**
 * @brief Creates a validated policy.
 *
 * @param init  Values to copy, every field as given; NULL means
 *              COMPACTION_POLICY_DEFAULT.
 * @return The policy; NULL with a pending error on failure.
 * @exception CompactionError when the threshold is outside (0, 1], a count is
 *            negative, or max_summary_chars is not positive.
 */

struct compaction_policy *compaction_policy_new(const struct compaction_policy *init);

/**
 * @brief Tells whether to compact now.
 *
 * In manual mode anything eligible triggers. Otherwise the pressure ratio and
 * the size floor both have to be met; without any input budget the floor
 * alone decides.
 *
 * @param self              Policy.
 * @param raw_tokens        Estimated size of the request.
 * @param available_tokens  Input budget of the request.
 * @param eligible_tokens   Estimated size of what could be compacted.
 * @return true when a compaction should run.
 */

bool compaction_policy_triggered(const struct compaction_policy *self, int64_t raw_tokens,
				 int64_t available_tokens, int64_t eligible_tokens);

/**
 * @brief What to compact.
 */

struct compaction_request {
	struct working_state *working_state;
	struct context_request *context_request;
	struct compaction_artifact *existing_artifact;	/**< Previous pass; may be NULL. */
	const char *trigger_reason;
};

/**
 * @brief Creates a compaction request.
 *
 * @param working_state      Authoritative state of the task.
 * @param context_request    Context to relieve.
 * @param existing_artifact  Artifact of the previous pass; may be NULL.
 * @param trigger_reason     Why; NULL means "context_pressure".
 * @return The request.
 */

struct compaction_request *compaction_request_new(struct working_state *working_state,
						  struct context_request *context_request,
						  struct compaction_artifact *existing_artifact,
						  const char *trigger_reason);

/**
 * @brief Contract of a summarizer.
 *
 * @c summarize returns the raw answer, expected to be a JSON object with a
 * "narrative_summary" string and optionally a "structured_state" restating
 * the projection. It returns NULL with a pending error on failure.
 */

struct conversation_summarizer {
	void *self;
	char *(*summarize)(void *self, const struct structured_compaction_state *structured_state,
			   const char *existing_summary, const char *source_text,
			   int64_t max_summary_chars);
};

/**
 * @brief Bounded local fallback requiring no model or external dependency.
 */

struct extractive_summarizer;

/**
 * @brief Creates the extractive summarizer.
 *
 * @return The summarizer; it holds no state.
 */

struct extractive_summarizer *extractive_summarizer_new(void);

/**
 * @brief Keeps the tail of the previous summary followed by the older context.
 *
 * @param self               Summarizer.
 * @param structured_state   Projection; not used.
 * @param existing_summary   Previous summary; may be NULL.
 * @param source_text        Context being compacted.
 * @param max_summary_chars  Characters to keep, counted from the end.
 * @return A JSON object with the "narrative_summary".
 */

char *extractive_summarizer_summarize(struct extractive_summarizer *self,
				      const struct structured_compaction_state *structured_state,
				      const char *existing_summary, const char *source_text,
				      int64_t max_summary_chars);

/**
 * @brief Presents the extractive summarizer through the summarizer contract.
 *
 * @param self  Summarizer.
 * @return The contract bound to it.
 */

struct conversation_summarizer *extractive_summarizer_as_conversation_summarizer(
	struct extractive_summarizer *self);

/**
 * @brief Summarizer that asks the configured model backend.
 */

struct model_backend_summarizer {
	struct model_backend *backend;
	struct trace_emitter *trace;		/**< May be NULL. */
	const char *provider;
	const char *model;			/**< May be NULL. */
	struct budget_manager *budget_manager;	/**< May be NULL. */
};

/**
 * @brief Creates a model-backed summarizer.
 *
 * @param backend         Backend to call.
 * @param trace           Where the model call is traced; may be NULL.
 * @param provider        Provider name; NULL takes the backend's type name.
 * @param model           Model name; NULL takes the backend's own, if any.
 * @param budget_manager  Budget the call is charged to; may be NULL.
 * @return The summarizer.
 */

struct model_backend_summarizer *model_backend_summarizer_new(
	struct model_backend *backend, struct trace_emitter *trace, const char *provider,
	const char *model, struct budget_manager *budget_manager);

/**
 * @brief Asks the model to narrate the older context against the facts.
 *
 * The call is auxiliary work: it is charged as an auxiliary model call, then
 * for its tokens, and traced as a model call without tools.
 *
 * @param self               Summarizer.
 * @param structured_state   Authoritative facts put in the prompt.
 * @param existing_summary   Previous summary; may be NULL.
 * @param source_text        Context being compacted.
 * @param max_summary_chars  Length the model is asked to stay under.
 * @return The model's raw answer; NULL with a pending error on failure.
 * @exception CompactionError when the model turn ends in an error.
 * @exception BudgetExceeded when the budget cannot cover the call.
 * @exception Exception whatever the backend raises, passed on unchanged.
 */

char *model_backend_summarizer_summarize(
	struct model_backend_summarizer *self,
	const struct structured_compaction_state *structured_state, const char *existing_summary,
	const char *source_text, int64_t max_summary_chars);

/**
 * @brief Presents the model-backed summarizer through the summarizer contract.
 *
 * @param self  Summarizer.
 * @return The contract bound to it.
 */

struct conversation_summarizer *model_backend_summarizer_as_conversation_summarizer(
	struct model_backend_summarizer *self);

/**
 * @brief Verdict on a candidate projection and its narrative.
 */

struct compaction_validation_result {
	bool valid;
	struct sp_strv *errors;	/**< Empty when valid. */
};

/**
 * @brief Checks a candidate projection and narrative against the working state.
 *
 * Every authoritative field must come back identical. Evidence may only gain
 * unavailable references to compacted context, and the narrative may not
 * claim a verification passed when the state does not say so.
 *
 * @param state                Working state of the task.
 * @param candidate            Projection to check.
 * @param narrative            Summary text to check.
 * @param expected_projection  Projection to compare with; NULL derives it
 *                             from the state.
 * @return The verdict; NULL with a pending error when the projection cannot
 *         be derived.
 */

struct compaction_validation_result *compaction_validate_compaction(
	const struct working_state *state, const struct structured_compaction_state *candidate,
	const char *narrative, const struct structured_compaction_state *expected_projection);

/**
 * @brief Runs compaction passes as transactions.
 */

struct compaction_service {
	struct context_engine *engine;
	struct conversation_summarizer *summarizer;
	struct compaction_policy *policy;
	struct trace_emitter *trace;	/**< May be NULL. */
};

/**
 * @brief Creates a compaction service.
 *
 * @param engine      Context engine; NULL creates a default one.
 * @param summarizer  Summarizer; NULL uses the extractive one.
 * @param policy      Policy; NULL uses the default one.
 * @param trace       Where passes are traced; may be NULL.
 * @return The service.
 */

struct compaction_service *compaction_service_new(struct context_engine *engine,
						  struct conversation_summarizer *summarizer,
						  struct compaction_policy *policy,
						  struct trace_emitter *trace);

/**
 * @brief Tells whether compaction_service_compact() would do anything at all.
 *
 * It is the same question asked of the same numbers, so the two cannot
 * disagree.
 *
 * @param self     Service.
 * @param request  Request to evaluate.
 * @return true when the policy triggers; false also when the request has no
 *         working state.
 */

bool compaction_service_will_compact(struct compaction_service *self,
				     const struct compaction_request *request);

/**
 * @brief Compacts the eligible context, or leaves it untouched.
 *
 * Nothing is committed until an attempt validates: a summary that overruns
 * its bound, drops or invents a fact, or still does not fit costs a retry,
 * never the context. A failed pass is reported in the result and traced.
 *
 * @param self     Service.
 * @param request  Request to serve.
 * @return The result; NULL with a pending error on failure.
 * @exception CompactionError when the request has no working state.
 */

struct compaction_result *compaction_service_compact(struct compaction_service *self,
						     const struct compaction_request *request);

/**
 * @brief Replaces the compacted items of a request by the artifact's summary.
 *
 * The previous summary item is dropped too. The caller commits the artifact.
 *
 * @param self             Service.
 * @param context_request  Request to rewrite; left unchanged.
 * @param artifact         Artifact to apply.
 * @return A new request with the same limits.
 */

struct context_request *compaction_service_apply_artifact(
	struct compaction_service *self, const struct context_request *context_request,
	const struct compaction_artifact *artifact);

#endif
