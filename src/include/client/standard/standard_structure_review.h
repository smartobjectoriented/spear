/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

class StandardStore;
class StandardStructureManifest;
class StandardStructureReview;
class StandardStructureStore;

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
 * @brief Tables StandardStructureReview::sample_tables() takes per stratum by default.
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

class StandardStructureReview {
public:
	StandardStore *store;                      /**< Store of the standard. */
	const char *standard_id;                           /**< Standard under review. */
	const char *revision;                              /**< Its revision. */
	const char *reviewer;                              /**< Who records the verdicts. */
	StandardStructureStore *structures_store; /**< Where structures live. */
	StandardStructureManifest *manifest;      /**< Manifest they were loaded with. */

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
	 * Normative links already looked up: table id to a `Map *` of
	 * `StandardNormativeRangeLink *` keyed by cell id.
	 */

	Map *links;

	/**
	 * Geometry re-derived for the links; NULL until first needed.
	 */

	struct standard_commands_load_structure_set_result *structures;

	/**
	 * @brief Gives the verdicts a human may record.
	 *
	 * @return "PASS", "ACCEPTABLE_WARNING", "FAIL" and "NEEDS_FOLLOWUP", in that
	 *         order; it must not be modified.
	 */

	static const Strv *human_verdicts();

	/**
	 * @brief Gives the verdicts that block approval.
	 *
	 * @return "FAIL" and "NEEDS_FOLLOWUP"; it must not be modified.
	 */

	static const Strv *blocking_verdicts();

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

	static const Strv *review_dimensions();

	/**
	 * @brief Gives the operator identity verdicts are recorded under.
	 *
	 * @return SPEARKA_OPERATOR, else USER, each stripped and when not blank; else
	 *         "operator".
	 */

	static const char *default_reviewer();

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

	static Strv *sample_tables(const sp_val *tables, int64_t per_stratum);

	/**
	 * @brief Loads the structures of one revision and the verdicts beside them.
	 *
	 * @param store        Store holding the standard.
	 * @param standard_id  Identifier of the stored standard.
	 * @param revision     Its revision.
	 * @param reviewer     Who records the verdicts; NULL or "" takes
	 *                     StandardStructureReview::default_reviewer().
	 * @return The review; NULL with a pending error on failure.
	 * @exception StandardStructureError when the structures are missing, stale
	 *            or malformed, or the recorded review belongs to other
	 *            structures.
	 * @exception StandardStoreError when the corpus does not verify.
	 * @exception FileNotFoundError when the revision is not in the store.
	 */

	static StandardStructureReview *create(StandardStore *store,
							const char *standard_id,
							const char *revision, const char *reviewer);

	/**
	 * @brief Gives the rules that position a field a diagram names but never places.
	 *
	 * Advisory only: when the geometry cannot be re-derived or the rules cannot
	 * be read, there are simply no links, so a panel still renders.
	 *
	 * @param table_id  Table the diagram is.
	 * @return Map of `StandardNormativeRangeLink *` keyed by the cell
	 *         id each rule positions; empty when there are none. Never fails.
	 */

	Map *normative_links(const char *table_id);

	/**
	 * @brief Gives the pinned layout artifact, read once, for raw word geometry.
	 *
	 * @return The parsed `layout.json`; NULL when the revision has none or it is
	 *         a symlink, and NULL with a pending error on failure (test
	 *         sp_err()).
	 * @exception JSONDecodeError when the artifact is not JSON.
	 */

	sp_val *get_layout();

	/**
	 * @brief Gives one table candidate.
	 *
	 * @param table_id  Its identifier.
	 * @return The table dict; NULL with a pending error on failure.
	 * @exception StandardStructureError when no table has that identifier.
	 */

	sp_val *table(const char *table_id);

	/**
	 * @brief Finds where to resume: the first table still awaiting a verdict.
	 *
	 * @param ids   Table ids, as standard_structure_review_selection() gives.
	 * @return Offset into `ids` of the first unreviewed table; 0 when every one
	 *         is reviewed.
	 */

	int64_t resume_at(const Strv *ids);

	/**
	 * @brief Records a verdict beside, never over, the automated status.
	 *
	 * The automated geometry status and warnings are kept in the row as they
	 * were; a dimension that is not given is recorded as "UNKNOWN".
	 *
	 * @param table_id    Table judged.
	 * @param verdict     One of StandardStructureReview::human_verdicts().
	 * @param dimensions  Dict of str judgements keyed by review dimension; NULL
	 *                    for none.
	 * @return 0, or -1 with a pending error.
	 * @exception StandardStructureError when the verdict, a dimension or the
	 *            table is unknown.
	 */

	int record(const char *table_id, const char *verdict, const sp_val *dimensions);

	/**
	 * @brief Forgets the verdict of one table.
	 *
	 * @param table_id  Table to clear; one without a verdict is left alone.
	 */

	void clear(const char *table_id);

	/**
	 * @brief Counts the tables by verdict.
	 *
	 * @return Dict of ints keyed "TOTAL", "UNREVIEWED" and each human verdict,
	 *         in that order.
	 */

	sp_val *summary();

	/**
	 * @brief Writes the verdict file atomically.
	 *
	 * @return Path of the file written; NULL with a pending error on failure.
	 * @exception StandardStructureError when the structures changed during the
	 *            review, or the file to replace is a symlink.
	 * @exception OSError when the file cannot be written.
	 */

	const char *save();

	/**
	 * @brief Renders one table as a text grid.
	 *
	 * Shows the first rows, each cell cut to a fixed width and header
	 * candidates marked "H", then how many rows were left out.
	 *
	 * @param table_id  Table to render.
	 * @return The grid, one row per line; NULL with a pending error on failure.
	 * @exception StandardStructureError when no table has that identifier.
	 */

	char *grid_text(const char *table_id);

	/**
	 * @brief Writes a local SVG of the inferred geometry, for eyeballing a table.
	 *
	 * @param table_id  Table to draw.
	 * @return Path of `figures/<table id>.svg` in the structures directory; NULL
	 *         with a pending error on failure.
	 * @exception StandardStructureError when no table has that identifier, or
	 *            the file to replace is a symlink.
	 * @exception OSError when the file cannot be written.
	 */

	const char *svg(const char *table_id);

	/**
	 * @brief Advises on one bitfield candidate: what the labels say, what the shapes suggest.
	 *
	 * Advisory only, and nothing here reads meaning out of prose. A span is
	 * called a field because the label states its bits, or because it covers a
	 * contiguous run of ruler labels; reserved because the visible label says so.
	 *
	 * @param table_id  Table the candidate sits on.
	 * @return Dict with "candidate" (RECOMMEND_PASS, RECOMMEND_ACCEPTABLE_WARNING,
	 *         RECOMMEND_FOLLOWUP or RECOMMEND_REJECT), "reasons" and "spans",
	 *         and for a table that has bit-label geometry also "bit_order",
	 *         "ruler_trusted" and "words"; NULL with a pending error on failure.
	 * @exception StandardStructureError when no table has that identifier.
	 */

	sp_val *recommend(const char *table_id);

	/**
	 * @brief Drives the terminal review loop, then saves.
	 *
	 * Shows each selected table with its grid and, for a bitfield candidate, the
	 * advice and the approval command; reads one key per line (verdict, skip,
	 * clear, back, view as SVG, quit, help) and stops at end of input.
	 *
	 * @param ids     Table ids to walk.
	 * @param in      Where keys are read; NULL for the standard input.
	 * @param out     Where the review is rendered; NULL for the standard output.
	 * @return The number of verdicts recorded; -1 with a pending error on
	 *         failure.
	 * @exception StandardStructureError when the review cannot be saved.
	 */

	int64_t run_review(const Strv *ids, FILE *in, FILE *out);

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

	static int main_io(const Strv *argv, FILE *in, FILE *out);

	/**
	 * @brief Entry point of the `standard_structure_review` program.
	 *
	 * @param argc  Number of arguments, program name included.
	 * @param argv  The arguments.
	 * @return The exit code of StandardStructureReview::main_io().
	 */

	static int main(int argc, char **argv);

	/**
	 * @brief Selects the tables to walk.
	 *
	 * @param opts  Which tables to keep; NULL keeps every table.
	 * @return The table ids, in the order of the structures; NULL with a pending
	 *         error on failure.
	 * @exception KeyError when a table lacks a field a filter reads.
	 */

	Strv *selection(const struct standard_structure_review_selection_opts *opts);
};

#endif
