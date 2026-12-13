/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Every human decision about a bitfield candidate, kept for good.
 *
 * Decisions are appended to a log and never rewritten; the approvals file
 * keeps only the pointer to the one that governs now. Superseding a decision
 * appends another that names it, so the chain reads in either direction:
 * what governs today, and everything it replaced.
 *
 * An event is self-contained: verdict, roles, reviewer, time, the geometry
 * it was recorded against and the evidence it was bound to. History is not
 * semantic input: promotion reads the active approval and only that.
 */

#ifndef STANDARD_STANDARD_APPROVAL_HISTORY_H
#define STANDARD_STANDARD_APPROVAL_HISTORY_H

#include <common/sp.h>

struct standard_bitfield_approval;
struct standard_store;
struct standard_structure_store;

/** The log of a revision, inside its structures directory: one JSON event per line. */

#define STANDARD_APPROVAL_HISTORY_HISTORY_FILE "approval-history.jsonl"

/**
 * Version of the approvals file layout, not of the decision model: the
 * number bound into review evidence is a different one, on purpose.
 */

#define STANDARD_APPROVAL_HISTORY_APPROVAL_FILE_SCHEMA_VERSION 3

/** Raised when recorded review history cannot be trusted as it stands. */

SP_EXC_DECLARE(StandardApprovalHistoryError);

/** How a decision came to be recorded. */

enum approval_event_type {
	APPROVAL_EVENT_TYPE_INITIAL_APPROVAL,
	APPROVAL_EVENT_TYPE_REAPPROVAL,
	APPROVAL_EVENT_TYPE_MIGRATED_INITIAL_APPROVAL,	/**< predates the log, carried in */
};

/**
 * @brief The stored name of an event type.
 *
 * @param type  The event type.
 * @return "INITIAL_APPROVAL", "REAPPROVAL" or "MIGRATED_INITIAL_APPROVAL".
 */

const char *approval_event_type_str(enum approval_event_type type);

/**
 * @brief Reads an event type from its stored name.
 *
 * @param text  The stored name.
 * @param type  Receives the event type.
 * @return false when text names no event type.
 */

bool approval_event_type_parse(const char *text, enum approval_event_type *type);

/**
 * Whether a decision was bound to a review-evidence fingerprint. The
 * earliest approvals were recorded before evidence binding existed; that is
 * a fact about when they were made, and it is written down as one.
 */

enum evidence_status {
	EVIDENCE_STATUS_BOUND,
	EVIDENCE_STATUS_PREDATES_EVIDENCE_BINDING,
};

/**
 * @brief The stored name of an evidence status.
 *
 * @param status  The evidence status.
 * @return "BOUND" or "PREDATES_EVIDENCE_BINDING".
 */

const char *evidence_status_str(enum evidence_status status);

/**
 * @brief Reads an evidence status from its stored name.
 *
 * @param text    The stored name.
 * @param status  Receives the evidence status.
 * @return false when text names no evidence status.
 */

bool evidence_status_parse(const char *text, enum evidence_status *status);

/** One human decision, exactly as it was made. Never modified once sealed. */

struct standard_approval_event {
	const char *candidate_id;
	const char *standard_id;
	const char *revision;
	const char *verdict;
	struct sp_strv *span_roles;
	const char *reviewer;
	const char *approved_at;		/**< when the human decided */
	const char *structure_fingerprint;	/**< geometry the decision was made against */
	const char *review_evidence_fingerprint; /**< NULL when it predates evidence binding */
	sp_val *reviewed_links;			/**< list of dicts, one per reviewed link */
	const char *packet_identity;		/**< may be NULL */
	const char *notes;			/**< may be NULL */
	int64_t approval_schema_version;
	enum approval_event_type event_type;
	const char *supersedes;			/**< event id this one replaces; NULL for none */
	const char *recorded_at;		/**< when it reached the log; "" until sealed */
	const char *event_id;			/**< "evt-" and 16 hex digits; "" until sealed */
};

/**
 * @brief An event with nothing decided yet.
 *
 * @return An event with empty span_roles and reviewed_links, no supersedes,
 *         and "" as recorded_at and event_id; the other fields are zero or NULL.
 */

struct standard_approval_event *standard_approval_event_new(void);

/**
 * @brief Whether the decision was bound to a review-evidence fingerprint.
 *
 * @param self  The event.
 * @return EVIDENCE_STATUS_BOUND when the event carries a fingerprint.
 */

enum evidence_status standard_approval_event_evidence_status(
	const struct standard_approval_event *self);

/**
 * @brief Everything that makes this decision the decision that it is.
 *
 * recorded_at is outside it, so carrying an existing approval into the log
 * twice produces the same event and the second carry adds nothing.
 *
 * @param self  The event.
 * @return A dict of the identifying fields; the event id is derived from it.
 */

sp_val *standard_approval_event_identity(const struct standard_approval_event *self);

/**
 * @brief The same decision, with its identity computed and stamped.
 *
 * @param self         The event.
 * @param recorded_at  Time to stamp; NULL for the current UTC time, to the second.
 * @return A copy carrying recorded_at and its event id.
 */

struct standard_approval_event *standard_approval_event_sealed(
	const struct standard_approval_event *self, const char *recorded_at);

/**
 * @brief The event as one line of the log holds it.
 *
 * @param self  The event.
 * @return A dict of every field, plus "evidence_status".
 */

sp_val *standard_approval_event_to_val(const struct standard_approval_event *self);

/**
 * @brief Reads an event from a line of the log.
 *
 * @param raw  A dict as standard_approval_event_to_val() writes it.
 * @return The event; NULL with a pending error on failure.
 * @exception StandardApprovalHistoryError when a required field is missing
 *            or has a value that cannot be read.
 */

struct standard_approval_event *standard_approval_event_from_val(const sp_val *raw);

/**
 * @brief The event that records one approval, taken from the approval itself.
 *
 * Nothing is recomputed: the reviewer, the time and the evidence are
 * whatever the decision already says they are, which is what makes carrying
 * an existing approval into the log a faithful copy rather than a new claim.
 *
 * @param approval     The approval to record.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param event_type   How the decision came to be recorded.
 * @param supersedes   Event id the decision replaces; NULL for none.
 * @return The sealed event.
 */

struct standard_approval_event *standard_approval_history_event_for(
	const struct standard_bitfield_approval *approval, const char *standard_id,
	const char *revision, enum approval_event_type event_type, const char *supersedes);

/** The append-only log of review decisions for one standard revision. */

struct standard_approval_history {
	struct standard_store *store;
	struct standard_structure_store *structures;
};

/**
 * @brief The approval history over a standard store.
 *
 * @param store  The standard store holding the revisions.
 * @return The history.
 */

struct standard_approval_history *standard_approval_history_new(struct standard_store *store);

/**
 * @brief Path of a revision's log.
 *
 * @param self         The history.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return The path; NULL with a pending error on failure.
 * @exception StandardStructureError when the structures directory is unsafe.
 * @exception StandardStoreError when the revision's path is invalid.
 */

char *standard_approval_history_path(struct standard_approval_history *self,
				     const char *standard_id, const char *revision);

/**
 * @brief Every recorded decision, oldest first, in the order it was written.
 *
 * A line that cannot be read is not skipped: a log that has been truncated
 * or corrupted is refused whole, because a decision quietly missing from it
 * is exactly what the log exists to prevent.
 *
 * @param self          The history.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Keep only this candidate's decisions; NULL for all.
 * @return Elements: struct standard_approval_event *; empty when there is no
 *         log; NULL with a pending error on failure.
 * @exception StandardApprovalHistoryError when the log is a symlink, holds
 *            an unreadable line or an event of another revision, or cannot
 *            be read as one chain per candidate.
 */

struct sp_vec *standard_approval_history_events(struct standard_approval_history *self,
						const char *standard_id, const char *revision,
						const char *candidate_id);

/**
 * @brief The one decision for a candidate that nothing has replaced.
 *
 * NULL is a valid answer: test sp_err() after the call.
 *
 * @param self          The history.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Candidate whose chain is read.
 * @return The event, or NULL when the candidate has no recorded decision.
 * @exception StandardApprovalHistoryError when the log cannot be trusted, or
 *            the candidate has more than one unsuperseded decision.
 */

struct standard_approval_event *standard_approval_history_tip(
	struct standard_approval_history *self, const char *standard_id, const char *revision,
	const char *candidate_id);

/**
 * @brief A candidate's decisions, oldest first, ending at the tip.
 *
 * @param self          The history.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Candidate whose chain is read.
 * @return Elements: struct standard_approval_event *; NULL with a pending error on failure.
 * @exception StandardApprovalHistoryError when the log cannot be trusted.
 */

struct sp_vec *standard_approval_history_chain(struct standard_approval_history *self,
					       const char *standard_id, const char *revision,
					       const char *candidate_id);

/**
 * @brief Adds decisions to the end of the log. Nothing already there moves.
 *
 * Written and synced before the active approval is swapped, so a crash can
 * only leave a decision recorded that never took effect.
 *
 * @param self         The history.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param events       Elements: struct standard_approval_event *, sealed. An
 *                     empty vector writes nothing.
 * @return 0, or -1 with a pending error.
 * @exception StandardApprovalHistoryError when the log is a symlink or
 *            cannot be trusted, or an event is already recorded.
 * @exception OSError when the log cannot be written.
 */

int standard_approval_history_append(struct standard_approval_history *self,
				     const char *standard_id, const char *revision,
				     const struct sp_vec *events);

/**
 * @brief Every way the active approvals and the log fail to agree.
 *
 * An active approval naming an event the log does not hold is the serious
 * case. One naming no event at all is not a fault: it is what every approval
 * taken before the log existed looks like.
 *
 * @param self         The history.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param approvals    Active approvals by candidate id; values:
 *                     struct standard_bitfield_approval *.
 * @return A list of dicts with "candidate_id", "reason" and "detail", in
 *         candidate order, empty when they agree; NULL with a pending error
 *         on failure.
 * @exception StandardApprovalHistoryError when the log cannot be trusted.
 */

sp_val *standard_approval_history_verify(struct standard_approval_history *self,
					 const char *standard_id, const char *revision,
					 const struct sp_map *approvals);

/**
 * @brief The events that would carry today's approvals into the log.
 *
 * One per approval that has none, each a faithful copy. An approval already
 * in the log produces nothing, so planning twice is the same as planning once.
 *
 * @param self         The history.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param approvals    Active approvals by candidate id; values:
 *                     struct standard_bitfield_approval *.
 * @return Elements: struct standard_approval_event *, in candidate order;
 *         NULL with a pending error on failure.
 * @exception StandardApprovalHistoryError when the log cannot be trusted.
 */

struct sp_vec *standard_approval_history_migration_plan(struct standard_approval_history *self,
							const char *standard_id,
							const char *revision,
							const struct sp_map *approvals);

#endif
