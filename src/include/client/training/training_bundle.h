/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Immutable, reproducible training bundles; this module never runs training.
 */

#ifndef TRAINING_TRAINING_BUNDLE_H
#define TRAINING_TRAINING_BUNDLE_H

#include <common/sp.h>

struct split_configuration;
struct training_data_governance_policy;
struct training_readiness_policy;
struct training_store;

#define TRAINING_BUNDLE_BUNDLE_SCHEMA_VERSION 1
#define TRAINING_BUNDLE_AXOLOTL_PROFILE_VERSION 2
#define TRAINING_BUNDLE_MASKING_POLICY_VERSION 1

SP_EXC_DECLARE(TrainingBundleError);

/**
 * @brief Kind of checkpoint a fine-tune starts from.
 */

enum source_model_kind {
	SOURCE_MODEL_KIND_INSTRUCT,
	SOURCE_MODEL_KIND_BASE,
};

/**
 * @brief Gives the stored text of a source model kind.
 *
 * @param kind  Kind to name.
 * @return "instruct_post_trained" or "base_pretrained".
 */

const char *source_model_kind_str(enum source_model_kind kind);

/**
 * @brief Reads a source model kind from its stored text.
 *
 * @param text  Candidate value; NULL matches nothing.
 * @param kind  Receives the kind on success; may be NULL.
 * @return true when text names a kind.
 */

bool source_model_kind_parse(const char *text, enum source_model_kind *kind);

/**
 * @brief Coarse verdict on whether a run fits the GPU memory of a host.
 */

enum vram_feasibility {
	VRAM_FEASIBILITY_LIKELY_FITS,
	VRAM_FEASIBILITY_MAY_FIT,
	VRAM_FEASIBILITY_LIKELY_DOES_NOT_FIT,
	VRAM_FEASIBILITY_UNKNOWN,
};

/**
 * @brief Gives the stored text of a feasibility verdict.
 *
 * @param feasibility  Verdict to name.
 * @return The value written in reports, e.g. "MAY_FIT".
 */

const char *vram_feasibility_str(enum vram_feasibility feasibility);

/**
 * @brief Model a bundle is meant to fine-tune.
 */

struct source_model_profile {
	const char *profile;
	const char *base_model;
	const char *source_kind;   /**< A source model kind value. */
	const char *revision;      /**< Pinned commit hash; NULL while unpinned. */
};

/**
 * @brief Allocates the profile of the model production serves, unpinned.
 *
 * @return The new profile.
 */

struct source_model_profile *source_model_profile_new(void);

/**
 * @brief Gives a profile by name.
 *
 * @param name  Profile name; only "qwen4_35b_a3b_sft" exists.
 * @return The profile; NULL with a pending error on failure.
 * @exception ValueError when the name is unknown.
 */

struct source_model_profile *source_model_profile_named(const char *name);

/**
 * @brief Refuses a source that cannot be fine-tuned.
 *
 * A GGUF path means training was pointed at a quantized inference build.
 *
 * @param self  Profile to check.
 * @return 0 when the profile is usable, -1 with a pending error otherwise.
 * @exception TrainingBundleError when the base model is a GGUF artifact or
 *            the source kind is unknown.
 */

int source_model_profile_validate(const struct source_model_profile *self);

/**
 * @brief Gives a profile as a dict of its fields.
 *
 * @param self  Profile to serialise.
 * @return A dict holding every field under its own name.
 */

sp_val *source_model_profile_to_val(const struct source_model_profile *self);

/**
 * @brief Builds a profile from the dict stored in a manifest.
 *
 * Absent fields take their default.
 *
 * @param value  Dict as written by source_model_profile_to_val().
 * @return The profile; NULL with a pending error on failure.
 * @exception TypeError when value is not a dict or names an unknown field.
 */

struct source_model_profile *source_model_profile_from_val(const sp_val *value);

/**
 * @brief Training hyper-parameters written into the Axolotl configurations.
 */

struct axolotl_profile {
	int64_t sequence_len;
	int64_t micro_batch_size;
	int64_t gradient_accumulation_steps;
	double learning_rate;
	int64_t num_epochs;
	sp_val *max_steps;                    /**< Int, or NULL for no step bound. */
	bool sample_packing;
	const char *gradient_checkpointing;
	int64_t lora_r;
	int64_t lora_alpha;
};

/**
 * @brief Allocates a profile with the default hyper-parameters.
 *
 * @return The new profile.
 */

struct axolotl_profile *axolotl_profile_new(void);

/**
 * @brief Applies the checks a profile must pass once its fields are set.
 *
 * @param self  Profile to check.
 * @return 0 when the sizes are usable, -1 with a pending error otherwise.
 * @exception ValueError when the sequence length or the micro batch size is
 *            not positive.
 */

int axolotl_profile_validate(const struct axolotl_profile *self);

/**
 * @brief Gives a profile as a dict of its fields.
 *
 * @param self  Profile to serialise.
 * @return A dict holding every field under its own name.
 */

sp_val *axolotl_profile_to_val(const struct axolotl_profile *self);

/**
 * @brief Hardware of a training host, detected locally or supplied as JSON.
 */

struct training_hardware_report {
	sp_val *cuda_available;                  /**< Bool, or NULL when unknown. */
	struct sp_strv *gpu_models;
	int64_t gpu_count;
	sp_val *total_vram_gib;                  /**< Float, or NULL when unknown. */
	struct sp_strv *compute_capabilities;
	sp_val *system_ram_gib;                  /**< Float, or NULL when unknown. */
	sp_val *disk_available_gib;              /**< Float, or NULL when unknown. */
	const char *platform;
	const char *source;
	const char *vram_feasibility;            /**< A feasibility value. */
	struct sp_strv *warnings;
};

/**
 * @brief Allocates a report with nothing known: empty lists, feasibility "UNKNOWN".
 *
 * @return The new report.
 */

struct training_hardware_report *training_hardware_report_new(void);

/**
 * @brief Detects the hardware of this host.
 *
 * Every GPU and memory probe is best-effort: this host is not necessarily the
 * training host, and an undetectable GPU is reported as absent, not raised.
 *
 * @param path  Where the bundle will be written, to measure free disk space
 *              on its nearest existing ancestor; NULL for the current directory.
 * @return The report; NULL with a pending error on failure.
 * @exception OSError when the free space cannot be measured.
 */

struct training_hardware_report *training_hardware_report_detect(const char *path);

/**
 * @brief Builds a report from a dict supplied by the operator.
 *
 * @param value  Dict with the report's field names; absent fields take a default.
 * @return The report; NULL with a pending error on failure.
 * @exception ValueError when a figure is not a number.
 * @exception TypeError when a list field is not a list.
 */

struct training_hardware_report *training_hardware_report_from_val(const sp_val *value);

/**
 * @brief Classifies the coarse feasibility of a 4-bit QLoRA run of the source model.
 *
 * MAY_FIT means "run the load preflight", not "go".
 *
 * @param self  Report to classify; left untouched.
 * @return A copy carrying the verdict and the memory warning.
 */

struct training_hardware_report *
training_hardware_report_classify(const struct training_hardware_report *self);

/**
 * @brief Gives a report as a dict of its fields.
 *
 * @param self  Report to serialise.
 * @return A dict holding every field under its own name.
 */

sp_val *training_hardware_report_to_val(const struct training_hardware_report *self);

/**
 * @brief Everything a bundle froze: sources, samples, split and policy versions.
 */

struct frozen_dataset_snapshot {
	const char *snapshot_id;
	int64_t schema_version;
	sp_val *source_episode_checksums;   /**< Dict: episode id to checksum. */
	sp_val *sft_samples;                /**< Dict: sample id to a dict of strings. */
	sp_val *unpaired_samples;           /**< Dict: sample id to a dict of strings. */
	sp_val *paired_samples;             /**< Dict: preference id to a dict of strings. */
	sp_val *split_policy;               /**< Dict. */
	sp_val *policy_versions;            /**< Dict: policy name to version. */
};

/**
 * @brief Allocates an empty snapshot.
 *
 * @return The new snapshot, with empty dicts.
 */

struct frozen_dataset_snapshot *frozen_dataset_snapshot_new(void);

/**
 * @brief Gives a snapshot as the dict stored in a manifest.
 *
 * @param self  Snapshot to serialise.
 * @return A dict holding every field under its own name.
 */

sp_val *frozen_dataset_snapshot_to_val(const struct frozen_dataset_snapshot *self);

/**
 * @brief Policies and profiles a bundle is built under.
 */

struct training_bundle_configuration {
	struct source_model_profile *model;
	struct axolotl_profile *axolotl;
	struct training_readiness_policy *readiness;
	struct training_data_governance_policy *governance;
	struct split_configuration *split;
	const char *tokenizer_path;                         /**< May be NULL. */
	struct training_hardware_report *hardware_report;   /**< May be NULL. */
	bool smoke_test_only;
};

/**
 * @brief Allocates a configuration made of the default profiles and policies.
 *
 * @return The new configuration.
 */

struct training_bundle_configuration *training_bundle_configuration_new(void);

/**
 * @brief Small deterministic generator of Axolotl configurations.
 */

struct axolotl_config_generator {
	struct source_model_profile *model;
	struct axolotl_profile *profile;
};

/**
 * @brief Binds a generator to a validated source model and to a profile.
 *
 * @param model    Source model.
 * @param profile  Hyper-parameters.
 * @return The generator; NULL with a pending error on failure.
 * @exception TrainingBundleError when the source model does not validate.
 */

struct axolotl_config_generator *axolotl_config_generator_new(struct source_model_profile *model,
							      struct axolotl_profile *profile);

/**
 * @brief Writes the supervised fine-tuning configuration.
 *
 * @param self                Generator.
 * @param include_validation  Adds the validation dataset as test dataset.
 * @return The YAML text.
 */

char *axolotl_config_generator_sft(const struct axolotl_config_generator *self,
				   bool include_validation);

/**
 * @brief Writes the unpaired preference (KTO) configuration.
 *
 * @param self  Generator.
 * @return The YAML text.
 */

char *axolotl_config_generator_kto(const struct axolotl_config_generator *self);

/**
 * @brief Writes the paired preference (DPO) configuration.
 *
 * @param self  Generator.
 * @return The YAML text.
 */

char *axolotl_config_generator_dpo(const struct axolotl_config_generator *self);

/**
 * @brief A tokenizer able to render and tokenize a chat, supplied by the caller.
 *
 * apply_chat_template renders messages (a list of message dicts) with the
 * model's chat template, without generation prompt, together with tools (a
 * list of tool schemas, or NULL when the record has none), and returns the
 * token ids: a list, or a dict holding the list under "input_ids". It fails
 * with NULL and a pending error.
 */

struct training_bundle_tokenizer {
	sp_val *(*apply_chat_template)(void *self, const sp_val *messages, const sp_val *tools);
	void *self;
};

/**
 * @brief Measures the exact token length of SFT records, when a tokenizer is at hand.
 */

struct tokenizer_validator {
	const char *path;                              /**< Local tokenizer; may be NULL. */
	struct training_bundle_tokenizer *tokenizer;   /**< Supplied tokenizer; may be NULL. */
};

/**
 * @brief Allocates a validator.
 *
 * @param tokenizer_path  Local tokenizer to load when none is supplied; may be NULL.
 * @param tokenizer       Tokenizer to use; may be NULL.
 * @return The new validator.
 */

struct tokenizer_validator *tokenizer_validator_new(const char *tokenizer_path,
						    struct training_bundle_tokenizer *tokenizer);

/**
 * @brief Counts the tokens of each record and lists the ones over the sequence length.
 *
 * Without a usable tokenizer no exact count is possible: the result says so
 * and defers the check to the trainer's own preprocessing step.
 *
 * @param self          Validator.
 * @param records       List of SFT trainer records (dicts with messages and
 *                      optionally tools).
 * @param sequence_len  Longest sequence the training run accepts.
 * @return A dict: exact, kind and either a reason or the counts and
 *         overlong_indexes; NULL with a pending error when the tokenizer fails.
 */

sp_val *tokenizer_validator_validate(struct tokenizer_validator *self, const sp_val *records,
				     int64_t sequence_len);

/**
 * @brief Checks that an SFT record trains on its final assistant message and nothing else.
 *
 * Masking must be stated, not merely absent: a context message without an
 * explicit false flag is refused.
 *
 * @param record  SFT trainer record, a dict.
 * @return 0 when the invariant holds, -1 with a pending error otherwise.
 * @exception TrainingBundleError when the record has no messages, does not
 *            have exactly one trainable final assistant message, or leaves a
 *            context message unmasked.
 */

int training_bundle_validate_loss_mask_intent(const sp_val *record);

/**
 * @brief Freezes the governed content of a training store into a bundle directory.
 */

struct training_bundle_builder {
	struct training_store *store;
	struct training_bundle_configuration *configuration;
	struct training_bundle_tokenizer *tokenizer;   /**< May be NULL. */
};

/**
 * @brief Binds a builder to a store.
 *
 * @param store          Store to freeze.
 * @param configuration  Policies and profiles; NULL for the defaults.
 * @param tokenizer      Tokenizer for exact length checks; may be NULL.
 * @return The builder; NULL with a pending error on failure.
 * @exception TrainingBundleError when the source model does not validate.
 */

struct training_bundle_builder *
training_bundle_builder_new(struct training_store *store,
			    struct training_bundle_configuration *configuration,
			    struct training_bundle_tokenizer *tokenizer);

/**
 * @brief Builds the bundle of the store's current content, or only reports on it.
 *
 * The bundle identifier is the fingerprint of the inputs: an existing
 * directory with that name is already this exact bundle, and is validated and
 * handed back unchanged. A new one is built under a temporary name and
 * renamed at the end, so a half-written bundle never exists.
 *
 * @param self         Builder.
 * @param output_root  Directory under which bundles/ is created.
 * @param dry_run      Computes everything and writes nothing.
 * @param directory    Receives the bundle directory, or NULL on a dry run;
 *                     may itself be NULL.
 * @return On a dry run a dict with manifest, readiness and governance;
 *         otherwise the manifest dict. NULL with a pending error on failure.
 * @exception TrainingBundleError when a record breaks the masking invariant
 *            or the written bundle does not validate.
 * @exception TrainingStoreError when an indexed episode cannot be loaded.
 * @exception OSError on a filesystem failure.
 */

sp_val *training_bundle_builder_freeze(struct training_bundle_builder *self,
				       const char *output_root, bool dry_run,
				       const char **directory);

/**
 * @brief Verifies a bundle directory end to end.
 *
 * Checks the required files, every checksum, the agreement of manifest and
 * checksum list, the structure and masking of every record, split leakage,
 * forbidden origins, and that configurations match the readiness verdict.
 * Given the originating store, the frozen samples are rebuilt from it and
 * compared.
 *
 * @param bundle  Bundle directory.
 * @param store   Store the bundle was frozen from; NULL skips the source checks.
 * @return The manifest dict; NULL with a pending error on failure.
 * @exception TrainingBundleError naming the first inconsistency found.
 * @exception SFTDatasetError when a record is structurally invalid.
 * @exception KeyError when a manifest, snapshot or readiness entry is missing.
 * @exception ValueError when a line of the checksum list is malformed.
 * @exception OSError when a file cannot be read.
 * @exception JSONDecodeError when a JSON file is malformed.
 */

sp_val *training_bundle_validate_training_bundle(const char *bundle, struct training_store *store);

#endif
