/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provider-neutral layered context composition and accounting.
 *
 * The engine selects bounded context items; it does not know how any provider
 * serializes messages. Callers keep typed references and render the selected
 * items after composition. It evicts by priority and freshness and truncates
 * text as a last resort; it does not summarize or compact.
 */

#ifndef CONTEXT_CONTEXT_ENGINE_H
#define CONTEXT_CONTEXT_ENGINE_H

#include <common/sp.h>

struct working_state;

/** Raised for a malformed context item, request or estimate; a ValueError. */

SP_EXC_DECLARE(ContextError);

/**
 * @brief The layer a context item belongs to.
 */

enum context_layer {
	CONTEXT_LAYER_SYSTEM_RULES,
	CONTEXT_LAYER_PROJECT_RULES,
	CONTEXT_LAYER_DURABLE_MEMORY,
	CONTEXT_LAYER_TASK_WORKING_STATE,
	CONTEXT_LAYER_CONVERSATION_SUMMARY,
	CONTEXT_LAYER_RECENT_CONVERSATION,
	CONTEXT_LAYER_RETRIEVED_CONTEXT,
	CONTEXT_LAYER_TOOL_EVIDENCE,
};

/**
 * @brief Gives the stored name of a layer.
 *
 * @param layer  Layer.
 * @return Its lower-case value, e.g. "system_rules"; NULL for an unknown one.
 */

const char *context_layer_str(enum context_layer layer);

/**
 * @brief Reads a layer from its stored name.
 *
 * @param value  Stored name.
 * @param out    Receives the layer.
 * @return false when the name is not a layer.
 */

bool context_layer_parse(const char *value, enum context_layer *out);

/**
 * @brief How current an item is; staler items are evicted first.
 */

enum freshness {
	FRESHNESS_STALE,
	FRESHNESS_RECENT,
	FRESHNESS_CURRENT,
};

/**
 * @brief Gives the stored name of a freshness.
 *
 * @param freshness  Freshness.
 * @return "stale", "recent" or "current"; NULL for an unknown one.
 */

const char *freshness_str(enum freshness freshness);

/**
 * @brief Reads a freshness from its stored name.
 *
 * @param value  Stored name.
 * @param out    Receives the freshness.
 * @return false when the name is not a freshness.
 */

bool freshness_parse(const char *value, enum freshness *out);

/**
 * @brief What the engine needs from a token estimator.
 */

struct token_estimator {
	bool approximate;        /**< whether the counts are estimates */
	int64_t chars_per_token; /**< 0 when the estimator declares none; 4 is then assumed */

	/** Tokens of a text; -1 with a pending error on failure. */

	int64_t (*estimate)(void *self, const char *content);
	void *self;
};

/**
 * @brief Estimator that counts a fixed number of characters per token.
 *
 * Three rather than the usual four: source code, JSON tool results and long
 * paths tokenise far worse than prose, and underestimating costs the turn
 * where overestimating only costs an earlier summary.
 */

struct approximate_token_estimator {
	int64_t chars_per_token;
	bool approximate;
};

/**
 * @brief Allocates an approximate estimator with its defaults.
 *
 * @return An estimator of three characters per token, marked approximate.
 */

struct approximate_token_estimator *approximate_token_estimator_new(void);

/**
 * @brief Estimates the tokens of a text.
 *
 * @param self     Estimator.
 * @param content  Text to measure, in code points.
 * @return 0 for an empty text, else length / chars_per_token + 1; -1 on error.
 * @exception ContextError when content is NULL.
 */

int64_t approximate_token_estimator_estimate(const struct approximate_token_estimator *self,
					     const char *content);

/**
 * @brief Presents an approximate estimator through the estimator interface.
 *
 * @param self  Estimator.
 * @return The interface the engine takes.
 */

struct token_estimator *
approximate_token_estimator_as_estimator(struct approximate_token_estimator *self);

/**
 * @brief One piece of context that may be shown to the model.
 */

struct context_item {
	const char *item_id;
	enum context_layer layer;
	const char *source;
	const char *content;
	int64_t priority; /**< 0 to 100, higher is kept longer */
	enum freshness freshness;
	bool protected_;        /**< never evicted, at most truncated */
	sp_val *token_estimate; /**< int; NULL until the engine estimates it */
	int64_t token_overhead;
	const char *inclusion_reason;
	sp_val *reference;          /**< the caller's own object; NULL when none */
	const char *eviction_group; /**< items of one group are evicted together; may be NULL */
	bool truncatable;
};

/**
 * @brief Allocates an item with the default field values.
 *
 * The caller fills in the identifier, layer, source and content, then calls
 * context_item_validate(): an item is only usable once it has passed.
 *
 * @return An item of priority 50, recent, unprotected, truncatable, with no
 *         estimate and the inclusion reason "available context".
 */

struct context_item *context_item_new(void);

/**
 * @brief Checks the invariants every item must hold.
 *
 * @param self  Item.
 * @return 0 when the item is valid, -1 otherwise.
 * @exception ContextError naming the first field that is wrong.
 */

int context_item_validate(const struct context_item *self);

/**
 * @brief What a model call may be given, and the window it must fit.
 */

struct context_request {
	struct sp_vec *items; /**< struct context_item *, in the caller's order */
	int64_t context_limit;
	int64_t output_reserve;
	int64_t safety_margin;
	int64_t fixed_input_tokens;
};

/**
 * @brief Allocates a request with the default field values.
 *
 * @return A request with no item, a 32768-token window, 8192 reserved for the
 *         output, a 768-token margin and no fixed input.
 */

struct context_request *context_request_new(void);

/**
 * @brief Checks the invariants every request must hold.
 *
 * @param self  Request.
 * @return 0 when the request is valid, -1 otherwise.
 * @exception ContextError naming the first field that is wrong.
 */

int context_request_validate(const struct context_request *self);

/**
 * @brief An item left out of the selection, and why.
 */

struct excluded_context_item {
	struct context_item *item;
	const char *reason;
};

/**
 * @brief Allocates an empty exclusion record.
 *
 * @return A zeroed record.
 */

struct excluded_context_item *excluded_context_item_new(void);

/**
 * @brief One item whose text was shortened to fit.
 */

struct truncation_decision {
	const char *item_id;
	int64_t original_tokens;
	int64_t selected_tokens;
	const char *reason;
};

/**
 * @brief Allocates an empty truncation record.
 *
 * @return A zeroed record.
 */

struct truncation_decision *truncation_decision_new(void);

/**
 * @brief Per-layer accounting of one composition.
 */

struct layer_statistics {
	int64_t included_items;
	int64_t excluded_items;
	int64_t estimated_tokens;
};

/**
 * @brief Allocates statistics with every counter at zero.
 *
 * @return The statistics.
 */

struct layer_statistics *layer_statistics_new(void);

/**
 * @brief The outcome of a composition: what was kept and what that cost.
 */

struct context_snapshot {
	struct sp_vec *selected_items; /**< struct context_item *, in the caller's order */
	struct sp_vec *excluded_items; /**< struct excluded_context_item * */
	int64_t estimated_input_tokens;
	int64_t available_input_tokens;
	int64_t fixed_input_tokens;
	struct sp_map *layer_statistics; /**< layer name -> struct layer_statistics *, all layers */
	struct sp_vec *truncation_decisions; /**< struct truncation_decision * */
	bool estimate_is_approximate;
	int64_t overflow_tokens;
	int64_t context_limit;
	int64_t output_reserve;
	int64_t safety_margin;
};

/**
 * @brief Allocates an empty snapshot.
 *
 * @return A snapshot with empty collections and zeroed counters.
 */

struct context_snapshot *context_snapshot_new(void);

/**
 * @brief Tells whether the selection fits the window.
 *
 * @param self  Snapshot.
 * @return true when nothing overflows.
 */

bool context_snapshot_within_budget(const struct context_snapshot *self);

/**
 * @brief Deterministic context selection that preserves the caller's order.
 */

struct context_engine {
	struct token_estimator *estimator;
};

/**
 * @brief Creates an engine.
 *
 * @param estimator  Token estimator; NULL selects the approximate one.
 * @return The engine.
 */

struct context_engine *context_engine_new(struct token_estimator *estimator);

/**
 * @brief Estimates the input size of a request before eviction or truncation.
 *
 * @param self     Engine.
 * @param request  Request to measure.
 * @return Fixed input tokens plus every item's estimate; -1 on error.
 * @exception ContextError when an item is invalid or an identifier repeats.
 */

int64_t context_engine_estimate_request_tokens(struct context_engine *self,
					       const struct context_request *request);

/**
 * @brief Fits a request into its window and reports exactly what that cost.
 *
 * Whole eviction groups are dropped first, cheapest layer first; text is
 * truncated only when what remains is protected or required and still too
 * large. A request that cannot fit is reported as overflowing.
 *
 * @param self     Engine.
 * @param request  Request to compose.
 * @return The snapshot; NULL with a pending error on failure.
 * @exception ContextError when an item is invalid or an identifier repeats.
 */

struct context_snapshot *context_engine_compose(struct context_engine *self,
						const struct context_request *request);

/**
 * @brief Renders the model-facing task truth of a working state.
 *
 * Deterministic, and never the event log: objective, constraints, plan,
 * unresolved failures, discoveries, latest verification and recovery point.
 *
 * @param state  Working state of the task.
 * @return The projection text; NULL with a pending error on failure.
 * @exception ContextError when state is NULL.
 */

char *context_engine_working_state_projection(const struct working_state *state);

/**
 * @brief Wraps the working-state projection as a protected context item.
 *
 * @param state  Working state of the task.
 * @return The item, of priority 100 and current; NULL with a pending error.
 * @exception ContextError when state is NULL.
 */

struct context_item *context_engine_working_state_context_item(const struct working_state *state);

#endif
