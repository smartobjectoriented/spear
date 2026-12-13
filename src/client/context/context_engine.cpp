/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Layered context composition: validation of items and requests, eviction by
 * layer, priority and freshness, last-resort truncation, and the projection
 * of the working state the model is shown.
 */

#include <client/context/context_engine.h>

#include <client/task/working_state.h>

SP_EXC_DEFINE(ContextError, ValueError);

#define LAYER_COUNT 8
#define TRUNCATION_MARKER "\n\xE2\x80\xA6" "[context truncated to fit budget]"

static const char *const layer_names[LAYER_COUNT] = {
	"system_rules",      "project_rules",        "durable_memory",    "task_working_state",
	"conversation_summary", "recent_conversation", "retrieved_context", "tool_evidence",
};

static const char *const freshness_names[] = { "stale", "recent", "current" };

/*
 * What gets dropped first when the window is too small. Old conversation goes
 * before tool evidence, which goes before retrieval, and the rules and task
 * state that define the work go last: they are what makes the rest legible.
 */

static const int eviction_tier[LAYER_COUNT] = {
	6, /* CONTEXT_LAYER_SYSTEM_RULES */
	5, /* CONTEXT_LAYER_PROJECT_RULES */
	3, /* CONTEXT_LAYER_DURABLE_MEMORY */
	4, /* CONTEXT_LAYER_TASK_WORKING_STATE */
	0, /* CONTEXT_LAYER_CONVERSATION_SUMMARY */
	0, /* CONTEXT_LAYER_RECENT_CONVERSATION */
	2, /* CONTEXT_LAYER_RETRIEVED_CONTEXT */
	1, /* CONTEXT_LAYER_TOOL_EVIDENCE */
};
static_assert(CONTEXT_LAYER_SYSTEM_RULES == 0 && CONTEXT_LAYER_PROJECT_RULES == 1 &&
	      CONTEXT_LAYER_DURABLE_MEMORY == 2 && CONTEXT_LAYER_TASK_WORKING_STATE == 3 &&
	      CONTEXT_LAYER_CONVERSATION_SUMMARY == 4 && CONTEXT_LAYER_RECENT_CONVERSATION == 5 &&
	      CONTEXT_LAYER_RETRIEVED_CONTEXT == 6 && CONTEXT_LAYER_TOOL_EVIDENCE == 7,
	      "the table follows the order of its enum");

/**
 * @brief A set of items that may be dropped together, with its eviction order.
 */

struct evictable_group {
	int64_t key[4];          /**< tier, priority, freshness, first position */
	struct sp_vec *indexes;  /**< positions of the members, as (void *)(index + 1) */
};

static struct sp_vec *normalize(struct context_engine *self, const struct sp_vec *items);
static struct sp_vec *evictable_groups(struct context_item **selected, size_t count);
static const char *exclusion_reason(enum context_layer layer);
static char *truncate_content(struct context_engine *self, const char *content,
			      int64_t target_tokens);
static struct sp_map *layer_statistics(const struct sp_vec *selected,
				       const struct sp_vec *excluded);

/**
 * @brief Gives the stored name of a layer.
 *
 * @param layer  Layer.
 * @return Its lower-case value, e.g. "system_rules"; NULL for an unknown one.
 */

const char *context_layer_str(enum context_layer layer)
{
	if ((unsigned)layer >= LAYER_COUNT)
		return NULL;

	return layer_names[layer];
}

/**
 * @brief Reads a layer from its stored name.
 *
 * @param value  Stored name.
 * @param out    Receives the layer.
 * @return false when the name is not a layer.
 */

bool context_layer_parse(const char *value, enum context_layer *out)
{
	size_t i;

	for (i = 0; i < LAYER_COUNT; i++) {
		if (sp_streq(value, layer_names[i])) {
			*out = (enum context_layer)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Gives the stored name of a freshness.
 *
 * @param freshness  Freshness.
 * @return "stale", "recent" or "current"; NULL for an unknown one.
 */

const char *freshness_str(enum freshness freshness)
{
	if ((unsigned)freshness >= SP_ARRAY_LEN(freshness_names))
		return NULL;

	return freshness_names[freshness];
}

/**
 * @brief Reads a freshness from its stored name.
 *
 * @param value  Stored name.
 * @param out    Receives the freshness.
 * @return false when the name is not a freshness.
 */

bool freshness_parse(const char *value, enum freshness *out)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(freshness_names); i++) {
		if (sp_streq(value, freshness_names[i])) {
			*out = (enum freshness)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Allocates an approximate estimator with its defaults.
 *
 * @return An estimator of three characters per token, marked approximate.
 */

struct approximate_token_estimator *approximate_token_estimator_new(void)
{
	struct approximate_token_estimator *self = SP_NEW(struct approximate_token_estimator);

	self->chars_per_token = 3;
	self->approximate = true;

	return self;
}

/**
 * @brief Estimates the tokens of a text.
 *
 * @param self     Estimator.
 * @param content  Text to measure, in code points.
 * @return 0 for an empty text, else length / chars_per_token + 1; -1 on error.
 * @exception ContextError when content is NULL.
 */

int64_t approximate_token_estimator_estimate(const struct approximate_token_estimator *self,
					     const char *content)
{
	if (!content)
		return SP_RAISE_INT(&ContextError, "token estimation requires text content");

	if (!*content)
		return 0;

	return (int64_t)sp_cplen(content) / self->chars_per_token + 1;
}

/**
 * @brief Calls the approximate estimator through the estimator interface.
 *
 * @param self     The struct approximate_token_estimator.
 * @param content  Text to measure.
 * @return The token count; -1 with a pending error.
 */

static int64_t approximate_estimate_thunk(void *self, const char *content)
{
	return approximate_token_estimator_estimate(static_cast<const struct approximate_token_estimator*>(self), content);
}

/**
 * @brief Presents an approximate estimator through the estimator interface.
 *
 * @param self  Estimator.
 * @return The interface the engine takes.
 */

struct token_estimator *
approximate_token_estimator_as_estimator(struct approximate_token_estimator *self)
{
	struct token_estimator *estimator = SP_NEW(struct token_estimator);

	estimator->approximate = self->approximate;
	estimator->chars_per_token = self->chars_per_token;
	estimator->estimate = approximate_estimate_thunk;
	estimator->self = self;

	return estimator;
}

/**
 * @brief Allocates an item with the default field values.
 *
 * The caller fills in the identifier, layer, source and content, then calls
 * context_item_validate(): an item is only usable once it has passed.
 *
 * @return An item of priority 50, recent, unprotected, truncatable, with no
 *         estimate and the inclusion reason "available context".
 */

struct context_item *context_item_new(void)
{
	struct context_item *self = SP_NEW(struct context_item);

	self->priority = 50;
	self->freshness = FRESHNESS_RECENT;
	self->inclusion_reason = "available context";
	self->truncatable = true;

	return self;
}

/**
 * @brief Checks the invariants every item must hold.
 *
 * @param self  Item.
 * @return 0 when the item is valid, -1 otherwise.
 * @exception ContextError naming the first field that is wrong.
 */

int context_item_validate(const struct context_item *self)
{
	if (sp_empty(self->item_id) || sp_empty(sp_strip(self->item_id)))
		return SP_RAISE_INT(&ContextError, "context item id must be a non-empty string");

	if (!context_layer_str(self->layer))
		return SP_RAISE_INT(&ContextError, "context item layer must be a ContextLayer");

	if (sp_empty(self->source) || sp_empty(sp_strip(self->source)))
		return SP_RAISE_INT(&ContextError,
				    "context item source must be a non-empty string");

	if (!self->content)
		return SP_RAISE_INT(&ContextError, "context item content must be text");

	if (!*self->content && !self->reference)
		return SP_RAISE_INT(&ContextError, "context item needs content or a reference");

	if (self->priority < 0 || self->priority > 100)
		return SP_RAISE_INT(&ContextError,
				    "context item priority must be between 0 and 100");

	if (!freshness_str(self->freshness))
		return SP_RAISE_INT(&ContextError, "context item freshness must be a Freshness");

	if (self->token_estimate &&
	    (!spv_is_int(self->token_estimate) || spv_as_int(self->token_estimate, 0) < 0))
		return SP_RAISE_INT(&ContextError, "token estimate must be null or non-negative");

	if (self->token_overhead < 0)
		return SP_RAISE_INT(&ContextError, "token overhead must be non-negative");

	if (sp_empty(self->inclusion_reason))
		return SP_RAISE_INT(&ContextError, "inclusion reason must be a non-empty string");

	if (self->eviction_group && !*self->eviction_group)
		return SP_RAISE_INT(&ContextError,
				    "eviction group must be null or non-empty text");

	return 0;
}

/**
 * @brief Allocates a request with the default field values.
 *
 * @return A request with no item, a 32768-token window, 8192 reserved for the
 *         output, a 768-token margin and no fixed input.
 */

struct context_request *context_request_new(void)
{
	struct context_request *self = SP_NEW(struct context_request);

	self->items = sp_vec_new();
	self->context_limit = 32768;
	self->output_reserve = 8192;
	self->safety_margin = 768;

	return self;
}

/**
 * @brief Checks the invariants every request must hold.
 *
 * @param self  Request.
 * @return 0 when the request is valid, -1 otherwise.
 * @exception ContextError naming the first field that is wrong.
 */

int context_request_validate(const struct context_request *self)
{
	const struct {
		const char *name;
		int64_t value;
	} fields[] = {
		{ "context_limit", self->context_limit },
		{ "output_reserve", self->output_reserve },
		{ "safety_margin", self->safety_margin },
		{ "fixed_input_tokens", self->fixed_input_tokens },
	};
	size_t i;

	if (!self->items)
		return SP_RAISE_INT(&ContextError, "context request items must be a tuple");

	for (i = 0; i < SP_ARRAY_LEN(fields); i++) {
		if (fields[i].value < 0)
			return SP_RAISE_INT(&ContextError, "%s must be a non-negative integer",
					    fields[i].name);
	}

	if (self->context_limit < 1)
		return SP_RAISE_INT(&ContextError, "context_limit must be positive");

	return 0;
}

/**
 * @brief Allocates an empty exclusion record.
 *
 * @return A zeroed record.
 */

struct excluded_context_item *excluded_context_item_new(void)
{
	return SP_NEW(struct excluded_context_item);
}

/**
 * @brief Allocates an empty truncation record.
 *
 * @return A zeroed record.
 */

struct truncation_decision *truncation_decision_new(void)
{
	return SP_NEW(struct truncation_decision);
}

/**
 * @brief Allocates statistics with every counter at zero.
 *
 * @return The statistics.
 */

struct layer_statistics *layer_statistics_new(void)
{
	return SP_NEW(struct layer_statistics);
}

/**
 * @brief Allocates an empty snapshot.
 *
 * @return A snapshot with empty collections and zeroed counters.
 */

struct context_snapshot *context_snapshot_new(void)
{
	struct context_snapshot *self = SP_NEW(struct context_snapshot);

	self->selected_items = sp_vec_new();
	self->excluded_items = sp_vec_new();
	self->layer_statistics = sp_map_new();
	self->truncation_decisions = sp_vec_new();

	return self;
}

/**
 * @brief Tells whether the selection fits the window.
 *
 * @param self  Snapshot.
 * @return true when nothing overflows.
 */

bool context_snapshot_within_budget(const struct context_snapshot *self)
{
	return self->overflow_tokens == 0;
}

/**
 * @brief Creates an engine.
 *
 * @param estimator  Token estimator; NULL selects the approximate one.
 * @return The engine.
 */

struct context_engine *context_engine_new(struct token_estimator *estimator)
{
	struct context_engine *self = SP_NEW(struct context_engine);

	self->estimator = estimator ? estimator
				    : approximate_token_estimator_as_estimator(
					      approximate_token_estimator_new());

	return self;
}

/**
 * @brief Gives the token estimate of an item, 0 while it has none.
 *
 * @param item  Item.
 * @return The estimate.
 */

static int64_t item_tokens(const struct context_item *item)
{
	return spv_as_int(item->token_estimate, 0);
}

/**
 * @brief Estimates the input size of a request before eviction or truncation.
 *
 * @param self     Engine.
 * @param request  Request to measure.
 * @return Fixed input tokens plus every item's estimate; -1 on error.
 * @exception ContextError when an item is invalid or an identifier repeats.
 */

int64_t context_engine_estimate_request_tokens(struct context_engine *self,
					       const struct context_request *request)
{
	struct sp_vec *normalized = normalize(self, request->items);
	int64_t total = request->fixed_input_tokens;
	size_t i;

	if (!normalized)
		return -1;

	for (i = 0; i < normalized->len; i++)
		total += item_tokens(SP_VEC_AT(struct context_item, normalized, i));

	return total;
}

/**
 * @brief Sums the fixed input and the estimates of the items still selected.
 *
 * @param fixed     Fixed input tokens of the request.
 * @param selected  Items by original position; NULL where one was evicted.
 * @param count     Number of positions.
 * @return The estimated input tokens.
 */

static int64_t selected_total(int64_t fixed, struct context_item **selected, size_t count)
{
	int64_t total = fixed;
	size_t i;

	for (i = 0; i < count; i++) {
		if (selected[i])
			total += item_tokens(selected[i]);
	}

	return total;
}

/**
 * @brief Orders two keys of the same length, item by item.
 *
 * @param a      First key.
 * @param b      Second key.
 * @param count  Number of items.
 * @return Negative, zero or positive as a sorts before, with or after b.
 */

static int key_cmp(const int64_t *a, const int64_t *b, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++) {
		if (a[i] != b[i])
			return a[i] < b[i] ? -1 : 1;
	}

	return 0;
}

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
						const struct context_request *request)
{
	struct context_snapshot *snapshot = context_snapshot_new();
	struct sp_vec *normalized = normalize(self, request->items);
	struct context_item **selected;
	struct excluded_context_item **excluded;
	int64_t available, estimated;
	size_t count, i;

	if (!normalized)
		return NULL;

	available = request->context_limit - request->output_reserve - request->safety_margin;
	if (available < 0)
		available = 0;

	/* Indexed by original position, so the caller's order survives eviction. */

	count = normalized->len;
	selected = SP_NEW_N(struct context_item *, count + 1);
	excluded = SP_NEW_N(struct excluded_context_item *, count + 1);

	for (i = 0; i < count; i++)
		selected[i] = static_cast<struct context_item*>(normalized->items[i]);

	/*
	 * First pass: drop whole groups, cheapest first, until it fits or
	 * nothing is left that may be dropped.
	 */

	while (selected_total(request->fixed_input_tokens, selected, count) > available) {
		struct sp_vec *groups = evictable_groups(selected, count);
		struct evictable_group *lowest = NULL;

		if (!groups->len)
			break;

		for (i = 0; i < groups->len; i++) {
			struct evictable_group *group = static_cast<struct evictable_group*>(groups->items[i]);

			if (!lowest || key_cmp(group->key, lowest->key, 4) < 0)
				lowest = group;
		}

		for (i = 0; i < lowest->indexes->len; i++) {
			size_t index = (size_t)(uintptr_t)lowest->indexes->items[i] - 1;

			excluded[index] = excluded_context_item_new();
			excluded[index]->item = selected[index];
			excluded[index]->reason = exclusion_reason(selected[index]->layer);
			selected[index] = NULL;
		}
	}

	/*
	 * Protected content survives as an item. If protected text alone is
	 * oversized, its text is reduced as a last resort rather than the rule
	 * or state source being silently dropped. Typed, non-truncatable
	 * references stay intact so the provider's tool-call structure holds.
	 */

	while (selected_total(request->fixed_input_tokens, selected, count) > available) {
		struct truncation_decision *decision;
		struct context_item *item = NULL, *shorter;
		int64_t best[4], excess, target, estimate;
		size_t index = 0;
		char *truncated;

		for (i = 0; i < count; i++) {
			struct context_item *candidate = selected[i];
			int64_t key[4];

			if (!candidate || !candidate->truncatable || !*candidate->content ||
			    item_tokens(candidate) <= candidate->token_overhead + 1)
				continue;

			key[0] = candidate->priority;
			key[1] = candidate->freshness;
			key[2] = -item_tokens(candidate);
			key[3] = (int64_t)i;

			if (!item || key_cmp(key, best, 4) < 0) {
				memcpy(best, key, sizeof(best));
				item = candidate;
				index = i;
			}
		}

		if (!item)
			break;

		excess = selected_total(request->fixed_input_tokens, selected, count) - available;
		target = item_tokens(item) - excess;
		if (target < 1)
			target = 1;

		target -= item->token_overhead;
		if (target < 1)
			target = 1;

		truncated = truncate_content(self, item->content, target);
		estimate = self->estimator->estimate(self->estimator->self, truncated);
		if (estimate < 0)
			return NULL;

		estimate += item->token_overhead;

		/*
		 * Truncation that saves nothing would loop forever; the request
		 * is then reported as overflowing rather than silently mangled.
		 */

		if (estimate >= item_tokens(item))
			break;

		shorter = SP_NEW(struct context_item);
		*shorter = *item;
		shorter->content = truncated;
		shorter->token_estimate = spv_int(estimate);
		if (context_item_validate(shorter) < 0)
			return NULL;

		selected[index] = shorter;

		decision = truncation_decision_new();
		decision->item_id = item->item_id;
		decision->original_tokens = item_tokens(item);
		decision->selected_tokens = estimate;
		decision->reason = "protected_or_required_item_truncated";
		sp_vec_push(snapshot->truncation_decisions, decision);
	}

	for (i = 0; i < count; i++) {
		if (selected[i])
			sp_vec_push(snapshot->selected_items, selected[i]);

		if (excluded[i])
			sp_vec_push(snapshot->excluded_items, excluded[i]);
	}

	estimated = selected_total(request->fixed_input_tokens, selected, count);

	snapshot->estimated_input_tokens = estimated;
	snapshot->available_input_tokens = available;
	snapshot->fixed_input_tokens = request->fixed_input_tokens;
	snapshot->layer_statistics =
		layer_statistics(snapshot->selected_items, snapshot->excluded_items);
	snapshot->estimate_is_approximate = self->estimator->approximate;
	snapshot->overflow_tokens = estimated > available ? estimated - available : 0;
	snapshot->context_limit = request->context_limit;
	snapshot->output_reserve = request->output_reserve;
	snapshot->safety_margin = request->safety_margin;

	return snapshot;
}

/**
 * @brief Validates the items and gives each one a token estimate up front.
 *
 * @param self   Engine.
 * @param items  struct context_item *, as the request holds them.
 * @return Copies of the items, each with an estimate; NULL with a pending error.
 * @exception ContextError when an item is missing or invalid, or an
 *            identifier repeats.
 */

static struct sp_vec *normalize(struct context_engine *self, const struct sp_vec *items)
{
	struct sp_vec *result = sp_vec_new();
	struct sp_set *ids = sp_set_new();
	size_t i;

	for (i = 0; items && i < items->len; i++) {
		const struct context_item *item = static_cast<const struct context_item*>(items->items[i]);
		struct context_item *copy;

		if (!item)
			return static_cast<struct sp_vec*>(sp_raise(&ContextError,
					"context requests may contain only ContextItem values"));

		if (context_item_validate(item) < 0)
			return NULL;

		if (!sp_set_add(ids, item->item_id))
			return static_cast<struct sp_vec*>(sp_raise(&ContextError, "duplicate context item id: %s",
					item->item_id));

		copy = SP_NEW(struct context_item);
		*copy = *item;

		if (!copy->token_estimate) {
			int64_t estimate =
				self->estimator->estimate(self->estimator->self, item->content);

			if (estimate < 0)
				return NULL;

			copy->token_estimate = spv_int(estimate + item->token_overhead);
		}

		sp_vec_push(result, copy);
	}

	return result;
}

/**
 * @brief Lists the groups that may be dropped, each with the key deciding the order.
 *
 * Items sharing an eviction group go together: a tool call and its result
 * are only meaningful as a pair, and evicting half would leave the
 * conversation malformed for the provider.
 *
 * @param selected  Items by original position; NULL where one was evicted.
 * @param count     Number of positions.
 * @return struct evictable_group *, in order of first member.
 */

static struct sp_vec *evictable_groups(struct context_item **selected, size_t count)
{
	struct sp_map *grouped = sp_map_new();
	struct sp_vec *result = sp_vec_new();
	const char *name;
	struct sp_vec *members;
	size_t i;

	for (i = 0; i < count; i++) {
		const char *group;

		if (!selected[i])
			continue;

		group = selected[i]->eviction_group;
		if (sp_empty(group))
			group = sp_fmt("item:%zu", i);

		members = static_cast<struct sp_vec*>(sp_map_get(grouped, group));
		if (!members) {
			members = sp_vec_new();
			sp_map_set(grouped, group, members);
		}

		sp_vec_push(members, (void *)(uintptr_t)(i + 1));
	}

	SP_MAP_FOREACH(grouped, name, members) {
		struct evictable_group *group = SP_NEW(struct evictable_group);
		bool protected_ = false;

		(void)name;

		for (i = 0; i < members->len; i++) {
			size_t index = (size_t)(uintptr_t)members->items[i] - 1;
			const struct context_item *item = selected[index];
			int64_t key[4] = { eviction_tier[item->layer], item->priority,
					   item->freshness, (int64_t)index };
			size_t k;

			/* One protected member protects the whole group. */

			if (item->protected_)
				protected_ = true;

			/*
			 * A group is as valuable as its most valuable member, so
			 * the lowest of each; the position breaks ties.
			 */

			for (k = 0; k < 4; k++) {
				if (i == 0 || key[k] < group->key[k])
					group->key[k] = key[k];
			}
		}

		if (protected_)
			continue;

		group->indexes = members;
		sp_vec_push(result, group);
	}

	return result;
}

/**
 * @brief Names why an item of a layer was evicted.
 *
 * @param layer  Layer of the evicted item.
 * @return The exclusion reason recorded in the snapshot.
 */

static const char *exclusion_reason(enum context_layer layer)
{
	if (layer == CONTEXT_LAYER_RECENT_CONVERSATION ||
	    layer == CONTEXT_LAYER_CONVERSATION_SUMMARY)
		return "obsolete_conversation_evicted";

	if (layer == CONTEXT_LAYER_TOOL_EVIDENCE)
		return "redundant_tool_evidence_evicted";

	if (layer == CONTEXT_LAYER_RETRIEVED_CONTEXT)
		return "low_value_retrieval_evicted";

	return "lower_priority_item_evicted";
}

/**
 * @brief Shortens a text to a token target, ending it with the truncation marker.
 *
 * The approximate estimator counts length / ratio + 1, so the largest text
 * that fits N tokens is N * ratio - 1 characters.
 *
 * @param self           Engine.
 * @param content        Text to shorten.
 * @param target_tokens  Tokens the result should fit.
 * @return The shortened text; the start of the marker when even that is too long.
 */

static char *truncate_content(struct context_engine *self, const char *content,
			      int64_t target_tokens)
{
	int64_t chars_per_token = self->estimator->chars_per_token;
	int64_t marker_chars = (int64_t)sp_cplen(TRUNCATION_MARKER);
	int64_t target_chars;

	if (!chars_per_token)
		chars_per_token = 4;

	target_chars = target_tokens * chars_per_token - 1;
	if (target_chars < 1)
		target_chars = 1;

	if (target_chars <= marker_chars)
		return sp_cpslice(TRUNCATION_MARKER, 0, target_chars);

	return sp_cat(sp_cpslice(content, 0, target_chars - marker_chars), TRUNCATION_MARKER,
		      NULL);
}

/**
 * @brief Counts the included and excluded items of every layer.
 *
 * @param selected  struct context_item * kept.
 * @param excluded  struct excluded_context_item * left out.
 * @return Layer name -> struct layer_statistics *, every layer present.
 */

static struct sp_map *layer_statistics(const struct sp_vec *selected,
				       const struct sp_vec *excluded)
{
	struct sp_map *values = sp_map_new();
	struct layer_statistics *current;
	size_t i;

	for (i = 0; i < LAYER_COUNT; i++)
		sp_map_set(values, layer_names[i], layer_statistics_new());

	for (i = 0; i < selected->len; i++) {
		const struct context_item *item = static_cast<const struct context_item*>(selected->items[i]);

		current = static_cast<struct layer_statistics*>(sp_map_get(values, layer_names[item->layer]));
		current->included_items++;
		current->estimated_tokens += item_tokens(item);
	}

	for (i = 0; i < excluded->len; i++) {
		const struct excluded_context_item *entry = static_cast<const struct excluded_context_item*>(excluded->items[i]);

		current = static_cast<struct layer_statistics*>(sp_map_get(values, layer_names[entry->item->layer]));
		current->excluded_items++;
	}

	return values;
}

/**
 * @brief Appends a blank line and a heading to the projection.
 *
 * @param lines    Lines of the projection.
 * @param heading  Heading of the section that starts.
 */

static void add_section(struct sp_strv *lines, const char *heading)
{
	sp_strv_push(lines, "");
	sp_strv_push(lines, heading);
}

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

char *context_engine_working_state_projection(const struct working_state *state)
{
	struct sp_strv *lines;
	struct sp_vec *pending = sp_vec_new();
	struct sp_vec *failures;
	struct plan_step *active, *step;
	const char *step_id;
	size_t i;

	if (!state)
		return static_cast<char*>(sp_raise(&ContextError, "working state projection requires WorkingState"));

	lines = sp_strv_of("\n\n## Current task state", "",
			   sp_fmt("Objective: %s", sp_or(state->objective, "")), NULL);

	if (state->user_constraints->len) {
		add_section(lines, "Constraints:");

		for (i = 0; i < state->user_constraints->len; i++)
			sp_strv_push(lines, sp_fmt("- %s", state->user_constraints->items[i]));
	}

	if (state->acceptance_criteria->len) {
		add_section(lines, "Acceptance criteria:");

		for (i = 0; i < state->acceptance_criteria->len; i++)
			sp_strv_push(lines, sp_fmt("- %s", state->acceptance_criteria->items[i]));
	}

	active = working_state_current_step(state);

	SP_MAP_FOREACH(state->plan_steps, step_id, step) {
		(void)step_id;

		if (step->status == PLAN_STEP_STATUS_PENDING ||
		    step->status == PLAN_STEP_STATUS_BLOCKED)
			sp_vec_push(pending, step);
	}

	if (active || pending->len) {
		add_section(lines, "Plan:");

		if (active) {
			const char *criteria = "";

			if (active->completion_criteria->len)
				criteria = sp_fmt("; done when: %s",
						  sp_join(", ", active->completion_criteria));

			sp_strv_push(lines,
				     sp_fmt("- [active] %s%s", active->description, criteria));
		}

		for (i = 0; i < pending->len; i++) {
			const char *dependencies = "";

			step = static_cast<struct plan_step*>(pending->items[i]);

			if (step->dependencies->len)
				dependencies = sp_fmt("; depends on: %s",
						      sp_join(", ", step->dependencies));

			sp_strv_push(lines, sp_fmt("- [%s] %s%s",
						   plan_step_status_str(step->status),
						   step->description, dependencies));
		}
	}

	failures = working_state_unresolved_failures(state);

	if (failures && failures->len) {
		add_section(lines, "Unresolved failures:");

		for (i = 0; i < failures->len; i++) {
			const struct failure_record *failure = static_cast<const struct failure_record*>(failures->items[i]);

			sp_strv_push(lines,
				     sp_fmt("- %s: %s", failure->category, failure->summary));
		}
	}

	if (state->discoveries->len) {
		add_section(lines, "Grounded discoveries:");

		for (i = 0; i < state->discoveries->len; i++) {
			const struct discovery *discovery = static_cast<const struct discovery*>(state->discoveries->items[i]);
			const char *location = "";

			if (!sp_empty(discovery->file_path)) {
				location = sp_cat(" (", discovery->file_path, NULL);

				if (!sp_empty(discovery->symbol))
					location = sp_cat(location, ": ", discovery->symbol, NULL);

				location = sp_cat(location, ")", NULL);
			}

			sp_strv_push(lines, sp_fmt("- %s%s", discovery->summary, location));
		}
	}

	if (state->verifications->len) {
		const struct verification_record *latest = static_cast<const struct verification_record*>(sp_vec_at(state->verifications, -1));
		const char *summary = "";

		if (!sp_empty(latest->summary))
			summary = sp_cat(" \xE2\x80\x94 ", latest->summary, NULL);

		add_section(lines, "Verification:");
		sp_strv_push(lines,
			     sp_fmt("- %s: %s (%s coverage, mutation generation %lld/%lld)%s",
				    latest->kind, verification_outcome_str(latest->outcome),
				    latest->coverage, (long long)latest->mutation_generation,
				    (long long)state->mutation_generation, summary));
	}

	if (!sp_empty(state->checkpoint_id)) {
		add_section(lines, "Recovery:");
		sp_strv_push(lines, sp_fmt("- checkpoint %s",
					   sp_empty(state->checkpoint_status)
						   ? "unknown" : state->checkpoint_status));
	}

	return sp_join("\n", lines);
}

/**
 * @brief Wraps the working-state projection as a protected context item.
 *
 * @param state  Working state of the task.
 * @return The item, of priority 100 and current; NULL with a pending error.
 * @exception ContextError when state is NULL.
 */

struct context_item *context_engine_working_state_context_item(const struct working_state *state)
{
	struct context_item *item = context_item_new();

	if (!state)
		return static_cast<struct context_item*>(sp_raise(&ContextError, "working state projection requires WorkingState"));

	item->item_id = sp_fmt("working-state:%s", state->task_id);
	item->layer = CONTEXT_LAYER_TASK_WORKING_STATE;
	item->source = "working_state_projection";
	item->content = context_engine_working_state_projection(state);
	item->priority = 100;
	item->freshness = FRESHNESS_CURRENT;
	item->protected_ = true;
	item->inclusion_reason = "authoritative task truth";

	if (!item->content || context_item_validate(item) < 0)
		return NULL;

	return item;
}
