/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Operator-only review of derived table geometry.
 *
 * Geometry that an algorithm is confident about is still not geometry a
 * person has looked at. This walks the candidates, shows each as a text grid
 * with its warnings and the canonical sources behind it, and records a human
 * verdict.
 *
 * Nothing here is registered as a model tool, and no structure is rewritten:
 * the review records verdicts beside the structures, never over them.
 */

#ifndef STANDARD_STANDARD_STRUCTURE_REVIEW_H
#define STANDARD_STANDARD_STRUCTURE_REVIEW_H

#include <common/sp.h>

struct standard_store;
struct standard_structure_store;
struct standard_structure_manifest;
struct standard_commands_load_structure_set_result;

/**
 * @brief Name of the verdict file, in the structures directory of a revision.
 */

#define STANDARD_STRUCTURE_REVIEW_REVIEW_FILE "review.json"

/**
 * @brief Schema version written into the verdict file.
 */

#define STANDARD_STRUCTURE_REVIEW_REVIEW_SCHEMA_VERSION 1

/**
 * @brief Verdict of a table no human has judged yet.
 */

#define STANDARD_STRUCTURE_REVIEW_UNREVIEWED "UNREVIEWED"

/**
 * @brief Tables standard_structure_review_sample_tables() takes per stratum by default.
 */

#define STANDARD_STRUCTURE_REVIEW_SAMPLE_PER_STRATUM 4

/**
 * @brief Which tables standard_structure_review_selection() keeps.
 *
 * A zeroed structure, like a NULL pointer, selects every table.
 */

struct standard_structure_review_selection_opts {
	bool only_unreviewed;       /**< Leave out tables that have a verdict. */
	bool sample;                /**< A stratified spread instead of every table. */
	bool bitfields;             /**< Only candidates with bit-label geometry. */
	bool provenance_sufficient; /**< Only tables whose semantic cells all have sources. */
	sp_val *page;               /**< Int: only tables covering this page; NULL for any. */
};

/**
 * @brief The derived structures of one revision, with their human verdicts.
 */

struct standard_structure_review {
	struct standard_store *store;                      /**< Store of the standard. */
	const char *standard_id;                           /**< Standard under review. */
	const char *revision;                              /**< Its revision. */
	const char *reviewer;                              /**< Who records the verdicts. */
	struct standard_structure_store *structures_store; /**< Where structures live. */
	struct standard_structure_manifest *manifest;      /**< Manifest they were loaded with. */

	/**
	 * Table candidates: list of dicts, each given a "_bitfield" bool saying
	 * whether a bitfield candidate sits on it.
	 */

	sp_val *tables;
	sp_val *bitfields; /**< Bitfield candidates (dicts) keyed by table id. */
	const char *path;  /**< Verdict file. */
	sp_val *verdicts;  /**< Recorded verdict rows (dicts) keyed by table id. */
	sp_val *layout;    /**< Pinned layout artifact; NULL until first read. */

	/**
	 * Normative links already looked up: table id to a `struct sp_map *` of
	 * `struct standard_normative_range_link *` keyed by cell id.
	 */

	struct sp_map *links;

	/**
	 * Geometry re-derived for the links; NULL until first needed.
	 */

	struct standard_commands_load_structure_set_result *structures;
};

/**
 * @brief Gives the verdicts a human may record.
 *
 * @return "PASS", "ACCEPTABLE_WARNING", "FAIL" and "NEEDS_FOLLOWUP", in that
 *         order; it must not be modified.
 */

const struct sp_strv *standard_structure_review_human_verdicts(void);

/**
 * @brief Gives the verdicts that block approval.
 *
 * @return "FAIL" and "NEEDS_FOLLOWUP"; it must not be modified.
 */

const struct sp_strv *standard_structure_review_blocking_verdicts(void);

/**
 * @brief Gives the aspects judged independently of the single verdict.
 *
 * A table can be a correct region with wrong columns, or have right columns
 * with provenance that is not good enough.
 *
 * @return "geometry_correct", "row_structure_correct",
 *         "column_structure_correct", "provenance_sufficient" and
 *         "bitfield_candidate_correct"; it must not be modified.
 */

const struct sp_strv *standard_structure_review_review_dimensions(void);

/**
 * @brief Gives the operator identity verdicts are recorded under.
 *
 * @return SPEAR_OPERATOR, else USER, each stripped and when not blank; else
 *         "operator".
 */

const char *standard_structure_review_default_reviewer(void);

/**
 * @brief Picks a stratified spread of candidates, not the first N of page one.
 *
 * The strata are tried in a fixed order (bitfield-like, multi-page, no
 * caption, large, simple, wide, each geometry warning, clean); a table
 * already taken by one stratum is not taken again.
 *
 * @param tables       List of table dicts, as a review holds them.
 * @param per_stratum  Tables per stratum, at most
 *                     (STANDARD_STRUCTURE_REVIEW_SAMPLE_PER_STRATUM by
 *                     default).
 * @return The chosen table ids, in the order they were taken; NULL with a
 *         pending error on failure.
 * @exception KeyError when a table has no "table_id".
 */

struct sp_strv *standard_structure_review_sample_tables(const sp_val *tables,
							int64_t per_stratum);

/**
 * @brief Loads the structures of one revision and the verdicts beside them.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @param reviewer     Who records the verdicts; NULL or "" takes
 *                     standard_structure_review_default_reviewer().
 * @return The review; NULL with a pending error on failure.
 * @exception StandardStructureError when the structures are missing, stale
 *            or malformed, or the recorded review belongs to other
 *            structures.
 * @exception StandardStoreError when the corpus does not verify.
 * @exception FileNotFoundError when the revision is not in the store.
 */

struct standard_structure_review *standard_structure_review_new(struct standard_store *store,
								const char *standard_id,
								const char *revision,
								const char *reviewer);

/**
 * @brief Gives the rules that position a field a diagram names but never places.
 *
 * Advisory only: when the geometry cannot be re-derived or the rules cannot
 * be read, there are simply no links, so a panel still renders.
 *
 * @param self      The review.
 * @param table_id  Table the diagram is.
 * @return Map of `struct standard_normative_range_link *` keyed by the cell
 *         id each rule positions; empty when there are none. Never fails.
 */

struct sp_map *standard_structure_review_normative_links(struct standard_structure_review *self,
							  const char *table_id);

/**
 * @brief Gives the pinned layout artifact, read once, for raw word geometry.
 *
 * @param self  The review.
 * @return The parsed `layout.json`; NULL when the revision has none or it is
 *         a symlink, and NULL with a pending error on failure (test
 *         sp_err()).
 * @exception JSONDecodeError when the artifact is not JSON.
 */

sp_val *standard_structure_review_layout(struct standard_structure_review *self);

/**
 * @brief Selects the tables to walk.
 *
 * @param self  The review.
 * @param opts  Which tables to keep; NULL keeps every table.
 * @return The table ids, in the order of the structures; NULL with a pending
 *         error on failure.
 * @exception KeyError when a table lacks a field a filter reads.
 */

struct sp_strv *
standard_structure_review_selection(struct standard_structure_review *self,
				    const struct standard_structure_review_selection_opts *opts);

/**
 * @brief Gives one table candidate.
 *
 * @param self      The review.
 * @param table_id  Its identifier.
 * @return The table dict; NULL with a pending error on failure.
 * @exception StandardStructureError when no table has that identifier.
 */

sp_val *standard_structure_review_table(struct standard_structure_review *self,
					const char *table_id);

/**
 * @brief Finds where to resume: the first table still awaiting a verdict.
 *
 * @param self  The review.
 * @param ids   Table ids, as standard_structure_review_selection() gives.
 * @return Offset into `ids` of the first unreviewed table; 0 when every one
 *         is reviewed.
 */

int64_t standard_structure_review_resume_at(struct standard_structure_review *self,
					    const struct sp_strv *ids);

/**
 * @brief Records a verdict beside, never over, the automated status.
 *
 * The automated geometry status and warnings are kept in the row as they
 * were; a dimension that is not given is recorded as "UNKNOWN".
 *
 * @param self        The review.
 * @param table_id    Table judged.
 * @param verdict     One of standard_structure_review_human_verdicts().
 * @param dimensions  Dict of str judgements keyed by review dimension; NULL
 *                    for none.
 * @return 0, or -1 with a pending error.
 * @exception StandardStructureError when the verdict, a dimension or the
 *            table is unknown.
 */

int standard_structure_review_record(struct standard_structure_review *self,
				     const char *table_id, const char *verdict,
				     const sp_val *dimensions);

/**
 * @brief Forgets the verdict of one table.
 *
 * @param self      The review.
 * @param table_id  Table to clear; one without a verdict is left alone.
 */

void standard_structure_review_clear(struct standard_structure_review *self,
				     const char *table_id);

/**
 * @brief Counts the tables by verdict.
 *
 * @param self  The review.
 * @return Dict of ints keyed "TOTAL", "UNREVIEWED" and each human verdict,
 *         in that order.
 */

sp_val *standard_structure_review_summary(struct standard_structure_review *self);

/**
 * @brief Writes the verdict file atomically.
 *
 * @param self  The review.
 * @return Path of the file written; NULL with a pending error on failure.
 * @exception StandardStructureError when the structures changed during the
 *            review, or the file to replace is a symlink.
 * @exception OSError when the file cannot be written.
 */

const char *standard_structure_review_save(struct standard_structure_review *self);

/**
 * @brief Renders one table as a text grid.
 *
 * Shows the first rows, each cell cut to a fixed width and header
 * candidates marked "H", then how many rows were left out.
 *
 * @param self      The review.
 * @param table_id  Table to render.
 * @return The grid, one row per line; NULL with a pending error on failure.
 * @exception StandardStructureError when no table has that identifier.
 */

char *standard_structure_review_grid_text(struct standard_structure_review *self,
					  const char *table_id);

/**
 * @brief Writes a local SVG of the inferred geometry, for eyeballing a table.
 *
 * @param self      The review.
 * @param table_id  Table to draw.
 * @return Path of `figures/<table id>.svg` in the structures directory; NULL
 *         with a pending error on failure.
 * @exception StandardStructureError when no table has that identifier, or
 *            the file to replace is a symlink.
 * @exception OSError when the file cannot be written.
 */

const char *standard_structure_review_svg(struct standard_structure_review *self,
					  const char *table_id);

/**
 * @brief Advises on one bitfield candidate: what the labels say, what the shapes suggest.
 *
 * Advisory only, and nothing here reads meaning out of prose. A span is
 * called a field because the label states its bits, or because it covers a
 * contiguous run of ruler labels; reserved because the visible label says so.
 *
 * @param review    The review.
 * @param table_id  Table the candidate sits on.
 * @return Dict with "candidate" (RECOMMEND_PASS, RECOMMEND_ACCEPTABLE_WARNING,
 *         RECOMMEND_FOLLOWUP or RECOMMEND_REJECT), "reasons" and "spans",
 *         and for a table that has bit-label geometry also "bit_order",
 *         "ruler_trusted" and "words"; NULL with a pending error on failure.
 * @exception StandardStructureError when no table has that identifier.
 */

sp_val *standard_structure_review_recommend(struct standard_structure_review *review,
					    const char *table_id);

/**
 * @brief Drives the terminal review loop, then saves.
 *
 * Shows each selected table with its grid and, for a bitfield candidate, the
 * advice and the approval command; reads one key per line (verdict, skip,
 * clear, back, view as SVG, quit, help) and stops at end of input.
 *
 * @param review  The review.
 * @param ids     Table ids to walk.
 * @param in      Where keys are read; NULL for the standard input.
 * @param out     Where the review is rendered; NULL for the standard output.
 * @return The number of verdicts recorded; -1 with a pending error on
 *         failure.
 * @exception StandardStructureError when the review cannot be saved.
 */

int64_t standard_structure_review_run_review(struct standard_structure_review *review,
					     const struct sp_strv *ids, FILE *in, FILE *out);

/**
 * @brief Runs the structure review program on explicit streams.
 *
 * Options: `--standard` and `--revision` (required), `--root`, `--reviewer`,
 * `--only-unreviewed`, `--sample`, `--bitfields`,
 * `--only-provenance-sufficient`, `--page` and `--summary`.
 *
 * @param argv  The arguments, program name excluded.
 * @param in    Where keys are read; NULL for the standard input.
 * @param out   Where everything is written; NULL for the standard output.
 * @return 0 on success; 2 when the structures are unavailable or the
 *         arguments are wrong.
 */

int standard_structure_review_main_io(const struct sp_strv *argv, FILE *in, FILE *out);

/**
 * @brief Entry point of the `standard_structure_review` program.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit code of standard_structure_review_main_io().
 */

int standard_structure_review_main(int argc, char **argv);

#endif
