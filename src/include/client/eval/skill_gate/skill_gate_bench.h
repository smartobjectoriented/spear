/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Labelled benchmark for the skill gate: which skills a turn is offered.
 *
 * Eligibility and relevance are kept apart. Eligibility is the deterministic
 * selector's (scope, project, task class) and is never questioned here; the
 * policies differ only in how they choose among the eligible skills:
 *
 *   current   the similarity lookup as it runs today: the library's eight
 *             nearest skills by MiniLM cosine distance, those within 0.55,
 *             then eligibility, then the two nearest
 *   relaxed   the same with another distance threshold and cap
 *   metadata  a skill's declared `triggers:` decide when the request uses
 *             one; the similarity lookup decides only for skills that
 *             declare none
 *   all       every eligible skill, no relevance gate
 *
 * Each case labels the skills relevant to it and those clearly irrelevant; a
 * skill in neither is neutral. Labels are read by this program only.
 */

#ifndef EVAL_SKILL_GATE_SKILL_GATE_BENCH_H
#define EVAL_SKILL_GATE_SKILL_GATE_BENCH_H

#include <common/sp.h>

struct skill;
struct workspace_context;

/**
 * @brief Nearest skills of the library the similarity lookup considers.
 */

#define SKILL_GATE_BENCH_LIBRARY_HITS 8

/**
 * @brief Cosine distance within which the lookup keeps a skill.
 */

#define SKILL_GATE_BENCH_DISTANCE 0.55

/**
 * @brief Skills offered to a turn at most.
 */

#define SKILL_GATE_BENCH_CAP 2

/**
 * @brief The model and metric of the production skills collection.
 */

struct mini_lm {
	void *function;       /**< The embedding function, owned by the retrieval block. */
	struct sp_map *cache; /**< Text -> its vector, so each text is embedded once. */
};

/**
 * @brief Gives the directory of this bench in the application tree.
 *
 * Its `fixture` directory and `cases.json` are the default skills and cases.
 *
 * @return The directory, two levels below the application directory.
 */

const char *skill_gate_bench_here(void);

/**
 * @brief Builds the workspace a case runs in.
 *
 * A name found in `projects` is a registered project rooted at its "path".
 * Otherwise the case file's own entry decides whether it is registered, and
 * the root is a directory that does not exist.
 *
 * @param name        Workspace name of the case.
 * @param workspaces  The case file's "workspaces" dict: name -> {"registered",
 *                    "spec"}; may be empty.
 * @param projects    Dict of real projects, name -> registry entry; may be empty.
 * @return The workspace; NULL with a pending error on failure.
 * @exception KeyError when a project entry has no "path".
 */

struct workspace_context *skill_gate_bench_workspace_for(const char *name,
							 const sp_val *workspaces,
							 const sp_val *projects);

/**
 * @brief Opens the embedder with an empty cache.
 *
 * @return The embedder; NULL with a pending error when it cannot be set up.
 */

struct mini_lm *mini_lm_new(void);

/**
 * @brief Embeds a text, once.
 *
 * @param self  The embedder.
 * @param text  Text to embed.
 * @param dim   Receives the number of components.
 * @return The vector, shared with the cache; NULL with a pending error when
 *         the embedding fails.
 */

const float *mini_lm_vector(struct mini_lm *self, const char *text, size_t *dim);

/**
 * @brief Measures the cosine distance between two texts.
 *
 * @param self   The embedder.
 * @param left   First text.
 * @param right  Second text.
 * @return One minus the cosine of their vectors. 0 with a pending error on
 *         failure: test sp_err().
 * @exception ZeroDivisionError when one of the vectors is null.
 */

double mini_lm_distance(struct mini_lm *self, const char *left, const char *right);

/**
 * @brief Reads a skill's declared `triggers:`.
 *
 * The skill library keeps it as an unknown frontmatter key: a comma-separated
 * list, optionally in square brackets, each item optionally quoted.
 *
 * @param skill  The skill.
 * @return The trigger terms, in order; empty when the skill declares none.
 */

struct sp_strv *skill_gate_bench_triggers(const struct skill *skill);

/**
 * @brief Tells whether a request uses one of a skill's declared triggers.
 *
 * Case is ignored, and a trigger matches only as a whole term: not inside a
 * longer word, nor next to a hyphen.
 *
 * @param skill    The skill.
 * @param request  The user's request.
 * @return true when at least one trigger occurs.
 */

bool skill_gate_bench_triggered(const struct skill *skill, const char *request);

/**
 * @brief Computes, for every case and phase, what every policy chooses from.
 *
 * @param spec      The case file: {"cases": [{"id", "workspace", "request",
 *                  "phases", "relevant", "irrelevant"}], "workspaces": {...}}.
 * @param library   The skills (struct skill *).
 * @param projects  As skill_gate_bench_workspace_for().
 * @param minilm    The embedder.
 * @return A list of row dicts: "case", "phase", "eligible" (ids
 *         "skill:<name>" the selector kept), "distance" (id -> distance from
 *         the request, for the whole library), "nearest" (every id, nearest
 *         first) and "ms"; NULL with a pending error on failure.
 * @exception KeyError when a case lacks one of its keys.
 */

sp_val *skill_gate_bench_evaluate(const sp_val *spec, const struct sp_vec *library,
				  const sp_val *projects, struct mini_lm *minilm);

/**
 * @brief Applies one policy to one row.
 *
 * @param row        A row of skill_gate_bench_evaluate().
 * @param policy     "all", "metadata", or anything else for the similarity
 *                   lookup ("current").
 * @param library    The skills (struct skill *).
 * @param threshold  Distance kept, a float; callers default to
 *                   SKILL_GATE_BENCH_DISTANCE. NULL only with "all".
 * @param cap        Skills kept at most, an int; callers default to
 *                   SKILL_GATE_BENCH_CAP. NULL for no cap.
 * @return The ids chosen, nearest first; NULL with a pending error on failure.
 * @exception TypeError when a policy that compares distances has no threshold.
 */

struct sp_strv *skill_gate_bench_choose(const sp_val *row, const char *policy,
					const struct sp_vec *library, const sp_val *threshold,
					const sp_val *cap);

/**
 * @brief Scores what a policy chose against the labels.
 *
 * Only eligible skills count, on either side of the labels.
 *
 * @param rows    Rows of skill_gate_bench_evaluate().
 * @param picks   What the policy chose for each row, in the same order
 *                (struct sp_strv *).
 * @param tokens  Dict, skill id -> token cost of its document.
 * @return A dict: "precision", "recall" (1.0 when nothing was chosen or
 *         relevant), "false_inclusions", "false_exclusions", "average" and
 *         "maximum" skills per selection, "tokens" per selection and
 *         "mistakes", one line per wrong inclusion or miss; NULL with a
 *         pending error on failure.
 * @exception ZeroDivisionError when there is no row.
 * @exception KeyError when a chosen skill has no token cost.
 */

sp_val *skill_gate_bench_tally(const sp_val *rows, const struct sp_vec *picks,
			       const sp_val *tokens);

/**
 * @brief Entry point of the skill gate bench.
 *
 * Options: --skills DIR, --cases FILE, --projects FILE, --details. Prints
 * one line per policy, the mistakes of the reference policies (of all with
 * --details), the rank of the relevant skills, and every selection.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return 0 on success, 2 on a usage error, 1 when the bench fails.
 */

int skill_gate_bench_main(int argc, char **argv);

#endif
