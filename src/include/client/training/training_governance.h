/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Shared origin, project and permanent-holdout governance for training data.
 */

#ifndef TRAINING_TRAINING_GOVERNANCE_H
#define TRAINING_TRAINING_GOVERNANCE_H

#include <common/sp.h>

class GovernanceDecision;
class TrainingDataGovernancePolicy;
class TrainingEpisode;

#define TRAINING_GOVERNANCE_GOVERNANCE_POLICY_VERSION 1

/**
 * @brief Where a training episode comes from.
 */

enum data_origin {
	DATA_ORIGIN_NORMAL_USAGE,
	DATA_ORIGIN_BENCHMARK,
	DATA_ORIGIN_TEST_FIXTURE,
	DATA_ORIGIN_SYNTHETIC,
	DATA_ORIGIN_MANUAL_IMPORT,
	DATA_ORIGIN_LICENSED_STANDARD,
};

/**
 * @brief Gives the stored text of a data origin.
 *
 * @param origin  Origin to name.
 * @return The value written in episodes and reports, e.g. "NORMAL_USAGE".
 */

const char *data_origin_str(enum data_origin origin);

/**
 * @brief Reads a data origin from its stored text.
 *
 * @param text    Candidate value; NULL matches nothing.
 * @param origin  Receives the origin on success; may be NULL.
 * @return true when text names a known origin.
 */

bool data_origin_parse(const char *text, enum data_origin *origin);

/**
 * @brief Verdict of the governance policy on one episode.
 */

class GovernanceDecision {
public:
	bool allowed;
	const char *origin;            /**< A data origin value, or "UNKNOWN". */
	const char *project;
	const char *split_group_id;
	Strv *reasons;       /**< Every ground for exclusion; empty when allowed. */

	/**
	 * @brief Allocates a decision with no reason and every other field unset.
	 *
	 * @return The new decision.
	 */

	static GovernanceDecision *create();
};

/**
 * @brief Fail-closed policy used by readiness and frozen training bundles.
 *
 * Episodes recorded before the origin field existed are treated as normal
 * usage. Benchmark, test and synthetic data is never allowed by the
 * production profile, even if project filters match.
 */

class TrainingDataGovernancePolicy {
public:
	Strv *include_projects;
	Strv *exclude_projects;
	Strv *permanent_holdout_groups;
	Strv *allowed_origins;   /**< Data origin values. */
	int64_t policy_version;

	/**
	 * @brief Allocates the production policy.
	 *
	 * No project filter, no holdout group, and only normal usage and manual
	 * imports allowed.
	 *
	 * @return The new policy.
	 */

	static TrainingDataGovernancePolicy *create();

	/**
	 * @brief Applies the checks a policy must pass once its fields are set.
	 *
	 * Call it after filling or changing a policy, before using it.
	 *
	 * @return 0 when the policy is coherent, -1 with a pending error otherwise.
	 * @exception ValueError when an allowed origin is unknown, or a project is
	 *            both included and excluded.
	 */

	int validate() const;

	/**
	 * @brief Gives an episode's data origin.
	 *
	 * A licensed standard binding overrides what the episode claims, unless the
	 * binding is public. An origin nobody can classify becomes "UNKNOWN", which
	 * no profile allows.
	 *
	 * @param episode  Episode to classify.
	 * @return A data origin value or "UNKNOWN".
	 */

	static const char *origin_for(const TrainingEpisode *episode);

	/**
	 * @brief Gives the policy as the dict written in readiness and governance reports.
	 *
	 * @return A dict with policy_version and the four lists.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Decides whether one episode may be used, and names every reason it may not.
 *
 * @param self     Policy to apply.
 * @param episode  Episode to assess.
 * @return The decision; NULL with a pending error when the split group cannot be derived.
 */

GovernanceDecision *
training_data_governance_policy_assess(const TrainingDataGovernancePolicy *self,
				       const TrainingEpisode *episode);

#endif
