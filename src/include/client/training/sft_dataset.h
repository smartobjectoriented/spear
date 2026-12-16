/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Deterministic turn-level SFT curation from canonical training episodes.
 *
 * This module depends on the provider-neutral episode records, not on a
 * trainer or a model tokenizer. A sample contains one selected assistant
 * target; earlier assistant messages are context only.
 */

#ifndef TRAINING_SFT_DATASET_H
#define TRAINING_SFT_DATASET_H

#include <common/sp.h>
#include <client/training/training_data.h>
#include <client/training/training_splits.h>

class SftBuildResult;
class SftDatasetBuilder;
class SftExportConfiguration;
class SftSample;
class SftSelectionPolicy;
class TrainingStore;

/**
 * @brief Schema version of a stored SFT sample.
 */

#define SFT_DATASET_SFT_SCHEMA_VERSION 1

/**
 * @brief Version of the target selection policy.
 */

#define SFT_DATASET_SFT_SELECTION_POLICY_VERSION 1

/**
 * @brief Version of the dataset exporter.
 */

#define SFT_DATASET_SFT_EXPORTER_VERSION 1

/**
 * @brief The VERSION of sft_selection_policy.
 */

#define SFT_SELECTION_POLICY_VERSION SFT_DATASET_SFT_SELECTION_POLICY_VERSION

/**
 * @brief An SFT sample or dataset that is malformed, corrupt or leaks across splits.
 *
 * Derives from RuntimeError.
 */

SP_EXC_DECLARE(SFTDatasetError);

/**
 * @brief What kind of target a sample teaches.
 */

enum sft_sample_type {
	SFT_SAMPLE_TYPE_FINAL_RESPONSE,      /**< "final_response" */
	SFT_SAMPLE_TYPE_TOOL_ACTION,         /**< "tool_action" */
	SFT_SAMPLE_TYPE_RECOVERY_ACTION,     /**< "recovery_action" */
	SFT_SAMPLE_TYPE_MUTATION_ACTION,     /**< "mutation_action" */
	SFT_SAMPLE_TYPE_VERIFICATION_ACTION, /**< "verification_action" */
};

/**
 * @brief Whether a candidate may ship without a human looking at it.
 */

enum review_status {
	REVIEW_STATUS_AUTO_APPROVED, /**< "AUTO_APPROVED" */
	REVIEW_STATUS_NEEDS_REVIEW,  /**< "NEEDS_REVIEW" */
	REVIEW_STATUS_REJECTED,      /**< "REJECTED" */
};

/**
 * @brief Gives the stored text of a review status.
 *
 * @param value  The review status.
 * @return Its text.
 */

const char *review_status_str(enum review_status value);

/**
 * @brief Whether a candidate fits the approximate token budget.
 */

enum length_status {
	LENGTH_STATUS_EXPORTABLE,   /**< "EXPORTABLE" */
	LENGTH_STATUS_OVERLONG,     /**< "OVERLONG" */
	LENGTH_STATUS_NEEDS_REVIEW, /**< "NEEDS_REVIEW" */
};

/**
 * @brief Gives the stored text of a length status.
 *
 * @param value  The length status.
 * @return Its text.
 */

const char *length_status_str(enum length_status value);

/**
 * @brief Which sample types an export keeps.
 */

enum export_profile {
	EXPORT_PROFILE_QWEN_AXOLOTL,        /**< "qwen_axolotl": every type. */
	EXPORT_PROFILE_FINAL_RESPONSE_ONLY, /**< "final_response_only" */
	EXPORT_PROFILE_AGENT_TOOL_USE,      /**< "agent_tool_use": all but final responses. */
};

/**
 * @brief Gives the text of an export profile, as the command line names it.
 *
 * @param value  The profile.
 * @return Its text.
 */

const char *export_profile_str(enum export_profile value);

/**
 * @brief Reads an export profile from its text.
 *
 * @param text   The text.
 * @param value  Receives the profile.
 * @return False when the text names no profile.
 */

bool export_profile_parse(const char *text, enum export_profile *value);

/**
 * @brief What an SFT export selects and how it bounds a sample.
 */

class SftExportConfiguration {
public:
	const char *profile;                   /**< An export_profile text, "qwen_axolotl". */
	SplitConfiguration *split;     /**< 90 / 5 / 5 by default. */
	bool allow_external_web;               /**< False by default. */
	int64_t max_approximate_tokens;        /**< 32768 by default. */
	Strv *project_filters;       /**< Empty: every project. */
	Strv *superseded_memory_ids; /**< Empty by default. */
	bool trim_tool_context;                /**< True by default. */
	int64_t kept_recent_tool_results;      /**< 4 by default. */

	/**
	 * @brief Allocates an export configuration with the default field values.
	 *
	 * Call SftExportConfiguration::validate() after changing a field.
	 *
	 * @return The configuration.
	 */

	static SftExportConfiguration *create();

	/**
	 * @brief Checks an export configuration.
	 *
	 * @return 0; -1 with a pending error.
	 * @exception ValueError when the profile is unknown, kept_recent_tool_results
	 *            is negative or max_approximate_tokens is not positive.
	 */

	int validate() const;
};

/**
 * @brief One curated training example and everything known about its origin.
 */

class SftSample {
public:
	const char *sample_id;
	const char *episode_id;
	const char *source_turn_id;
	const char *task_id;
	const char *split_group_id;
	int64_t schema_version;
	sp_val *messages;                      /**< List of OpenAI-form messages. */
	sp_val *tools;                         /**< List of OpenAI-form tool definitions. */
	sp_val *target;                        /**< The message at target_message_index. */
	int64_t target_message_index;
	const char *sample_type;               /**< An sft_sample_type text. */
	Strv *source_labels;
	const char *task_outcome;
	const char *verification_state;
	int64_t mutation_generation;
	Strv *tool_action_ids;
	Strv *recovery_turn_ids;
	Strv *provenance_classes;
	Strv *memory_provenance_ids;
	sp_val *redaction_status;              /**< Dict. */
	Strv *quality_gates_passed;
	const char *review_status;             /**< A review_status text. */
	Strv *review_flags;
	const char *length_status;             /**< A length_status text. */
	int64_t character_count;
	int64_t token_count;
	const char *token_count_kind;
	int64_t message_count;
	int64_t tool_schema_size;
	const char *source_episode_checksum;
	const char *harness_commit;            /**< NULL when unknown. */
	const char *tool_view_hash;
	const char *system_prompt_hash;
	const char *fingerprint;               /**< Hash of what a trainer would see. */
	const char *split;                     /**< "train", "validation" or "test". */

	/**
	 * @brief Gives the stored text of a sample type.
	 *
	 * @param value  The sample type.
	 * @return Its text.
	 */

	static const char *type_str(enum sft_sample_type value);

	/**
	 * @brief Allocates an empty sample.
	 *
	 * @return The sample: empty lists and dicts, NULL texts, zero counts.
	 */

	static SftSample *create();

	/**
	 * @brief Gives a sample as a dict, the form that is stored.
	 *
	 * @return A fresh, deep dict with one key per field.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Builds a sample from its stored dict form and checks its structure.
	 *
	 * @param raw  The stored dict.
	 * @return The sample; NULL with a pending error.
	 * @exception SFTDatasetError when raw is not a dict of the supported schema,
	 *            omits a field, is not a well-formed conversation or its target
	 *            disagrees with its messages.
	 */

	static SftSample *from_val(const sp_val *raw);

	/**
	 * @brief Gives the record a trainer reads: the messages, and the tools if any.
	 *
	 * @return {"messages"} with "tools" added when the sample has some.
	 */

	sp_val *trainer_record() const;
};

/**
 * @brief What a build produced, held back or counted.
 */

class SftBuildResult {
public:
	Vec *samples;     /**< SftSample *: approved and exportable. */
	Vec *all_samples; /**< SftSample *: every unique candidate. */
	sp_val *report;             /**< Dict: the quality report. */
	sp_val *source_checksums;   /**< Dict: episode id -> checksum text. */
	sp_val *tool_schemas;       /**< Dict: tool view hash -> schema snapshot. */
	sp_val *duplicate_sources;  /**< Dict: sample id -> list of {"episode_id", "turn_id"}. */

	/**
	 * @brief Allocates an empty build result.
	 *
	 * @return The result: empty lists and dicts.
	 */

	static SftBuildResult *create();
};

/**
 * @brief Serialises a value in the canonical form every hash is taken over.
 *
 * Compact JSON with sorted keys and non-ASCII characters left as they are.
 *
 * @param value  Any JSON-like value.
 * @return The UTF-8 text, without a trailing newline; its length in bytes is
 *         its strlen().
 */

char *sft_dataset_canonical_bytes(const sp_val *value);

/**
 * @brief Hashes a value over its canonical form.
 *
 * @param value  Any JSON-like value.
 * @return The SHA-256 digest, as 64 lowercase hex digits.
 */

char *sft_dataset_hash(const sp_val *value);

/**
 * @brief Converts a captured tool view to OpenAI-form tool definitions.
 *
 * @param snapshot  The tool view; NULL or empty gives no tools.
 * @return A list of {"type": "function", "function": {...}}; NULL with a
 *         pending error.
 * @exception SFTDatasetError when a tool of the snapshot is not a named dict.
 */

sp_val *sft_dataset_openai_tools(const sp_val *snapshot);

/**
 * @brief Materialises the exact captured context of a turn, in OpenAI form.
 *
 * What is rebuilt is what the model saw at that moment: the system prompt
 * then the turn's messages, each tool result as a "tool" message of its own.
 * Nothing that happened afterwards is consulted.
 *
 * @param turn  The turn.
 * @return The list of messages; NULL with a pending error.
 * @exception SFTDatasetError when a message has unsupported content or role.
 */

sp_val *sft_dataset_openai_context(const TrainingTurn *turn);

/**
 * @brief Gives the placeholder that replaces an elided tool output.
 *
 * @param chars  Length of the output it replaces, in characters.
 * @return "[tool output elided for length: <chars> characters]".
 */

char *sft_dataset_elided_tool_output(int64_t chars);

/**
 * @brief Elides the oldest tool outputs of a context until it fits a budget.
 *
 * A tool-call target depends on the latest results, so the last keep_recent
 * stay whole, and so do the calls, the system prompt, the user's words and
 * the target, which is the last message.
 *
 * @param messages     List of OpenAI-form messages ending in the target.
 * @param tools        List of OpenAI-form tool definitions.
 * @param budget       Approximate token budget.
 * @param keep_recent  How many of the latest tool outputs are never elided.
 * @param elided       Receives how many outputs were elided.
 * @return The fitted list of messages; NULL, without an error, when even that
 *         does not fit.
 */

sp_val *sft_dataset_trim_tool_context(const sp_val *messages, const sp_val *tools,
				      int64_t budget, int64_t keep_recent, int64_t *elided);

/**
 * @brief Gives the assistant message a turn produced, in OpenAI form.
 *
 * @param turn  The turn.
 * @return {"role": "assistant", "content"} with "tool_calls" added when the
 *         turn made some.
 */

sp_val *sft_dataset_target_message(const TrainingTurn *turn);

/**
 * @brief Checks that a sample is a well-formed conversation a trainer accepts.
 *
 * Every tool call must name an offered tool and carry arguments matching its
 * schema, every tool result must answer an earlier call, and the target must
 * be the last message and an assistant one.
 *
 * @param messages                      List of OpenAI-form messages.
 * @param tools                         List of OpenAI-form tool definitions.
 * @param target_index                  Index of the target in messages.
 * @param allow_target_schema_mismatch  Skips the schema check of the target's
 *                                      own calls: a turn recorded with invalid
 *                                      arguments is an observation worth keeping.
 * @return 0; -1 with a pending error.
 * @exception SFTDatasetError when the conversation is malformed.
 * @exception AttributeError when a message, a call or a tool is not a dict.
 * @exception TypeError when messages or a "tool_calls" value is not a list.
 * @exception IndexError when messages is empty and target_index is -1.
 */

int sft_dataset_validate_structure(const sp_val *messages, const sp_val *tools,
				   int64_t target_index, bool allow_target_schema_mismatch);

/**
 * @brief Conservative, grounded target selection: failed history is never a target.
 */

class SftSelectionPolicy {
public:
	int64_t version; /**< SFT_SELECTION_POLICY_VERSION */

	/**
	 * @brief Creates the selection policy.
	 *
	 * @return The policy.
	 */

	static SftSelectionPolicy *create();

	/**
	 * @brief Gives the turn labels that bar a turn from being a target.
	 *
	 * @return The set; it must not be modified.
	 */

	static const Set *bad_labels();

	/**
	 * @brief Gives the turn labels that show a tool action got somewhere.
	 *
	 * @return The set; it must not be modified.
	 */

	static const Set *useful_labels();

	/**
	 * @brief Gives the tool names that only read or search.
	 *
	 * @return The set; it must not be modified.
	 */

	static const Set *read_search_names();

	/**
	 * @brief Gives the rejection reason reported for a bad label, when it differs.
	 *
	 * @return Map of label -> const char * reason; it must not be modified.
	 */

	static const Map *reason_names();

	/**
	 * @brief Says whether a turn is worth imitating, and if not, every reason why.
	 *
	 * The gates run first and are absolute; only a turn that clears all of them
	 * is then classified by what it accomplished.
	 *
	 * @param episode             The episode the turn belongs to.
	 * @param turn                The turn.
	 * @param allow_external_web  Accepts a turn that depends on external web content.
	 * @param sample_type         Receives the type when the turn is selected.
	 * @param reasons             Receives the reasons, empty when selected.
	 * @return 1 when the turn is selected, 0 when it is not; -1 with a pending error.
	 * @exception ValueError when the episode's mutation generation is not a number.
	 */

	int select(const TrainingEpisode *episode, const TrainingTurn *turn,
		   bool allow_external_web, enum sft_sample_type *sample_type,
		   Strv **reasons);
};

/**
 * @brief Curates the samples of a training store.
 */

class SftDatasetBuilder {
public:
	TrainingStore *store;
	SftExportConfiguration *configuration;
	TrainingRedactionPolicy *redaction_policy;
	SftSelectionPolicy *selection_policy;

	/**
	 * @brief Creates a builder over a training store.
	 *
	 * @param store             The store; open one first to build from a path.
	 * @param configuration     NULL for the default configuration.
	 * @param redaction_policy  NULL for the policy of the process environment.
	 * @param selection_policy  NULL for the standard policy.
	 * @return The builder; NULL with a pending error.
	 * @exception ValueError when the configuration is invalid.
	 */

	static SftDatasetBuilder *create(TrainingStore *store,
						  SftExportConfiguration *configuration,
						  TrainingRedactionPolicy *redaction_policy,
						  SftSelectionPolicy *selection_policy);

	/**
	 * @brief Curates every exportable sample the stored episodes support.
	 *
	 * @return The result; NULL with a pending error.
	 * @exception SFTDatasetError when a source episode or its checksum is corrupt,
	 *            a tool view does not match its hash, or an episode, a split
	 *            group or an exact duplicate spans more than one split.
	 */

	SftBuildResult *build();

	/**
	 * @brief Derives and stores the candidates of one freshly finalized episode.
	 *
	 * Cheap and append-safe: it writes the immutable per-sample, per-schema and
	 * per-episode files below datasets/sft in the store and never a trainer file.
	 *
	 * @param episode  The stored episode.
	 * @return Paths of the sample files; NULL with a pending error.
	 * @exception SFTDatasetError when the source checksum is missing or malformed,
	 *            a sample is malformed or a stored file differs from what would
	 *            be written.
	 * @exception OSError when a file cannot be written.
	 */

	Strv *persist_episode_candidates(const TrainingEpisode *episode);

	/**
	 * @brief Builds, then writes the dataset below an output directory.
	 *
	 * The dataset directory is named after the inputs and the configuration, so
	 * the same build always lands in the same place. It receives one JSONL file
	 * per split, the sample manifest, the dataset manifest and the quality
	 * report.
	 *
	 * @param output_directory  Directory below which the dataset directory goes.
	 * @param dry_run           Builds and validates without writing anything.
	 * @param report_only       Same: nothing is written.
	 * @param dataset_dir       Receives the dataset directory, NULL when nothing
	 *                          was written; may be NULL.
	 * @return The build result; NULL with a pending error.
	 * @exception SFTDatasetError as SftDatasetBuilder::build(), or when an
	 *            immutable stored file differs from what would be written.
	 * @exception OSError when a file cannot be written.
	 */

	SftBuildResult *materialize(const char *output_directory, bool dry_run,
					     bool report_only, const char **dataset_dir);
};

#endif
