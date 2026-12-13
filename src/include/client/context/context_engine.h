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

class ApproximateTokenEstimator;
class ContextEngine;
class ContextItem;
class ContextRequest;
class ContextSnapshot;
class ExcludedContextItem;
class LayerStatistics;
class TruncationDecision;
class WorkingState;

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

class ApproximateTokenEstimator {
public:
	int64_t chars_per_token;
	bool approximate;

	/**
	 * @brief Allocates an approximate estimator with its defaults.
	 *
	 * @return An estimator of three characters per token, marked approximate.
	 */

	static ApproximateTokenEstimator *create();

	/**
	 * @brief Estimates the tokens of a text.
	 *
	 * @param content  Text to measure, in code points.
	 * @return 0 for an empty text, else length / chars_per_token + 1; -1 on error.
	 * @exception ContextError when content is NULL.
	 */

	int64_t estimate(const char *content) const;
};

/**
 * @brief Presents an approximate estimator through the estimator interface.
 *
 * @param self  Estimator.
 * @return The interface the engine takes.
 */

struct token_estimator *
approximate_token_estimator_as_estimator(ApproximateTokenEstimator *self);

/**
 * @brief One piece of context that may be shown to the model.
 */

class ContextItem {
public:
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

	/**
	 * @brief Allocates an item with the default field values.
	 *
	 * The caller fills in the identifier, layer, source and content, then calls
	 * ContextItem::validate(): an item is only usable once it has passed.
	 *
	 * @return An item of priority 50, recent, unprotected, truncatable, with no
	 *         estimate and the inclusion reason "available context".
	 */

	static ContextItem *create();

	/**
	 * @brief Checks the invariants every item must hold.
	 *
	 * @return 0 when the item is valid, -1 otherwise.
	 * @exception ContextError naming the first field that is wrong.
	 */

	int validate() const;
};

/**
 * @brief What a model call may be given, and the window it must fit.
 */

class ContextRequest {
public:
	Vec *items; /**< ContextItem *, in the caller's order */
	int64_t context_limit;
	int64_t output_reserve;
	int64_t safety_margin;
	int64_t fixed_input_tokens;

	/**
	 * @brief Allocates a request with the default field values.
	 *
	 * @return A request with no item, a 32768-token window, 8192 reserved for the
	 *         output, a 768-token margin and no fixed input.
	 */

	static ContextRequest *create();

	/**
	 * @brief Checks the invariants every request must hold.
	 *
	 * @return 0 when the request is valid, -1 otherwise.
	 * @exception ContextError naming the first field that is wrong.
	 */

	int validate() const;
};

/**
 * @brief An item left out of the selection, and why.
 */

class ExcludedContextItem {
public:
	ContextItem *item;
	const char *reason;

	/**
	 * @brief Allocates an empty exclusion record.
	 *
	 * @return A zeroed record.
	 */

	static ExcludedContextItem *create();
};

/**
 * @brief One item whose text was shortened to fit.
 */

class TruncationDecision {
public:
	const char *item_id;
	int64_t original_tokens;
	int64_t selected_tokens;
	const char *reason;

	/**
	 * @brief Allocates an empty truncation record.
	 *
	 * @return A zeroed record.
	 */

	static TruncationDecision *create();
};

/**
 * @brief Per-layer accounting of one composition.
 */

class LayerStatistics {
public:
	int64_t included_items;
	int64_t excluded_items;
	int64_t estimated_tokens;

	/**
	 * @brief Allocates statistics with every counter at zero.
	 *
	 * @return The statistics.
	 */

	static LayerStatistics *create();
};

/**
 * @brief The outcome of a composition: what was kept and what that cost.
 */

class ContextSnapshot {
public:
	Vec *selected_items; /**< ContextItem *, in the caller's order */
	Vec *excluded_items; /**< ExcludedContextItem * */
	int64_t estimated_input_tokens;
	int64_t available_input_tokens;
	int64_t fixed_input_tokens;
	Map *layer_statistics; /**< layer name -> LayerStatistics *, all layers */
	Vec *truncation_decisions; /**< TruncationDecision * */
	bool estimate_is_approximate;
	int64_t overflow_tokens;
	int64_t context_limit;
	int64_t output_reserve;
	int64_t safety_margin;

	/**
	 * @brief Allocates an empty snapshot.
	 *
	 * @return A snapshot with empty collections and zeroed counters.
	 */

	static ContextSnapshot *create();

	/**
	 * @brief Tells whether the selection fits the window.
	 *
	 * @return true when nothing overflows.
	 */

	bool within_budget() const;
};

/**
 * @brief Deterministic context selection that preserves the caller's order.
 */

class ContextEngine {
public:
	struct token_estimator *estimator;

	/**
	 * @brief Creates an engine.
	 *
	 * @param estimator  Token estimator; NULL selects the approximate one.
	 * @return The engine.
	 */

	static ContextEngine *create(struct token_estimator *estimator);

	/**
	 * @brief Estimates the input size of a request before eviction or truncation.
	 *
	 * @param request  Request to measure.
	 * @return Fixed input tokens plus every item's estimate; -1 on error.
	 * @exception ContextError when an item is invalid or an identifier repeats.
	 */

	int64_t estimate_request_tokens(const ContextRequest *request);

	/**
	 * @brief Fits a request into its window and reports exactly what that cost.
	 *
	 * Whole eviction groups are dropped first, cheapest layer first; text is
	 * truncated only when what remains is protected or required and still too
	 * large. A request that cannot fit is reported as overflowing.
	 *
	 * @param request  Request to compose.
	 * @return The snapshot; NULL with a pending error on failure.
	 * @exception ContextError when an item is invalid or an identifier repeats.
	 */

	ContextSnapshot *compose(const ContextRequest *request);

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

	static char *working_state_projection(const WorkingState *state);

	/**
	 * @brief Wraps the working-state projection as a protected context item.
	 *
	 * @param state  Working state of the task.
	 * @return The item, of priority 100 and current; NULL with a pending error.
	 * @exception ContextError when state is NULL.
	 */

	static ContextItem *working_state_context_item(const WorkingState *state);
};

#endif
