/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What a standard-bound turn may say, decided deterministically around the loop.
 *
 * The model reaches the right evidence and then over-reads it, so the boundary
 * is drawn where it can be drawn deterministically: around the tool loop,
 * after the model has finished, out of its sight. This module owns that
 * lifecycle for one turn. The interactive runtime and the evaluation harness
 * both drive this same object, because two copies of a policy are two
 * policies.
 *
 * The order is the validated one:
 *
 *     tool loop -> zero-tool bootstrap -> empty-structure recovery
 *               -> evidence accumulation -> bounded rendering at the budget
 *               -> structural validation -> provenance validation -> answer
 *
 * Nothing here is exposed to the model. It sees the same four normative tools
 * it always saw.
 */

#ifndef STANDARD_STANDARD_ANSWER_POLICY_H
#define STANDARD_STANDARD_ANSWER_POLICY_H

#include <common/sp.h>
#include <client/evidence/evidence_progress.h>
#include <client/evidence/evidence_recovery.h>

class ClauseLedger;
class CodeEvidenceLedger;
class CodeReadLedger;
class EvidenceLedger;
class Injection;
class NormativeEvidence;
class ProgressTracker;
class ProvenanceLedger;
class StandardAnswerPolicy;

/**
 * @brief Asks the model one question with no tools.
 *
 * @param ctx     Caller's context.
 * @param prompt  The question.
 * @return The model's text; NULL or "" when it has none. A pending error is
 *         treated as no answer.
 */

typedef const char *(*standard_answer_policy_repair_ask_fn)(void *ctx, const char *prompt);

/**
 * @brief Who asked for a tool call: the model, or one of the policy's stages.
 *
 * The opening retrieval is the same call as the zero-tool bootstrap, made
 * before the model has said anything instead of after it has finished: a
 * retrieval that arrives after the conclusion is read as a rebuttal, the same
 * one placed before the first round is read as a source.
 */

#define STANDARD_ANSWER_POLICY_MODEL "MODEL"
#define STANDARD_ANSWER_POLICY_ZERO_TOOL_BOOTSTRAP EVIDENCE_RECOVERY_ZERO_TOOL_BOOTSTRAP
#define STANDARD_ANSWER_POLICY_EMPTY_STRUCTURE_RECOVERY EVIDENCE_RECOVERY_EMPTY_STRUCTURE_RECOVERY
#define STANDARD_ANSWER_POLICY_OPENING_RETRIEVAL "OPENING_RETRIEVAL"

/**
 * @brief How the turn ended, which decides whether a bounded conclusion is rendered.
 */

#define STANDARD_ANSWER_POLICY_STOPPED_BY_MODEL "MODEL"
#define STANDARD_ANSWER_POLICY_STOPPED_BY_BUDGET EVIDENCE_PROGRESS_BUDGET
#define STANDARD_ANSWER_POLICY_STOPPED_BY_EXHAUSTION EVIDENCE_PROGRESS_EXHAUSTED

/** @brief One deterministic tool call the policy wants made before answering. */

class Injection {
public:
	const char *tool;
	sp_val *arguments;    /**< Dict of the call's arguments. */
	const char *origin;   /**< The stage that asks for the call. */

	/**
	 * @brief Creates an injection.
	 *
	 * @param tool       Tool to call.
	 * @param arguments  Dict of the call's arguments.
	 * @param origin     The stage that asks for the call.
	 * @return The injection.
	 */

	static Injection *create(const char *tool, sp_val *arguments, const char *origin);
};

/**
 * @brief The deterministic lifecycle of one standard-bound turn.
 *
 * Constructed per turn. It holds every ledger the boundary needs and makes
 * every decision the harness would otherwise make inline, so the interactive
 * runtime and the evaluation runner cannot drift apart.
 */

class StandardAnswerPolicy {
public:
	const char *question;
	const char *standard_id;
	const char *revision;

	/**
	 * The binding dict itself, so the guards can build the standard's own
	 * names from it; NULL when the policy was not made from one.
	 */

	sp_val *binding;

	EvidenceLedger *evidence;
	ProvenanceLedger *provenance;
	ClauseLedger *clauses;

	/**
	 * The same retrievals as `clauses`, kept with their words, their
	 * modality and their type: the clause ledger answers "was it
	 * retrieved?" and cannot answer "does it agree?".
	 */

	NormativeEvidence *claim_evidence;
	CodeReadLedger *code;

	/**
	 * The names the turn's own tool results put in front of the model.
	 * Existence only: what the standard requires is `claim_evidence`.
	 */

	CodeEvidenceLedger *code_evidence;
	bool conformance_turn;   /**< The question asks whether code conforms. */
	ProgressTracker *progress;

	sp_val *calls;           /**< List of {"tool", "origin", "empty_structure"} dicts. */
	sp_val *round_results;   /**< List of [name, text, payload] of the open round. */

	bool opening_fired;
	bool bootstrap_fired;
	bool recovery_fired;

	/**
	 * List of [tool, canonical arguments] this policy has already issued,
	 * so a later stage does not spend a round asking again.
	 */

	sp_val *issued;
	Strv *suppressed;   /**< Origins of the injections dropped as repeats. */
	bool exhaustion_fired;
	const char *stopped_by;       /**< One of the STOPPED_BY names, or NULL. */

	const char *pre_bootstrap_answer;   /**< NULL unless the bootstrap fired. */
	const char *pre_recovery_answer;    /**< NULL unless the recovery fired. */
	const char *raw_answer;
	const char *evidence_guarded_answer;
	bool guard_fired;
	bool conformance_fired;
	sp_val *conformance_findings;   /**< List of dicts. */
	sp_val *replaced_verdicts;      /**< List. */
	bool provenance_fired;
	bool precedence_fired;
	bool claims_fired;
	bool repair_attempted;
	bool repair_accepted;

	/**
	 * ANSWER_REPAIR_REPAIR_ANSWERED, _WITHHELD or _FAILED, or "" when no
	 * repair was attempted.
	 */

	const char *repair_outcome;

	/**
	 * Injected by whatever drives the loop. NULL means no repair is
	 * possible, and the answer is withheld.
	 */

	standard_answer_policy_repair_ask_fn repair_ask;
	void *repair_ask_ctx;           /**< Passed back to `repair_ask`. */
	sp_val *claim_findings;         /**< List of dicts. */
	sp_val *precedence_findings;    /**< List of dicts. */
	sp_val *replaced_requirements;  /**< List. */
	sp_val *guard_violations;       /**< List of dicts. */
	sp_val *removed_provenance;     /**< List. */
	int64_t rounds;
	sp_val *problems;   /**< Internal: what the provenance guard last found; NULL before. */

	/**
	 * @brief Gives the four normative tools, so a caller can filter without more includes.
	 *
	 * @return The names evidence_bootstrap_standard_tools() gives; shared, never
	 *         modified.
	 */

	static const Strv *standard_tools();

	/**
	 * @brief Gives a stable key for one tool call's arguments, order-independent.
	 *
	 * @param arguments  Arguments of the call; NULL or empty reads as an empty dict.
	 * @return The arguments as JSON with sorted keys, values that JSON cannot
	 *         hold written as their string form.
	 */

	static char *canonical_arguments(const sp_val *arguments);

	/**
	 * @brief Creates the policy of one turn.
	 *
	 * @param question  The user's question.
	 * @return A policy with empty ledgers and lists, no binding, nothing fired
	 *         and no repair callback.
	 */

	static StandardAnswerPolicy *create(const char *question);

	/**
	 * @brief Takes in one tool result, exactly as the model was shown it.
	 *
	 * Every ledger reads from here and none of them writes anywhere: the payload
	 * is parsed, never modified, and a result that is not JSON or is a refusal
	 * contributes nothing but its provenance.
	 *
	 * A fetch is shown as rendered text, so its payload is the structured result
	 * cut back to that rendering.
	 *
	 * @param name        Name of the tool.
	 * @param text        The result as the model was shown it; NULL reads as "".
	 * @param origin      Who asked for the call; NULL for STANDARD_ANSWER_POLICY_MODEL.
	 * @param structured  The envelope's whole text, for a fetch shown as rendered
	 *                    text; NULL when there is none.
	 * @return The parsed payload; NULL when the result is not JSON. NULL is also
	 *         the error sentinel: test sp_err().
	 */

	sp_val *observe_tool_result(const char *name, const char *text, const char *origin,
				    const char *structured);

	/**
	 * @brief Takes in any tool call at all, for which source files the model saw.
	 *
	 * The evidence ledgers never see these.
	 *
	 * @param name       Name of the tool.
	 * @param arguments  Arguments of the call; may be NULL.
	 * @param text       The result; NULL reads as "".
	 */

	void observe_code_read(const char *name, const sp_val *arguments, const char *text);

	/**
	 * @brief Ends one round of retrieval: did it establish anything new?
	 *
	 * @param round_index  Number of the round that ends.
	 */

	void close_round(int64_t round_index);

	/**
	 * @brief Gives the one retrieval to make before the model's first round.
	 *
	 * Unconditional on a bound turn: the turn engages the standard, so the
	 * standard is what it should read first. Fires once.
	 *
	 * @return The call to make; NULL when the opening already fired or the call
	 *         was already issued this turn.
	 */

	Injection *opening();

	/**
	 * @brief Decides, as the model is about to answer, on one deterministic call or none.
	 *
	 * The bootstrap is for a turn that called nothing, the recovery for a turn
	 * that asked the structure registry, was told it holds nothing, and stopped
	 * there. They cannot both fire for the same failure.
	 *
	 * @param answer  The answer about to leave; NULL reads as "".
	 * @return The call to make before answering; NULL when there is none.
	 */

	Injection *answer_boundary(const char *answer);

	/**
	 * @brief Tells whether retrieval has stopped establishing anything at all.
	 *
	 * @param answer  The answer so far; NULL reads as "".
	 * @return true when the loop should stop; the policy then records that it
	 *         stopped by exhaustion.
	 */

	bool should_stop_for_exhaustion(const char *answer);

	/**
	 * @brief Gives the user-visible answer, and only what the evidence supports of it.
	 *
	 * Runs the evidence guard, the conformance and precedence guards, the claims
	 * guard with at most one constrained rewrite, then the provenance guard. An
	 * answer the guards removed entirely is replaced by a note saying so, and a
	 * conformance turn ends with the record of what was read.
	 *
	 * @param answer      The model's answer; NULL reads as "".
	 * @param rounds      Int, rounds the loop ran; NULL keeps the count observed.
	 * @param stopped_by  How the loop ended; NULL keeps what is recorded, and a
	 *                    value already recorded is never replaced.
	 * @return The answer to show; NULL with a pending error on failure.
	 */

	char *finalize(const char *answer, const sp_val *rounds, const char *stopped_by);

	/**
	 * @brief Gives everything a diagnosis needs and nothing the user sees.
	 *
	 * @return A dict of the turn's counters, flags, findings and answers.
	 */

	sp_val *trace() const;
};

/**
 * @brief Gives a policy for a turn bound to a standard, or none for every other turn.
 *
 * Activation is the session's own binding and nothing else, never the user's
 * wording.
 *
 * @param binding         The session's binding dict; NULL or empty for an
 *                        unbound turn.
 * @param question        The user's question; NULL reads as "".
 * @param repair_ask      Asks the model one question with no tools; NULL
 *                        means no repair.
 * @param repair_ask_ctx  Context of @p repair_ask.
 * @return The policy; NULL for an unbound turn.
 */

StandardAnswerPolicy *
standard_answer_policy_policy_for(const sp_val *binding, const char *question,
				  standard_answer_policy_repair_ask_fn repair_ask,
				  void *repair_ask_ctx);

#endif
