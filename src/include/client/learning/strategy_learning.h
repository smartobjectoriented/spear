/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Supervised strategy comparisons on independently specified probes.
 *
 * No strategy is an authorization or a completion verdict. The operator's
 * oracle is not included in the model prompt. Comparisons use only observed
 * tool results, and only compare runs of the same case and oracle.
 */

#ifndef LEARNING_STRATEGY_LEARNING_H
#define LEARNING_STRATEGY_LEARNING_H

#include <common/sp.h>

struct tool_record;

/** Pattern a case or family label must match entirely. */

#define STRATEGY_LEARNING_LABEL "[a-zA-Z0-9_-]{1,64}"

/** Pattern an oracle digest must match entirely. */

#define STRATEGY_LEARNING_HEX "[0-9a-f]{64}"

/**
 * @brief Gives the experiment modes.
 *
 * @return "baseline", "adaptive".
 */

const struct sp_strv *strategy_learning_modes(void);

/**
 * @brief Gives the strategies a trial may be classified as.
 *
 * @return "focused", "exploratory", "masked_first", "no_probe".
 */

const struct sp_strv *strategy_learning_strategies(void);

/**
 * @brief Gives the recommendations a trial may run under.
 *
 * @return "none", "focused", "exploratory".
 */

const struct sp_strv *strategy_learning_recommendations(void);

/**
 * @brief Gives the tools counted as inspections before a probe.
 *
 * @return "read_file", "search_files".
 */

const struct sp_strv *strategy_learning_inspections(void);

/**
 * @brief An experiment the operator armed for the next task.
 */

struct experiment_spec {
	const char *root;
	const char *case_; /**< the "case" field */
	const char *family;
	const char *mode;
	struct sp_strv *commands; /**< exact command alternatives that count as the probe */
	int64_t expected_exit;
	const char *marker; /**< text the probe's output must contain */
};

/**
 * @brief Allocates an empty experiment.
 *
 * @return An experiment with no command.
 */

struct experiment_spec *experiment_spec_new(void);

/**
 * @brief Identifies the oracle of an experiment.
 *
 * @param self  Experiment.
 * @return The SHA-256, in hex, of the sorted commands, the expected exit and
 *         the marker.
 */

char *experiment_spec_oracle(const struct experiment_spec *self);

/**
 * @brief Reads an experiment from the operator's JSON.
 *
 * @param payload  JSON object with exactly case, family, mode, commands,
 *                 expected_exit and marker; at most 8192 characters.
 * @param root     Project root; stored resolved.
 * @return The experiment; NULL with a pending error on failure.
 * @exception ValueError when the payload is too large, a field repeats, is
 *            missing, unknown or invalid.
 * @exception JSONDecodeError when the payload is not JSON.
 */

struct experiment_spec *strategy_learning_parse_spec(const char *payload, const char *root);

/**
 * @brief Live steering independent of the hidden oracle; no action is blocked.
 */

struct focused_coach {
	int64_t actions;
	bool probe_seen;
	int64_t next_review;
};

/**
 * @brief Creates a coach that reviews after the third action.
 *
 * @return The coach.
 */

struct focused_coach *focused_coach_new(void);

/**
 * @brief Records one call and returns the remark it deserves.
 *
 * @param self  Coach.
 * @param item  Record of the call.
 * @return A remark on the first completed build or test-like probe, or when
 *         none has been seen by the next review; NULL otherwise.
 */

const char *focused_coach_observe(struct focused_coach *self, const struct tool_record *item);

/**
 * @brief One run of an experiment, classified as it is observed.
 */

struct trial {
	const struct experiment_spec *spec;
	const char *recommendation;
	struct focused_coach *coach; /**< NULL unless the recommendation is "focused" */
	int64_t actions;
	int64_t prior_inspections;
	bool prior_other;
	bool prior_masked;
	const char *strategy;
	sp_val *hit_action; /**< int: the action that satisfied the oracle; NULL until then */
	bool mutated;
};

/**
 * @brief Creates a trial.
 *
 * @param spec            Experiment being run.
 * @param recommendation  Advice the run was given; NULL reads as "none".
 * @return The trial.
 */

struct trial *trial_new(const struct experiment_spec *spec, const char *recommendation);

/**
 * @brief Records one call of the run.
 *
 * @param self               Trial.
 * @param item               Record of the call.
 * @param changed            Whether a change was observed.
 * @param generation_before  Mutation generation before the call.
 * @param generation_after   Mutation generation after the call.
 */

void trial_observe(struct trial *self, const struct tool_record *item, bool changed,
		   int64_t generation_before, int64_t generation_after);

/**
 * @brief Closes the trial and renders what is stored with the episode.
 *
 * @param self    Trial.
 * @param status  Final task status.
 * @param reason  Reason the run stopped.
 * @return A dict with the case, family, oracle, mode, recommendation,
 *         strategy, hit_action, policy_version and passed.
 */

sp_val *trial_finish(const struct trial *self, const char *status, const char *reason);

/**
 * @brief Validates a stored trial against the episode that carries it.
 *
 * @param t        Trial dict read from an episode.
 * @param episode  Episode dict it belongs to.
 * @return true when every field is of the expected kind and consistent.
 */

bool strategy_learning_valid_trial(const sp_val *t, const sp_val *episode);

/**
 * @brief Results of one strategy on one case.
 */

struct strategy_learning_stats {
	int64_t passed;        /**< runs that satisfied the oracle */
	int64_t runs;          /**< all runs, failures included */
	double median_actions; /**< median action count of the passing runs */
};

/**
 * @brief The strategy that won one case, with the results it won on.
 */

struct strategy_learning_comparison {
	const char *case_;
	const char *winner;
	struct sp_map *stats; /**< strategy -> struct strategy_learning_stats * */
};

/**
 * @brief Compares strategies within each case of a family.
 *
 * Cost is never compared across unlike cases. Each strategy needs at least
 * one oracle-passing run; failures count in pass rates. A single pair is
 * pilot evidence, not statistical proof.
 *
 * @param episodes      List of episode dicts, newest first.
 * @param family        Family of the cases to compare.
 * @param exclude_case  Case left out; NULL excludes none.
 * @return struct strategy_learning_comparison *, ordered by case then oracle;
 *         only cases with a strict "focused" or "exploratory" winner.
 */

struct sp_vec *strategy_learning_comparisons(const sp_val *episodes, const char *family,
					     const char *exclude_case);

/**
 * @brief Recommends a strategy for an adaptive experiment from other cases.
 *
 * @param episodes  List of episode dicts, newest first.
 * @param spec      Experiment about to run.
 * @param note      Receives the advisory note for the prompt, "" when there
 *                  is no recommendation; may be NULL.
 * @return "focused" or "exploratory" when one wins more cases, else "none".
 */

const char *strategy_learning_recommendation(const sp_val *episodes,
					     const struct experiment_spec *spec, const char **note);

/**
 * @brief Lists the observed trials for the operator.
 *
 * @param episodes  List of episode dicts.
 * @return One line per valid trial under a heading, at most 32 trials;
 *         "(no H8 trials)" when there is none.
 */

char *strategy_learning_report(const sp_val *episodes);

#endif
