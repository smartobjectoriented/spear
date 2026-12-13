/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Operator-only human review of a standard's extraction review file.
 *
 * The automated review that produced the file is evidence, not approval. An
 * operator walks the rows, sees enough local text to judge each one, and
 * records a human verdict beside the automated one, never over it.
 *
 * Deliberately not a model tool: nothing here is registered with the tool
 * registry, and normative text is rendered to the operator's terminal only,
 * never written into the review file or any log.
 */

#ifndef STANDARD_STANDARD_REVIEW_H
#define STANDARD_STANDARD_REVIEW_H

#include <common/sp.h>

struct standard_store;

/**
 * @brief Schema version written into a review file.
 */

#define STANDARD_REVIEW_REVIEW_SCHEMA_VERSION 2

/**
 * @brief Value of "report_kind" that marks a standard review report.
 */

#define STANDARD_REVIEW_REVIEW_REPORT_KIND "STD1E_OPERATOR_REVIEW"

/**
 * @brief Review status of a row no human has judged yet.
 */

#define STANDARD_REVIEW_UNREVIEWED "UNREVIEWED"

/**
 * @brief Rows a fresh sample takes from each stratum, at most.
 */

#define STANDARD_REVIEW_DEFAULT_SAMPLE_PER_STRATUM 6

/**
 * @brief Default bound, in characters, of standard_review_excerpt().
 */

#define STANDARD_REVIEW_EXCERPT_CHARS 700

/**
 * @brief Default bound, in characters, of each neighbour in standard_review_context().
 */

#define STANDARD_REVIEW_CONTEXT_CHARS 180

/**
 * @brief Default number of units standard_review_context() shows on each side.
 */

#define STANDARD_REVIEW_CONTEXT_UNITS 1

/**
 * @brief The review file cannot be used, or a verdict cannot be recorded.
 *
 * Derives from RuntimeError.
 */

SP_EXC_DECLARE(StandardReviewError);

/**
 * @brief One row of the review file, as the operator sees it.
 */

struct review_item {
	int64_t position;                /**< Index of the row in the file. */
	const char *source_id;           /**< Canonical unit the row reviews. */
	int64_t page;                    /**< Page of the unit; 0 when not recorded. */
	const char *section;             /**< Section of the unit; NULL when none. */
	const char *content_type;        /**< Content type name; "" when absent. */
	const char *layout_kind;         /**< Layout kind name; "" when absent. */
	const char *stratum;             /**< Why the row was sampled; "" when absent. */
	struct sp_strv *warnings;        /**< Extraction warnings of the unit. */
	const char *automated_verdict;   /**< Verdict of the automated review, or NULL. */
	const char *automated_note;      /**< Its note, or NULL. */
	const char *human_verdict;       /**< Verdict a human recorded, or NULL. */
	const char *review_status;       /**< STANDARD_REVIEW_UNREVIEWED or a verdict. */
	const char *reviewed_at;         /**< UTC time of the human verdict, or NULL. */
	const char *reviewed_by;         /**< Who recorded it, or NULL. */
	const char *previous_source_id;  /**< Unit of the previous corpus, or NULL. */
	const char *previous_section;    /**< Its section, or NULL. */
};

/**
 * @brief One neighbouring unit shown around a reviewed row.
 */

struct standard_review_context_entry {
	const char *where; /**< "before" or "after". */
	const char *text;  /**< Bounded text of the neighbour. */
};

/**
 * @brief A review file bound to one canonical corpus, with human verdicts.
 */

struct standard_review {
	struct standard_store *store; /**< Store the corpus is read through. */
	const char *standard_id;      /**< Standard under review. */
	const char *revision;         /**< Its revision. */
	const char *path;             /**< Review file this was loaded from. */
	const char *reviewer;         /**< One identity for the whole session. */
	sp_val *document;             /**< Whole review document (dict). */
	sp_val *rows;                 /**< Its rows: list of dicts, edited in place. */

	/**
	 * Units of the corpus in reading order, as `struct standard_document_unit *`;
	 * NULL until a context is first asked for.
	 */

	struct sp_vec *ordered;
};

/**
 * @brief Creates an empty row.
 *
 * @return A row with no warnings and every text field NULL.
 */

struct review_item *review_item_new(void);

/**
 * @brief Tells whether a human has judged the row.
 *
 * @param self  The row.
 * @return true unless its review status is STANDARD_REVIEW_UNREVIEWED.
 */

bool review_item_reviewed(const struct review_item *self);

/**
 * @brief Gives the verdicts a human may record.
 *
 * @return "PASS", "ACCEPTABLE_WARNING", "FAIL" and "NEEDS_FOLLOWUP", in that
 *         order; it must not be modified.
 */

const struct sp_strv *standard_review_human_verdicts(void);

/**
 * @brief Gives the verdicts that block approval.
 *
 * @return "FAIL" and "NEEDS_FOLLOWUP"; it must not be modified.
 */

const struct sp_strv *standard_review_blocking_verdicts(void);

/**
 * @brief Gives one operator identity for the whole session, never per row.
 *
 * @return SPEAR_OPERATOR, else USER, each stripped and when not blank; else
 *         the login name of the process; else "operator".
 */

const char *standard_review_default_reviewer(void);

/**
 * @brief Builds a stratified sample of the active corpus for review.
 *
 * Each stratum is a named slice an operator should look at (headings of
 * several kinds, contents entries, page furniture, captions, columnar rows,
 * requirements and so on); its first units in reading order are taken.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @param per_stratum  Rows per stratum, at most
 *                     (STANDARD_REVIEW_DEFAULT_SAMPLE_PER_STRATUM by default).
 * @return The review document (dict) with every row unreviewed; NULL with a
 *         pending error on failure.
 * @exception StandardStoreError when the corpus does not verify.
 * @exception FileNotFoundError when the revision is not in the store.
 */

sp_val *standard_review_build_review_sample(struct standard_store *store,
					    const char *standard_id, const char *revision,
					    int64_t per_stratum);

/**
 * @brief Writes a fresh sample, keeping any existing review as history.
 *
 * An existing review file is first archived under `history/` beside it, with
 * the time in its name.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @param per_stratum  Rows per stratum, at most.
 * @param archived     Receives the path the previous review was archived
 *                     to, or NULL when there was none. May be NULL.
 * @return Path of the review file written; NULL with a pending error on
 *         failure.
 * @exception StandardReviewError when a file to replace is a symlink.
 * @exception StandardStoreError when the corpus does not verify.
 * @exception OSError when a file cannot be written.
 */

const char *standard_review_write_review_sample(struct standard_store *store,
						const char *standard_id, const char *revision,
						int64_t per_stratum, const char **archived);

/**
 * @brief Gives the path of the review file of one revision.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return `<revision dir>/evaluation/std1e-operator-review.json`; NULL with
 *         a pending error on failure.
 * @exception StandardStoreError when the identifier or the revision is not a
 *            valid path component.
 */

char *standard_review_review_path(struct standard_store *store, const char *standard_id,
				  const char *revision);

/**
 * @brief Wraps an already validated review document.
 *
 * @param store        Store the corpus is read through.
 * @param standard_id  Standard under review.
 * @param revision     Its revision.
 * @param document     Review document (dict); its rows are duplicated so the
 *                     caller's stay untouched.
 * @param path         File the review is saved to.
 * @param reviewer     Who records the verdicts; NULL or "" takes
 *                     standard_review_default_reviewer().
 * @return The review; NULL with a pending error on failure.
 * @exception KeyError when the document has no "rows".
 */

struct standard_review *standard_review_new(struct standard_store *store,
					    const char *standard_id, const char *revision,
					    const sp_val *document, const char *path,
					    const char *reviewer);

/**
 * @brief Loads and validates the review file of one revision.
 *
 * The corpus is the authority: a review written against another generation
 * is refused, and every row must name a source the corpus holds. A path a
 * row recorded for inspection is ignored.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @param path         Review file; NULL takes standard_review_review_path().
 * @param reviewer     Who records the verdicts; NULL takes the default.
 * @return The review; NULL with a pending error on failure.
 * @exception StandardReviewError when the file is missing, unreadable, a
 *            symlink, malformed, or about another standard or corpus.
 * @exception StandardStoreError when the corpus does not verify.
 */

struct standard_review *standard_review_load(struct standard_store *store,
					     const char *standard_id, const char *revision,
					     const char *path, const char *reviewer);

/**
 * @brief Gives every row of the review.
 *
 * @param self  The review.
 * @return Vector of `struct review_item *`, in file order.
 */

struct sp_vec *standard_review_items(struct standard_review *self);

/**
 * @brief Selects the rows to walk.
 *
 * @param self             The review.
 * @param only_unreviewed  Leave out rows a human already judged.
 * @param only_warning     Keep only rows the automated review marked
 *                         ACCEPTABLE_WARNING.
 * @param stratum          Keep only rows of this stratum; NULL for all.
 * @return List of int row positions, in file order.
 */

sp_val *standard_review_select(struct standard_review *self, bool only_unreviewed,
			       bool only_warning, const char *stratum);

/**
 * @brief Gives the strata the rows were sampled from.
 *
 * @param self  The review.
 * @return The distinct stratum names, sorted.
 */

struct sp_strv *standard_review_strata(struct standard_review *self);

/**
 * @brief Finds where to resume: the first row still awaiting a verdict.
 *
 * @param self       The review.
 * @param positions  List of int row positions, as standard_review_select()
 *                   gives.
 * @return Offset into `positions` of the first unreviewed row; 0 when every
 *         one is reviewed.
 */

int64_t standard_review_resume_at(struct standard_review *self, const sp_val *positions);

/**
 * @brief Gives a bounded excerpt of a row's unit, read through the store.
 *
 * Whitespace runs are collapsed; a text over the limit is cut and ends with
 * an ellipsis.
 *
 * @param self      The review.
 * @param position  Row position.
 * @param limit     Characters at most (STANDARD_REVIEW_EXCERPT_CHARS by
 *                  default).
 * @return The excerpt; NULL with a pending error on failure.
 * @exception IndexError when there is no such row.
 * @exception StandardStoreError when the store cannot resolve the source.
 * @exception KeyError when the corpus does not hold the source.
 */

char *standard_review_excerpt(struct standard_review *self, int64_t position, int64_t limit);

/**
 * @brief Gives the bounded text of the units just before and after a row's.
 *
 * @param self        The review.
 * @param position    Row position.
 * @param neighbours  Units on each side (STANDARD_REVIEW_CONTEXT_UNITS by
 *                    default).
 * @param limit       Characters of each at most
 *                    (STANDARD_REVIEW_CONTEXT_CHARS by default).
 * @return Vector of `struct standard_review_context_entry *`, those before
 *         first; empty when the unit is not in the corpus; NULL with a
 *         pending error on failure.
 * @exception IndexError when there is no such row.
 * @exception StandardStoreError when the units cannot be loaded.
 */

struct sp_vec *standard_review_context(struct standard_review *self, int64_t position,
				       int64_t neighbours, int64_t limit);

/**
 * @brief Records a human verdict on one row, beside the automated one.
 *
 * A row of the first schema has its automated verdict and note moved under
 * their current names on the way.
 *
 * @param self      The review.
 * @param position  Row position.
 * @param verdict   One of standard_review_human_verdicts().
 * @return The row as it now reads; NULL with a pending error on failure.
 * @exception StandardReviewError when the verdict is unknown.
 * @exception IndexError when there is no such row.
 */

struct review_item *standard_review_record(struct standard_review *self, int64_t position,
					   const char *verdict);

/**
 * @brief Clears the human verdict of one row.
 *
 * @param self      The review.
 * @param position  Row position.
 * @return The row as it now reads; NULL with a pending error on failure.
 * @exception IndexError when there is no such row.
 */

struct review_item *standard_review_clear(struct standard_review *self, int64_t position);

/**
 * @brief Counts the rows by review status.
 *
 * @param self  The review.
 * @return Dict of ints keyed "TOTAL", "UNREVIEWED" and each human verdict,
 *         in that order.
 */

sp_val *standard_review_summary(struct standard_review *self);

/**
 * @brief Tells whether every row has a human verdict.
 *
 * @param self  The review.
 * @return true when no row is unreviewed.
 */

bool standard_review_is_complete(struct standard_review *self);

/**
 * @brief Counts the verdicts that block approval.
 *
 * @param self  The review.
 * @return Dict of ints keyed by blocking verdict, holding only those that
 *         occur; empty when nothing blocks.
 */

sp_val *standard_review_blocking(struct standard_review *self);

/**
 * @brief Names the state of the approval gate.
 *
 * @param self  The review.
 * @return "REVIEW_INCOMPLETE", "APPROVAL_BLOCKED" or
 *         "ELIGIBLE_FOR_APPROVAL".
 */

const char *standard_review_approval_state(struct standard_review *self);

/**
 * @brief Rewrites the private review file atomically: verdicts and ids only.
 *
 * The file is durable before it replaces the previous one. A path a row
 * recorded for inspection is dropped: it is not evidence.
 *
 * @param self  The review.
 * @return Path of the file written; NULL with a pending error on failure.
 * @exception StandardReviewError when the active corpus changed during the
 *            review, or the file to replace is a symlink.
 * @exception StandardStoreError when the corpus does not verify.
 * @exception OSError when the file cannot be written.
 */

const char *standard_review_save(struct standard_review *self);

/**
 * @brief Drives the terminal review loop, then saves.
 *
 * Shows each selected row with its excerpt and neighbours, reads one key per
 * line (verdict, skip, clear, back, quit, help) and stops at end of input.
 *
 * @param review     The review.
 * @param positions  List of int row positions to walk.
 * @param in         Where keys are read; NULL for the standard input.
 * @param out        Where the review is rendered; NULL for the standard
 *                   output.
 * @return The number of verdicts recorded; -1 with a pending error on
 *         failure.
 * @exception StandardReviewError when the review cannot be saved.
 * @exception StandardStoreError when a unit cannot be read.
 */

int64_t standard_review_run_review(struct standard_review *review, const sp_val *positions,
				   FILE *in, FILE *out);

/**
 * @brief Runs the review program on explicit streams.
 *
 * Options: `--standard` and `--revision` (required), `--root`, `--reviewer`,
 * `--only-unreviewed`, `--only-warning`, `--stratum`, `--summary` and
 * `--build-sample`.
 *
 * @param argv  The arguments, program name excluded.
 * @param in    Where keys are read; NULL for the standard input.
 * @param out   Where everything is written; NULL for the standard output.
 * @return 0 on success; 2 when the review is unavailable, the stratum is
 *         unknown or the arguments are wrong.
 */

int standard_review_main_io(const struct sp_strv *argv, FILE *in, FILE *out);

/**
 * @brief Entry point of the `standard_review` program.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit code of standard_review_main_io().
 */

int standard_review_main(int argc, char **argv);

#endif
