/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * MODEL_USE_V1 harness: drives the real model against the frozen normative
 * tools.
 *
 * Generic on purpose. It knows how to run a question through the live tool
 * loop and record everything that happened; it knows nothing about the
 * standard. The cases and their ground truth live beside it and stay
 * private, because they quote the document being evaluated.
 *
 * The deterministic policy is not implemented here. Every decision (when to
 * bootstrap, when to recover, what the evidence establishes, what the
 * finished answer may say and cite) belongs to the standard answer policy,
 * the same object the interactive runtime drives. This module only runs the
 * loop and records it, so what the battery measures is what production
 * executes.
 */

#ifndef EVAL_MODELUSE_MODELUSE_HARNESS_H
#define EVAL_MODELUSE_MODELUSE_HARNESS_H

#include <common/sp.h>

class ModeluseHarness;
class ToolRegistry;

/**
 * @brief Chat completions endpoint the battery drives.
 */

#define MODELUSE_HARNESS_ENDPOINT "http://127.0.0.1:8082/v1/chat/completions"

/**
 * @brief Model name sent with every request.
 */

#define MODELUSE_HARNESS_MODEL "qwen4"

/**
 * @brief Model rounds allowed for one question before the run is cut.
 */

#define MODELUSE_HARNESS_MAX_ROUNDS 14

/**
 * @brief The MODEL_USE_V1 harness: drives the real model against the frozen normative corpus.
 */

class ModeluseHarness {
public:
	/**
	 * @brief Gives the standard the battery drives.
	 *
	 * Overridable so that the same cases, prompts and policy can be run against
	 * a second extraction of the same document; the store itself is selected by
	 * SPEAR_STANDARDS_ROOT.
	 *
	 * @return SPEAR_EVAL_STANDARD as first read, "EXAMPLE-STD-1.0" when unset or empty.
	 */

	static const char *sid(void);

	/**
	 * @brief Gives the revision of that standard.
	 *
	 * @return SPEAR_EVAL_REVISION as first read, "2024" when unset or empty.
	 */

	static const char *rev(void);

	/**
	 * @brief Gives the sampling parameters sent with every request.
	 *
	 * Deterministic as far as the model server allows.
	 *
	 * @return A new dict: temperature 0.0, top_p 1.0, top_k 1, seed 20260901,
	 *         max_tokens 900.
	 */

	static sp_val *inference(void);

	/**
	 * @brief Builds a registry holding the normative tools and reads the binding.
	 *
	 * @param binding  Receives the binding of ModeluseHarness::sid() and
	 *                 ModeluseHarness::rev() in the session's standard store, as
	 *                 a dict.
	 * @return The registry; NULL with a pending error when the store has no
	 *         such binding or a tool cannot be registered.
	 */

	static ToolRegistry *build_registry(sp_val **binding);

	/**
	 * @brief Gives the normative tools in the OpenAI function shape the model sees.
	 *
	 * @param registry  Registry to read.
	 * @return A list of {"type": "function", "function": {"name", "description",
	 *         "parameters"}}, sorted by name, limited to the standard tools.
	 */

	static sp_val *tool_specs(ToolRegistry *registry);

	/**
	 * @brief Runs one question through the real loop and gives the whole trace.
	 *
	 * The policy's opening retrieval, when it has one, is executed before the
	 * first round and shown to the model as a tool call of its own. Each round
	 * posts the conversation with the tools; the model's tool calls are executed
	 * and observed by the policy. When the model answers, the policy may inject
	 * one deterministic retrieval instead of letting an answer without evidence
	 * stand. The policy's repair step asks the same model with no tools. The
	 * finished answer goes through the policy's final boundary exactly as
	 * production runs it.
	 *
	 * A transport failure does not raise: it is recorded under "error" and the
	 * trace is finalised with what was gathered.
	 *
	 * @param question    The question.
	 * @param registry    Registry holding the normative tools.
	 * @param binding     Binding dict, as ModeluseHarness::build_registry() gives.
	 * @param system      System prompt; NULL for none.
	 * @param max_rounds  Rounds allowed; MODELUSE_HARNESS_MAX_ROUNDS by default.
	 * @return The trace dict: "question", "calls", "answer", "rounds", "error"
	 *         (None, "MAX_ROUNDS" or the transport failure), "sources_returned",
	 *         "latency_s", "messages", the policy's own trace keys and
	 *         "guard_ledger"; NULL with a pending error on failure.
	 * @exception AttributeError when the binding is empty: no policy applies to the turn.
	 * @exception KeyError when the server's answer lacks an expected member.
	 */

	static sp_val *run_case(const char *question, ToolRegistry *registry, sp_val *binding,
				const char *system, int64_t max_rounds);

	/**
	 * @brief Adds to a trace every unit a tool call put in front of the model.
	 *
	 * Whoever made the call: the policy's opening call is retrieval too. Sources
	 * come from the record's metadata ("standard_source_ids") and from every
	 * "std-..." string found at any depth of its result, when that is JSON.
	 * A source already listed is not added again.
	 *
	 * @param trace   Trace dict; its "sources_returned" list is extended.
	 * @param record  Record of one executed call, with "metadata" and "result".
	 * @return 0; -1 with a pending error on failure.
	 * @exception KeyError when the record or the trace lacks one of those keys.
	 */

	static int record_sources(sp_val *trace, const sp_val *record);
};

#endif
