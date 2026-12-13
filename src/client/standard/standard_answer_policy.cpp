/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a standard-bound turn may say, decided deterministically around the
 * tool loop: the injected retrievals before and at the answer boundary, then
 * the evidence, rule, claims and provenance guards over the answer.
 */

#include <client/standard/standard_answer_policy.h>

#include <client/completion/answer_repair.h>
#include <client/evidence/code_evidence.h>
#include <client/evidence/conformance_guard.h>
#include <client/evidence/conformance_mode.h>
#include <client/evidence/evidence_bootstrap.h>
#include <client/evidence/evidence_guard.h>
#include <client/evidence/evidence_progress.h>
#include <client/evidence/evidence_recovery.h>
#include <client/evidence/provenance_guard.h>
#include <client/normative/normative_claims.h>
#include <client/normative/normative_precedence.h>
#include <common/sp.h>
#include <client/standard/diagram_geometry.h>
#include <client/standard/standard_tools.h>

/**
 * @brief Gives the four normative tools, so a caller can filter without more includes.
 *
 * @return The names evidence_bootstrap_standard_tools() gives; shared, never
 *         modified.
 */

const struct sp_strv *standard_answer_policy_standard_tools(void)
{
	return evidence_bootstrap_standard_tools();
}

/**
 * @brief Gives a stable key for one tool call's arguments, order-independent.
 *
 * @param arguments  Arguments of the call; NULL or empty reads as an empty dict.
 * @return The arguments as JSON with sorted keys, values that JSON cannot
 *         hold written as their string form.
 */

char *standard_answer_policy_canonical_arguments(const sp_val *arguments)
{
	return sp_json_dumps_ex(spv_truthy(arguments) ? arguments : spv_dict(),
				SP_JSON_SORT_KEYS | SP_JSON_DEFAULT_STR, -1);
}

/**
 * @brief Creates an injection.
 *
 * @param tool       Tool to call.
 * @param arguments  Dict of the call's arguments.
 * @param origin     The stage that asks for the call.
 * @return The injection.
 */

struct injection *injection_new(const char *tool, sp_val *arguments, const char *origin)
{
	struct injection *self = SP_NEW(struct injection);

	self->tool = tool;
	self->arguments = arguments;
	self->origin = origin;

	return self;
}

/**
 * @brief Creates the policy of one turn.
 *
 * @param question  The user's question.
 * @return A policy with empty ledgers and lists, no binding, nothing fired
 *         and no repair callback.
 */

struct standard_answer_policy *standard_answer_policy_new(const char *question)
{
	struct standard_answer_policy *self = SP_NEW(struct standard_answer_policy);

	self->question = sp_or(question, "");
	self->standard_id = "";
	self->revision = "";
	self->binding = NULL;
	self->evidence = evidence_ledger_new();
	self->provenance = provenance_ledger_new();
	self->clauses = clause_ledger_new();
	self->claim_evidence = normative_evidence_new();
	self->code = code_read_ledger_new();
	self->code_evidence = code_evidence_ledger_new();
	self->progress = progress_tracker_new();
	self->calls = spv_list();
	self->round_results = spv_list();
	self->issued = spv_list();
	self->suppressed = sp_strv_new();
	self->raw_answer = "";
	self->evidence_guarded_answer = "";
	self->conformance_findings = spv_list();
	self->replaced_verdicts = spv_list();
	self->repair_outcome = "";
	self->claim_findings = spv_list();
	self->precedence_findings = spv_list();
	self->replaced_requirements = spv_list();
	self->guard_violations = spv_list();
	self->removed_provenance = spv_list();

	return self;
}

/**
 * @brief Parses a tool result as JSON, a result that is not JSON giving None.
 *
 * @param text  The result; NULL or "" gives None.
 * @return The value; NULL for None or invalid JSON, or with a pending error
 *         other than a decoding one.
 */

static sp_val *loads_or_none(const char *text)
{
	sp_val *value;

	if (sp_empty(text))
		return NULL;

	value = sp_json_loads(text);

	if (!value && sp_err_is(&ValueError))
		sp_err_clear();

	return value;
}

/**
 * @brief Tells whether a payload is a dict that is not a refusal.
 *
 * @param payload  Parsed tool result, or NULL.
 * @return true for a dict whose "error" is absent or falsy.
 */

static bool accepted(const sp_val *payload)
{
	return spv_is_dict(payload) && !spv_truthy(spv_get(payload, "error"));
}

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
 * @param self        Policy.
 * @param name        Name of the tool.
 * @param text        The result as the model was shown it; NULL reads as "".
 * @param origin      Who asked for the call; NULL for STANDARD_ANSWER_POLICY_MODEL.
 * @param structured  The envelope's whole text, for a fetch shown as rendered
 *                    text; NULL when there is none.
 * @return The parsed payload; NULL when the result is not JSON. NULL is also
 *         the error sentinel: test sp_err().
 */

sp_val *standard_answer_policy_observe_tool_result(struct standard_answer_policy *self,
						   const char *name, const char *text,
						   const char *origin, const char *structured)
{
	sp_val *payload;
	bool empty = false;

	text = sp_or(text, "");
	origin = origin ? origin : STANDARD_ANSWER_POLICY_MODEL;
	provenance_ledger_observe(self->provenance, text);
	payload = loads_or_none(text);

	if (sp_err())
		return NULL;

	if (!payload && !sp_empty(structured) && sp_streq(name, "standard.fetch")) {
		sp_val *whole = loads_or_none(structured);

		if (sp_err())
			return NULL;

		if (accepted(whole))
			payload = standard_tools_shown_fetch(whole, text);
	}

	/* Which clauses the model was actually shown. A refusal carries none. */

	if (accepted(payload)) {
		clause_ledger_observe(self->clauses, payload, text);
		normative_evidence_observe(self->claim_evidence, payload);

		if (sp_streq(name, "standard.get_structure")) {
			evidence_ledger_observe(self->evidence, payload);
		} else if (sp_streq(name, "standard.fetch")) {
			sp_val *unit = spv_get(payload, "unit");

			evidence_ledger_observe_fetch(self->evidence, payload);

			/*
			 * The unit handed over is a flattened diagram row; the
			 * cells it was printed as are recovered read-only from
			 * the store's own layout artifact.
			 */

			if (spv_is_dict(unit) && !sp_empty(self->standard_id) &&
			    !sp_empty(self->revision)) {
				struct sp_vec *cells = diagram_geometry_cells_for_unit(
					unit, self->standard_id, self->revision);

				if (!cells)
					return NULL;

				evidence_ledger_observe_cells(self->evidence, cells);
			}
		}

		if (sp_err())
			return NULL;
	}

	if (sp_streq(name, EVIDENCE_RECOVERY_STRUCTURE_TOOL))
		empty = evidence_recovery_is_empty_structure(payload);

	spv_append(self->calls, spv_dict_of("tool", spv_str(name), "origin", spv_str(origin),
					    "empty_structure", spv_bool(empty), NULL));
	spv_append(self->round_results, spv_list_of(3, spv_str(name), spv_str(text), payload));

	return payload;
}

/**
 * @brief Takes in any tool call at all, for which source files the model saw.
 *
 * The evidence ledgers never see these.
 *
 * @param self       Policy.
 * @param name       Name of the tool.
 * @param arguments  Arguments of the call; may be NULL.
 * @param text       The result; NULL reads as "".
 */

void standard_answer_policy_observe_code_read(struct standard_answer_policy *self,
					      const char *name, const sp_val *arguments,
					      const char *text)
{
	code_read_ledger_observe(self->code, name, arguments, sp_or(text, ""));

	/*
	 * From the result alone, and separately: this ledger answers whether
	 * the model saw a name, which the file list cannot.
	 */

	code_evidence_ledger_observe(self->code_evidence, name, sp_or(text, ""));
}

/**
 * @brief Ends one round of retrieval: did it establish anything new?
 *
 * @param self         Policy.
 * @param round_index  Number of the round that ends.
 */

void standard_answer_policy_close_round(struct standard_answer_policy *self, int64_t round_index)
{
	sp_val *results = self->round_results;

	self->round_results = spv_list();

	if (spv_len(results))
		progress_tracker_observe_round(self->progress, round_index, results, NULL);

	if (round_index > self->rounds)
		self->rounds = round_index;
}

/**
 * @brief Records an injection, or drops it as one already made this turn.
 *
 * @param self       Policy.
 * @param injection  The call a stage asks for.
 * @return The injection; NULL when the same call was already issued.
 */

static struct injection *issue(struct standard_answer_policy *self, struct injection *injection)
{
	sp_val *key = spv_list_of(2, spv_str(injection->tool),
				  spv_str(standard_answer_policy_canonical_arguments(
					  injection->arguments)));

	if (spv_contains(self->issued, key)) {
		sp_strv_push(self->suppressed, injection->origin);

		return NULL;
	}

	spv_append(self->issued, key);

	return injection;
}

/**
 * @brief Gives the one retrieval to make before the model's first round.
 *
 * Unconditional on a bound turn: the turn engages the standard, so the
 * standard is what it should read first. Fires once.
 *
 * @param self  Policy.
 * @return The call to make; NULL when the opening already fired or the call
 *         was already issued this turn.
 */

struct injection *standard_answer_policy_opening(struct standard_answer_policy *self)
{
	const char *tool;
	sp_val *arguments;

	if (self->opening_fired)
		return NULL;

	self->opening_fired = true;
	evidence_bootstrap_route(self->question, &tool, &arguments);

	return issue(self, injection_new(tool, arguments, STANDARD_ANSWER_POLICY_OPENING_RETRIEVAL));
}

/**
 * @brief Decides, as the model is about to answer, on one deterministic call or none.
 *
 * The bootstrap is for a turn that called nothing, the recovery for a turn
 * that asked the structure registry, was told it holds nothing, and stopped
 * there. They cannot both fire for the same failure.
 *
 * @param self    Policy.
 * @param answer  The answer about to leave; NULL reads as "".
 * @return The call to make before answering; NULL when there is none.
 */

struct injection *standard_answer_policy_answer_boundary(struct standard_answer_policy *self,
							 const char *answer)
{
	const char *tool;
	sp_val *arguments;

	answer = sp_or(answer, "");

	if (evidence_bootstrap_should_bootstrap(self->question, self->calls, true,
						self->bootstrap_fired, answer)) {
		self->bootstrap_fired = true;
		self->pre_bootstrap_answer = answer;
		evidence_bootstrap_route(self->question, &tool, &arguments);

		return issue(self, injection_new(tool, arguments,
						 STANDARD_ANSWER_POLICY_ZERO_TOOL_BOOTSTRAP));
	}

	if (evidence_recovery_should_recover(self->question, self->calls, true,
					     self->recovery_fired, answer)) {
		self->recovery_fired = true;
		self->pre_recovery_answer = answer;
		evidence_recovery_route(self->question, &tool, &arguments);

		return issue(self, injection_new(tool, arguments,
						 STANDARD_ANSWER_POLICY_EMPTY_STRUCTURE_RECOVERY));
	}

	return NULL;
}

/**
 * @brief Tells whether retrieval has stopped establishing anything at all.
 *
 * @param self    Policy.
 * @param answer  The answer so far; NULL reads as "".
 * @return true when the loop should stop; the policy then records that it
 *         stopped by exhaustion.
 */

bool standard_answer_policy_should_stop_for_exhaustion(struct standard_answer_policy *self,
						       const char *answer)
{
	if (evidence_progress_should_terminate(self->progress, true, sp_or(answer, ""),
					       self->calls)) {
		self->exhaustion_fired = true;
		self->stopped_by = STANDARD_ANSWER_POLICY_STOPPED_BY_EXHAUSTION;

		return true;
	}

	return false;
}

/**
 * @brief Runs the conformance and precedence guards and records them on the policy.
 *
 * The conformance guard reads the evidence-guarded text, and what it writes
 * in place of a verdict is built from the clause ledger, so the provenance
 * guard behind it has nothing to find there. The precedence guard is the
 * same question on the other subject: a statement of what the standard
 * requires, backed by a clause this turn retrieved.
 *
 * @param self  Policy.
 * @param text  The evidence-guarded answer.
 * @return The answer after both guards; NULL with a pending error on failure.
 */

static const char *rule_guards(struct standard_answer_policy *self, const char *text)
{
	struct conformance_guard_guard_result *conformance;
	struct normative_precedence_guard_result *precedence;

	conformance = conformance_guard_guard(text, self->clauses, self->standard_id,
					      self->revision, self->binding);

	if (!conformance)
		return NULL;

	self->conformance_fired = conformance->fired;
	self->conformance_findings = spv_copy(conformance->findings);
	self->replaced_verdicts = spv_from_strv(conformance->replaced);

	precedence = normative_precedence_guard(conformance->answer, self->clauses,
						self->standard_id, self->revision, self->binding);

	if (!precedence)
		return NULL;

	self->precedence_fired = precedence->fired;
	self->precedence_findings = spv_copy(precedence->problems);
	self->replaced_requirements = spv_from_strv(precedence->replaced);

	return precedence->answer;
}

/**
 * @brief Says why the answer is empty when the model's was not.
 *
 * @param self  Policy.
 * @return The note naming every guard that fired.
 */

static char *withheld_note(const struct standard_answer_policy *self)
{
	struct sp_strv *fired = sp_strv_new();
	const char *why;

	if (self->guard_fired)
		sp_strv_push(fired, "the evidence guard (claims not supported by what was "
				    "retrieved)");

	if (self->conformance_fired)
		sp_strv_push(fired, "the conformance guard (a verdict the turn was not entitled "
				    "to)");

	if (self->precedence_fired)
		sp_strv_push(fired, "normative precedence (a requirement stated with no clause "
				    "behind it)");

	if (self->provenance_fired)
		sp_strv_push(fired, "the provenance guard (sources that cannot be traced)");

	why = fired->len ? sp_join("; ", fired) : "the answer guards";

	return sp_fmt("The model produced an answer this turn and none of it survived "
		      "the guards: %s. Nothing above is withheld silently -- the "
		      "record below states what was read. Ask again more narrowly, or "
		      "ask for the clauses and files themselves.",
		      why);
}

/**
 * @brief Gives the user-visible answer, and only what the evidence supports of it.
 *
 * Runs the evidence guard, the conformance and precedence guards, the claims
 * guard with at most one constrained rewrite, then the provenance guard. An
 * answer the guards removed entirely is replaced by a note saying so, and a
 * conformance turn ends with the record of what was read.
 *
 * @param self        Policy.
 * @param answer      The model's answer; NULL reads as "".
 * @param rounds      Int, rounds the loop ran; NULL keeps the count observed.
 * @param stopped_by  How the loop ended; NULL keeps what is recorded, and a
 *                    value already recorded is never replaced.
 * @return The answer to show; NULL with a pending error on failure.
 */

char *standard_answer_policy_finalize(struct standard_answer_policy *self, const char *answer,
				      const sp_val *rounds, const char *stopped_by)
{
	struct evidence_guard_guard_result *evidence;
	const char *text, *guarded, *evidence_guarded, *before_repair, *cleaned;
	struct sp_strv *requested, *removed = NULL;
	struct sp_set *permitted;
	sp_val *claim_problems = NULL, *problems = NULL;
	bool claims_fired = false, fired = false;

	self->raw_answer = sp_or(answer, "");

	if (rounds)
		self->rounds = spv_as_int(rounds, self->rounds);

	if (stopped_by && !self->stopped_by)
		self->stopped_by = stopped_by;

	text = self->raw_answer;

	/*
	 * A loop that ends without the model saying anything still has to say
	 * what it read.
	 */

	if (!*sp_strip(text) && self->stopped_by &&
	    (sp_streq(self->stopped_by, STANDARD_ANSWER_POLICY_STOPPED_BY_BUDGET) ||
	     sp_streq(self->stopped_by, STANDARD_ANSWER_POLICY_STOPPED_BY_EXHAUSTION))) {
		text = evidence_progress_bounded_absence(self->question, self->evidence,
							 self->progress, self->stopped_by,
							 self->rounds,
							 sp_set_sorted(self->provenance->source_ids));

		if (!text)
			return NULL;
	}

	evidence = evidence_guard_guard(text, self->evidence);

	if (!evidence)
		return NULL;

	self->evidence_guarded_answer = evidence->answer;
	self->guard_fired = evidence->replaced;
	self->guard_violations = spv_copy(evidence->violations);
	evidence_guarded = evidence->answer;
	guarded = rule_guards(self, evidence_guarded);

	if (!guarded)
		return NULL;

	/*
	 * What the answer claims, against what the evidence says. The names it
	 * may use are fixed here, before the first check, so a repair is judged
	 * against the same set: the clauses' own, the repository's, and the
	 * ones the operator's request names.
	 */

	permitted = code_evidence_ledger_identifiers(self->code_evidence);
	requested = normative_claims_identifiers_in(self->question);
	guarded = normative_claims_guard(guarded, self->claim_evidence, self->question, permitted,
					 self->binding, requested, &claim_problems, &claims_fired);

	if (!guarded)
		return NULL;

	/*
	 * One constrained rewrite, when the evidence in hand can settle what was
	 * wrong with the prose, and the same guards again on what comes back.
	 * It rewrites the answer as the model wrote it, not the rule guards'
	 * notes.
	 */

	before_repair = evidence_guarded;

	if (claims_fired && self->repair_ask && answer_repair_is_repairable(claim_problems)) {
		char *repaired;

		self->repair_attempted = true;
		repaired = answer_repair_attempt(self->question, before_repair,
						 self->claim_evidence, claim_problems,
						 self->repair_ask, self->repair_ask_ctx);

		if (!repaired && sp_err())
			return NULL;

		/*
		 * A repair that stops answering has not settled the findings; it
		 * has removed what they attached to.
		 */

		self->repair_outcome = answer_repair_outcome(before_repair, repaired,
							     claim_problems);

		if (!sp_empty(repaired) &&
		    sp_streq(self->repair_outcome, ANSWER_REPAIR_REPAIR_ANSWERED)) {
			sp_val *retry_problems = NULL;
			bool retry_fired = false;
			const char *checked;

			checked = normative_claims_guard(repaired, self->claim_evidence,
							 self->question, permitted, self->binding,
							 requested, &retry_problems, &retry_fired);

			if (!checked)
				return NULL;

			if (!retry_fired) {
				guarded = rule_guards(self, checked);

				if (!guarded)
					return NULL;

				claim_problems = spv_list();
				claims_fired = false;
				self->repair_accepted = true;
			} else {
				claim_problems = spv_copy(retry_problems);
			}
		}
	}

	self->claims_fired = claims_fired;
	self->claim_findings = claim_problems ? spv_copy(claim_problems) : spv_list();
	cleaned = provenance_guard_guard(guarded, self->provenance, &problems, &removed, &fired);

	if (!cleaned)
		return NULL;

	self->provenance_fired = fired;
	self->removed_provenance = removed ? spv_from_strv(removed) : spv_list();
	self->problems = problems ? spv_copy(problems) : spv_list();

	/*
	 * Three guards in series can remove all of an answer. What was removed
	 * is not recoverable, but the fact of the removal is, and the reader is
	 * owed it.
	 */

	if (!*sp_strip(cleaned) && *sp_strip(self->raw_answer))
		cleaned = withheld_note(self);

	/*
	 * Last, and only on a conformance turn: the record of what was and was
	 * not looked at, built from ledgers and so never sanitised as prose.
	 */

	if (self->conformance_turn)
		cleaned = conformance_mode_render(cleaned, self->clauses, self->code,
						  self->standard_id, self->revision);

	return cleaned ? sp_strdup(cleaned) : NULL;
}

/**
 * @brief Counts the calls of the turn made by one origin.
 *
 * @param calls   List of call dicts.
 * @param origin  Origin to count.
 * @return The number of calls with that origin.
 */

static int64_t calls_from(const sp_val *calls, const char *origin)
{
	int64_t count = 0;
	sp_val *call;

	SPV_LIST_FOREACH(calls, call) {
		if (sp_streq(spv_get_str(call, "origin"), origin))
			count++;
	}

	return count;
}

/**
 * @brief Picks some keys of every dict of a list.
 *
 * @param items  List of dicts.
 * @param keys   Keys to keep, NULL-terminated; an absent key gives None.
 * @return A list of dicts holding only those keys, in that order.
 */

static sp_val *pick(const sp_val *items, const char *const *keys)
{
	sp_val *out = spv_list(), *item;

	SPV_LIST_FOREACH(items, item) {
		sp_val *one = spv_dict();
		size_t k;

		for (k = 0; keys[k]; k++)
			spv_set(one, keys[k], spv_get(item, keys[k]));

		spv_append(out, one);
	}

	return out;
}

/**
 * @brief Gives the sorted distinct values of the problems of one kind.
 *
 * @param problems  List of provenance problem dicts.
 * @param kind      Kind to keep.
 * @return Sorted list of their "value".
 */

static sp_val *values_of_kind(const sp_val *problems, const char *kind)
{
	struct sp_set *values = sp_set_new();
	sp_val *item;

	SPV_LIST_FOREACH(problems, item) {
		if (sp_streq(spv_get_str(item, "kind"), kind))
			sp_set_add(values, spv_get_str(item, "value"));
	}

	return spv_from_strv(sp_set_sorted(values));
}

/**
 * @brief Gives everything a diagnosis needs and nothing the user sees.
 *
 * @param self  Policy.
 * @return A dict of the turn's counters, flags, findings and answers.
 */

sp_val *standard_answer_policy_trace(const struct standard_answer_policy *self)
{
	static const char *const violation_keys[] = { "kind", "label", "detail", "reason", NULL };
	static const char *const verdict_keys[] = { "kind", "clauses", "sentence", NULL };
	static const char *const claim_keys[] = { "kind", "identifier", "asserted", "reference",
						  "sentence", NULL };
	sp_val *problems = self->problems ? self->problems : spv_list();
	sp_val *d = spv_dict(), *cells = spv_list(), *cell;
	const char *key;

	SPV_DICT_FOREACH(self->evidence->cell_fields, key, cell)
		spv_append(cells, spv_get(cell, "label"));

	(void)key;

	spv_set_str(d, "standard_id", self->standard_id);
	spv_set_str(d, "revision", self->revision);
	spv_set_int(d, "rounds", self->rounds);
	spv_set(d, "stopped_by", self->stopped_by ? spv_str(self->stopped_by) : NULL);
	spv_set_int(d, "model_tool_calls", calls_from(self->calls, STANDARD_ANSWER_POLICY_MODEL));
	spv_set_int(d, "opening_retrieval_calls",
		    calls_from(self->calls, STANDARD_ANSWER_POLICY_OPENING_RETRIEVAL));
	spv_set_bool(d, "opening_retrieval_triggered", self->opening_fired);
	spv_set(d, "suppressed_injections", spv_from_strv(self->suppressed));
	spv_set_int(d, "zero_tool_bootstrap_calls",
		    calls_from(self->calls, STANDARD_ANSWER_POLICY_ZERO_TOOL_BOOTSTRAP));
	spv_set_int(d, "empty_structure_recovery_calls",
		    calls_from(self->calls, STANDARD_ANSWER_POLICY_EMPTY_STRUCTURE_RECOVERY));
	spv_set_bool(d, "bootstrap_triggered", self->bootstrap_fired);
	spv_set_bool(d, "empty_structure_recovery_triggered", self->recovery_fired);
	spv_set_bool(d, "exhaustion_triggered", self->exhaustion_fired);
	spv_set(d, "pre_bootstrap_answer",
		self->pre_bootstrap_answer ? spv_str(self->pre_bootstrap_answer) : NULL);
	spv_set(d, "pre_recovery_answer",
		self->pre_recovery_answer ? spv_str(self->pre_recovery_answer) : NULL);
	spv_set_bool(d, "guard_replaced", self->guard_fired);
	spv_set(d, "guard_violations", pick(self->guard_violations, violation_keys));
	spv_set_bool(d, "conformance_guard_triggered", self->conformance_fired);
	spv_set(d, "unentitled_verdicts", pick(self->conformance_findings, verdict_keys));
	spv_set(d, "clauses_read", spv_from_strv(sp_set_sorted(self->clauses->sections)));
	spv_set_bool(d, "conformance_turn", self->conformance_turn);
	spv_set(d, "code_read", spv_from_strv(sp_set_sorted(self->code->files)));
	spv_set(d, "code_tool_calls", spv_copy(self->code->tools));
	spv_set(d, "code_identifiers", code_evidence_ledger_provenance(self->code_evidence));
	spv_set_bool(d, "normative_precedence_triggered", self->precedence_fired);
	spv_set(d, "ungrounded_requirements", pick(self->precedence_findings, verdict_keys));
	spv_set_bool(d, "provenance_guard_triggered", self->provenance_fired);
	spv_set(d, "fabricated_source_ids",
		values_of_kind(problems, PROVENANCE_GUARD_FABRICATED_SOURCE_ID));
	spv_set(d, "fabricated_urls", values_of_kind(problems, PROVENANCE_GUARD_FABRICATED_URL));
	spv_set(d, "fabricated_paths", values_of_kind(problems, PROVENANCE_GUARD_FABRICATED_PATH));
	spv_set(d, "removed_spans", self->removed_provenance);

	/*
	 * What the answer claimed against what the evidence says, and whether
	 * the one constrained rewrite was tried: without these a battery cannot
	 * say which check withheld a turn.
	 */

	spv_set_bool(d, "claims_guard_triggered", self->claims_fired);
	spv_set(d, "claim_findings", pick(self->claim_findings, claim_keys));
	spv_set_bool(d, "repair_attempted", self->repair_attempted);
	spv_set_bool(d, "repair_accepted", self->repair_accepted);
	spv_set_str(d, "repair_outcome", self->repair_outcome);
	spv_set(d, "diagram_cells", cells);
	spv_set(d, "evidence_progress_by_round", self->progress->by_round);
	spv_set_int(d, "consecutive_no_progress", self->progress->consecutive_no_progress);
	spv_set_str(d, "raw_answer", self->raw_answer);
	spv_set_str(d, "evidence_guarded_answer", self->evidence_guarded_answer);

	return d;
}

/**
 * @brief Attaches the repair callback to a policy.
 *
 * @param repair_ask      Asks the model one question with no tools; NULL for none.
 * @param repair_ask_ctx  Its context.
 * @param policy          Policy to complete.
 * @return @p policy.
 */

static struct standard_answer_policy *with_repair(standard_answer_policy_repair_ask_fn repair_ask,
						  void *repair_ask_ctx,
						  struct standard_answer_policy *policy)
{
	policy->repair_ask = repair_ask;
	policy->repair_ask_ctx = repair_ask_ctx;

	return policy;
}

/**
 * @brief Gives the text form of a binding field, empty when it is falsy.
 *
 * @param identity  Binding dict.
 * @param key       Field to read.
 * @return The field as text, or "".
 */

static const char *identity_field(const sp_val *identity, const char *key)
{
	sp_val *value = spv_get(identity, key);

	if (!spv_truthy(value))
		return "";

	return spv_is_str(value) ? spv_as_str(value) : spv_to_str(value);
}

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

struct standard_answer_policy *
standard_answer_policy_policy_for(const sp_val *binding, const char *question,
				  standard_answer_policy_repair_ask_fn repair_ask,
				  void *repair_ask_ctx)
{
	struct standard_answer_policy *policy;
	sp_val *identity;

	if (!spv_truthy(binding))
		return NULL;

	identity = spv_copy(binding);
	policy = standard_answer_policy_new(question);
	policy->standard_id = identity_field(identity, "standard_id");
	policy->revision = identity_field(identity, "revision");
	policy->binding = identity;
	policy->conformance_turn = conformance_mode_is_conformance_turn(sp_or(question, ""));

	return with_repair(repair_ask, repair_ask_ctx, policy);
}
