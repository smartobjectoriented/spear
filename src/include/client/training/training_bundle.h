/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Immutable, reproducible training bundles; this module never runs training.
 */

#ifndef TRAINING_TRAINING_BUNDLE_H
#define TRAINING_TRAINING_BUNDLE_H

#include <common/sp.h>

class AxolotlConfigGenerator;
class AxolotlProfile;
class FrozenDatasetSnapshot;
class SourceModelProfile;
class SplitConfiguration;
class TokenizerValidator;
class TrainingBundleBuilder;
class TrainingBundleConfiguration;
class TrainingBundleTokenizer;
class TrainingDataGovernancePolicy;
class TrainingHardwareReport;
class TrainingReadinessPolicy;
class TrainingStore;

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

class SourceModelProfile {
public:
	const char *profile;
	const char *base_model;
	const char *source_kind;   /**< A source model kind value. */
	const char *revision;      /**< Pinned commit hash; NULL while unpinned. */

	/**
	 * @brief Allocates the profile of the model production serves, unpinned.
	 *
	 * @return The new profile.
	 */

	static SourceModelProfile *create();

	/**
	 * @brief Gives a profile by name.
	 *
	 * @param name  Profile name; only "qwen4_35b_a3b_sft" exists.
	 * @return The profile; NULL with a pending error on failure.
	 * @exception ValueError when the name is unknown.
	 */

	static SourceModelProfile *named(const char *name);

	/**
	 * @brief Refuses a source that cannot be fine-tuned.
	 *
	 * A GGUF path means training was pointed at a quantized inference build.
	 *
	 * @return 0 when the profile is usable, -1 with a pending error otherwise.
	 * @exception TrainingBundleError when the base model is a GGUF artifact or
	 *            the source kind is unknown.
	 */

	int validate() const;

	/**
	 * @brief Gives a profile as a dict of its fields.
	 *
	 * @return A dict holding every field under its own name.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Builds a profile from the dict stored in a manifest.
	 *
	 * Absent fields take their default.
	 *
	 * @param value  Dict as written by SourceModelProfile::to_val().
	 * @return The profile; NULL with a pending error on failure.
	 * @exception TypeError when value is not a dict or names an unknown field.
	 */

	static SourceModelProfile *from_val(const sp_val *value);
};

/**
 * @brief Training hyper-parameters written into the Axolotl configurations.
 */

class AxolotlProfile {
public:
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

	/**
	 * @brief Allocates a profile with the default hyper-parameters.
	 *
	 * @return The new profile.
	 */

	static AxolotlProfile *create();

	/**
	 * @brief Applies the checks a profile must pass once its fields are set.
	 *
	 * @return 0 when the sizes are usable, -1 with a pending error otherwise.
	 * @exception ValueError when the sequence length or the micro batch size is
	 *            not positive.
	 */

	int validate() const;

	/**
	 * @brief Gives a profile as a dict of its fields.
	 *
	 * @return A dict holding every field under its own name.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Hardware of a training host, detected locally or supplied as JSON.
 */

class TrainingHardwareReport {
public:
	sp_val *cuda_available;                  /**< Bool, or NULL when unknown. */
	Strv *gpu_models;
	int64_t gpu_count;
	sp_val *total_vram_gib;                  /**< Float, or NULL when unknown. */
	Strv *compute_capabilities;
	sp_val *system_ram_gib;                  /**< Float, or NULL when unknown. */
	sp_val *disk_available_gib;              /**< Float, or NULL when unknown. */
	const char *platform;
	const char *source;
	const char *vram_feasibility;            /**< A feasibility value. */
	Strv *warnings;

	/**
	 * @brief Allocates a report with nothing known: empty lists, feasibility "UNKNOWN".
	 *
	 * @return The new report.
	 */

	static TrainingHardwareReport *create();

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

	static TrainingHardwareReport *detect(const char *path);

	/**
	 * @brief Builds a report from a dict supplied by the operator.
	 *
	 * @param value  Dict with the report's field names; absent fields take a default.
	 * @return The report; NULL with a pending error on failure.
	 * @exception ValueError when a figure is not a number.
	 * @exception TypeError when a list field is not a list.
	 */

	static TrainingHardwareReport *from_val(const sp_val *value);

	/**
	 * @brief Gives a report as a dict of its fields.
	 *
	 * @return A dict holding every field under its own name.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Classifies the coarse feasibility of a 4-bit QLoRA run of the source model.
 *
 * MAY_FIT means "run the load preflight", not "go".
 *
 * @param self  Report to classify; left untouched.
 * @return A copy carrying the verdict and the memory warning.
 */

TrainingHardwareReport *
training_hardware_report_classify(const TrainingHardwareReport *self);

/**
 * @brief Everything a bundle froze: sources, samples, split and policy versions.
 */

class FrozenDatasetSnapshot {
public:
	const char *snapshot_id;
	int64_t schema_version;
	sp_val *source_episode_checksums;   /**< Dict: episode id to checksum. */
	sp_val *sft_samples;                /**< Dict: sample id to a dict of strings. */
	sp_val *unpaired_samples;           /**< Dict: sample id to a dict of strings. */
	sp_val *paired_samples;             /**< Dict: preference id to a dict of strings. */
	sp_val *split_policy;               /**< Dict. */
	sp_val *policy_versions;            /**< Dict: policy name to version. */

	/**
	 * @brief Allocates an empty snapshot.
	 *
	 * @return The new snapshot, with empty dicts.
	 */

	static FrozenDatasetSnapshot *create();

	/**
	 * @brief Gives a snapshot as the dict stored in a manifest.
	 *
	 * @return A dict holding every field under its own name.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Policies and profiles a bundle is built under.
 */

class TrainingBundleConfiguration {
public:
	SourceModelProfile *model;
	AxolotlProfile *axolotl;
	TrainingReadinessPolicy *readiness;
	TrainingDataGovernancePolicy *governance;
	SplitConfiguration *split;
	const char *tokenizer_path;                         /**< May be NULL. */
	TrainingHardwareReport *hardware_report;   /**< May be NULL. */
	bool smoke_test_only;

	/**
	 * @brief Allocates a configuration made of the default profiles and policies.
	 *
	 * @return The new configuration.
	 */

	static TrainingBundleConfiguration *create();
};

/**
 * @brief Small deterministic generator of Axolotl configurations.
 */

class AxolotlConfigGenerator {
public:
	SourceModelProfile *model;
	AxolotlProfile *profile;

	/**
	 * @brief Binds a generator to a validated source model and to a profile.
	 *
	 * @param model    Source model.
	 * @param profile  Hyper-parameters.
	 * @return The generator; NULL with a pending error on failure.
	 * @exception TrainingBundleError when the source model does not validate.
	 */

	static AxolotlConfigGenerator *create(SourceModelProfile *model,
						       AxolotlProfile *profile);

	/**
	 * @brief Writes the supervised fine-tuning configuration.
	 *
	 * @param include_validation  Adds the validation dataset as test dataset.
	 * @return The YAML text.
	 */

	char *sft(bool include_validation) const;

	/**
	 * @brief Writes the unpaired preference (KTO) configuration.
	 *
	 * @return The YAML text.
	 */

	char *kto() const;

	/**
	 * @brief Writes the paired preference (DPO) configuration.
	 *
	 * @return The YAML text.
	 */

	char *dpo() const;
};

/**
 * @brief A tokenizer able to render and tokenize a chat, supplied by the caller.
 */

class TrainingBundleTokenizer : public Object {
public:
	/**
	 * @brief Renders a chat with the model's template, without generation
	 *        prompt, and tokenizes it.
	 *
	 * @param messages  A list of message dicts.
	 * @param tools     A list of tool schemas; NULL when the record has none.
	 * @return The token ids: a list, or a dict holding the list under
	 *         "input_ids"; NULL with a pending error.
	 */

	virtual sp_val *apply_chat_template(const sp_val *messages, const sp_val *tools) = 0;
};

/**
 * @brief Measures the exact token length of SFT records, when a tokenizer is at hand.
 */

class TokenizerValidator {
public:
	const char *path;                              /**< Local tokenizer; may be NULL. */
	TrainingBundleTokenizer *tokenizer;   /**< Supplied tokenizer; may be NULL. */

	/**
	 * @brief Allocates a validator.
	 *
	 * @param tokenizer_path  Local tokenizer to load when none is supplied; may be NULL.
	 * @param tokenizer       Tokenizer to use; may be NULL.
	 * @return The new validator.
	 */

	static TokenizerValidator *create(const char *tokenizer_path,
						  TrainingBundleTokenizer *tokenizer);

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

	static sp_val *validate(TokenizerValidator *self, const sp_val *records,
				int64_t sequence_len);
};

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

class TrainingBundleBuilder {
public:
	TrainingStore *store;
	TrainingBundleConfiguration *configuration;
	TrainingBundleTokenizer *tokenizer;   /**< May be NULL. */

	/**
	 * @brief Builds the bundle of the store's current content, or only reports on it.
	 *
	 * The bundle identifier is the fingerprint of the inputs: an existing
	 * directory with that name is already this exact bundle, and is validated and
	 * handed back unchanged. A new one is built under a temporary name and
	 * renamed at the end, so a half-written bundle never exists.
	 *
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

	sp_val *freeze(const char *output_root, bool dry_run, const char **directory);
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

TrainingBundleBuilder *
training_bundle_builder_new(TrainingStore *store,
			    TrainingBundleConfiguration *configuration,
			    TrainingBundleTokenizer *tokenizer);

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

sp_val *training_bundle_validate_training_bundle(const char *bundle, TrainingStore *store);

#endif
