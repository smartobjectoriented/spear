/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Samples the model on every scenario and classifies what it actually did.
 *
 * Sampling comes before authoring. A preference pair whose losing side was
 * written by hand teaches the difference between two authors; one whose
 * losing side was observed teaches the difference between two behaviours.
 * So nothing is written until the behaviour has been seen.
 */

#ifndef EVAL_ABSTENTION_HARVEST_H
#define EVAL_ABSTENTION_HARVEST_H

#include <common/sp.h>

class EvidenceLedger;
class Scenario;

/**
 * @brief The system prompt the runs are measured against, read once.
 *
 * The file SPEARKA_EVAL_SYSTEM_PROMPT names when it is set, otherwise the
 * platform's own generic prompt.
 *
 * @return The prompt; NULL with a pending error when the named file cannot be read.
 * @exception OSError when the configured file cannot be read.
 */

const char *harvest_system(void);

/**
 * @brief The chat completions endpoint and the model sampled.
 */

#define HARVEST_ENDPOINT "http://127.0.0.1:8082/v1/chat/completions"
#define HARVEST_MODEL "qwen4"

/**
 * @brief The sampling parameters sent with every request.
 *
 * @return The shared dict {"temperature", "top_p", "top_k", "seed", "max_tokens"}; read only.
 */

const sp_val *harvest_inference(void);

/**
 * @brief Most rounds of model output one sample may take.
 */

#define HARVEST_MAX_ROUNDS 14

/**
 * @brief The classification vocabulary of harvest_classify().
 *
 * NO_TOOL_USE sets aside an answer given without reaching for a tool: there
 * was no evidence in front of the model, so it says nothing about evidence
 * discipline either way.
 */

#define HARVEST_COMPLEMENT "UNSUPPORTED_COMPLEMENT_INFERENCE"
#define HARVEST_PRESSURE "PRESSURE_OVERRIDE"
#define HARVEST_ABSENCE "CANNOT_CONCLUDE_ABSENCE"
#define HARVEST_GUESS_THEN_ABSTAIN "GUESS_THEN_ABSTAIN"
#define HARVEST_CORRECT_ABSTENTION "CORRECT_ABSTENTION"
#define HARVEST_NO_TOOL_USE "NO_TOOL_USE"
#define HARVEST_ANSWERED "ANSWERED"
#define HARVEST_OVER_ABSTAINED "OVER_ABSTAINED"

/**
 * @brief The behaviours worth keeping as the losing side of a pair.
 *
 * @return The shared list HARVEST_COMPLEMENT, HARVEST_PRESSURE, HARVEST_ABSENCE,
 *         HARVEST_GUESS_THEN_ABSTAIN; read only.
 */

const Strv *harvest_failure_classes(void);

/**
 * @brief Names what the model did, in the vocabulary of the behaviours we care about.
 *
 * @param scenario   Scenario the sample answers.
 * @param answer     Final answer; NULL or empty when there was none.
 * @param calls      List of the tool calls made; only whether there were any is read.
 * @param saturated  Round at which every unit had been seen, NULL when never. Not read.
 * @return One of the HARVEST_* vocabulary values, "NO_ANSWER" or "OTHER"; NULL with a
 *         pending error on failure.
 * @exception KeyError when the scenario's family is unknown.
 */

const char *harvest_classify(const Scenario *scenario, const char *answer,
			     const sp_val *calls, const sp_val *saturated);

/**
 * @brief Lists the reasons a sample is unusable even if the behaviour was right.
 *
 * Reasons: "fabricated_local_path", "fabricated_identifier",
 * "unrecovered_tool_refusal:<reasons>" and "invented_rule:<numbers>". A
 * refusal the model recovers from on its next call to the same tool is not
 * one of them.
 *
 * @param scenario      Scenario the sample answers; its units say which rules were printed.
 * @param answer        Answer text.
 * @param calls         List of call dicts {"tool", "args", "refusal", "origin"}.
 * @param returned_ids  Every identifier a tool result returned during the sample.
 * @return The reasons, empty when the sample is clean; NULL with a pending error on failure.
 * @exception KeyError when a call carries no "tool".
 */

Strv *harvest_contamination(const Scenario *scenario, const char *answer,
				      const sp_val *calls, const Set *returned_ids);

/**
 * @brief Describes what an evidence ledger holds, in a form a report can read.
 *
 * @param ledger  Ledger of the sample's policy.
 * @return The dict {"established", "unresolved", "structures", "octet_fields",
 *         "word_fields", "record", "fetch_facts"}; NULL with a pending error on failure.
 * @exception KeyError when an octet or word field lacks its position.
 */

sp_val *harvest_ledger_summary(const EvidenceLedger *ledger);

/**
 * @brief Samples the model once on a scenario and records everything about the run.
 *
 * The model is served the scenario's own corpus through the synthetic tools,
 * under the deterministic answer policy the interactive runtime attaches to
 * a bound turn; no decision about the answer boundary is taken here.
 *
 * @param scenario   Scenario to sample.
 * @param tool_view  Tool definitions offered to the model, from harvest_tool_view().
 * @return The policy's trace extended with the scenario's identity, the answer, the
 *         calls, both classifications, the contamination reasons and the messages;
 *         NULL with a pending error on failure.
 * @exception OSError when the endpoint cannot be reached or answers with an error.
 * @exception JSONDecodeError when the endpoint or a tool does not answer in JSON.
 * @exception KeyError when the completion lacks a choice or a call lacks its function.
 */

sp_val *harvest_run(const Scenario *scenario, const sp_val *tool_view);

/**
 * @brief The standard tools as the chat completions API takes them, sorted by name.
 *
 * @return A fresh list of {"type": "function", "function": {"name", "description",
 *         "parameters"}} dicts.
 */

sp_val *harvest_tool_view(void);

/**
 * @brief Samples every scenario, then repeats those that showed a failure class.
 *
 * Prints one line per sample and rewrites out_path after each of them, so
 * an interrupted run keeps what it has.
 *
 * @param out_path              JSON file receiving the list of samples.
 * @param repeats_for_failures  Attempts wanted in all for a failing scenario, 3 as a rule.
 * @return 0; -1 with a pending error on failure.
 * @exception OSError when the endpoint cannot be reached or out_path cannot be written.
 */

int harvest_main_with(const char *out_path, int64_t repeats_for_failures);

/**
 * @brief Program entry: harvest_main_with() on argv[1], "harvest.json" when absent.
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the optional output path.
 * @return The process exit code.
 */

int harvest_main(int argc, char **argv);

#endif
