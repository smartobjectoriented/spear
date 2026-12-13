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
	Vec *indexes;  /**< positions of the members, as (void *)(index + 1) */
};

static Vec *normalize(ContextEngine *self, const Vec *items);
static Vec *evictable_groups(ContextItem **selected, size_t count);
static const char *exclusion_reason(enum context_layer layer);
static char *truncate_content(ContextEngine *self, const char *content,
			      int64_t target_tokens);
static Map *layer_statistics(const Vec *selected,
				       const Vec *excluded);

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

ApproximateTokenEstimator *ApproximateTokenEstimator::create()
{
	ApproximateTokenEstimator *self = SP_NEW(ApproximateTokenEstimator);

	self->chars_per_token = 3;
	self->approximate = true;

	return self;
}

/**
 * @brief Estimates the tokens of a text.
 *
 * @param content  Text to measure, in code points.
 * @return 0 for an empty text, else length / chars_per_token + 1; -1 on error.
 * @exception ContextError when content is NULL.
 */

int64_t ApproximateTokenEstimator::estimate(const char *content) const
{
	if (!content)
		return SP_RAISE_INT(&ContextError, "token estimation requires text content");

	if (!*content)
		return 0;

	return (int64_t)sp_cplen(content) / this->chars_per_token + 1;
}

/**
 * @brief Calls the approximate estimator through the estimator interface.
 *
 * @param self     The ApproximateTokenEstimator.
 * @param content  Text to measure.
 * @return The token count; -1 with a pending error.
 */

static int64_t approximate_estimate_thunk(void *self, const char *content)
{
	return (static_cast<const ApproximateTokenEstimator*>(self))->estimate(content);
}

/**
 * @brief Presents an approximate estimator through the estimator interface.
 *
 * @param self  Estimator.
 * @return The interface the engine takes.
 */

struct token_estimator *
approximate_token_estimator_as_estimator(ApproximateTokenEstimator *self)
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
 * ContextItem::validate(): an item is only usable once it has passed.
 *
 * @return An item of priority 50, recent, unprotected, truncatable, with no
 *         estimate and the inclusion reason "available context".
 */

ContextItem *ContextItem::create()
{
	ContextItem *self = SP_NEW(ContextItem);

	self->priority = 50;
	self->freshness = FRESHNESS_RECENT;
	self->inclusion_reason = "available context";
	self->truncatable = true;

	return self;
}

/**
 * @brief Checks the invariants every item must hold.
 *
 * @return 0 when the item is valid, -1 otherwise.
 * @exception ContextError naming the first field that is wrong.
 */

int ContextItem::validate() const
{
	if (sp_empty(this->item_id) || sp_empty(sp_strip(this->item_id)))
		return SP_RAISE_INT(&ContextError, "context item id must be a non-empty string");

	if (!context_layer_str(this->layer))
		return SP_RAISE_INT(&ContextError, "context item layer must be a ContextLayer");

	if (sp_empty(this->source) || sp_empty(sp_strip(this->source)))
		return SP_RAISE_INT(&ContextError,
				    "context item source must be a non-empty string");

	if (!this->content)
		return SP_RAISE_INT(&ContextError, "context item content must be text");

	if (!*this->content && !this->reference)
		return SP_RAISE_INT(&ContextError, "context item needs content or a reference");

	if (this->priority < 0 || this->priority > 100)
		return SP_RAISE_INT(&ContextError,
				    "context item priority must be between 0 and 100");

	if (!freshness_str(this->freshness))
		return SP_RAISE_INT(&ContextError, "context item freshness must be a Freshness");

	if (this->token_estimate &&
	    (!spv_is_int(this->token_estimate) || spv_as_int(this->token_estimate, 0) < 0))
		return SP_RAISE_INT(&ContextError, "token estimate must be null or non-negative");

	if (this->token_overhead < 0)
		return SP_RAISE_INT(&ContextError, "token overhead must be non-negative");

	if (sp_empty(this->inclusion_reason))
		return SP_RAISE_INT(&ContextError, "inclusion reason must be a non-empty string");

	if (this->eviction_group && !*this->eviction_group)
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

ContextRequest *ContextRequest::create()
{
	ContextRequest *self = SP_NEW(ContextRequest);

	self->items = Vec::create();
	self->context_limit = 32768;
	self->output_reserve = 8192;
	self->safety_margin = 768;

	return self;
}

/**
 * @brief Checks the invariants every request must hold.
 *
 * @return 0 when the request is valid, -1 otherwise.
 * @exception ContextError naming the first field that is wrong.
 */

int ContextRequest::validate() const
{
	const struct {
		const char *name;
		int64_t value;
	} fields[] = {
		{ "context_limit", this->context_limit },
		{ "output_reserve", this->output_reserve },
		{ "safety_margin", this->safety_margin },
		{ "fixed_input_tokens", this->fixed_input_tokens },
	};
	size_t i;

	if (!this->items)
		return SP_RAISE_INT(&ContextError, "context request items must be a tuple");

	for (i = 0; i < SP_ARRAY_LEN(fields); i++) {
		if (fields[i].value < 0)
			return SP_RAISE_INT(&ContextError, "%s must be a non-negative integer",
					    fields[i].name);
	}

	if (this->context_limit < 1)
		return SP_RAISE_INT(&ContextError, "context_limit must be positive");

	return 0;
}

/**
 * @brief Allocates an empty exclusion record.
 *
 * @return A zeroed record.
 */

ExcludedContextItem *ExcludedContextItem::create()
{
	return SP_NEW(ExcludedContextItem);
}

/**
 * @brief Allocates an empty truncation record.
 *
 * @return A zeroed record.
 */

TruncationDecision *TruncationDecision::create()
{
	return SP_NEW(TruncationDecision);
}

/**
 * @brief Allocates statistics with every counter at zero.
 *
 * @return The statistics.
 */

LayerStatistics *LayerStatistics::create()
{
	return SP_NEW(LayerStatistics);
}

/**
 * @brief Allocates an empty snapshot.
 *
 * @return A snapshot with empty collections and zeroed counters.
 */

ContextSnapshot *ContextSnapshot::create()
{
	ContextSnapshot *self = SP_NEW(ContextSnapshot);

	self->selected_items = Vec::create();
	self->excluded_items = Vec::create();
	self->layer_statistics = Map::create();
	self->truncation_decisions = Vec::create();

	return self;
}

/**
 * @brief Tells whether the selection fits the window.
 *
 * @return true when nothing overflows.
 */

bool ContextSnapshot::within_budget() const
{
	return this->overflow_tokens == 0;
}

/**
 * @brief Creates an engine.
 *
 * @param estimator  Token estimator; NULL selects the approximate one.
 * @return The engine.
 */

ContextEngine *ContextEngine::create(struct token_estimator *estimator)
{
	ContextEngine *self = SP_NEW(ContextEngine);

	self->estimator = estimator ? estimator
				    : approximate_token_estimator_as_estimator(
					      ApproximateTokenEstimator::create());

	return self;
}

/**
 * @brief Gives the token estimate of an item, 0 while it has none.
 *
 * @param item  Item.
 * @return The estimate.
 */

static int64_t item_tokens(const ContextItem *item)
{
	return spv_as_int(item->token_estimate, 0);
}

/**
 * @brief Estimates the input size of a request before eviction or truncation.
 *
 * @param request  Request to measure.
 * @return Fixed input tokens plus every item's estimate; -1 on error.
 * @exception ContextError when an item is invalid or an identifier repeats.
 */

int64_t ContextEngine::estimate_request_tokens(const ContextRequest *request)
{
	Vec *normalized = normalize(this, request->items);
	int64_t total = request->fixed_input_tokens;
	size_t i;

	if (!normalized)
		return -1;

	for (i = 0; i < normalized->len; i++)
		total += item_tokens(SP_VEC_AT(ContextItem, normalized, i));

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

static int64_t selected_total(int64_t fixed, ContextItem **selected, size_t count)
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
 * @param request  Request to compose.
 * @return The snapshot; NULL with a pending error on failure.
 * @exception ContextError when an item is invalid or an identifier repeats.
 */

ContextSnapshot *ContextEngine::compose(const ContextRequest *request)
{
	ContextSnapshot *snapshot = ContextSnapshot::create();
	Vec *normalized = normalize(this, request->items);
	ContextItem **selected;
	ExcludedContextItem **excluded;
	int64_t available, estimated;
	size_t count, i;

	if (!normalized)
		return NULL;

	available = request->context_limit - request->output_reserve - request->safety_margin;
	if (available < 0)
		available = 0;

	/* Indexed by original position, so the caller's order survives eviction. */

	count = normalized->len;
	selected = SP_NEW_N(ContextItem *, count + 1);
	excluded = SP_NEW_N(ExcludedContextItem *, count + 1);

	for (i = 0; i < count; i++)
		selected[i] = static_cast<ContextItem*>(normalized->items[i]);

	/*
	 * First pass: drop whole groups, cheapest first, until it fits or
	 * nothing is left that may be dropped.
	 */

	while (selected_total(request->fixed_input_tokens, selected, count) > available) {
		Vec *groups = evictable_groups(selected, count);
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

			excluded[index] = ExcludedContextItem::create();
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
		TruncationDecision *decision;
		ContextItem *item = NULL, *shorter;
		int64_t best[4], excess, target, estimate;
		size_t index = 0;
		char *truncated;

		for (i = 0; i < count; i++) {
			ContextItem *candidate = selected[i];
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

		truncated = truncate_content(this, item->content, target);
		estimate = this->estimator->estimate(this->estimator->self, truncated);
		if (estimate < 0)
			return NULL;

		estimate += item->token_overhead;

		/*
		 * Truncation that saves nothing would loop forever; the request
		 * is then reported as overflowing rather than silently mangled.
		 */

		if (estimate >= item_tokens(item))
			break;

		shorter = SP_NEW(ContextItem);
		*shorter = *item;
		shorter->content = truncated;
		shorter->token_estimate = spv_int(estimate);
		if (shorter->validate() < 0)
			return NULL;

		selected[index] = shorter;

		decision = TruncationDecision::create();
		decision->item_id = item->item_id;
		decision->original_tokens = item_tokens(item);
		decision->selected_tokens = estimate;
		decision->reason = "protected_or_required_item_truncated";
		snapshot->truncation_decisions->push(decision);
	}

	for (i = 0; i < count; i++) {
		if (selected[i])
			snapshot->selected_items->push(selected[i]);

		if (excluded[i])
			snapshot->excluded_items->push(excluded[i]);
	}

	estimated = selected_total(request->fixed_input_tokens, selected, count);

	snapshot->estimated_input_tokens = estimated;
	snapshot->available_input_tokens = available;
	snapshot->fixed_input_tokens = request->fixed_input_tokens;
	snapshot->layer_statistics =
		layer_statistics(snapshot->selected_items, snapshot->excluded_items);
	snapshot->estimate_is_approximate = this->estimator->approximate;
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
 * @param items  ContextItem *, as the request holds them.
 * @return Copies of the items, each with an estimate; NULL with a pending error.
 * @exception ContextError when an item is missing or invalid, or an
 *            identifier repeats.
 */

static Vec *normalize(ContextEngine *self, const Vec *items)
{
	Vec *result = Vec::create();
	Set *ids = Set::create();
	size_t i;

	for (i = 0; items && i < items->len; i++) {
		const ContextItem *item = static_cast<const ContextItem*>(items->items[i]);
		ContextItem *copy;

		if (!item)
			return static_cast<Vec*>(sp_raise(&ContextError,
					"context requests may contain only ContextItem values"));

		if (item->validate() < 0)
			return NULL;

		if (!Set::add(ids, item->item_id))
			return static_cast<Vec*>(sp_raise(&ContextError, "duplicate context item id: %s",
					item->item_id));

		copy = SP_NEW(ContextItem);
		*copy = *item;

		if (!copy->token_estimate) {
			int64_t estimate =
				self->estimator->estimate(self->estimator->self, item->content);

			if (estimate < 0)
				return NULL;

			copy->token_estimate = spv_int(estimate + item->token_overhead);
		}

		result->push(copy);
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

static Vec *evictable_groups(ContextItem **selected, size_t count)
{
	Map *grouped = Map::create();
	Vec *result = Vec::create();
	const char *name;
	Vec *members;
	size_t i;

	for (i = 0; i < count; i++) {
		const char *group;

		if (!selected[i])
			continue;

		group = selected[i]->eviction_group;
		if (sp_empty(group))
			group = sp_fmt("item:%zu", i);

		members = static_cast<Vec*>(grouped->get(group));
		if (!members) {
			members = Vec::create();
			grouped->set(group, members);
		}

		members->push((void *)(uintptr_t)(i + 1));
	}

	SP_MAP_FOREACH(grouped, name, members) {
		struct evictable_group *group = SP_NEW(struct evictable_group);
		bool protected_ = false;

		(void)name;

		for (i = 0; i < members->len; i++) {
			size_t index = (size_t)(uintptr_t)members->items[i] - 1;
			const ContextItem *item = selected[index];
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
		result->push(group);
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

static char *truncate_content(ContextEngine *self, const char *content,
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
 * @param selected  ContextItem * kept.
 * @param excluded  ExcludedContextItem * left out.
 * @return Layer name -> LayerStatistics *, every layer present.
 */

static Map *layer_statistics(const Vec *selected,
				       const Vec *excluded)
{
	Map *values = Map::create();
	LayerStatistics *current;
	size_t i;

	for (i = 0; i < LAYER_COUNT; i++)
		values->set(layer_names[i], LayerStatistics::create());

	for (i = 0; i < selected->len; i++) {
		const ContextItem *item = static_cast<const ContextItem*>(selected->items[i]);

		current = static_cast<LayerStatistics*>(values->get(layer_names[item->layer]));
		current->included_items++;
		current->estimated_tokens += item_tokens(item);
	}

	for (i = 0; i < excluded->len; i++) {
		const ExcludedContextItem *entry = static_cast<const ExcludedContextItem*>(excluded->items[i]);

		current = static_cast<LayerStatistics*>(values->get(layer_names[entry->item->layer]));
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

static void add_section(Strv *lines, const char *heading)
{
	lines->push("");
	lines->push(heading);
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

char *ContextEngine::working_state_projection(const WorkingState *state)
{
	Strv *lines;
	Vec *pending = Vec::create();
	Vec *failures;
	PlanStep *active, *step;
	const char *step_id;
	size_t i;

	if (!state)
		return static_cast<char*>(sp_raise(&ContextError, "working state projection requires WorkingState"));

	lines = Strv::of("\n\n## Current task state", "",
			   sp_fmt("Objective: %s", sp_or(state->objective, "")), NULL);

	if (state->user_constraints->len) {
		add_section(lines, "Constraints:");

		for (i = 0; i < state->user_constraints->len; i++)
			lines->push(sp_fmt("- %s", state->user_constraints->items[i]));
	}

	if (state->acceptance_criteria->len) {
		add_section(lines, "Acceptance criteria:");

		for (i = 0; i < state->acceptance_criteria->len; i++)
			lines->push(sp_fmt("- %s", state->acceptance_criteria->items[i]));
	}

	active = state->current_step();

	SP_MAP_FOREACH(state->plan_steps, step_id, step) {
		(void)step_id;

		if (step->status == PLAN_STEP_STATUS_PENDING ||
		    step->status == PLAN_STEP_STATUS_BLOCKED)
			pending->push(step);
	}

	if (active || pending->len) {
		add_section(lines, "Plan:");

		if (active) {
			const char *criteria = "";

			if (active->completion_criteria->len)
				criteria = sp_fmt("; done when: %s",
						  sp_join(", ", active->completion_criteria));

			lines->push(
				     sp_fmt("- [active] %s%s", active->description, criteria));
		}

		for (i = 0; i < pending->len; i++) {
			const char *dependencies = "";

			step = static_cast<PlanStep*>(pending->items[i]);

			if (step->dependencies->len)
				dependencies = sp_fmt("; depends on: %s",
						      sp_join(", ", step->dependencies));

			lines->push(sp_fmt("- [%s] %s%s",
						   PlanStep::status_str(step->status),
						   step->description, dependencies));
		}
	}

	failures = state->unresolved_failures();

	if (failures && failures->len) {
		add_section(lines, "Unresolved failures:");

		for (i = 0; i < failures->len; i++) {
			const FailureRecord *failure = static_cast<const FailureRecord*>(failures->items[i]);

			lines->push(
				     sp_fmt("- %s: %s", failure->category, failure->summary));
		}
	}

	if (state->discoveries->len) {
		add_section(lines, "Grounded discoveries:");

		for (i = 0; i < state->discoveries->len; i++) {
			const Discovery *discovery = static_cast<const Discovery*>(state->discoveries->items[i]);
			const char *location = "";

			if (!sp_empty(discovery->file_path)) {
				location = sp_cat(" (", discovery->file_path, NULL);

				if (!sp_empty(discovery->symbol))
					location = sp_cat(location, ": ", discovery->symbol, NULL);

				location = sp_cat(location, ")", NULL);
			}

			lines->push(sp_fmt("- %s%s", discovery->summary, location));
		}
	}

	if (state->verifications->len) {
		const VerificationRecord *latest = static_cast<const VerificationRecord*>(Vec::at(state->verifications, -1));
		const char *summary = "";

		if (!sp_empty(latest->summary))
			summary = sp_cat(" \xE2\x80\x94 ", latest->summary, NULL);

		add_section(lines, "Verification:");
		lines->push(
			     sp_fmt("- %s: %s (%s coverage, mutation generation %lld/%lld)%s",
				    latest->kind, verification_outcome_str(latest->outcome),
				    latest->coverage, (long long)latest->mutation_generation,
				    (long long)state->mutation_generation, summary));
	}

	if (!sp_empty(state->checkpoint_id)) {
		add_section(lines, "Recovery:");
		lines->push(sp_fmt("- checkpoint %s",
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

ContextItem *ContextEngine::working_state_context_item(const WorkingState *state)
{
	ContextItem *item = ContextItem::create();

	if (!state)
		return static_cast<ContextItem*>(sp_raise(&ContextError, "working state projection requires WorkingState"));

	item->item_id = sp_fmt("working-state:%s", state->task_id);
	item->layer = CONTEXT_LAYER_TASK_WORKING_STATE;
	item->source = "working_state_projection";
	item->content = ContextEngine::working_state_projection(state);
	item->priority = 100;
	item->freshness = FRESHNESS_CURRENT;
	item->protected_ = true;
	item->inclusion_reason = "authoritative task truth";

	if (!item->content || item->validate() < 0)
		return NULL;

	return item;
}
