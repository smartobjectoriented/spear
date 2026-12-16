/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Evidence-based readiness decisions for governed training data.
 */

#ifndef TRAINING_TRAINING_READINESS_H
#define TRAINING_TRAINING_READINESS_H

#include <common/sp.h>

class SplitConfiguration;
class TrainingDataGovernancePolicy;
class TrainingEpisode;
class TrainingReadinessEvaluator;
class TrainingReadinessIndex;
class TrainingReadinessPolicy;
class TrainingReadinessReport;
class TrainingStageReadiness;
class TrainingStore;

#define TRAINING_READINESS_READINESS_SCHEMA_VERSION 1
#define TRAINING_READINESS_READINESS_POLICY_VERSION 1

/**
 * @brief State of the data behind one training stage.
 */

enum training_readiness_state {
	TRAINING_READINESS_STATE_EMPTY,
	TRAINING_READINESS_STATE_COLLECTING,
	TRAINING_READINESS_STATE_READY,
	TRAINING_READINESS_STATE_BLOCKED,
	TRAINING_READINESS_STATE_NEEDS_REVIEW,
};

/**
 * @brief Gives the stored text of a readiness state.
 *
 * @param state  State to name.
 * @return The value written in reports, e.g. "NEEDS_REVIEW".
 */

const char *training_readiness_state_str(enum training_readiness_state state);

/**
 * @brief How far a training stage may go with the data at hand.
 */

enum readiness_level {
	READINESS_LEVEL_NOT_READY,
	READINESS_LEVEL_READY_FOR_SMOKE,
	READINESS_LEVEL_READY_FOR_EXPERIMENT,
};

/**
 * @brief Gives the stored text of a readiness level.
 *
 * @param level  Level to name.
 * @return The value written in reports, e.g. "READY_FOR_SMOKE".
 */

const char *readiness_level_str(enum readiness_level level);

/**
 * @brief What to do next with the corpus.
 */

enum training_strategy_recommendation {
	TRAINING_STRATEGY_RECOMMENDATION_COLLECT_MORE_DATA,
	TRAINING_STRATEGY_RECOMMENDATION_SFT_ONLY,
	TRAINING_STRATEGY_RECOMMENDATION_SFT_THEN_UNPAIRED_PREFERENCE,
	TRAINING_STRATEGY_RECOMMENDATION_SFT_THEN_PAIRED_PREFERENCE,
	TRAINING_STRATEGY_RECOMMENDATION_NEEDS_MANUAL_DATA_REVIEW,
};

/**
 * @brief Gives the stored text of a recommendation.
 *
 * @param recommendation  Recommendation to name.
 * @return The value written in reports, e.g. "SFT_ONLY".
 */

const char *
training_strategy_recommendation_str(enum training_strategy_recommendation recommendation);

/**
 * @brief Verdict on one training stage.
 */

class TrainingStageReadiness {
public:
	const char *stage;           /**< "SFT", "UNPAIRED_PREFERENCE" or "PAIRED_PREFERENCE". */
	const char *state;           /**< A readiness state value. */
	const char *level;           /**< A readiness level value. */
	Strv *reasons;     /**< What blocks the stage. */
	Strv *warnings;    /**< What keeps it out of an experiment. */
	sp_val *metrics;             /**< Dict of the figures the verdict rests on. */

	/**
	 * @brief Allocates a stage verdict with empty reasons, warnings and metrics.
	 *
	 * @return The new verdict.
	 */

	static TrainingStageReadiness *create();

	/**
	 * @brief Gives a stage verdict as a dict of its fields.
	 *
	 * @return A dict holding every field under its own name.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Readiness of the three training stages and the evidence behind it.
 */

class TrainingReadinessReport {
public:
	int64_t schema_version;
	int64_t policy_version;
	TrainingStageReadiness *sft;
	TrainingStageReadiness *unpaired_preference;
	TrainingStageReadiness *paired_preference;
	const char *recommendation;      /**< A recommendation value. */
	sp_val *governance;              /**< Dict: policy, origin_distribution, exclusions. */
	sp_val *distribution;            /**< Dict of corpus distributions. */
	sp_val *token_validation;        /**< Dict describing how lengths were checked. */

	/**
	 * @brief Allocates an empty report.
	 *
	 * @return The new report, with no stage and empty dicts.
	 */

	static TrainingReadinessReport *create();

	/**
	 * @brief Gives the report as the dict stored in readiness.json.
	 *
	 * @return A dict holding every field under its own name, stages included.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Renders the report as the Markdown page shipped in a bundle.
	 *
	 * @return The Markdown text.
	 */

	char *to_markdown() const;
};

/**
 * @brief Operational thresholds; callers may set values for their experiment.
 */

class TrainingReadinessPolicy {
public:
	int64_t sft_smoke_train_samples;
	int64_t sft_experiment_samples;
	int64_t sft_experiment_split_groups;
	int64_t sft_experiment_projects;
	int64_t minimum_validation_samples;
	int64_t minimum_test_samples;
	int64_t unpaired_smoke_per_class;
	int64_t unpaired_experiment_per_class;
	int64_t unpaired_experiment_groups;
	int64_t paired_smoke_pairs;
	int64_t paired_experiment_pairs;
	int64_t paired_experiment_contexts;
	double maximum_quarantine_rate;
	double maximum_duplicate_rate;
	double minimum_strong_evidence_rate;
	double maximum_preference_class_ratio;
	bool allow_preference_without_sft_baseline;
	int64_t policy_version;

	/**
	 * @brief Allocates a policy with the default thresholds.
	 *
	 * @return The new policy.
	 */

	static TrainingReadinessPolicy *create();

	/**
	 * @brief Applies the checks a policy must pass once its fields are set.
	 *
	 * Call it after changing a policy, before using it.
	 *
	 * @return 0 when the thresholds are coherent, -1 with a pending error otherwise.
	 * @exception ValueError when a count is negative, a rate is outside [0, 1] or
	 *            the class ratio is below one.
	 */

	int validate() const;

	/**
	 * @brief Gives the policy as a dict of its thresholds.
	 *
	 * @return A dict holding every field under its own name.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Judges each training stage on the data a store actually holds.
 */

class TrainingReadinessEvaluator {
public:
	TrainingStore *store;
	TrainingReadinessPolicy *policy;
	TrainingDataGovernancePolicy *governance;
	SplitConfiguration *split;

	/**
	 * @brief Binds an evaluator to a store and to its policies.
	 *
	 * @param store       Store to read.
	 * @param policy      Thresholds; NULL for the defaults.
	 * @param governance  Governance policy; NULL for the production one.
	 * @param split       Split percentages; NULL for the defaults.
	 * @return The new evaluator.
	 */

	static TrainingReadinessEvaluator *create(TrainingStore *store,
							   TrainingReadinessPolicy *policy,
							   TrainingDataGovernancePolicy *governance,
							   SplitConfiguration *split);

	/**
	 * @brief Builds the readiness report of the store.
	 *
	 * The dataset builders run over the whole store and their output is filtered
	 * afterwards: split assignment must not depend on what governance allows.
	 *
	 * @param token_validation  Result of an exact tokenizer check, a dict; NULL
	 *                          when lengths were only estimated.
	 * @return The report; NULL with a pending error on failure.
	 * @exception TrainingStoreError when an indexed episode cannot be loaded.
	 * @exception SFTDatasetError when the SFT builder fails.
	 * @exception PreferenceDatasetError when the preference builder fails.
	 */

	TrainingReadinessReport *evaluate(const sp_val *token_validation);
};

/**
 * @brief Cheap, rebuildable counters updated as episodes are sealed; never dataset truth.
 */

class TrainingReadinessIndex {
public:
	const char *directory;       /**< root/datasets/readiness */
	const char *path;            /**< directory/summary.json */
	const char *checksum_path;   /**< directory/summary.sha256 */

	/**
	 * @brief Names the index of a training store; nothing is created yet.
	 *
	 * @param root  Root directory of the training store.
	 * @return The new index.
	 */

	static TrainingReadinessIndex *create(const char *root);

	/**
	 * @brief Records one episode in the index and rewrites it atomically.
	 *
	 * @param episode  Episode just sealed.
	 * @return 0 on success, -1 with a pending error on failure.
	 * @exception ValueError when the existing index is corrupt or unsupported.
	 * @exception OSError on a filesystem failure.
	 */

	int update_episode(const TrainingEpisode *episode);

	/**
	 * @brief Reads the index after verifying its checksum.
	 *
	 * @return The index dict (schema_version, episodes), empty when nothing was
	 *         written yet; NULL with a pending error on failure.
	 * @exception ValueError when the checksum disagrees or the schema is unsupported.
	 * @exception OSError when one of the two files cannot be read.
	 * @exception JSONDecodeError when the summary is not JSON.
	 */

	sp_val *load();
};

#endif
