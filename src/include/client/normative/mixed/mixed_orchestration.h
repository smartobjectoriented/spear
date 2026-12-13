/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A change that has to satisfy a bound standard: three passes, not one loop.
 *
 *   1. The normative runtime, read-only, finds the provisions that govern the
 *      change. Its cited provisions become the constraint packet; nothing from
 *      its prose enters a constraint.
 *   2. The frozen coding core makes the change from a brief: the objective and
 *      the packet. It sees the accepted coding tools only, no standard tools
 *      and no corpus.
 *   3. A tool-less check reads the final source against the same packet. What
 *      it says is a candidate finding; a constraint is satisfied or violated
 *      only where a deterministic predicate or a bound project check decides
 *      it from the final source. An established violation of a requirement
 *      earns one repair brief to the same core, and one re-check; a model's
 *      finding alone earns none.
 *
 * The verdict keeps two dimensions apart: the implementation evidence and the
 * normative status of the packet. Neither stands in for the other, and the
 * answer is qualified wherever it claims compliance the check did not
 * establish. Generic over standards.
 */

#ifndef NORMATIVE_MIXED_MIXED_ORCHESTRATION_H
#define NORMATIVE_MIXED_MIXED_ORCHESTRATION_H

#include <common/sp.h>

struct agent_context;
struct agent_result;
struct normative_constraint_set;
struct standard_binding;
struct task_controller;
struct task_request;
struct task_result;
struct tool_view;

/* The normative pass's question; {objective} stands for the requested change. */

#define MIXED_ORCHESTRATION_PREPASS \
	"Do not change anything yet, and do not look at any code: answer from the bound " \
	"standard alone. Before this change is made, identify the provisions of the standard " \
	"that govern it, and state exactly what each one requires: its force (shall, " \
	"should or may), any condition it is stated under, any count, and any identifiers " \
	"or values it names. Cite every provision by its printed label.\n" \
	"\n" \
	"Change requested: {objective}"

/*
 * The repair brief; {items}, {set_id}, {standard} and {revision} stand for the
 * violated constraints and the packet they belong to.
 */

#define MIXED_ORCHESTRATION_REPAIR \
	"The final source contradicts these constraints, as read from the source itself. " \
	"Change only what is needed to satisfy them, as stated; leave everything else " \
	"as it is.\n" \
	"\n" \
	"{items}\n" \
	"\n" \
	"Constraint set {set_id} ({standard} {revision}) is otherwise unchanged."

#define MIXED_ORCHESTRATION_VERIFIER_MAX_TOKENS 8192
#define MIXED_ORCHESTRATION_MAX_FILE_BYTES 200000

/*
 * How the normative pass ended, which an empty packet does not say by itself.
 * ANSWERED with nothing cited is a valid empty packet; WITHHELD is an answer
 * the evidence guards would not let through; FAILED is a pass that produced
 * no answer at all. None of them may be reported as the others.
 */

#define MIXED_ORCHESTRATION_PREPASS_ANSWERED "ANSWERED"
#define MIXED_ORCHESTRATION_PREPASS_WITHHELD "WITHHELD"
#define MIXED_ORCHESTRATION_PREPASS_FAILED "FAILED"

/**
 * @brief One check of the final source: what it found, and the tree it read.
 */

struct mixed_record_check {
	struct sp_vec *statuses; /**< struct constraint_status *, one per constraint */
	const char *fingerprint; /**< source fingerprint the statuses were read at */
};

/**
 * @brief What the orchestration did, for the audit trail and the report.
 */

struct mixed_record {
	struct normative_constraint_set *packet; /**< NULL until the normative pass ended */
	const char *prepass;        /**< ANSWERED, WITHHELD or FAILED; "" before the pass */
	struct sp_vec *statuses;    /**< struct constraint_status *, from the last check */
	struct sp_vec *checks;      /**< struct mixed_record_check *: every check, in order */
	const char *implementation; /**< final-state verdict of the core calls; "NO_CHANGE" */
	const char *normative;      /**< normative status of the packet; "NOT_DEMONSTRATED" */
	const char *verdict;        /**< the composite of the two */
	bool repaired;              /**< whether the repair cycle ran */

	/**
	 * Dict of the prompt tokens each phase spent: phase ("prepass",
	 * "implementation", "postcheck", "repair", "postcheck-after-repair") ->
	 * {"requests", "first", "max", "total"}, plus "prepass_status" and
	 * "packet_chars".
	 */

	sp_val *tokens;
	int64_t excluded;           /**< provisions established as not applicable */
	sp_val *report;             /**< coverage report of the packet, a dict */
	struct sp_vec *check_runs;  /**< struct constraint_check_evidence *: project checks run */
};

/**
 * @brief Creates the record of an orchestration that has not started.
 *
 * @return A record without packet, with empty vectors and dicts,
 *         implementation "NO_CHANGE" and normative status "NOT_DEMONSTRATED".
 */

struct mixed_record *mixed_record_new(void);

/**
 * @brief Tells how the normative pass ended.
 *
 * FAILED when its finalization window failed, when it gave no answer, or when
 * it stopped on a model failure, a runtime failure, an invalid turn or an
 * interruption. WITHHELD when the packet is empty and one of the evidence
 * guards of its answer policy fired. ANSWERED otherwise.
 *
 * @param normative  Context the normative pass ran in.
 * @param prepass    What the pass returned.
 * @param packet     Constraint packet built from it.
 * @param reason     Receives why, or "" when the packet's own coverage reason
 *                   already says it; may be NULL.
 * @return MIXED_ORCHESTRATION_PREPASS_ANSWERED, _WITHHELD or _FAILED.
 */

const char *mixed_orchestration_prepass_outcome(const struct agent_context *normative,
						const struct agent_result *prepass,
						const struct normative_constraint_set *packet,
						const char **reason);

/**
 * @brief Tells whether a turn is mixed: bound, about both sides, and asking for a change.
 *
 * @param controller  Task controller handling the turn.
 * @param request     The task; it must select the coding core.
 * @param context     Context of the turn; it must carry a standard binding.
 * @param view        Tools selected for the turn; a read-only view never applies.
 * @return true when the three passes should run instead of one loop.
 */

bool mixed_orchestration_applies(const struct task_controller *controller,
				 const struct task_request *request,
				 const struct agent_context *context,
				 const struct tool_view *view);

/**
 * @brief Runs the three passes of one mixed turn.
 */

struct mixed_orchestrator {
	struct task_controller *controller;
	struct sp_vec *bindings; /**< struct constraint_check_binding *; NULL before the packet */

	/**
	 * Binding id -> struct sp_set * of the provision instance ids the
	 * binding names; NULL before the packet is built.
	 */

	struct sp_map *bound_instances;
};

/**
 * @brief Creates the orchestrator of a controller.
 *
 * @param controller  Task controller whose runtime, registry, tool exposure
 *                    policy and standard store the passes use.
 * @return The orchestrator.
 */

struct mixed_orchestrator *mixed_orchestrator_new(struct task_controller *controller);

/**
 * @brief Runs a mixed turn: normative pass, implementation, check, at most one repair.
 *
 * The context's backend is metered for the duration and the record is left
 * on the context. The final answer is headed by the verdict and qualified by
 * the normative status; a check of an earlier tree is never carried forward.
 *
 * @param self     Orchestrator.
 * @param request  The task: objective and project scope.
 * @param context  Context of the turn, already bound to a standard.
 * @return The task result, completed or blocked when completion was deferred,
 *         with the warning "mixed:<verdict>"; NULL with a pending error when a
 *         pass fails.
 */

struct task_result *mixed_orchestrator_run(struct mixed_orchestrator *self,
					   struct task_request *request,
					   struct agent_context *context);

/**
 * @brief Writes the final answer of a mixed turn.
 *
 * A verdict line, the coverage and the requirement counts, one line per
 * constraint with its status, reason and up to two source locations, the two
 * dimensions of the verdict, then the implementation's own answer qualified
 * by the normative status.
 *
 * @param record   What the orchestration did.
 * @param binding  The bound standard.
 * @param answer   Final answer of the implementation.
 * @return The answer to give.
 */

char *mixed_orchestrator_render(const struct mixed_record *record,
				const struct standard_binding *binding, const char *answer);

/**
 * @brief Reads the final text of every file the change touched.
 *
 * Tracked changes against HEAD and new untracked files, as the working tree
 * holds them now. Generated paths, files over
 * MIXED_ORCHESTRATION_MAX_FILE_BYTES, files that are not UTF-8 and files that
 * cannot be read are left out, as is everything when git cannot be run.
 *
 * @param root  Project root, a git working tree.
 * @return Map from a path relative to root to its content (const char *), each
 *         path once, in the order git lists them.
 */

struct sp_map *mixed_orchestration_final_files(const char *root);

#endif
