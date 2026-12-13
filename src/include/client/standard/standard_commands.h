/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Strict operator-only `/standard` control plane.
 *
 * The operator ingests documents, binds one of them (and companions beside
 * it) for every session of the machine, rebuilds its indexes and records the
 * human approvals. Nothing here is ever registered as a model tool.
 */

#ifndef STANDARD_STANDARD_COMMANDS_H
#define STANDARD_STANDARD_COMMANDS_H

#include <common/sp.h>

#include <client/standard/standard_progress.h>

struct standard_store;
struct standard_binding;
struct standard_ingestion_manifest;
struct standard_structure_manifest;
struct standard_structure_set;

/**
 * @brief A `/standard` command that cannot be carried out as typed.
 *
 * Derives from ValueError. The message is what the operator is shown.
 */

SP_EXC_DECLARE(StandardCommandError);

/**
 * @brief Owns ingestion and binding; intentionally never a model tool.
 *
 * The binding file belongs to the machine: every session reads the same one.
 */

struct standard_operator {
	struct standard_store *store; /**< Store the bindings are checked against. */
	const char *active_path;      /**< `<root>/.active-binding.json`. */

	/**
	 * Where ingest and rebuild report their phases; NULL reports nothing.
	 * `done` and `total` are ints, or NULL when the phase has no count.
	 */

	standard_progress_fn progress;
	void *progress_ctx;           /**< Passed back to `progress`. */

	/**
	 * The operator bound a standard in this process (use or add). The
	 * binding file is the machine's; this says the session itself asked.
	 */

	bool selected_this_session;
};

/**
 * @brief One bound standard as the binding file names it.
 */

struct standard_operator_bound_name {
	const char *standard_id; /**< str() of the recorded identifier. */
	const char *revision;    /**< str() of the recorded revision. */
};

/**
 * @brief One operator action with the arguments it takes.
 */

struct standard_commands_action {
	const char *name;      /**< Word typed after `/standard`. */
	const char *arguments; /**< Argument synopsis; "" when it takes none. */
};

/**
 * @brief What standard_commands_load_structure_set() re-derived.
 */

struct standard_commands_load_structure_set_result {
	struct standard_structure_manifest *manifest; /**< Stored geometry manifest. */
	struct standard_structure_set *structures;    /**< Geometry extracted again. */
	struct standard_ingestion_manifest *corpus;   /**< Verified corpus manifest. */
	sp_val *layout;                               /**< Parsed `layout.json` (dict). */
};

/**
 * @brief Creates the operator of one store.
 *
 * No progress callback is set and nothing is selected yet; a caller that
 * wants phases reported assigns `progress` and `progress_ctx`.
 *
 * @param store  Store holding the ingested standards.
 * @return The operator.
 */

struct standard_operator *standard_operator_new(struct standard_store *store);

/**
 * @brief Gives the active binding, verified against the store.
 *
 * A corpus that moved under the binding is refused; a retrieval fingerprint
 * that moved over an unchanged corpus is refreshed in the binding file. The
 * role taxonomy the standard ships is registered on the way.
 *
 * @param self  The operator.
 * @return The current binding; NULL when none is bound, and NULL with a
 *         pending error on failure (test sp_err()).
 * @exception StandardCommandError when the binding file is invalid or the
 *            canonical source changed.
 */

struct standard_binding *standard_operator_active_binding(struct standard_operator *self);

/**
 * @brief Binds one stored standard as the active one.
 *
 * Companions already bound are kept, except the one that becomes active.
 *
 * @param self         The operator.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return The new binding; NULL with a pending error on failure.
 * @exception StandardStoreError when the store cannot bind that revision.
 * @exception FileNotFoundError when the revision is not in the store.
 */

struct standard_binding *standard_operator_use(struct standard_operator *self,
					       const char *standard_id, const char *revision);

/**
 * @brief Gives the standards bound beside the active one, each verified.
 *
 * A companion is read, searched and cited like the active standard and is
 * held to the same rule: a corpus that moved underneath it is refused.
 *
 * @param self  The operator.
 * @return Vector of `struct standard_binding *`, possibly empty; NULL with a
 *         pending error on failure.
 * @exception StandardCommandError when a companion binding is invalid or its
 *            canonical source changed.
 */

struct sp_vec *standard_operator_companion_bindings(struct standard_operator *self);

/**
 * @brief Binds one more standard beside the active one.
 *
 * @param self         The operator.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return The companion's binding; NULL with a pending error on failure.
 * @exception StandardCommandError when nothing is active, or when the
 *            standard named is the active one.
 * @exception StandardStoreError when the store cannot bind that revision.
 */

struct standard_binding *standard_operator_add_companion(struct standard_operator *self,
							 const char *standard_id,
							 const char *revision);

/**
 * @brief Unbinds one companion standard.
 *
 * @param self         The operator.
 * @param standard_id  Identifier of the companion.
 * @return true when it was bound and is no longer; false when nothing is
 *         active or it was not a companion, and false with a pending error
 *         on failure (test sp_err()).
 * @exception StandardCommandError when a binding is invalid.
 */

bool standard_operator_drop_companion(struct standard_operator *self, const char *standard_id);

/**
 * @brief Gives the active binding as a session carries it.
 *
 * @param self  The operator.
 * @return The binding as a dict, with a "companions" list when there are
 *         any; NULL when none is bound, and NULL with a pending error on
 *         failure (test sp_err()).
 * @exception StandardCommandError when a binding is invalid.
 */

sp_val *standard_operator_session_binding(struct standard_operator *self);

/**
 * @brief Explains a binding the store can no longer honour, without guessing.
 *
 * Reports what the binding file names and, best effort, what the store still
 * holds for that revision with the commands that recover it.
 *
 * @param self    The operator.
 * @param reason  Message of the StandardCommandError that refused the binding.
 * @return The status text, one fact per line. Never fails.
 */

char *standard_operator_stale_binding_status(struct standard_operator *self,
					     const char *reason);

/**
 * @brief Summarises the candidate corpora awaiting review, on one line.
 *
 * @param self         The operator.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return "Candidates: none" or the list of candidate identifiers; NULL with
 *         a pending error on failure.
 * @exception StandardStoreError when the revision cannot be listed.
 */

char *standard_operator_candidate_summary(struct standard_operator *self,
					  const char *standard_id, const char *revision);

/**
 * @brief Gives a metadata-only old-versus-candidate summary of one candidate.
 *
 * A candidate that cannot be loaded is reported as unreadable, with the
 * error, instead of failing.
 *
 * @param self          The operator.
 * @param standard_id   Identifier of the stored standard.
 * @param revision      Its revision.
 * @param candidate_id  Candidate to report.
 * @return The indented report.
 */

char *standard_operator_candidate_report(struct standard_operator *self,
					 const char *standard_id, const char *revision,
					 const char *candidate_id);

/**
 * @brief Clears the binding: the file then records no active standard.
 *
 * @param self  The operator.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the binding file cannot be written.
 */

int standard_operator_unbind(struct standard_operator *self);

/**
 * @brief Names the active standard and its companions, as recorded.
 *
 * Nothing is verified, so nothing slow runs: the binding file is read and
 * that is all.
 *
 * @param self  The operator.
 * @return Vector of `struct standard_operator_bound_name *`, the active one
 *         first; NULL with a pending error on failure.
 * @exception OSError when the binding file exists and cannot be read.
 */

struct sp_vec *standard_operator_bound_names(struct standard_operator *self);

/**
 * @brief Every operator action the handler implements, in help order.
 *
 * The usage string and the help listing are both rendered from this table,
 * so an action cannot be handled and go missing from the help.
 *
 * @return The table, ended by an entry whose name is NULL.
 */

const struct standard_commands_action *standard_commands_standard_actions(void);

/**
 * @brief Gives the one-line usage of `/standard`.
 *
 * @return "usage: /standard " followed by the action names joined by "|".
 */

char *standard_commands_standard_usage(void);

/**
 * @brief Gives the operator actions for the interactive help.
 *
 * @return One "  /standard <name> <arguments>" line per action, to print
 *         verbatim.
 */

struct sp_strv *standard_commands_standard_help_lines(void);

/**
 * @brief Says how a document is searched right now, and who decided it.
 *
 * The document records its own setting; a session variable may still
 * override it, and the summary names the override so it cannot go unseen.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return "<mode>, completion <n> (<origin>)", or "UNAVAILABLE (<reason>)"
 *         when the store cannot read the settings; NULL with a pending error
 *         on failure.
 * @exception StandardConfigurationError when SPEAR_STANDARD_RETRIEVAL_MODE
 *            names no retrieval mode.
 */

char *standard_commands_retrieval_summary(struct standard_store *store,
					  const char *standard_id, const char *revision);

/**
 * @brief Gives the candidates for the word being typed after `/standard`.
 *
 * Identifiers and revisions come from the store. A path (ingest) is left to
 * the caller, which knows the filesystem; only what is a property of the
 * command is returned.
 *
 * @param words  Complete words before the one being typed, `/standard`
 *               itself excluded.
 * @param text   Start of the word being typed; "" when nothing is typed yet.
 * @param store  Store listing the ingested standards.
 * @return The sorted candidates that start with `text`, possibly none; NULL
 *         with a pending error on failure.
 */

struct sp_strv *standard_commands_complete_standard(const struct sp_strv *words,
						    const char *text,
						    struct standard_store *store);

/**
 * @brief Carries out one `/standard` command line.
 *
 * The line is split as a shell would split it. Ingest, rebuild and the
 * approval actions report their phases through the operator's progress
 * callback and may run for a long time.
 *
 * @param command  The whole line, starting with `/standard`.
 * @param op       Operator the command acts through.
 * @return The text to show the operator; NULL with a pending error on
 *         failure.
 * @exception StandardCommandError for a syntax error, an unknown action, bad
 *            arguments, or an action the store or a review gate refuses.
 * @exception StandardStoreError passed through from an action that reads the
 *            store without a refusal of its own (list, status, ingest,
 *            rebuild, verify).
 */

char *standard_commands_handle_standard_command(const char *command,
						struct standard_operator *op);

/**
 * @brief Re-derives the stored geometry and proves it is the one on disk.
 *
 * The structures are extracted again from the verified corpus and the pinned
 * layout; they must land on the fingerprint the store recorded.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return The manifest, the structures, the corpus manifest and the layout;
 *         NULL with a pending error on failure.
 * @exception StandardSemanticError when the stored geometry does not
 *            reproduce.
 * @exception StandardStructureError when the structures are missing or stale.
 * @exception StandardStoreError when the corpus does not verify.
 * @exception FileNotFoundError when the layout artifact is absent.
 */

struct standard_commands_load_structure_set_result *
standard_commands_load_structure_set(struct standard_store *store, const char *standard_id,
				     const char *revision);

#endif
