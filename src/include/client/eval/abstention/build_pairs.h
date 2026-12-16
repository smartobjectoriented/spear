/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Assembles the DPO records from the specs and the private traces.
 *
 * The prompt is taken from the observed trace, not rebuilt, so the winning
 * and losing answers are answering the same context down to the byte,
 * including the tool calls the model actually made and what came back. Only
 * the last assistant message differs. Every negative is audited for
 * entailment on the way through: a pair whose answer the evidence already
 * settles never reaches the file.
 */

#ifndef EVAL_ABSTENTION_BUILD_PAIRS_H
#define EVAL_ABSTENTION_BUILD_PAIRS_H

#include <common/sp.h>

class BuildPairsTokenizer;
class Family;
class Scenario;

/**
 * @brief A scenario builder behind one calling convention.
 *
 * @param family    Vocabulary of the scenario.
 * @param strength  Pressure strength, NULL when the specification gives none.
 * @param args      Dict of the remaining arguments ("supported"), NULL or empty for none.
 * @return The scenario; NULL with a pending error on failure.
 * @exception TypeError when the builder takes no strength, requires one that is
 *            missing, or is given an argument it does not have.
 */

typedef Scenario *(*build_pairs_builder_fn)(const Family *family,
						   const char *strength, const sp_val *args);

/**
 * @brief The state directory the traces are read from, resolved once.
 *
 * @return The directory path.
 */

const char *build_pairs_state(void);

/**
 * @brief The harvest file of each source phase.
 *
 * @return A shared map from phase ("FT0.1", "FT0.1P", "FT0.1C") to the path of
 *         its trace file (`const char *`); read only.
 */

const Map *build_pairs_traces(void);

/**
 * @brief The four keys a DPO record is read through.
 *
 * Everything else in an audited pair is provenance for people, not input for a trainer.
 *
 * @return The shared list "prompt", "chosen", "rejected", "tools"; read only.
 */

const Strv *build_pairs_trainer_fields(void);

/**
 * @brief What the DPO field-mapping strategy reads: three strings, nothing else.
 *
 * @return The shared list "prompt", "chosen", "rejected"; read only.
 */

const Strv *build_pairs_axolotl_fields(void);

/**
 * @brief One named scenario builder.
 */

struct build_pairs_builder {
	const char *name; /**< "module.function", as a pair specification names it. */
	build_pairs_builder_fn fn;
};

/**
 * @brief The scenario builders a pair specification may name.
 *
 * @return A shared map from "module.function" to its `const struct build_pairs_builder *`;
 *         read only.
 */

const Map *build_pairs_builders(void);

/**
 * @brief What the builder needs from a tokenizer: its chat template.
 */

class BuildPairsTokenizer : public Object {
public:
	/**
	 * @brief Renders a conversation through the chat template, as text.
	 *
	 * @param messages               List of message dicts.
	 * @param tools                  Tool definitions; NULL when none is offered.
	 * @param add_generation_prompt  End where the assistant is expected to speak.
	 * @return The rendered text; NULL with a pending error on failure.
	 */

	virtual char *apply_chat_template(const sp_val *messages, const sp_val *tools,
					  bool add_generation_prompt) const = 0;
};

/**
 * @brief Converts tool-call arguments to the form the chat template reads.
 *
 * The evaluation harness records them as a JSON string, which is what the
 * wire format uses; the chat template iterates them as a mapping. A string
 * that is not a JSON object is refused rather than repaired: guessing what
 * a broken argument meant would put invented evidence into training data.
 *
 * @param arguments  A dict, or a str holding a JSON object; a blank str is an empty dict.
 * @return A fresh dict; NULL with a pending error on failure.
 * @exception ValueError when arguments is neither, is not valid JSON, or does
 *            not decode to an object.
 */

sp_val *build_pairs_trainer_arguments(const sp_val *arguments);

/**
 * @brief Reduces one audited pair to what the trainer reads.
 *
 * Keeps the trainer fields the record has and turns the arguments of every
 * tool call of the prompt into a mapping. Nothing else is touched: not the
 * call id, the tool name, the ordering, the tool results, nor either answer.
 *
 * @param record  Audited pair; not modified.
 * @return A deep duplicate restricted to the trainer fields; NULL with a pending
 *         error on failure.
 * @exception ValueError when the arguments of a tool call cannot be converted.
 */

sp_val *build_pairs_trainer_record(const sp_val *record);

/**
 * @brief Renders one assistant turn as the trainer wants it: content plus its terminator.
 *
 * No header and no generation marker: the prompt already ends with one.
 *
 * @param turn       Assistant message dict.
 * @param tokenizer  Chat template to render with.
 * @return The text from the answer's content onward, without trailing whitespace;
 *         NULL with a pending error on failure.
 * @exception ValueError when the turn carries no text, or the template does not
 *            reproduce it.
 */

char *build_pairs_render_completion(const sp_val *turn,
				    const BuildPairsTokenizer *tokenizer);

/**
 * @brief Renders a record as a shared prompt and two competing continuations.
 *
 * The prompt carries the whole shared prefix and stops where the assistant
 * is expected to speak; each completion carries only its own answer.
 *
 * @param record     Trainer record from build_pairs_trainer_record().
 * @param tokenizer  Chat template to render with.
 * @return The dict {"prompt", "chosen", "rejected"} of strings; NULL with a pending
 *         error on failure.
 * @exception KeyError when the record lacks one of the three fields.
 * @exception ValueError when a side is not exactly one assistant target, the
 *            prefix already ends in an answer, or a completion cannot be rendered.
 */

sp_val *build_pairs_render_dpo_strings(const sp_val *record,
				       const BuildPairsTokenizer *tokenizer);

/**
 * @brief Renders the whole conversation with one answer attached, for equivalence checks.
 *
 * @param record     Trainer record.
 * @param side       "chosen" or "rejected".
 * @param tokenizer  Chat template to render with.
 * @return The rendered conversation; NULL with a pending error on failure.
 * @exception KeyError when the record lacks "prompt" or the side.
 */

char *build_pairs_conversational_reference(const sp_val *record, const char *side,
					   const BuildPairsTokenizer *tokenizer);

/**
 * @brief Builds every audited pair the specifications and the traces allow.
 *
 * A specification without a trace, whose negative is entailed by the
 * evidence, whose trace does not end in an answer or which has no rejected
 * text is excluded and reported instead.
 *
 * @param problems  Receives one line per excluded specification.
 * @return The list of record dicts; NULL with a pending error on failure.
 * @exception OSError when a trace file cannot be read.
 * @exception JSONDecodeError when a trace file is not JSON.
 * @exception KeyError when a trace row, a builder name or a family is unknown.
 */

sp_val *build_pairs_build(Strv **problems);

/**
 * @brief Loads the chat template of the pinned model.
 *
 * @return The tokenizer; NULL with a pending error when it is not available.
 * @exception OSError when the template cannot be obtained.
 */

BuildPairsTokenizer *build_pairs_load_tokenizer(void);

/**
 * @brief Writes the train and eval pair files and their trainer-facing views.
 *
 * Writes preference_train.jsonl, preference_eval.jsonl and the
 * *_trainer.jsonl rendering of each under out_dir, printing the excluded
 * specifications and one count per file.
 *
 * @param out_dir    Directory receiving the files; created when missing.
 * @param tokenizer  Chat template to render with; NULL loads the pinned one.
 * @return The list of record dicts; NULL with a pending error on failure.
 * @exception OSError when a trace cannot be read or a file cannot be written.
 * @exception ValueError when a record cannot be rendered for the trainer.
 */

sp_val *build_pairs_main_with(const char *out_dir, const BuildPairsTokenizer *tokenizer);

/**
 * @brief Program entry: build_pairs_main_with() on argv[1], "<state>/ft0.2" when absent.
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the optional output directory.
 * @return The process exit code.
 */

int build_pairs_main(int argc, char **argv);

#endif
