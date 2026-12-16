/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Grounded paired and unpaired preference mining from canonical episodes.
 *
 * Pairing is intentionally stricter than recovery linkage: an automatically
 * approved pair must contain two observed completions for the exact same
 * model-visible decision context. Changed-context recoveries remain
 * independent outcome-labelled observations.
 */

#ifndef TRAINING_PREFERENCE_DATASET_H
#define TRAINING_PREFERENCE_DATASET_H

#include <common/sp.h>
#include <client/training/sft_dataset.h>
#include <client/training/training_data.h>
#include <client/training/training_splits.h>

class DecisionContextIndex;
class OutcomeLabelPolicy;
class OutcomePreferenceSample;
class PreferenceBuildResult;
class PreferenceCandidate;
class PreferenceConfiguration;
class PreferenceDatasetBuilder;
class TrainingStore;
class TurnObservation;

/**
 * @brief Schema version of a stored pair or outcome sample.
 */

#define PREFERENCE_DATASET_PREFERENCE_SCHEMA_VERSION 1

/**
 * @brief Version of the outcome labelling policy.
 */

#define PREFERENCE_DATASET_OUTCOME_POLICY_VERSION 2

/**
 * @brief Version of the preference exporter.
 */

#define PREFERENCE_DATASET_PREFERENCE_EXPORTER_VERSION 1

/**
 * @brief Schema version of the decision context index file.
 */

#define PREFERENCE_DATASET_CONTEXT_INDEX_SCHEMA_VERSION 1

/**
 * @brief Version of the decision context fingerprint.
 */

#define DECISION_CONTEXT_FINGERPRINT_VERSION 1

/**
 * @brief The VERSION of outcome_label_policy.
 */

#define OUTCOME_LABEL_POLICY_VERSION PREFERENCE_DATASET_OUTCOME_POLICY_VERSION

/**
 * @brief A preference dataset or index that is corrupt, malformed or leaks across splits.
 *
 * Derives from RuntimeError.
 */

SP_EXC_DECLARE(PreferenceDatasetError);

/**
 * @brief What the observed outcome says about a turn.
 */

enum outcome_label {
	OUTCOME_LABEL_DESIRABLE,   /**< "DESIRABLE" */
	OUTCOME_LABEL_UNDESIRABLE, /**< "UNDESIRABLE" */
	OUTCOME_LABEL_UNKNOWN,     /**< "UNKNOWN" */
};

/**
 * @brief Gives the stored text of an outcome label.
 *
 * @param value  The label.
 * @return Its text.
 */

const char *outcome_label_str(enum outcome_label value);

/**
 * @brief How much the evidence behind a label can carry.
 */

enum evidence_strength {
	EVIDENCE_STRENGTH_STRONG,   /**< "STRONG" */
	EVIDENCE_STRENGTH_MODERATE, /**< "MODERATE" */
	EVIDENCE_STRENGTH_WEAK,     /**< "WEAK" */
};

/**
 * @brief Gives the stored text of an evidence strength.
 *
 * @param value  The strength.
 * @return Its text.
 */

const char *evidence_strength_str(enum evidence_strength value);

/**
 * @brief Which preference product an export writes.
 */

enum preference_profile {
	PREFERENCE_PROFILE_PAIRED_DPO,       /**< "paired_dpo" */
	PREFERENCE_PROFILE_UNPAIRED_OUTCOME, /**< "unpaired_outcome" */
};

/**
 * @brief Gives the text of a preference profile, as the command line names it.
 *
 * @param value  The profile.
 * @return Its text.
 */

const char *preference_profile_str(enum preference_profile value);

/**
 * @brief Reads a preference profile from its text.
 *
 * @param text   The text.
 * @param value  Receives the profile.
 * @return False when the text names no profile.
 */

bool preference_profile_parse(const char *text, enum preference_profile *value);

/**
 * @brief How the two halves of a pair relate.
 */

enum comparison_status {
	COMPARISON_STATUS_EXACT_CONTEXT,                /**< "EXACT_CONTEXT" */
	COMPARISON_STATUS_NOT_PAIRABLE_CONTEXT_CHANGED, /**< "NOT_PAIRABLE_CONTEXT_CHANGED" */
	COMPARISON_STATUS_NOT_COMPARABLE,               /**< "NOT_COMPARABLE" */
	COMPARISON_STATUS_CONFLICT,                     /**< "CONFLICT" */
};

/**
 * @brief Gives the stored text of a comparison status.
 *
 * @param value  The status.
 * @return Its text.
 */

const char *comparison_status_str(enum comparison_status value);

/**
 * @brief What a preference export selects and how it bounds a candidate.
 */

class PreferenceConfiguration {
public:
	const char *profile;                   /**< A preference_profile text, "paired_dpo". */
	SplitConfiguration *split;     /**< 90 / 5 / 5 by default. */
	bool allow_external_web;               /**< False by default. */
	int64_t max_approximate_tokens;        /**< 32768 by default. */
	Strv *project_filters;       /**< Empty: every project. */
	Strv *split_filters;         /**< Empty: every split. */
	Strv *superseded_memory_ids; /**< Empty by default. */

	/**
	 * @brief Allocates a preference configuration with the default field values.
	 *
	 * Call PreferenceConfiguration::validate() after changing a field.
	 *
	 * @return The configuration.
	 */

	static PreferenceConfiguration *create();

	/**
	 * @brief Checks a preference configuration.
	 *
	 * @return 0; -1 with a pending error.
	 * @exception ValueError when the profile is unknown, max_approximate_tokens
	 *            is not positive or a split filter names no split.
	 */

	int validate() const;
};

/**
 * @brief Identifies the decision the model faced, and nothing else.
 *
 * Two completions are only comparable if the model saw exactly the same
 * thing before producing them: prompt, tools, role and purpose. Anything
 * from outside the model boundary would make a pair claim more than the
 * evidence supports.
 *
 * @param prompt   List of OpenAI-form messages the model was sent.
 * @param tools    List of OpenAI-form tool definitions it was offered.
 * @param role     Agent role.
 * @param purpose  Purpose of the call.
 * @return "context_" followed by 64 hex digits.
 */

char *decision_context_fingerprint_compute(const sp_val *prompt, const sp_val *tools,
					   const char *role, const char *purpose);

/**
 * @brief A chosen and a rejected completion for one decision context.
 */

class PreferenceCandidate {
public:
	const char *preference_id;
	int64_t schema_version;
	const char *decision_context_hash;
	const char *split_group_id;
	const char *chosen_episode_id;
	const char *chosen_turn_id;
	const char *rejected_episode_id;
	const char *rejected_turn_id;
	sp_val *prompt;                        /**< List of OpenAI-form messages. */
	sp_val *chosen;                        /**< List holding the chosen message. */
	sp_val *rejected;                      /**< List holding the rejected message. */
	const char *tool_view_hash;
	sp_val *tools;                         /**< List of OpenAI-form tool definitions. */
	sp_val *chosen_outcome_evidence;       /**< Dict. */
	sp_val *rejected_outcome_evidence;     /**< Dict. */
	Strv *comparison_basis;
	const char *evidence_strength;         /**< An evidence_strength text. */
	const char *comparison_status;         /**< A comparison_status text. */
	const char *review_status;             /**< A review_status text. */
	Strv *review_flags;
	Strv *provenance;
	Strv *memory_provenance_ids;
	sp_val *redaction_metadata;            /**< Dict: {"chosen", "rejected"}. */
	sp_val *source_checksums;              /**< Dict: episode id -> checksum text. */
	Strv *harness_commits;
	int64_t character_count;
	int64_t token_count;
	const char *token_count_kind;
	const char *length_status;             /**< A length_status text. */
	const char *fingerprint;
	const char *split;                     /**< "train", "validation" or "test". */

	/**
	 * @brief Allocates an empty pair.
	 *
	 * @return The pair: empty lists and dicts, NULL texts, zero counts.
	 */

	static PreferenceCandidate *create();

	/**
	 * @brief Gives a pair as a dict, the form that is stored.
	 *
	 * @return A fresh, deep dict with one key per field.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Gives the record a trainer reads for a pair.
	 *
	 * @return {"prompt", "chosen", "rejected"} with "tools" added when there are some.
	 */

	sp_val *trainer_record() const;
};

/**
 * @brief One completion with the label its observed outcome earned.
 */

class OutcomePreferenceSample {
public:
	const char *sample_id;
	int64_t schema_version;
	const char *source_episode_id;
	const char *source_turn_id;
	const char *decision_context_hash;
	sp_val *prompt;                        /**< List of OpenAI-form messages. */
	sp_val *completion;                    /**< List holding the completion message. */
	bool desirable;
	Strv *grounded_label_basis;
	const char *evidence_strength;         /**< An evidence_strength text. */
	const char *tool_view_hash;
	sp_val *tools;                         /**< List of OpenAI-form tool definitions. */
	Strv *action_ids;
	sp_val *tool_outcomes;                 /**< List of dicts, one per tool call. */
	Strv *recovery_turn_ids;
	Strv *provenance;
	Strv *memory_provenance_ids;
	const char *review_status;             /**< A review_status text. */
	Strv *review_flags;
	sp_val *redaction_metadata;            /**< Dict. */
	const char *source_checksum;
	const char *harness_commit;            /**< NULL when unknown. */
	const char *split_group_id;
	int64_t character_count;
	int64_t token_count;
	const char *token_count_kind;
	const char *length_status;             /**< A length_status text. */
	const char *fingerprint;
	const char *split;                     /**< "train", "validation" or "test". */

	/**
	 * @brief Allocates an empty outcome sample.
	 *
	 * @return The sample: empty lists and dicts, NULL texts, zero counts.
	 */

	static OutcomePreferenceSample *create();

	/**
	 * @brief Gives an outcome sample as a dict, the form that is stored.
	 *
	 * @return A fresh, deep dict with one key per field.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Gives the record a trainer reads for an outcome sample.
	 *
	 * @return {"prompt", "completion", "label"} with "tools" added when there are some.
	 */

	sp_val *trainer_record() const;
};

/**
 * @brief One captured turn, labelled and redacted, before any pairing.
 */

class TurnObservation {
public:
	const char *episode_id;
	const char *turn_id;
	const char *task_id;
	sp_val *prompt;                    /**< List of OpenAI-form messages. */
	sp_val *completion;                /**< Dict: the assistant message. */
	sp_val *tools;                     /**< List of OpenAI-form tool definitions. */
	const char *context_hash;          /**< decision_context_fingerprint_compute(). */
	const char *completion_hash;
	const char *completion_type;
	const char *label;                 /**< An outcome_label text. */
	Strv *label_basis;
	const char *evidence_strength;     /**< An evidence_strength text. */
	const char *review_status;         /**< A review_status text. */
	Strv *review_flags;
	const char *tool_view_hash;
	Strv *action_ids;
	sp_val *tool_outcomes;             /**< List of dicts, one per tool call. */
	Strv *recovery_turn_ids;
	Strv *provenance;
	Strv *memory_ids;
	sp_val *redaction;                 /**< Dict. */
	const char *source_checksum;
	const char *harness_commit;        /**< NULL when unknown. */
	const char *split_group_id;
	const char *split;                 /**< "train", "validation" or "test". */
	int64_t character_count;
	int64_t token_count;
	const char *length_status;         /**< A length_status text. */

	/**
	 * @brief Allocates an empty observation.
	 *
	 * @return The observation: empty lists and dicts, NULL texts, zero counts.
	 */

	static TurnObservation *create();
};

/**
 * @brief What a build produced, held back or counted.
 */

class PreferenceBuildResult {
public:
	Vec *paired;       /**< PreferenceCandidate *: auto-approved. */
	Vec *unpaired;     /**< OutcomePreferenceSample *: auto-approved. */
	Vec *all_paired;   /**< PreferenceCandidate *: every pair. */
	Vec *all_unpaired; /**< OutcomePreferenceSample *: every labelled one. */
	Vec *observations; /**< TurnObservation * */
	sp_val *report;              /**< Dict: the quality report. */
	sp_val *source_checksums;    /**< Dict: episode id -> checksum text. */
	sp_val *tool_schemas;        /**< Dict: tool view hash -> schema snapshot. */

	/**
	 * @brief Allocates an empty build result.
	 *
	 * @return The result: empty lists and dicts.
	 */

	static PreferenceBuildResult *create();
};

/**
 * @brief Labels turns from observed outcomes and the operator's verdicts.
 */

class OutcomeLabelPolicy {
public:
	int64_t version;         /**< OUTCOME_LABEL_POLICY_VERSION */
	Map *verdicts; /**< Episode id -> const char * "good" or "bad". */

	/**
	 * @brief Creates a labelling policy.
	 *
	 * @param verdicts  The operator's verdicts, episode id -> const char * "good"
	 *                  or "bad", as the training store gives them; NULL for
	 *                  none. The map is copied.
	 * @return The policy.
	 */

	static OutcomeLabelPolicy *create(const Map *verdicts);

	/**
	 * @brief Gives the turn labels that make a turn undesirable.
	 *
	 * @return The set; it must not be modified.
	 */

	static const Set *negative_labels();

	/**
	 * @brief Gives the turn labels that show a turn made progress.
	 *
	 * @return The set; it must not be modified.
	 */

	static const Set *progress_labels();

	/**
	 * @brief Labels one turn from observed outcomes, or refuses to.
	 *
	 * Unknown is the honest default and is used freely: a turn is only called
	 * desirable or undesirable when something actually observed says so. The
	 * basis is always given, so a label can be audited afterwards.
	 *
	 * @param episode   The episode the turn belongs to.
	 * @param turn      The turn; it is the episode's answer only when it is the
	 *                  very object that ends episode->turns.
	 * @param basis     Receives what the label rests on.
	 * @param strength  Receives how strong that evidence is.
	 * @return The label.
	 */

	enum outcome_label label(const TrainingEpisode *episode,
				 const TrainingTurn *turn, Strv **basis,
				 enum evidence_strength *strength) const;
};

/**
 * @brief Rebuildable, checksummed filesystem index of observed decision inputs.
 */

class DecisionContextIndex {
public:
	const char *root;          /**< Resolved root of the training store. */
	const char *directory;     /**< <root>/datasets/preferences/index */
	const char *path;          /**< <directory>/decision-contexts.json */
	const char *checksum_path; /**< <directory>/decision-contexts.sha256 */
	const char *lock_path;     /**< <directory>/.index.lock */

	/**
	 * @brief Names the index of a training store, without touching the disk.
	 *
	 * @param root  Root of the training store.
	 * @return The index.
	 */

	static DecisionContextIndex *create(const char *root);

	/**
	 * @brief Reads the index after verifying its checksum.
	 *
	 * Neither file present means the index was never built, and gives an empty
	 * one; one present without the other is corruption.
	 *
	 * @return {"schema_version", "contexts"}; NULL with a pending error.
	 * @exception PreferenceDatasetError when the index is unreadable, does not
	 *            match its checksum or is of an unsupported schema.
	 */

	sp_val *load() const;

	/**
	 * @brief Adds observations to the index, under its exclusive lock.
	 *
	 * Each observation replaces any earlier row for the same turn, and the rows
	 * are kept sorted, so the file is byte-stable.
	 *
	 * @param observations  TurnObservation *
	 * @param rebuild       Starts from an empty index instead of the stored one.
	 * @return 0; -1 with a pending error.
	 * @exception PreferenceDatasetError when the stored index is corrupt.
	 * @exception OSError when the index cannot be locked or written.
	 */

	int update(const Vec *observations, bool rebuild);
};

/**
 * @brief Mines the pairs and the outcome samples of a training store.
 */

class PreferenceDatasetBuilder {
public:
	TrainingStore *store;
	PreferenceConfiguration *configuration;
	TrainingRedactionPolicy *redaction_policy;
	OutcomeLabelPolicy *outcome_policy;
	DecisionContextIndex *index;

	/**
	 * @brief Creates a builder over a training store.
	 *
	 * @param store             The store; open one first to build from a path.
	 * @param configuration     NULL for the default configuration.
	 * @param redaction_policy  NULL for the policy of the process environment.
	 * @param outcome_policy    NULL for a policy over the store's operator verdicts.
	 * @return The builder; NULL with a pending error.
	 * @exception ValueError when the configuration is invalid.
	 * @exception OSError when the store's verdict journal cannot be read.
	 */

	static PreferenceDatasetBuilder *create(TrainingStore *store,
							 PreferenceConfiguration *configuration,
							 TrainingRedactionPolicy *redaction_policy,
							 OutcomeLabelPolicy *outcome_policy);

	/**
	 * @brief Mines every pair and outcome sample the stored episodes support.
	 *
	 * Every desirable answer is paired against every undesirable one for the
	 * same decision context; that is the whole pairing rule.
	 *
	 * @return The result; NULL with a pending error.
	 * @exception PreferenceDatasetError when a source episode or its checksum is
	 *            corrupt, a tool view does not match its hash, or a split group
	 *            or an episode spans more than one split.
	 */

	PreferenceBuildResult *build();

	/**
	 * @brief Adds one episode's decision contexts to the index as it is captured.
	 *
	 * A turn that cannot be observed is skipped: indexing is an optimisation,
	 * and a build derives everything again from the episodes.
	 *
	 * @param episode  The stored episode.
	 * @return 0; -1 with a pending error.
	 * @exception PreferenceDatasetError when the source checksum is missing or
	 *            malformed, or the stored index is corrupt.
	 * @exception OSError when the index cannot be locked or written.
	 */

	int index_episode(const TrainingEpisode *episode);

	/**
	 * @brief Rebuilds the decision context index from every stored episode.
	 *
	 * @return 0; -1 with a pending error.
	 * @exception PreferenceDatasetError when a source episode is corrupt.
	 * @exception OSError when the index cannot be locked or written.
	 */

	int rebuild_index();

	/**
	 * @brief Builds, then writes the dataset below an output directory.
	 *
	 * The dataset directory is named after the inputs and the configuration, so
	 * the same build always lands in the same place. The splits hold only what
	 * was auto-approved; the sample manifest beside them lists every candidate,
	 * so a reviewer can see what was held back and why.
	 *
	 * @param output_directory  Directory below which the dataset directory goes.
	 * @param dry_run           Builds and validates without writing anything.
	 * @param report_only       Same: nothing is written.
	 * @param dataset_dir       Receives the dataset directory, NULL when nothing
	 *                          was written; may be NULL.
	 * @return The build result; NULL with a pending error.
	 * @exception PreferenceDatasetError as PreferenceDatasetBuilder::build().
	 * @exception OSError when a file cannot be written.
	 */

	PreferenceBuildResult *materialize(const char *output_directory, bool dry_run,
						    bool report_only, const char **dataset_dir);
};

#endif
