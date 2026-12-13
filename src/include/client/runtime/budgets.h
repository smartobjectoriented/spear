/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provider-neutral hierarchical runtime budget accounting.
 *
 * A manager is a small set of counters with optional limits. A child manager
 * carved out of a parent debits both its own allowance and the parent's.
 */

#ifndef RUNTIME_BUDGETS_H
#define RUNTIME_BUDGETS_H

#include <common/sp.h>

/**
 * @brief What a budget counts.
 */

enum budget_kind {
	BUDGET_KIND_PRIMARY_MODEL_CALLS,
	BUDGET_KIND_AUXILIARY_MODEL_CALLS,
	BUDGET_KIND_MODEL_TURNS,
	BUDGET_KIND_TOOL_CALLS,
	BUDGET_KIND_COMMAND_EXECUTIONS,
	BUDGET_KIND_INPUT_TOKENS,
	BUDGET_KIND_OUTPUT_TOKENS,
	BUDGET_KIND_CHILD_AGENT_CALLS,
	BUDGET_KIND_CHILD_MODEL_TURNS,
	BUDGET_KIND_WALL_TIME_MS,
};

/** Number of budget kinds, for iterating over all of them in declaration order. */

#define BUDGET_KIND_COUNT 10

/**
 * @brief Gives the serialized name of a budget kind.
 *
 * @param kind  Budget kind.
 * @return The name used in snapshots, traces and messages, e.g. "model_turns".
 */

const char *budget_kind_str(enum budget_kind kind);

/**
 * @brief Reads a budget kind from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the kind when the name is known.
 * @return true when the name is one of the kinds.
 */

bool budget_kind_parse(const char *text, enum budget_kind *out);

/** Base of the budget errors; derives from RuntimeError. */

SP_EXC_DECLARE(BudgetError);

/**
 * A limit was reached; derives from BudgetError.
 *
 * The message is "<component> <kind> budget exhausted" and the payload is a
 * dict with "kind" (the serialized kind name) and "component".
 */

SP_EXC_DECLARE(BudgetExceeded);

/**
 * @brief Raises BudgetExceeded with its message and payload.
 *
 * @param kind       Budget that ran out.
 * @param component  Component whose manager refused.
 * @return Always NULL.
 * @exception BudgetExceeded always.
 */

void *budget_exceeded_raise(enum budget_kind kind, const char *component);

/**
 * @brief One limit of a manager.
 */

struct budget_limit {
	int64_t amount;
	bool approximate;	/**< The counter measured against it is an estimate. */
};

/**
 * @brief Creates a limit.
 *
 * @param amount       Largest total the counter may reach.
 * @param approximate  Whether consumption against it is estimated.
 * @return The limit; NULL with a pending error on failure.
 * @exception ValueError when the amount is negative.
 */

struct budget_limit *budget_limit_new(int64_t amount, bool approximate);

/**
 * @brief Counter set with an optional parent allocation.
 *
 * Token counters may be estimates; that fact is retained in snapshots. The
 * maps are keyed by the serialized kind name and keep insertion order, which
 * is the order of the snapshot.
 */

struct budget_manager {
	const char *component;
	struct sp_map *limits;		/**< Kind name -> struct budget_limit *. */
	sp_val *consumed;		/**< Dict: kind name -> int. */
	struct sp_set *approximate;	/**< Kind names whose counter is an estimate. */
	struct sp_map *children;	/**< Allocation id -> struct budget_manager *. */
	double started_monotonic;	/**< Monotonic clock, in seconds, at creation. */
	struct budget_manager *parent;	/**< Internal: debited along with this one. */
	int64_t wall_offset_ms;		/**< Internal: wall time spent before a resume. */
};

/**
 * @brief Creates a manager with no consumption.
 *
 * @param component  Name reported in errors and snapshots; NULL means "main".
 * @param limits     Kind name -> struct budget_limit *, taken as is; NULL means
 *                   no limit at all.
 * @return The manager.
 */

struct budget_manager *budget_manager_new(const char *component, struct sp_map *limits);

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
						  int64_t tool_calls, int64_t context_tokens);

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
			   bool approximate);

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

void budget_manager_refund(struct budget_manager *self, enum budget_kind kind, int64_t amount);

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
				    int64_t amount);

/**
 * @brief Tells how much of a limit is left.
 *
 * @param self  Manager.
 * @param kind  Counter.
 * @return An int value, never negative; NULL when the kind has no limit.
 */

sp_val *budget_manager_remaining(const struct budget_manager *self, enum budget_kind kind);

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
						     struct sp_map *limits);

/**
 * @brief Updates the wall-time counter and enforces its limit.
 *
 * Does nothing when no wall-time limit is set.
 *
 * @param self  Manager.
 * @return 0, or -1 with a pending error.
 * @exception BudgetExceeded when the elapsed time passes the limit.
 */

int budget_manager_check_wall_time(struct budget_manager *self);

/**
 * @brief Snapshots the manager and its children.
 *
 * @param self  Manager.
 * @return A dict with "schema_version", "component", "limits", "consumed",
 *         "approximate" (sorted) and "children".
 */

sp_val *budget_manager_to_val(const struct budget_manager *self);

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

struct budget_manager *budget_manager_from_val(const sp_val *raw);

/**
 * @brief Reports every kind, limited or not.
 *
 * @param self  Manager.
 * @return A dict: kind name -> {"allocated", "consumed", "remaining",
 *         "approximate"}, in the order of the kinds.
 */

sp_val *budget_manager_metrics(const struct budget_manager *self);

#endif
