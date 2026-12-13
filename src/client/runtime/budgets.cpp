/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provider-neutral hierarchical runtime budget accounting.
 */

#include <time.h>

#include <client/runtime/budgets.h>

SP_EXC_DEFINE(BudgetError, RuntimeError);
SP_EXC_DEFINE(BudgetExceeded, BudgetError);

static const char *const budget_kind_names[BUDGET_KIND_COUNT] = {
	"primary_model_calls", /* BUDGET_KIND_PRIMARY_MODEL_CALLS */
	"auxiliary_model_calls", /* BUDGET_KIND_AUXILIARY_MODEL_CALLS */
	"model_turns", /* BUDGET_KIND_MODEL_TURNS */
	"tool_calls", /* BUDGET_KIND_TOOL_CALLS */
	"command_executions", /* BUDGET_KIND_COMMAND_EXECUTIONS */
	"input_tokens", /* BUDGET_KIND_INPUT_TOKENS */
	"output_tokens", /* BUDGET_KIND_OUTPUT_TOKENS */
	"child_agent_calls", /* BUDGET_KIND_CHILD_AGENT_CALLS */
	"child_model_turns", /* BUDGET_KIND_CHILD_MODEL_TURNS */
	"wall_time_ms", /* BUDGET_KIND_WALL_TIME_MS */
};
static_assert(BUDGET_KIND_PRIMARY_MODEL_CALLS == 0 &&
	      BUDGET_KIND_AUXILIARY_MODEL_CALLS == 1 && BUDGET_KIND_MODEL_TURNS == 2 &&
	      BUDGET_KIND_TOOL_CALLS == 3 && BUDGET_KIND_COMMAND_EXECUTIONS == 4 &&
	      BUDGET_KIND_INPUT_TOKENS == 5 && BUDGET_KIND_OUTPUT_TOKENS == 6 &&
	      BUDGET_KIND_CHILD_AGENT_CALLS == 7 && BUDGET_KIND_CHILD_MODEL_TURNS == 8 &&
	      BUDGET_KIND_WALL_TIME_MS == 9,
	      "the table follows the order of its enum");

/**
 * @brief Reads the monotonic clock.
 *
 * @return Seconds since an arbitrary fixed point.
 */

static double monotonic_seconds(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief Gives the serialized name of a budget kind.
 *
 * @param kind  Budget kind.
 * @return The name used in snapshots, traces and messages, e.g. "model_turns".
 */

const char *budget_kind_str(enum budget_kind kind)
{
	if ((size_t)kind >= BUDGET_KIND_COUNT)
		return NULL;

	return budget_kind_names[kind];
}

/**
 * @brief Reads a budget kind from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the kind when the name is known.
 * @return true when the name is one of the kinds.
 */

bool budget_kind_parse(const char *text, enum budget_kind *out)
{
	size_t i;

	for (i = 0; i < BUDGET_KIND_COUNT; i++) {
		if (sp_streq(text, budget_kind_names[i])) {
			*out = (enum budget_kind)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Raises BudgetExceeded with its message and payload.
 *
 * @param kind       Budget that ran out.
 * @param component  Component whose manager refused.
 * @return Always NULL.
 * @exception BudgetExceeded always.
 */

void *budget_exceeded_raise(enum budget_kind kind, const char *component)
{
	const char *name = budget_kind_str(kind);
	sp_val *payload = spv_dict_of("kind", spv_str(name), "component", spv_str(component), NULL);

	return sp_raise_with(&BudgetExceeded, payload, "%s %s budget exhausted", component, name);
}

/**
 * @brief Creates a limit.
 *
 * @param amount       Largest total the counter may reach.
 * @param approximate  Whether consumption against it is estimated.
 * @return The limit; NULL with a pending error on failure.
 * @exception ValueError when the amount is negative.
 */

struct budget_limit *budget_limit_new(int64_t amount, bool approximate)
{
	struct budget_limit *self;

	if (amount < 0)
		return static_cast<struct budget_limit*>(sp_raise(&ValueError, "budget limit cannot be negative"));

	self = SP_NEW(struct budget_limit);
	self->amount = amount;
	self->approximate = approximate;

	return self;
}

/**
 * @brief Creates a manager with no consumption.
 *
 * @param component  Name reported in errors and snapshots; NULL means "main".
 * @param limits     Kind name -> struct budget_limit *, taken as is; NULL means
 *                   no limit at all.
 * @return The manager.
 */

struct budget_manager *budget_manager_new(const char *component, struct sp_map *limits)
{
	struct budget_manager *self = SP_NEW(struct budget_manager);

	self->component = component ? component : "main";
	self->limits = limits ? limits : sp_map_new();
	self->consumed = spv_dict();
	self->approximate = sp_set_new();
	self->children = sp_map_new();
	self->started_monotonic = monotonic_seconds();

	return self;
}

/**
 * @brief Builds a manager from the old two-number round and tool limits.
 *
 * Four turns are added to the model allowance for the calls the runtime makes
 * around the loop, which the round count never included.
 *
 * @param component       Name reported in errors and snapshots.
 * @param model_turns     Round limit.
 * @param tool_calls      Tool call limit.
 * @param context_tokens  Approximate input token limit; 0 sets none.
 * @return The manager; NULL with a pending error on failure.
 * @exception ValueError when a resulting limit is negative.
 */

struct budget_manager *budget_manager_from_legacy(const char *component, int64_t model_turns,
						  int64_t tool_calls, int64_t context_tokens)
{
	struct sp_map *limits = sp_map_new();
	struct budget_limit *limit;

	limit = budget_limit_new(model_turns + 4, false);
	if (!limit)
		return NULL;

	sp_map_set(limits, budget_kind_names[BUDGET_KIND_MODEL_TURNS], limit);

	limit = budget_limit_new(model_turns + 4, false);
	if (!limit)
		return NULL;

	sp_map_set(limits, budget_kind_names[BUDGET_KIND_PRIMARY_MODEL_CALLS], limit);

	limit = budget_limit_new(tool_calls, false);
	if (!limit)
		return NULL;

	sp_map_set(limits, budget_kind_names[BUDGET_KIND_TOOL_CALLS], limit);

	if (context_tokens) {
		limit = budget_limit_new(context_tokens, true);
		if (!limit)
			return NULL;

		sp_map_set(limits, budget_kind_names[BUDGET_KIND_INPUT_TOKENS], limit);
	}

	return budget_manager_new(component, limits);
}

/**
 * @brief Maps a child's counter to the parent counter it also debits.
 *
 * A child's model turns count against the parent's child model turns, not
 * its own turns: delegated work is a separate allowance.
 *
 * @param kind  Counter of the child.
 * @param out   Receives the parent's counter.
 * @return false when the kind is not passed on to the parent.
 */

static bool parent_kind_of(enum budget_kind kind, enum budget_kind *out)
{
	switch (kind) {
	case BUDGET_KIND_MODEL_TURNS:
		*out = BUDGET_KIND_CHILD_MODEL_TURNS;

		return true;
	case BUDGET_KIND_PRIMARY_MODEL_CALLS:
	case BUDGET_KIND_AUXILIARY_MODEL_CALLS:
	case BUDGET_KIND_TOOL_CALLS:
	case BUDGET_KIND_COMMAND_EXECUTIONS:
	case BUDGET_KIND_INPUT_TOKENS:
	case BUDGET_KIND_OUTPUT_TOKENS:
		*out = kind;

		return true;
	default:
		return false;
	}
}

/**
 * @brief Charges a counter, and the parent's matching counter with it.
 *
 * The parent is debited first and may itself refuse; nothing is recorded here
 * in that case. A child's model turns count against the parent's child model
 * turns.
 *
 * @param self         Manager.
 * @param kind         Counter to charge.
 * @param amount       Units to add.
 * @param approximate  Whether the amount is an estimate.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when the amount is negative.
 * @exception BudgetExceeded when a limit, the wall time included, would be passed.
 */

int budget_manager_consume(struct budget_manager *self, enum budget_kind kind, int64_t amount,
			   bool approximate)
{
	const char *name = budget_kind_str(kind);
	const struct budget_limit *limit;
	enum budget_kind parent_kind;
	int64_t current;

	if (amount < 0)
		return SP_RAISE_INT(&ValueError, "budget consumption cannot be negative");

	if (budget_manager_check_wall_time(self) < 0)
		return -1;

	current = spv_get_int(self->consumed, name, 0);
	limit = static_cast<const struct budget_limit*>(sp_map_get(self->limits, name));

	if (limit && current + amount > limit->amount) {
		budget_exceeded_raise(kind, self->component);

		return -1;
	}

	/*
	 * The parent is debited first, and may itself refuse. Recording our own
	 * consumption last keeps the two ledgers from disagreeing on a refusal.
	 */

	if (self->parent && parent_kind_of(kind, &parent_kind) &&
	    budget_manager_consume(self->parent, parent_kind, amount, approximate) < 0)
		return -1;

	spv_set_int(self->consumed, name, current + amount);

	/*
	 * Once anything estimated has been counted, the whole counter is an
	 * estimate, and every snapshot of it says so.
	 */

	if (approximate || (limit && limit->approximate))
		sp_set_add(self->approximate, name);

	return 0;
}

/**
 * @brief Gives back units the caller consumed and got nothing for.
 *
 * The counter never goes below zero, and a refund on a kind without a limit
 * does nothing. The parent is refunded the same kind.
 *
 * @param self    Manager.
 * @param kind    Counter to credit.
 * @param amount  Units to give back; a negative amount counts as zero.
 */

void budget_manager_refund(struct budget_manager *self, enum budget_kind kind, int64_t amount)
{
	const char *name = budget_kind_str(kind);
	int64_t left;

	if (!sp_map_has(self->limits, name))
		return;

	left = spv_get_int(self->consumed, name, 0) - (amount > 0 ? amount : 0);
	spv_set_int(self->consumed, name, left > 0 ? left : 0);

	if (self->parent)
		budget_manager_refund(self->parent, kind, amount);
}

/**
 * @brief Fails before an operation without consuming its eventual outcome.
 *
 * @param self    Manager.
 * @param kind    Counter the operation will charge.
 * @param amount  Units it will need.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when the amount is negative.
 * @exception BudgetExceeded when this manager or its parent cannot cover it.
 */

int budget_manager_ensure_available(struct budget_manager *self, enum budget_kind kind,
				    int64_t amount)
{
	const char *name = budget_kind_str(kind);
	const struct budget_limit *limit;
	enum budget_kind parent_kind;

	if (amount < 0)
		return SP_RAISE_INT(&ValueError, "budget check cannot be negative");

	if (budget_manager_check_wall_time(self) < 0)
		return -1;

	limit = static_cast<const struct budget_limit*>(sp_map_get(self->limits, name));

	if (limit && spv_get_int(self->consumed, name, 0) + amount > limit->amount) {
		budget_exceeded_raise(kind, self->component);

		return -1;
	}

	if (self->parent && parent_kind_of(kind, &parent_kind))
		return budget_manager_ensure_available(self->parent, parent_kind, amount);

	return 0;
}

/**
 * @brief Tells how much of a limit is left.
 *
 * @param self  Manager.
 * @param kind  Counter.
 * @return An int value, never negative; NULL when the kind has no limit.
 */

sp_val *budget_manager_remaining(const struct budget_manager *self, enum budget_kind kind)
{
	const char *name = budget_kind_str(kind);
	const struct budget_limit *limit = static_cast<const struct budget_limit*>(sp_map_get(self->limits, name));
	int64_t left;

	if (!limit)
		return NULL;

	left = limit->amount - spv_get_int(self->consumed, name, 0);

	return spv_int(left > 0 ? left : 0);
}

/**
 * @brief Carves a child allowance out of this budget.
 *
 * Costs one child agent call. An allowance the parent cannot cover is refused
 * up front rather than part-way through the child's run.
 *
 * @param self           Parent manager.
 * @param allocation_id  Key of the child in @c children; must be new and not empty.
 * @param component      Name of the child manager.
 * @param limits         Kind name -> struct budget_limit * of the child.
 * @return The child manager; NULL with a pending error on failure.
 * @exception BudgetError when the identifier is empty or already used.
 * @exception BudgetExceeded when the parent has no room for the child.
 */

struct budget_manager *budget_manager_allocate_child(struct budget_manager *self,
						     const char *allocation_id,
						     const char *component,
						     struct sp_map *limits)
{
	static const enum budget_kind pairs[][2] = {
		{ BUDGET_KIND_MODEL_TURNS, BUDGET_KIND_CHILD_MODEL_TURNS },
		{ BUDGET_KIND_PRIMARY_MODEL_CALLS, BUDGET_KIND_PRIMARY_MODEL_CALLS },
		{ BUDGET_KIND_TOOL_CALLS, BUDGET_KIND_TOOL_CALLS },
	};
	struct budget_manager *child;
	struct sp_map *normalized;
	size_t i;

	if (sp_empty(allocation_id) || sp_map_has(self->children, allocation_id))
		return static_cast<struct budget_manager*>(sp_raise(&BudgetError, "child allocation identifier must be unique"));

	if (budget_manager_consume(self, BUDGET_KIND_CHILD_AGENT_CALLS, 1, false) < 0)
		return NULL;

	normalized = limits ? sp_map_copy(limits) : sp_map_new();

	/*
	 * Refused up front rather than part-way through the child's run: an
	 * allowance the parent cannot cover would fail at an arbitrary point.
	 */

	for (i = 0; i < SP_ARRAY_LEN(pairs); i++) {
		const struct budget_limit *requested =
			static_cast<const struct budget_limit*>(sp_map_get(normalized, budget_kind_str(pairs[i][0])));
		const sp_val *remaining = budget_manager_remaining(self, pairs[i][1]);

		if (requested && remaining && requested->amount > spv_as_int(remaining, 0)) {
			budget_exceeded_raise(pairs[i][1], self->component);

			return NULL;
		}
	}

	child = budget_manager_new(component, normalized);
	child->parent = self;
	sp_map_set(self->children, allocation_id, child);

	return child;
}

/**
 * @brief Updates the wall-time counter and enforces its limit.
 *
 * Does nothing when no wall-time limit is set.
 *
 * @param self  Manager.
 * @return 0, or -1 with a pending error.
 * @exception BudgetExceeded when the elapsed time passes the limit.
 */

int budget_manager_check_wall_time(struct budget_manager *self)
{
	const char *name = budget_kind_names[BUDGET_KIND_WALL_TIME_MS];
	const struct budget_limit *limit = static_cast<const struct budget_limit*>(sp_map_get(self->limits, name));
	int64_t elapsed;

	if (!limit)
		return 0;

	/*
	 * The offset carries the time already elapsed before a resume, so a
	 * restored budget does not restart the clock at zero.
	 */

	elapsed = self->wall_offset_ms +
		  (int64_t)((monotonic_seconds() - self->started_monotonic) * 1000);
	spv_set_int(self->consumed, name, elapsed);

	if (elapsed > limit->amount) {
		budget_exceeded_raise(BUDGET_KIND_WALL_TIME_MS, self->component);

		return -1;
	}

	return 0;
}

/**
 * @brief Snapshots the manager and its children.
 *
 * @param self  Manager.
 * @return A dict with "schema_version", "component", "limits", "consumed",
 *         "approximate" (sorted) and "children".
 */

sp_val *budget_manager_to_val(const struct budget_manager *self)
{
	sp_val *limits = spv_dict(), *consumed = spv_dict(), *children = spv_dict();
	const struct budget_manager *child;
	const struct budget_limit *limit;
	const char *key;
	sp_val *value;

	SP_MAP_FOREACH(self->limits, key, limit)
		spv_set(limits, key, spv_dict_of("amount", spv_int(limit->amount),
						 "approximate", spv_bool(limit->approximate), NULL));

	SPV_DICT_FOREACH(self->consumed, key, value)
		spv_set(consumed, key, value);

	SP_MAP_FOREACH(self->children, key, child)
		spv_set(children, key, budget_manager_to_val(child));

	return spv_dict_of("schema_version", spv_int(1),
			   "component", spv_str(self->component),
			   "limits", limits,
			   "consumed", consumed,
			   "approximate", spv_from_strv(sp_set_sorted(self->approximate)),
			   "children", children, NULL);
}

/**
 * @brief Names the type of a value in the wording of type errors.
 *
 * @param v  Any value.
 * @return The type name, e.g. "NoneType" or "dict".
 */

static const char *type_name(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	default:
		return "object";
	}
}

/**
 * @brief Converts a snapshot value to an integer.
 *
 * A number is truncated, a string is parsed as a decimal integer.
 *
 * @param v    Value to convert.
 * @param out  Receives the integer.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when a string does not hold an integer.
 * @exception TypeError when the value is neither a number nor a string.
 */

static int to_int(const sp_val *v, int64_t *out)
{
	switch (spv_kind(v)) {
	case SPV_BOOL:
	case SPV_INT:
	case SPV_FLOAT:
		*out = spv_as_int(v, 0);

		return 0;
	case SPV_STR:
		if (sp_parse_int(spv_as_str(v), out))
			return 0;

		return SP_RAISE_INT(&ValueError, "invalid literal for int() with base 10: %s",
				    sp_repr(spv_as_str(v)));
	default:
		return SP_RAISE_INT(&TypeError,
				    "int() argument must be a string, a bytes-like object or a "
				    "real number, not '%s'", type_name(v));
	}
}

/**
 * @brief Reads a budget kind written in a snapshot.
 *
 * @param text  Serialized kind name.
 * @param out   Receives the kind.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when the name is not a budget kind.
 */

static int kind_of(const char *text, enum budget_kind *out)
{
	if (budget_kind_parse(text, out))
		return 0;

	return SP_RAISE_INT(&ValueError, "%s is not a valid BudgetKind", sp_repr(text));
}

/**
 * @brief Reads a dict-valued entry of a snapshot.
 *
 * @param raw  Snapshot.
 * @param key  Entry name.
 * @return The dict, an empty one when the entry is absent; NULL with a
 *         pending error on failure.
 * @exception TypeError when the entry is present and not a dict.
 */

static const sp_val *dict_entry(const sp_val *raw, const char *key)
{
	const sp_val *value;

	if (!spv_has(raw, key))
		return spv_dict();

	value = spv_get(raw, key);

	if (!spv_is_dict(value))
		return static_cast<const sp_val*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(value)));

	return value;
}

/**
 * @brief Rebuilds a manager from a snapshot whose version was checked.
 *
 * @param raw  Snapshot dict.
 * @return The manager; NULL with a pending error on failure.
 * @exception KeyError, TypeError, ValueError on a malformed entry.
 * @exception BudgetError when a child snapshot is refused.
 */

static struct budget_manager *restore(const sp_val *raw)
{
	struct sp_map *limits = sp_map_new();
	struct budget_manager *manager, *child;
	const sp_val *entries, *value;
	struct budget_limit *limit;
	enum budget_kind kind;
	const char *key;
	int64_t amount;

	entries = dict_entry(raw, "limits");
	if (!entries)
		return NULL;

	SPV_DICT_FOREACH(entries, key, value) {
		if (kind_of(key, &kind) < 0)
			return NULL;

		if (!spv_is_dict(value))
			return static_cast<struct budget_manager*>(sp_raise(&TypeError, "'%s' object is not subscriptable",
					type_name(value)));

		if (!spv_has(value, "amount"))
			return static_cast<struct budget_manager*>(sp_raise(&KeyError, "'amount'"));

		if (to_int(spv_get(value, "amount"), &amount) < 0)
			return NULL;

		limit = budget_limit_new(amount, spv_truthy(spv_get(value, "approximate")));
		if (!limit)
			return NULL;

		sp_map_set(limits, budget_kind_str(kind), limit);
	}

	if (!spv_has(raw, "component"))
		return static_cast<struct budget_manager*>(sp_raise(&KeyError, "'component'"));

	manager = budget_manager_new(spv_to_str(spv_get(raw, "component")), limits);

	entries = dict_entry(raw, "consumed");
	if (!entries)
		return NULL;

	SPV_DICT_FOREACH(entries, key, value) {
		if (kind_of(key, &kind) < 0 || to_int(value, &amount) < 0)
			return NULL;

		spv_set_int(manager->consumed, budget_kind_str(kind), amount);
	}

	if (spv_has(raw, "approximate")) {
		entries = spv_get(raw, "approximate");

		if (!spv_is_list(entries))
			return static_cast<struct budget_manager*>(sp_raise(&TypeError, "'%s' object is not iterable",
					type_name(entries)));

		SPV_LIST_FOREACH(entries, value) {
			if (!spv_is_str(value))
				return static_cast<struct budget_manager*>(sp_raise(&ValueError, "%s is not a valid BudgetKind",
						spv_repr(value)));

			if (kind_of(spv_as_str(value), &kind) < 0)
				return NULL;

			sp_set_add(manager->approximate, budget_kind_str(kind));
		}
	}

	manager->wall_offset_ms = spv_get_int(manager->consumed,
					      budget_kind_names[BUDGET_KIND_WALL_TIME_MS], 0);

	entries = dict_entry(raw, "children");
	if (!entries)
		return NULL;

	SPV_DICT_FOREACH(entries, key, value) {
		child = budget_manager_from_val(value);
		if (!child)
			return NULL;

		child->parent = manager;
		sp_map_set(manager->children, key, child);
	}

	return manager;
}

/**
 * @brief Restores a manager from a snapshot.
 *
 * The wall time already consumed carries over, so a restored budget does not
 * restart its clock at zero.
 *
 * @param raw  Snapshot written by budget_manager_to_val().
 * @return The manager; NULL with a pending error on failure.
 * @exception BudgetError when the snapshot is malformed or of another version.
 */

struct budget_manager *budget_manager_from_val(const sp_val *raw)
{
	struct budget_manager *manager;

	if (!spv_is_dict(raw) || !spv_eq(spv_get(raw, "schema_version"), spv_int(1)))
		return static_cast<struct budget_manager*>(sp_raise(&BudgetError, "unsupported or malformed budget snapshot"));

	manager = restore(raw);

	if (!manager && (sp_err_is(&KeyError) || sp_err_is(&TypeError) || sp_err_is(&ValueError)))
		return static_cast<struct budget_manager*>(sp_raise(&BudgetError, "malformed budget snapshot: %s", sp_err_msg()));

	return manager;
}

/**
 * @brief Reports every kind, limited or not.
 *
 * @param self  Manager.
 * @return A dict: kind name -> {"allocated", "consumed", "remaining",
 *         "approximate"}, in the order of the kinds.
 */

sp_val *budget_manager_metrics(const struct budget_manager *self)
{
	sp_val *metrics = spv_dict();
	size_t i;

	for (i = 0; i < BUDGET_KIND_COUNT; i++) {
		const char *name = budget_kind_names[i];
		const struct budget_limit *limit = static_cast<const struct budget_limit*>(sp_map_get(self->limits, name));

		spv_set(metrics, name,
			spv_dict_of("allocated", limit ? spv_int(limit->amount) : NULL,
				    "consumed", spv_int(spv_get_int(self->consumed, name, 0)),
				    "remaining", budget_manager_remaining(self, (enum budget_kind)i),
				    "approximate", spv_bool(sp_set_has(self->approximate, name)),
				    NULL));
	}

	return metrics;
}
