/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The lifecycle of a turn that changes code to meet an authoritative source.
 *
 * What is required comes from a document nobody in the repository controls;
 * what is currently true comes from the repository. The change is the
 * difference between them, so nothing writes until the session can state, for
 * at least one requirement, what the source demands, what the implementation
 * does, where they differ, what will change and what will demonstrate it.
 *
 * The gate is about evidence, not wording: a plan item is accepted because the
 * requirement it cites was retrieved and the file it names was read. A refusal
 * is visible and says what is missing. A plan is not a promise: evidence that
 * contradicts it sends the turn back to PLAN, with the reason recorded.
 *
 * The phases are INVESTIGATE, PLAN, EDIT, TEST, REVIEW and DONE.
 */

#ifndef TASK_WORK_PHASE_H
#define TASK_WORK_PHASE_H

#include <common/sp.h>

class EvidenceState;
class GapItem;
class ItemVerdict;
class PlanAcceptance;
class Replan;
class Requirement;
class RequirementSet;
class WorkItem;
class WorkPhaseLedger;
class WriteDecision;

/**
 * @brief Where a governed turn stands.
 */

enum phase {
	PHASE_INVESTIGATE,
	PHASE_PLAN,
	PHASE_EDIT,
	PHASE_TEST,
	PHASE_REVIEW,
	PHASE_DONE,
};

/**
 * @brief The wire value of a phase.
 *
 * @param phase  Phase to name.
 * @return Its lower-case name, e.g. "investigate".
 */

const char *phase_str(enum phase phase);

/**
 * @brief The first sentence of every refusal.
 *
 * Fixed wording: a diagnostic reads it to tell a gated refusal from any other denial.
 */

#define WORK_PHASE_WRITE_BLOCKED                                          \
	"Complete investigation and establish an evidence-backed "       \
	"implementation plan before modifying files."

/**
 * @brief The tool that records the plan; the registry spells the same name.
 */

#define WORK_PHASE_PLAN_TOOL "plan_change"

/**
 * @brief Why a write was refused: no requirement was retrieved from the source.
 */

#define WORK_PHASE_NO_AUTHORITY "authority_evidence_missing"

/**
 * @brief Why a write was refused: no implementation file was read.
 */

#define WORK_PHASE_NO_IMPLEMENTATION "implementation_evidence_missing"

/**
 * @brief Why a write was refused: both halves are in hand and nothing is planned.
 */

#define WORK_PHASE_NO_PLAN "plan_missing"

/**
 * @brief Why a write was refused: the file is named by no planned change.
 */

#define WORK_PHASE_OUTSIDE_WORK_ITEM "outside_the_planned_change"

/**
 * @brief Why a write was refused: the plan does not answer for its own requirements yet.
 */

#define WORK_PHASE_PLAN_INCOMPLETE "plan_does_not_cover_the_requirements"

/**
 * @brief Why a write was refused: the normative review does not write.
 */

#define WORK_PHASE_REVIEW_IS_READ_ONLY "review_is_read_only"

/**
 * @brief How many barren calls in a row mean the session has stopped learning.
 */

#define WORK_PHASE_REPETITION_LIMIT 2

/**
 * @brief How many times a turn is told to synthesise before the round is narrowed instead.
 */

#define WORK_PHASE_MAX_SYNTHESES 2

/**
 * @brief How many times one validation command may fail unchanged before it is given up.
 */

#define WORK_PHASE_FAILED_VALIDATION_LIMIT 2

/**
 * @brief How many calls a turn may spend once it holds both halves and has planned nothing.
 */

#define WORK_PHASE_PLAN_PATIENCE 8

/**
 * @brief How many times the turn is reminded that a plan is owed.
 */

#define WORK_PHASE_MAX_PLAN_DEMANDS 2

/**
 * @brief Validation design: a new focused test is planned.
 */

#define WORK_PHASE_FOCUSED_PLANNED "focused_test_planned"

/**
 * @brief Validation design: an existing test, read this turn, is claimed to cover it.
 */

#define WORK_PHASE_EXISTING_PROVEN "existing_test_proven_to_cover"

/**
 * @brief Validation design: no automated test is practical, said plainly with a reason.
 */

#define WORK_PHASE_NOT_PRACTICAL "automated_test_not_practical"

/**
 * @brief How a requirement nobody has planned yet appears in the ledger.
 */

#define WORK_PHASE_NOT_YET_ANALYSED "open / not yet analysed"

/**
 * @brief What kind of validation a plan item has planned, if any.
 *
 * Derived from the statement and the evidence: a design names what makes the
 * behaviour happen and what result shows it worked.
 *
 * @param statement   The item's validation text; may be NULL.
 * @param read_files  Files read this turn; NULL for none.
 * @return WORK_PHASE_FOCUSED_PLANNED, WORK_PHASE_EXISTING_PROVEN or
 *         WORK_PHASE_NOT_PRACTICAL, or "" when the statement is not a design.
 */

const char *work_phase_validation_design(const char *statement, const Set *read_files);

/**
 * @brief What this turn has actually been shown, on each side of the gap.
 *
 * Filled by the harness from the tool results themselves, never from what a
 * call asked for.
 */

class EvidenceState {
public:
	Set *authority_keys;	/**< section numbers and retrieval handles returned */
	int64_t authority_units;	/**< units of authoritative text shown to the model */
	Set *implementation_files;	/**< files read, as the tools named them */
	const char *root;	/**< tree the session is about; "" accepts every path */

	/**
	 * @brief An evidence state holding nothing.
	 *
	 * @return The state.
	 */

	static EvidenceState *create();

	/**
	 * @brief Adds authoritative evidence.
	 *
	 * @param keys   Sections and handles returned; lower-cased, empty ones skipped. May be NULL.
	 * @param units  Units of text to add; negative counts as 0.
	 * @return self.
	 */

	EvidenceState *observe_authority(const Strv *keys, int64_t units);

	/**
	 * @brief Adds implementation files, keeping only those inside the session's tree.
	 *
	 * @param paths  Files a reading tool showed; empty ones skipped. May be NULL.
	 * @return self.
	 */

	EvidenceState *observe_implementation(const Strv *paths);

	/**
	 * @brief Whether anything was retrieved from the authoritative source.
	 *
	 * @return True when a key or a unit of text is held.
	 */

	bool has_authority() const;

	/**
	 * @brief Whether any implementation file was read.
	 *
	 * @return True when at least one file is held.
	 */

	bool has_implementation() const;

	/**
	 * @brief Whether the cited provision was actually retrieved.
	 *
	 * A handle matches exactly. A section matches when that section was read, or
	 * something inside it; reading a chapter heading does not back the rule under it.
	 *
	 * @param citation  The citation as the plan item wrote it.
	 * @return True when the citation is backed.
	 */

	bool backs_requirement(const char *citation) const;

	/**
	 * @brief Whether the citation quotes the tree's own statement of a requirement.
	 *
	 * A quotation of at least 24 characters must appear verbatim, as prose, in a
	 * file the citation names and the turn read.
	 *
	 * @param citation  The citation as the plan item wrote it.
	 * @return True when such a quotation is found; unreadable files back nothing.
	 */

	bool backs_contract(const char *citation) const;

	/**
	 * @brief Whether a file the citation names was actually read.
	 *
	 * @param citation  Text naming files, with or without their directory.
	 * @return True when one of the named base names was read.
	 */

	bool backs_implementation(const char *citation) const;

	/**
	 * @brief What the session holds, in the spelling it holds it.
	 *
	 * @param implementation  True lists the files read, false the authority keys.
	 * @param limit           How many to show before "and N more"; 12 by default.
	 * @return The sorted list, or "(nothing read yet)".
	 */

	const char *summary(bool implementation, int64_t limit) const;

	/**
	 * @brief The evidence as a dict, for diagnostics.
	 *
	 * @return {"authority_units", "authority_keys", "implementation_files"}, lists sorted.
	 */

	sp_val *to_val() const;
};

/**
 * @brief One requirement, what the code does about it, and what will be done.
 *
 * The first seven fields are what must be said; the others are settled by the ledger.
 */

class GapItem {
public:
	const char *requirement;
	const char *requirement_evidence;
	const char *current_behaviour;
	const char *implementation_evidence;
	const char *gap;
	const char *correction;
	const char *validation;
	const char *disposition;	/**< what is to become of it; "change_planned" by default */
	const char *bound_to;	/**< key of the carried provision it answers, or "" */
	const char *branch_gap;	/**< conditional branch its validation leaves out, or "" */
	const char *testability;	/**< its validation design, or "" */

	/**
	 * @brief The names of the seven fields a plan item must fill, in declaration order.
	 *
	 * @return "requirement", "requirement_evidence", "current_behaviour",
	 *         "implementation_evidence", "gap", "correction", "validation".
	 */

	static const Strv *fields();

	/**
	 * @brief An empty plan item with the default disposition.
	 *
	 * @return The item.
	 */

	static GapItem *create();

	/**
	 * @brief Reads a plan item from a tool call's arguments.
	 *
	 * Each of the seven fields is stripped. A disposition the plan tool may not
	 * state falls back to the default.
	 *
	 * @param raw  Arguments dict; anything else reads as empty.
	 * @return The item.
	 */

	static GapItem *from_mapping(const sp_val *raw);

	/**
	 * @brief The fields this item left empty.
	 *
	 * @return Their names, in declaration order.
	 */

	Strv *missing() const;

	/**
	 * @brief The disposition, corrected by the item's own content.
	 *
	 * An item labelled undetermined that names a gap and a place to change has
	 * determined it: the fields decide, not the label.
	 *
	 * @return The disposition to record.
	 */

	const char *settled_disposition() const;

	/**
	 * @brief What makes two plan items the same item.
	 *
	 * The provision when one was resolved, else the normalised citation; never the
	 * free-text requirement, which a model rewords between calls.
	 *
	 * @return The identity.
	 */

	const char *identity() const;

	/**
	 * @brief The item as a dict, for diagnostics.
	 *
	 * @return The seven fields, then "disposition" and "bound_to".
	 */

	sp_val *to_val() const;
};

/**
 * @brief One intended change to one behaviour, and everything it must answer.
 *
 * Grouped by code path, never by document section: items that touch the same
 * files and symbols are one edit, one build and one test.
 */

class WorkItem {
public:
	const char *key;
	Set *requirements;	/**< requirement keys it answers */
	Set *paths;	/**< files it changes, by base name */
	Set *symbols;	/**< symbols named in its corrections */
	Set *coupled;	/**< requirements pulled in for the same behaviour */
	Set *depends_on;	/**< keys of work items to finish first */
	bool closed;
	int64_t reopened;

	/**
	 * @brief An open work item with empty sets.
	 *
	 * @param key  Its name, e.g. "work-1".
	 * @return The work item.
	 */

	static WorkItem *create(const char *key);

	/**
	 * @brief Whether this work item authorises an edit to a file.
	 *
	 * @param path  File about to be written; may be NULL.
	 * @return True when the file's base name is among the item's paths.
	 */

	bool covers(const char *path) const;

	/**
	 * @brief The work item as a dict, for diagnostics.
	 *
	 * @return {"key", "requirements", "paths", "symbols", "coupled", "depends_on",
	 *         "closed", "reopened"}, sets as sorted lists.
	 */

	sp_val *to_val() const;
};

/**
 * @brief The ledger's ruling on one plan item.
 */

class ItemVerdict {
public:
	GapItem *item;
	bool accepted;
	const char *reason;	/**< why it was refused; "" when accepted */

	/**
	 * @brief Builds a verdict.
	 *
	 * @param item      The item judged.
	 * @param accepted  Whether it stands.
	 * @param reason    Why not; NULL reads as "".
	 * @return The verdict.
	 */

	static ItemVerdict *create(GapItem *item, bool accepted,
					   const char *reason);
};

/**
 * @brief What became of the items of one plan call.
 */

class PlanAcceptance {
public:
	Vec *accepted;	/**< ItemVerdict * */
	Vec *rejected;	/**< ItemVerdict * */

	/**
	 * @brief Builds a plan acceptance.
	 *
	 * @param accepted  Verdicts that stand (ItemVerdict *); NULL for none.
	 * @param rejected  Verdicts refused (ItemVerdict *); NULL for none.
	 * @return The acceptance.
	 */

	static PlanAcceptance *create(Vec *accepted, Vec *rejected);

	/**
	 * @brief Whether at least one item was accepted.
	 *
	 * @return True when the accepted list is not empty.
	 */

	bool any_accepted() const;

	/**
	 * @brief What to tell the model when something was refused.
	 *
	 * @return A numbered list of the refused items with their reasons, or "".
	 */

	const char *report() const;
};

/**
 * @brief Whether a mutating action may run, and why not.
 */

class WriteDecision {
public:
	bool allowed;
	const char *reason;	/**< one of the WORK_PHASE_* refusal tokens, or "" */
	const char *message;	/**< what to tell the model, or "" */

	/**
	 * @brief Builds a write decision.
	 *
	 * @param allowed  Whether the write may run.
	 * @param reason   Refusal token; NULL reads as "".
	 * @param message  Refusal text; NULL reads as "".
	 * @return The decision.
	 */

	static WriteDecision *create(bool allowed, const char *reason, const char *message);
};

/**
 * @brief One time the plan was replaced or invalidated.
 */

class Replan {
public:
	const char *reason;
	const char *invalidated;	/**< requirement of the item at fault, or "" */
	const char *evidence;	/**< what was found, or "" */

	/**
	 * @brief Builds a replan record.
	 *
	 * @param reason       Why the plan changed.
	 * @param invalidated  Requirement of the item at fault; may be "".
	 * @param evidence     What was found; may be "".
	 * @return The record.
	 */

	static Replan *create(const char *reason, const char *invalidated,
				     const char *evidence);
};

/**
 * @brief One turn's phase, its gap model, its plan and why it changed.
 *
 * Inert unless engaged: a pure question and a pure code task take exactly the
 * path they took without it.
 */

class WorkPhaseLedger {
public:
	bool engaged;
	enum phase phase;
	EvidenceState *evidence;
	RequirementSet *requirements;	/**< what the previous turn established */
	Vec *items;	/**< GapItem *, one per provision */
	Vec *rejected;	/**< ItemVerdict * */
	Vec *replans;	/**< Replan * */
	sp_val *revised;	/**< list of {"requirement", "from", "to", "new_evidence"} */
	int64_t idle_revisions;	/**< revisions made with nothing new to go on */
	bool replan_pending;	/**< the plan was invalidated and nothing replaced it */
	sp_val *_planned_at;	/**< identity -> evidence mark it was last planned against */
	Vec *work_items;	/**< WorkItem *, one per intended change */
	Set *_branch_asked;	/**< identities asked once for the other branch */
	Set *_context_asked;	/**< identities asked once for both ends of a call */
	Set *_point_asked;	/**< identities asked once for the lifecycle point */
	const char *first_write_phase;	/**< phase the first write landed in, or "" */
	int64_t writes;
	int64_t refusals;
	sp_val *validations;	/**< list of {"command", "status", "covers", "generation"} */
	sp_val *failed_validations;	/**< command -> consecutive failures */
	Set *written;	/**< every path this turn wrote */
	int64_t consecutive_without_evidence;
	int64_t syntheses_forced;
	int64_t calls_since_investigated;	/**< calls spent in PLAN with nothing planned */
	int64_t plan_demands;

	/**
	 * @brief A disengaged ledger in INVESTIGATE, holding nothing.
	 *
	 * @return The ledger.
	 */

	static WorkPhaseLedger *create();

	/**
	 * @brief Decides whether this lifecycle governs the turn at all.
	 *
	 * Both halves, and only both: a bound source and a requested change. Evidence
	 * the session already holds settles the authority half; the implementation
	 * still has to be read in this turn.
	 *
	 * @param authority_bound  The turn is bound to an authoritative source.
	 * @param write_requested  The user asked for the code to change.
	 * @param root             Tree the session is about; NULL or "" for no boundary.
	 * @param prior_authority  Clauses earlier turns retrieved; may be NULL.
	 * @param requirements     The carried contract; NULL when the turn set its own scope.
	 * @return Whether the ledger is engaged.
	 */

	bool engage(bool authority_bound, bool write_requested, const char *root,
		    const Strv *prior_authority, RequirementSet *requirements);

	/**
	 * @brief Records one tool call and what it added to either side of the gap.
	 *
	 * Totals are passed, not deltas. A call that established nothing is counted
	 * as barren; only a run of them means the session is circling.
	 *
	 * @param authority_keys        Sections and handles retrieved so far; may be NULL.
	 * @param authority_units       Units of authoritative text shown so far.
	 * @param implementation_paths  Files read so far; may be NULL.
	 * @return self.
	 */

	WorkPhaseLedger *observe_call(const Strv *authority_keys,
					       int64_t authority_units,
					       const Strv *implementation_paths);

	/**
	 * @brief Which half of the question is still unanswered.
	 *
	 * @return WORK_PHASE_NO_AUTHORITY and/or WORK_PHASE_NO_IMPLEMENTATION, in that order.
	 */

	Strv *investigation_gaps() const;

	/**
	 * @brief Whether both halves of the gap are in hand.
	 *
	 * @return True when no investigation gap remains.
	 */

	bool investigation_complete() const;

	/**
	 * @brief Takes a plan, keeping only the items the evidence actually backs.
	 *
	 * A second item for the same provision revises the first. Rejected items are
	 * kept with their reason. An accepted plan moves the turn to EDIT.
	 *
	 * @param raw_items     List of argument dicts, one per item; may be NULL.
	 * @param supersedes    Requirement of the item this call replaces; NULL or "" for none.
	 * @param reason        Why the plan changed; NULL or "" for none.
	 * @param new_evidence  What was found since; NULL or "" for none.
	 * @return What was accepted and what was refused.
	 */

	PlanAcceptance *record_plan(const sp_val *raw_items, const char *supersedes,
					    const char *reason, const char *new_evidence);

	/**
	 * @brief The work item that authorises an edit to a file.
	 *
	 * @param path  File about to be written.
	 * @return The first work item covering it, or NULL.
	 */

	WorkItem *work_item_for(const char *path) const;

	/**
	 * @brief Pulls in every carried requirement constraining the same behaviour.
	 *
	 * A requirement joins when its own words name a symbol this change touches.
	 *
	 * @param work  Work item to widen.
	 * @return work.
	 */

	WorkItem *couple(WorkItem *work);

	/**
	 * @brief What a work item still owes before it may be written.
	 *
	 * Only its own requirements, never the whole contract.
	 *
	 * @param work  Work item to check.
	 * @return A list of two-item lists [requirement key, what is missing].
	 */

	sp_val *local_gaps(const WorkItem *work) const;

	/**
	 * @brief Open work items waiting on another that is not finished yet.
	 *
	 * @return Unfinished dependency key -> keys of the work items waiting on it
	 *         (Set *).
	 */

	Map *blocked_work_items() const;

	/**
	 * @brief The work items not finished yet.
	 *
	 * @return The open work items (WorkItem *), in creation order.
	 */

	Vec *open_work_items() const;

	/**
	 * @brief Freezes a work item; only named new evidence reopens it.
	 *
	 * @param work  Work item to close.
	 * @return work.
	 */

	WorkItem *close_work_item(WorkItem *work);

	/**
	 * @brief Whether at least one plan item stands.
	 *
	 * @return True when the plan is not empty.
	 */

	bool has_plan() const;

	/**
	 * @brief Records that new information has made the current plan wrong.
	 *
	 * Every work item reopens and the turn goes back to PLAN, whether or not the
	 * item at fault could be named.
	 *
	 * @param reason       Why the plan no longer holds.
	 * @param invalidated  Requirement of the item to drop; NULL or "" for none.
	 * @param evidence     What was found; NULL or "" for none.
	 * @return self.
	 */

	WorkPhaseLedger *invalidate(const char *reason, const char *invalidated,
					     const char *evidence);

	/**
	 * @brief Carried requirements this turn has said nothing about yet.
	 *
	 * @return The silent in-scope requirements (Requirement *).
	 */

	Vec *uncovered_requirements() const;

	/**
	 * @brief Whether a mutating action may run, and why not.
	 *
	 * The permission belongs to a work item: which one authorises this edit, and
	 * has it answered for its own requirements. A disengaged ledger allows everything.
	 *
	 * @param path  File about to be written; NULL or "" asks about writing in general.
	 * @return The decision.
	 */

	WriteDecision *may_write(const char *path);

	/**
	 * @brief Records that the gate turned a write away.
	 *
	 * @return self.
	 */

	WorkPhaseLedger *refuse_write();

	/**
	 * @brief Records a mutation that reached the tree, and the phase it landed in.
	 *
	 * A planned requirement whose files were touched becomes "code changed,
	 * awaiting validation" here, from the paths and not from what the model says.
	 *
	 * @param paths  Paths the write touched; may be NULL.
	 * @return self.
	 */

	WorkPhaseLedger *note_write(const Strv *paths);

	/**
	 * @brief Whether this exact command already passed on this exact state.
	 *
	 * @param command  Validation command.
	 * @return True when it passed since the last write.
	 */

	bool already_validated(const char *command) const;

	/**
	 * @brief Records one validation action: what ran, what it said, what it covers.
	 *
	 * A pass promotes what it proves and closes the work items it settles; any
	 * validation moves an editing turn to TEST.
	 *
	 * @param command  What ran.
	 * @param status   "passed", or anything else for a failure.
	 * @param covers   Requirements it names outright; may be NULL.
	 * @return self.
	 */

	WorkPhaseLedger *note_validation(const char *command, const char *status,
						  const Strv *covers);

	/**
	 * @brief Whether this exact command has failed unchanged often enough to stop.
	 *
	 * @param command  Validation command.
	 * @return True at WORK_PHASE_FAILED_VALIDATION_LIMIT consecutive failures.
	 */

	bool validation_exhausted(const char *command) const;

	/**
	 * @brief Plan items nothing that ran claims to cover.
	 *
	 * Reported, not enforced. An item is covered when a validation named it, or a
	 * command that passed shares a word of four letters or more with its
	 * validation statement.
	 *
	 * @return The uncovered items (GapItem *).
	 */

	Vec *unresolved_items() const;

	/**
	 * @brief Requirements whose behaviour changed and nothing proves it.
	 *
	 * Decided by the design each item committed to and whether the work that
	 * design calls for actually happened.
	 *
	 * @return The unproven requirements (Requirement *); empty when disengaged.
	 */

	Vec *unvalidated_requirements() const;

	/**
	 * @brief Promotes to implemented what the validation just proved, and nothing else.
	 *
	 * @return self.
	 */

	WorkPhaseLedger *settle_validated();

	/**
	 * @brief Whether a validation ran and passed.
	 *
	 * @return True when any recorded validation passed.
	 */

	bool validated() const;

	/**
	 * @brief Whether the session has stopped learning and may still be told so.
	 *
	 * @return True at the repetition limit, until the synthesis limit is reached.
	 */

	bool repeating() const;

	/**
	 * @brief Whether to remind the turn that a plan is owed, counting the reminder.
	 *
	 * True at most WORK_PHASE_MAX_PLAN_DEMANDS times, each after `after` calls
	 * spent in PLAN. A reminder, not a second gate.
	 *
	 * @param after  Calls to wait; WORK_PHASE_PLAN_PATIENCE by default.
	 * @return True when the reminder is due.
	 */

	bool owes_a_plan(int64_t after);

	/**
	 * @brief Whether the turn was asked for a plan as often as allowed and went on reading.
	 *
	 * @return True when the round's tool list should be narrowed instead of asking again.
	 */

	bool plan_demand_ignored() const;

	/**
	 * @brief Coverage the turn was asked for and did not give, by requirement.
	 *
	 * @return A dict requirement key -> description of the gap.
	 */

	sp_val *branch_gaps() const;

	/**
	 * @brief Requirements whose code changed and whose proof is still owed.
	 *
	 * @return The requirements (Requirement *).
	 */

	Vec *awaiting_validation() const;

	/**
	 * @brief The requirements a failing project build leaves unproven.
	 *
	 * @param command  The failing command; unused, may be NULL.
	 * @return The requirements awaiting validation (Requirement *) while a
	 *         validation is failing, else empty.
	 */

	Vec *build_broken_for(const char *command) const;

	/**
	 * @brief Binding requirements no work item has taken on yet.
	 *
	 * @return The open in-scope requirements (Requirement *) outside every work item.
	 */

	Vec *next_open_requirements() const;

	/**
	 * @brief Whether every in-scope requirement is disposed, none open, none unvalidated.
	 *
	 * @return True when the contract is closed and no validation is failing.
	 */

	bool contract_closed() const;

	/**
	 * @brief Counts a forced synthesis and resets the barren-call count.
	 *
	 * @return The current phase.
	 */

	enum phase force_synthesis();

	/**
	 * @brief Moves an engaged turn from EDIT or TEST to REVIEW.
	 *
	 * @return self.
	 */

	WorkPhaseLedger *begin_review();

	/**
	 * @brief Moves an engaged turn to DONE.
	 *
	 * @return self.
	 */

	WorkPhaseLedger *finish();

	/**
	 * @brief The whole ledger as a dict, for diagnostics.
	 *
	 * @return The record, schema version 1.
	 */

	sp_val *to_val() const;
};

#endif
