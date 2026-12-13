/* SPDX-License-Identifier: Apache-2.0 */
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

struct training_store;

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

struct preference_configuration {
	const char *profile;                   /**< A preference_profile text, "paired_dpo". */
	struct split_configuration *split;     /**< 90 / 5 / 5 by default. */
	bool allow_external_web;               /**< False by default. */
	int64_t max_approximate_tokens;        /**< 32768 by default. */
	struct sp_strv *project_filters;       /**< Empty: every project. */
	struct sp_strv *split_filters;         /**< Empty: every split. */
	struct sp_strv *superseded_memory_ids; /**< Empty by default. */
};

/**
 * @brief Allocates a preference configuration with the default field values.
 *
 * Call preference_configuration_validate() after changing a field.
 *
 * @return The configuration.
 */

struct preference_configuration *preference_configuration_new(void);

/**
 * @brief Checks a preference configuration.
 *
 * @param self  The configuration.
 * @return 0; -1 with a pending error.
 * @exception ValueError when the profile is unknown, max_approximate_tokens
 *            is not positive or a split filter names no split.
 */

int preference_configuration_validate(const struct preference_configuration *self);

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

struct preference_candidate {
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
	struct sp_strv *comparison_basis;
	const char *evidence_strength;         /**< An evidence_strength text. */
	const char *comparison_status;         /**< A comparison_status text. */
	const char *review_status;             /**< A review_status text. */
	struct sp_strv *review_flags;
	struct sp_strv *provenance;
	struct sp_strv *memory_provenance_ids;
	sp_val *redaction_metadata;            /**< Dict: {"chosen", "rejected"}. */
	sp_val *source_checksums;              /**< Dict: episode id -> checksum text. */
	struct sp_strv *harness_commits;
	int64_t character_count;
	int64_t token_count;
	const char *token_count_kind;
	const char *length_status;             /**< A length_status text. */
	const char *fingerprint;
	const char *split;                     /**< "train", "validation" or "test". */
};

/**
 * @brief Allocates an empty pair.
 *
 * @return The pair: empty lists and dicts, NULL texts, zero counts.
 */

struct preference_candidate *preference_candidate_new(void);

/**
 * @brief Gives a pair as a dict, the form that is stored.
 *
 * @param self  The pair.
 * @return A fresh, deep dict with one key per field.
 */

sp_val *preference_candidate_to_val(const struct preference_candidate *self);

/**
 * @brief Gives the record a trainer reads for a pair.
 *
 * @param self  The pair.
 * @return {"prompt", "chosen", "rejected"} with "tools" added when there are some.
 */

sp_val *preference_candidate_trainer_record(const struct preference_candidate *self);

/**
 * @brief One completion with the label its observed outcome earned.
 */

struct outcome_preference_sample {
	const char *sample_id;
	int64_t schema_version;
	const char *source_episode_id;
	const char *source_turn_id;
	const char *decision_context_hash;
	sp_val *prompt;                        /**< List of OpenAI-form messages. */
	sp_val *completion;                    /**< List holding the completion message. */
	bool desirable;
	struct sp_strv *grounded_label_basis;
	const char *evidence_strength;         /**< An evidence_strength text. */
	const char *tool_view_hash;
	sp_val *tools;                         /**< List of OpenAI-form tool definitions. */
	struct sp_strv *action_ids;
	sp_val *tool_outcomes;                 /**< List of dicts, one per tool call. */
	struct sp_strv *recovery_turn_ids;
	struct sp_strv *provenance;
	struct sp_strv *memory_provenance_ids;
	const char *review_status;             /**< A review_status text. */
	struct sp_strv *review_flags;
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
};

/**
 * @brief Allocates an empty outcome sample.
 *
 * @return The sample: empty lists and dicts, NULL texts, zero counts.
 */

struct outcome_preference_sample *outcome_preference_sample_new(void);

/**
 * @brief Gives an outcome sample as a dict, the form that is stored.
 *
 * @param self  The sample.
 * @return A fresh, deep dict with one key per field.
 */

sp_val *outcome_preference_sample_to_val(const struct outcome_preference_sample *self);

/**
 * @brief Gives the record a trainer reads for an outcome sample.
 *
 * @param self  The sample.
 * @return {"prompt", "completion", "label"} with "tools" added when there are some.
 */

sp_val *outcome_preference_sample_trainer_record(const struct outcome_preference_sample *self);

/**
 * @brief One captured turn, labelled and redacted, before any pairing.
 */

struct turn_observation {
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
	struct sp_strv *label_basis;
	const char *evidence_strength;     /**< An evidence_strength text. */
	const char *review_status;         /**< A review_status text. */
	struct sp_strv *review_flags;
	const char *tool_view_hash;
	struct sp_strv *action_ids;
	sp_val *tool_outcomes;             /**< List of dicts, one per tool call. */
	struct sp_strv *recovery_turn_ids;
	struct sp_strv *provenance;
	struct sp_strv *memory_ids;
	sp_val *redaction;                 /**< Dict. */
	const char *source_checksum;
	const char *harness_commit;        /**< NULL when unknown. */
	const char *split_group_id;
	const char *split;                 /**< "train", "validation" or "test". */
	int64_t character_count;
	int64_t token_count;
	const char *length_status;         /**< A length_status text. */
};

/**
 * @brief Allocates an empty observation.
 *
 * @return The observation: empty lists and dicts, NULL texts, zero counts.
 */

struct turn_observation *turn_observation_new(void);

/**
 * @brief What a build produced, held back or counted.
 */

struct preference_build_result {
	struct sp_vec *paired;       /**< struct preference_candidate *: auto-approved. */
	struct sp_vec *unpaired;     /**< struct outcome_preference_sample *: auto-approved. */
	struct sp_vec *all_paired;   /**< struct preference_candidate *: every pair. */
	struct sp_vec *all_unpaired; /**< struct outcome_preference_sample *: every labelled one. */
	struct sp_vec *observations; /**< struct turn_observation * */
	sp_val *report;              /**< Dict: the quality report. */
	sp_val *source_checksums;    /**< Dict: episode id -> checksum text. */
	sp_val *tool_schemas;        /**< Dict: tool view hash -> schema snapshot. */
};

/**
 * @brief Allocates an empty build result.
 *
 * @return The result: empty lists and dicts.
 */

struct preference_build_result *preference_build_result_new(void);

/**
 * @brief Labels turns from observed outcomes and the operator's verdicts.
 */

struct outcome_label_policy {
	int64_t version;         /**< OUTCOME_LABEL_POLICY_VERSION */
	struct sp_map *verdicts; /**< Episode id -> const char * "good" or "bad". */
};

/**
 * @brief Creates a labelling policy.
 *
 * @param verdicts  The operator's verdicts, episode id -> const char * "good"
 *                  or "bad", as the training store gives them; NULL for
 *                  none. The map is copied.
 * @return The policy.
 */

struct outcome_label_policy *outcome_label_policy_new(const struct sp_map *verdicts);

/**
 * @brief Gives the turn labels that make a turn undesirable.
 *
 * @return The set; it must not be modified.
 */

const struct sp_set *outcome_label_policy_negative_labels(void);

/**
 * @brief Gives the turn labels that show a turn made progress.
 *
 * @return The set; it must not be modified.
 */

const struct sp_set *outcome_label_policy_progress_labels(void);

/**
 * @brief Labels one turn from observed outcomes, or refuses to.
 *
 * Unknown is the honest default and is used freely: a turn is only called
 * desirable or undesirable when something actually observed says so. The
 * basis is always given, so a label can be audited afterwards.
 *
 * @param self      The policy.
 * @param episode   The episode the turn belongs to.
 * @param turn      The turn; it is the episode's answer only when it is the
 *                  very object that ends episode->turns.
 * @param basis     Receives what the label rests on.
 * @param strength  Receives how strong that evidence is.
 * @return The label.
 */

enum outcome_label outcome_label_policy_label(const struct outcome_label_policy *self,
					      const struct training_episode *episode,
					      const struct training_turn *turn,
					      struct sp_strv **basis,
					      enum evidence_strength *strength);

/**
 * @brief Rebuildable, checksummed filesystem index of observed decision inputs.
 */

struct decision_context_index {
	const char *root;          /**< Resolved root of the training store. */
	const char *directory;     /**< <root>/datasets/preferences/index */
	const char *path;          /**< <directory>/decision-contexts.json */
	const char *checksum_path; /**< <directory>/decision-contexts.sha256 */
	const char *lock_path;     /**< <directory>/.index.lock */
};

/**
 * @brief Names the index of a training store, without touching the disk.
 *
 * @param root  Root of the training store.
 * @return The index.
 */

struct decision_context_index *decision_context_index_new(const char *root);

/**
 * @brief Reads the index after verifying its checksum.
 *
 * Neither file present means the index was never built, and gives an empty
 * one; one present without the other is corruption.
 *
 * @param self  The index.
 * @return {"schema_version", "contexts"}; NULL with a pending error.
 * @exception PreferenceDatasetError when the index is unreadable, does not
 *            match its checksum or is of an unsupported schema.
 */

sp_val *decision_context_index_load(const struct decision_context_index *self);

/**
 * @brief Adds observations to the index, under its exclusive lock.
 *
 * Each observation replaces any earlier row for the same turn, and the rows
 * are kept sorted, so the file is byte-stable.
 *
 * @param self          The index.
 * @param observations  struct turn_observation *
 * @param rebuild       Starts from an empty index instead of the stored one.
 * @return 0; -1 with a pending error.
 * @exception PreferenceDatasetError when the stored index is corrupt.
 * @exception OSError when the index cannot be locked or written.
 */

int decision_context_index_update(struct decision_context_index *self,
				  const struct sp_vec *observations, bool rebuild);

/**
 * @brief Mines the pairs and the outcome samples of a training store.
 */

struct preference_dataset_builder {
	struct training_store *store;
	struct preference_configuration *configuration;
	struct training_redaction_policy *redaction_policy;
	struct outcome_label_policy *outcome_policy;
	struct decision_context_index *index;
};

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

struct preference_dataset_builder *preference_dataset_builder_new(
	struct training_store *store, struct preference_configuration *configuration,
	struct training_redaction_policy *redaction_policy,
	struct outcome_label_policy *outcome_policy);

/**
 * @brief Mines every pair and outcome sample the stored episodes support.
 *
 * Every desirable answer is paired against every undesirable one for the
 * same decision context; that is the whole pairing rule.
 *
 * @param self  The builder.
 * @return The result; NULL with a pending error.
 * @exception PreferenceDatasetError when a source episode or its checksum is
 *            corrupt, a tool view does not match its hash, or a split group
 *            or an episode spans more than one split.
 */

struct preference_build_result *preference_dataset_builder_build(
	struct preference_dataset_builder *self);

/**
 * @brief Adds one episode's decision contexts to the index as it is captured.
 *
 * A turn that cannot be observed is skipped: indexing is an optimisation,
 * and a build derives everything again from the episodes.
 *
 * @param self     The builder.
 * @param episode  The stored episode.
 * @return 0; -1 with a pending error.
 * @exception PreferenceDatasetError when the source checksum is missing or
 *            malformed, or the stored index is corrupt.
 * @exception OSError when the index cannot be locked or written.
 */

int preference_dataset_builder_index_episode(struct preference_dataset_builder *self,
					     const struct training_episode *episode);

/**
 * @brief Rebuilds the decision context index from every stored episode.
 *
 * @param self  The builder.
 * @return 0; -1 with a pending error.
 * @exception PreferenceDatasetError when a source episode is corrupt.
 * @exception OSError when the index cannot be locked or written.
 */

int preference_dataset_builder_rebuild_index(struct preference_dataset_builder *self);

/**
 * @brief Builds, then writes the dataset below an output directory.
 *
 * The dataset directory is named after the inputs and the configuration, so
 * the same build always lands in the same place. The splits hold only what
 * was auto-approved; the sample manifest beside them lists every candidate,
 * so a reviewer can see what was held back and why.
 *
 * @param self              The builder.
 * @param output_directory  Directory below which the dataset directory goes.
 * @param dry_run           Builds and validates without writing anything.
 * @param report_only       Same: nothing is written.
 * @param dataset_dir       Receives the dataset directory, NULL when nothing
 *                          was written; may be NULL.
 * @return The build result; NULL with a pending error.
 * @exception PreferenceDatasetError as preference_dataset_builder_build().
 * @exception OSError when a file cannot be written.
 */

struct preference_build_result *preference_dataset_builder_materialize(
	struct preference_dataset_builder *self, const char *output_directory, bool dry_run,
	bool report_only, const char **dataset_dir);

#endif
