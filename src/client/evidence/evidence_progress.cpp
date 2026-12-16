/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Whether a round of navigation added anything, and what to say when it stops.
 *
 * Progress is decided by comparing what a result establishes against what the
 * session has already seen; wording, ordering and the route taken to the same
 * evidence are not progress. When the loop stops with nothing said, the
 * accumulated evidence is rendered into a bounded conclusion.
 */

#include <client/evidence/evidence_progress.h>

#include <client/evidence/evidence_fetch.h>
#include <client/evidence/evidence_guard.h>
#include <common/sp_re.h>

#define SOURCE "\\bstd-[0-9a-f]{8,}\\b"
#define STRUCTURE "\\b(?:bfd|fld|pkg|vgr)-[0-9a-f]{8,}\\b"

#define ASKED "\\b(?:bit position|bit range|physical bit|bit)s?\\b"

/**
 * @brief Gives the tools whose results count as evidence.
 *
 * @return "standard.search", "standard.fetch", "standard.get_structure" and
 *         "standard.cite", in that order; shared, never modified.
 */

const Strv *evidence_progress_evidence_tools(void)
{
	static Strv *tools;

	if (!tools)
		tools = Strv::of("standard.search", "standard.fetch", "standard.get_structure",
				   "standard.cite", NULL);

	return tools;
}

/**
 * @brief Writes an optional number as a signature writes it.
 *
 * @param value  The number; NULL for none.
 * @return Its text, "None" for none.
 */

static char *opt_text(const sp_val *value)
{
	return const_cast<char*>(value ? spv_to_str(value) : "None");
}

/**
 * @brief Gives the signature entry of one fact.
 *
 * @param fact  The fact.
 * @return "fact:" followed by its class, key and every numeric field.
 */

static char *fact_key(const NormativeFact *fact)
{
	return sp_fmt("fact:%s:%s:%s:%s:%s:%s:%s:%s:%s", fact->fact_class,
		      fact->key(), opt_text(fact->offset), opt_text(fact->length),
		      opt_text(fact->word_index), opt_text(fact->msb), opt_text(fact->lsb),
		      opt_text(fact->octets), opt_text(fact->words));
}

/**
 * @brief Adds every match of a pattern to a signature, under a prefix.
 *
 * @param found    The signature.
 * @param prefix   The entry prefix, colon included.
 * @param pattern  The pattern, without groups.
 * @param text     The text searched.
 */

static void add_matches(Set *found, const char *prefix, const char *pattern,
			const char *text)
{
	Strv *values = Re::findall_p(pattern, 0, text);
	size_t i;

	for (i = 0; values && i < values->len; i++)
		Set::add(found, sp_cat(prefix, values->items[i], NULL));
}

/**
 * @brief Gives the keys of a dict as a set.
 *
 * @param dict  The dict; NULL gives an empty set.
 * @return The keys.
 */

static Set *key_set(const sp_val *dict)
{
	return Set::from_strv(spv_keys(dict));
}

/**
 * @brief Gives what one result establishes, as strings two rounds can compare.
 *
 * Derived from the result, never from its presentation: the same unit reached
 * by search and then by fetch signs the same, and a payload that differs only
 * in ordering or wrapper metadata signs identically. The payload is not
 * modified.
 *
 * @param name     Tool that produced the result.
 * @param text     The result as text; NULL reads as "".
 * @param payload  The result as a value; only source ids are read from the
 *                 text when it is not a dict or carries an "error".
 * @param ledger   Evidence ledger a standard.get_structure result is observed
 *                 into, to sign what it newly settles or leaves open; NULL
 *                 for none.
 * @return The signature: "source:", "structure:", "unit:", "fact:",
 *         "established:", "unresolved:" and "citation:" entries.
 */

Set *evidence_progress_evidence_signature(const char *name, const char *text,
						    sp_val *payload,
						    EvidenceLedger *ledger)
{
	Set *found = Set::create();
	const sp_val *unit, *citation;
	Vec *facts;
	sp_val *values[2];
	size_t i;

	text = sp_or(text, "");
	add_matches(found, "source:", SOURCE, text);

	if (!spv_is_dict(payload) || spv_truthy(spv_get(payload, "error")))
		return found;

	add_matches(found, "structure:", STRUCTURE, text);

	if (sp_streq(name, "standard.fetch")) {
		unit = spv_get(payload, "unit");

		if (spv_truthy(spv_get(unit, "source_id")))
			Set::add(found, sp_cat("unit:", spv_to_str(spv_get(unit, "source_id")),
						 NULL));

		facts = evidence_fetch_unit_facts(payload);

		for (i = 0; i < facts->len; i++)
			Set::add(found, fact_key(static_cast<const NormativeFact*>(facts->items[i])));
	}

	if (sp_streq(name, "standard.get_structure") && ledger) {
		Set *before = key_set(ledger->established)->union_(
						     key_set(ledger->unresolved));
		Strv *fresh;

		if (!ledger->observe(payload))
			return NULL;

		fresh = Set::items(key_set(ledger->established)->difference(before));

		for (i = 0; i < fresh->len; i++)
			Set::add(found, sp_cat("established:", fresh->items[i], NULL));

		fresh = Set::items(key_set(ledger->unresolved)->difference(before));

		for (i = 0; i < fresh->len; i++)
			Set::add(found, sp_cat("unresolved:", fresh->items[i], NULL));
	}

	citation = spv_get(payload, "citation");
	values[0] = spv_get(payload, "source_id");
	values[1] = spv_get(citation, "source_id");

	for (i = 0; i < 2; i++) {
		if (spv_truthy(values[i]))
			Set::add(found, sp_cat("citation:", spv_to_str(values[i]), NULL));
	}

	return found;
}

/**
 * @brief Creates a tracker that has seen nothing.
 *
 * @return The tracker.
 */

ProgressTracker *ProgressTracker::create()
{
	ProgressTracker *self = SP_NEW(ProgressTracker);

	self->seen = Set::create();
	self->consecutive_no_progress = 0;
	self->by_round = spv_list();
	self->evidence_rounds = 0;

	return self;
}

/**
 * @brief Records one round's results.
 *
 * Any new evidence puts the no-progress counter back to zero, so the policy
 * can never stop a session that is still finding normative material.
 *
 * @param round_index  Number of the round, recorded in `by_round`.
 * @param results      List of `[name, text, payload]` lists, one per tool result.
 * @param ledger       Evidence ledger, as for
 *                     evidence_progress_evidence_signature(); NULL for none.
 * @return Whether the round added evidence; true as well for a round that
 *         used no evidence tool, which is not counted.
 */

bool ProgressTracker::observe_round(int64_t round_index, const sp_val *results,
				    EvidenceLedger *ledger)
{
	const Strv *evidence = evidence_progress_evidence_tools();
	Set *fresh = Set::create();
	Strv *tools = Strv::create();
	sp_val *result;

	SPV_LIST_FOREACH(results, result) {
		const char *name = spv_as_str(spv_at(result, 0));
		Set *signature;

		if (!name || !evidence->contains(name))
			continue;

		tools->push(name);
		signature = evidence_progress_evidence_signature(name, spv_as_str(spv_at(result, 1)),
								 spv_at(result, 2), ledger);

		if (!signature)
			return false;

		fresh->update(signature->difference(this->seen));
	}

	if (!tools->len)
		return true;

	this->evidence_rounds++;
	this->seen->update(fresh);

	/*
	 * Any genuinely new evidence puts the counter back to zero, so the
	 * policy can never stop a session that is still finding normative
	 * material.
	 */

	if (Set::len(fresh))
		this->consecutive_no_progress = 0;
	else
		this->consecutive_no_progress++;

	spv_append(this->by_round,
		   spv_dict_of("round", spv_int(round_index),
			       "tools", spv_from_strv(tools),
			       "new_evidence", spv_from_strv(fresh->sorted()),
			       "new_count", spv_int((int64_t)Set::len(fresh)),
			       "progress", spv_bool(Set::len(fresh) > 0),
			       "consecutive_no_progress", spv_int(this->consecutive_no_progress),
			       NULL));

	return Set::len(fresh) > 0;
}

/**
 * @brief Tells whether retrieval has stopped establishing anything.
 *
 * @return true once EVIDENCE_PROGRESS_NO_PROGRESS_LIMIT rounds in a row added nothing.
 */

bool ProgressTracker::exhausted() const
{
	return this->consecutive_no_progress >= EVIDENCE_PROGRESS_NO_PROGRESS_LIMIT;
}

/**
 * @brief Tells whether the loop should stop for exhaustion.
 *
 * Exactly the situation this policy exists for: a bound turn with no answer
 * yet, that used an evidence tool, and whose retrieval is exhausted.
 *
 * @param tracker  The turn's tracker.
 * @param bound    Whether a standard is bound; true by default.
 * @param answer   The answer so far; NULL reads as "".
 * @param calls    List of call dicts, each with a "tool" key; NULL reads as empty.
 * @return true when the loop should stop.
 */

bool evidence_progress_should_terminate(const ProgressTracker *tracker, bool bound,
					const char *answer, const sp_val *calls)
{
	const Strv *evidence = evidence_progress_evidence_tools();
	bool used = false;
	sp_val *call;

	if (!bound || !sp_empty(sp_strip(answer)))
		return false;

	SPV_LIST_FOREACH(calls, call) {
		if (evidence->contains(spv_str_or(spv_get(call, "tool"), ""))) {
			used = true;
			break;
		}
	}

	if (!used)
		return false;

	return tracker->exhausted();
}

/**
 * @brief Gives the names the question asks about, as the question wrote them.
 *
 * @param question  The question; NULL reads as "".
 * @return At most four names of more than one word, first seen first.
 */

static Strv *wanted(const char *question)
{
	Strv *found, *ordered = Strv::create();
	size_t i;

	question = sp_or(question, "");
	found = Re::findall_p("\\b([A-Z][a-z]+(?:\\s+[A-Z][a-z]+){0,3})\\s+(?:and|"
				"fields?|field)\\b", 0, question);
	found->extend(Re::findall_p("\\b([A-Z][a-z]+(?:\\s+[A-Z][a-z]+){1,3})\\b", 0,
					      question));

	for (i = 0; i < found->len; i++) {
		const char *name = found->items[i];

		if (!ordered->contains(name) && sp_split(name, NULL)->len > 1)
			ordered->push(name);
	}

	return Strv::slice(ordered, 0, 4);
}

/**
 * @brief Orders established facts by word, then by most significant bit, highest first.
 *
 * @param a    First fact dict (sp_val *).
 * @param b    Second fact dict.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison does.
 */

static int by_position(const void *a, const void *b, void *ctx)
{
	int64_t word_a = spv_as_int(spv_get(static_cast<const sp_val*>(a), "word_index"), 0);
	int64_t word_b = spv_as_int(spv_get(static_cast<const sp_val*>(b), "word_index"), 0);
	int64_t msb_a = -spv_as_int(spv_get(static_cast<const sp_val*>(a), "msb"), 0);
	int64_t msb_b = -spv_as_int(spv_get(static_cast<const sp_val*>(b), "msb"), 0);

	if (word_a != word_b)
		return word_a < word_b ? -1 : 1;

	if (msb_a != msb_b)
		return msb_a < msb_b ? -1 : 1;

	return 0;
}

/**
 * @brief Renders a grounded ending: what was read, what stayed open, and what follows.
 *
 * Deterministic, and built only from what the session actually retrieved. It
 * states no position, no range and no width that the evidence did not.
 *
 * @param question  The user's question; NULL reads as "".
 * @param ledger    The turn's evidence ledger.
 * @param tracker   The turn's tracker.
 * @param reason    EVIDENCE_PROGRESS_EXHAUSTED (the default, also for NULL) or
 *                  EVIDENCE_PROGRESS_BUDGET.
 * @param rounds    Rounds of retrieval made; 0 by default.
 * @param sources   Source ids read; NULL reads as none.
 * @return The text.
 */

char *evidence_progress_bounded_absence(const char *question, const EvidenceLedger *ledger,
					const ProgressTracker *tracker, const char *reason,
					int64_t rounds, const Strv *sources)
{
	Strv *lines = Strv::create();
	Strv *asked = wanted(question);
	Strv *citations = Strv::create();
	const char *outcome, *why;
	bool positional;
	size_t i;

	reason = sp_or(reason, EVIDENCE_PROGRESS_EXHAUSTED);

	if (asked->len) {
		lines->push(sp_cat("Requested: ", sp_join(", ", asked), ".", NULL));
		lines->push("");
	}

	if (spv_len(ledger->established)) {
		Vec *facts = Map::values(ledger->established->u.dict);

		lines->push("Established by the normative evidence retrieved:");
		facts->sort(by_position, NULL);

		for (i = 0; i < facts->len && i < 12; i++) {
			const sp_val *item = static_cast<const sp_val*>(facts->items[i]);
			sp_val *word = spv_get(item, "word_index");
			const char *where = spv_is_none(word) ?
						    "" :
						    sp_cat(" of word ", spv_to_str(word), NULL);

			lines->push(sp_fmt("- %s \xE2\x80\x94 bits %s..%s%s",
						   spv_to_str(spv_get(item, "label")),
						   spv_to_str(spv_get(item, "msb")),
						   spv_to_str(spv_get(item, "lsb")), where));
		}

		lines->push("");
	}

	if (spv_len(ledger->unresolved)) {
		Strv *labels = Strv::create();
		sp_val *label;
		const char *key;

		lines->push("Present in the evidence with no established position:");

		SPV_DICT_FOREACH(ledger->unresolved, key, label) {
			(void)key;
			labels->push(spv_to_str(label));
		}

		labels->sort();

		for (i = 0; i < labels->len; i++)
			lines->push(sp_cat("- ", labels->items[i], NULL));

		lines->push("");
	}

	/*
	 * The question decides the noun; the ledger decides whether "bit
	 * positions" was ever the subject. A question that never asked for any
	 * is not told the requested bit positions were not established.
	 */

	positional = asked->len || spv_len(ledger->established) || spv_len(ledger->unresolved);
	outcome = positional ? "does not establish the requested bit positions" :
			       "does not settle the question as asked";

	if (sp_streq(reason, EVIDENCE_PROGRESS_EXHAUSTED))
		why = sp_fmt("Navigation stopped because the last %lld rounds of retrieval "
			     "returned no evidence that had not already been read",
			     (long long)tracker->consecutive_no_progress);
	else
		why = sp_fmt("Navigation stopped after %lld rounds of retrieval", (long long)rounds);

	lines->push(sp_fmt("The retrieved normative evidence %s. %s; %zu distinct pieces "
				   "of evidence were read in total.",
				   outcome, why, Set::len(tracker->seen)));
	lines->push("");
	lines->push("No position, range or width is inferred here beyond what the "
			    "evidence states. Nothing above is a guess.");

	for (i = 0; sources && i < sources->len; i++) {
		if (sp_startswith(sources->items[i], "std-"))
			citations->push(sources->items[i]);
	}

	citations = Strv::slice(citations, 0, 8);

	if (citations->len) {
		lines->push("");
		lines->push(sp_cat("Sources read: ", sp_join(", ", citations), NULL));
	}

	return sp_join("\n", lines);
}
