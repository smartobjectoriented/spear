/* SPDX-License-Identifier: Apache-2.0 */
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

const struct sp_strv *evidence_progress_evidence_tools(void)
{
	static struct sp_strv *tools;

	if (!tools)
		tools = sp_strv_of("standard.search", "standard.fetch", "standard.get_structure",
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

static char *fact_key(const struct normative_fact *fact)
{
	return sp_fmt("fact:%s:%s:%s:%s:%s:%s:%s:%s:%s", fact->fact_class,
		      normative_fact_key(fact), opt_text(fact->offset), opt_text(fact->length),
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

static void add_matches(struct sp_set *found, const char *prefix, const char *pattern,
			const char *text)
{
	struct sp_strv *values = sp_re_findall_p(pattern, 0, text);
	size_t i;

	for (i = 0; values && i < values->len; i++)
		sp_set_add(found, sp_cat(prefix, values->items[i], NULL));
}

/**
 * @brief Gives the keys of a dict as a set.
 *
 * @param dict  The dict; NULL gives an empty set.
 * @return The keys.
 */

static struct sp_set *key_set(const sp_val *dict)
{
	return sp_set_from_strv(spv_keys(dict));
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

struct sp_set *evidence_progress_evidence_signature(const char *name, const char *text,
						    sp_val *payload,
						    struct evidence_ledger *ledger)
{
	struct sp_set *found = sp_set_new();
	const sp_val *unit, *citation;
	struct sp_vec *facts;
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
			sp_set_add(found, sp_cat("unit:", spv_to_str(spv_get(unit, "source_id")),
						 NULL));

		facts = evidence_fetch_unit_facts(payload);

		for (i = 0; i < facts->len; i++)
			sp_set_add(found, fact_key(static_cast<const struct normative_fact*>(facts->items[i])));
	}

	if (sp_streq(name, "standard.get_structure") && ledger) {
		struct sp_set *before = sp_set_union(key_set(ledger->established),
						     key_set(ledger->unresolved));
		struct sp_strv *fresh;

		if (!evidence_ledger_observe(ledger, payload))
			return NULL;

		fresh = sp_set_items(sp_set_difference(key_set(ledger->established), before));

		for (i = 0; i < fresh->len; i++)
			sp_set_add(found, sp_cat("established:", fresh->items[i], NULL));

		fresh = sp_set_items(sp_set_difference(key_set(ledger->unresolved), before));

		for (i = 0; i < fresh->len; i++)
			sp_set_add(found, sp_cat("unresolved:", fresh->items[i], NULL));
	}

	citation = spv_get(payload, "citation");
	values[0] = spv_get(payload, "source_id");
	values[1] = spv_get(citation, "source_id");

	for (i = 0; i < 2; i++) {
		if (spv_truthy(values[i]))
			sp_set_add(found, sp_cat("citation:", spv_to_str(values[i]), NULL));
	}

	return found;
}

/**
 * @brief Creates a tracker that has seen nothing.
 *
 * @return The tracker.
 */

struct progress_tracker *progress_tracker_new(void)
{
	struct progress_tracker *self = SP_NEW(struct progress_tracker);

	self->seen = sp_set_new();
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
 * @param self         The tracker.
 * @param round_index  Number of the round, recorded in `by_round`.
 * @param results      List of `[name, text, payload]` lists, one per tool result.
 * @param ledger       Evidence ledger, as for
 *                     evidence_progress_evidence_signature(); NULL for none.
 * @return Whether the round added evidence; true as well for a round that
 *         used no evidence tool, which is not counted.
 */

bool progress_tracker_observe_round(struct progress_tracker *self, int64_t round_index,
				    const sp_val *results, struct evidence_ledger *ledger)
{
	const struct sp_strv *evidence = evidence_progress_evidence_tools();
	struct sp_set *fresh = sp_set_new();
	struct sp_strv *tools = sp_strv_new();
	sp_val *result;

	SPV_LIST_FOREACH(results, result) {
		const char *name = spv_as_str(spv_at(result, 0));
		struct sp_set *signature;

		if (!name || !sp_strv_contains(evidence, name))
			continue;

		sp_strv_push(tools, name);
		signature = evidence_progress_evidence_signature(name, spv_as_str(spv_at(result, 1)),
								 spv_at(result, 2), ledger);

		if (!signature)
			return false;

		sp_set_update(fresh, sp_set_difference(signature, self->seen));
	}

	if (!tools->len)
		return true;

	self->evidence_rounds++;
	sp_set_update(self->seen, fresh);

	/*
	 * Any genuinely new evidence puts the counter back to zero, so the
	 * policy can never stop a session that is still finding normative
	 * material.
	 */

	if (sp_set_len(fresh))
		self->consecutive_no_progress = 0;
	else
		self->consecutive_no_progress++;

	spv_append(self->by_round,
		   spv_dict_of("round", spv_int(round_index),
			       "tools", spv_from_strv(tools),
			       "new_evidence", spv_from_strv(sp_set_sorted(fresh)),
			       "new_count", spv_int((int64_t)sp_set_len(fresh)),
			       "progress", spv_bool(sp_set_len(fresh) > 0),
			       "consecutive_no_progress", spv_int(self->consecutive_no_progress),
			       NULL));

	return sp_set_len(fresh) > 0;
}

/**
 * @brief Tells whether retrieval has stopped establishing anything.
 *
 * @param self  The tracker.
 * @return true once EVIDENCE_PROGRESS_NO_PROGRESS_LIMIT rounds in a row added nothing.
 */

bool progress_tracker_exhausted(const struct progress_tracker *self)
{
	return self->consecutive_no_progress >= EVIDENCE_PROGRESS_NO_PROGRESS_LIMIT;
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

bool evidence_progress_should_terminate(const struct progress_tracker *tracker, bool bound,
					const char *answer, const sp_val *calls)
{
	const struct sp_strv *evidence = evidence_progress_evidence_tools();
	bool used = false;
	sp_val *call;

	if (!bound || !sp_empty(sp_strip(answer)))
		return false;

	SPV_LIST_FOREACH(calls, call) {
		if (sp_strv_contains(evidence, spv_str_or(spv_get(call, "tool"), ""))) {
			used = true;
			break;
		}
	}

	if (!used)
		return false;

	return progress_tracker_exhausted(tracker);
}

/**
 * @brief Gives the names the question asks about, as the question wrote them.
 *
 * @param question  The question; NULL reads as "".
 * @return At most four names of more than one word, first seen first.
 */

static struct sp_strv *wanted(const char *question)
{
	struct sp_strv *found, *ordered = sp_strv_new();
	size_t i;

	question = sp_or(question, "");
	found = sp_re_findall_p("\\b([A-Z][a-z]+(?:\\s+[A-Z][a-z]+){0,3})\\s+(?:and|"
				"fields?|field)\\b", 0, question);
	sp_strv_extend(found, sp_re_findall_p("\\b([A-Z][a-z]+(?:\\s+[A-Z][a-z]+){1,3})\\b", 0,
					      question));

	for (i = 0; i < found->len; i++) {
		const char *name = found->items[i];

		if (!sp_strv_contains(ordered, name) && sp_split(name, NULL)->len > 1)
			sp_strv_push(ordered, name);
	}

	return sp_strv_slice(ordered, 0, 4);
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

char *evidence_progress_bounded_absence(const char *question, const struct evidence_ledger *ledger,
					const struct progress_tracker *tracker, const char *reason,
					int64_t rounds, const struct sp_strv *sources)
{
	struct sp_strv *lines = sp_strv_new();
	struct sp_strv *asked = wanted(question);
	struct sp_strv *citations = sp_strv_new();
	const char *outcome, *why;
	bool positional;
	size_t i;

	reason = sp_or(reason, EVIDENCE_PROGRESS_EXHAUSTED);

	if (asked->len) {
		sp_strv_push(lines, sp_cat("Requested: ", sp_join(", ", asked), ".", NULL));
		sp_strv_push(lines, "");
	}

	if (spv_len(ledger->established)) {
		struct sp_vec *facts = sp_map_values(ledger->established->u.dict);

		sp_strv_push(lines, "Established by the normative evidence retrieved:");
		sp_vec_sort(facts, by_position, NULL);

		for (i = 0; i < facts->len && i < 12; i++) {
			const sp_val *item = static_cast<const sp_val*>(facts->items[i]);
			sp_val *word = spv_get(item, "word_index");
			const char *where = spv_is_none(word) ?
						    "" :
						    sp_cat(" of word ", spv_to_str(word), NULL);

			sp_strv_push(lines, sp_fmt("- %s \xE2\x80\x94 bits %s..%s%s",
						   spv_to_str(spv_get(item, "label")),
						   spv_to_str(spv_get(item, "msb")),
						   spv_to_str(spv_get(item, "lsb")), where));
		}

		sp_strv_push(lines, "");
	}

	if (spv_len(ledger->unresolved)) {
		struct sp_strv *labels = sp_strv_new();
		sp_val *label;
		const char *key;

		sp_strv_push(lines, "Present in the evidence with no established position:");

		SPV_DICT_FOREACH(ledger->unresolved, key, label) {
			(void)key;
			sp_strv_push(labels, spv_to_str(label));
		}

		sp_strv_sort(labels);

		for (i = 0; i < labels->len; i++)
			sp_strv_push(lines, sp_cat("- ", labels->items[i], NULL));

		sp_strv_push(lines, "");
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

	sp_strv_push(lines, sp_fmt("The retrieved normative evidence %s. %s; %zu distinct pieces "
				   "of evidence were read in total.",
				   outcome, why, sp_set_len(tracker->seen)));
	sp_strv_push(lines, "");
	sp_strv_push(lines, "No position, range or width is inferred here beyond what the "
			    "evidence states. Nothing above is a guess.");

	for (i = 0; sources && i < sources->len; i++) {
		if (sp_startswith(sources->items[i], "std-"))
			sp_strv_push(citations, sources->items[i]);
	}

	citations = sp_strv_slice(citations, 0, 8);

	if (citations->len) {
		sp_strv_push(lines, "");
		sp_strv_push(lines, sp_cat("Sources read: ", sp_join(", ", citations), NULL));
	}

	return sp_join("\n", lines);
}
