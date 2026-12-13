/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Where a statement of what the standard requires is allowed to come from:
 * the sentence-level guard on claims that speak for the bound standard.
 */

#include <client/normative/normative_precedence.h>

#include <client/evidence/conformance_guard.h>
#include <common/sp_re.h>

/*
 * Speaking for the standard: stating what it requires, permits or forbids.
 * "states", "defines" and "says" are here because a claim introduced that way
 * is the same claim.
 */

#define STATES                                                                    \
	"(?:require(?:s|d)?|mandate[sd]?|oblige[sd]?|permit(?:s|ted)?|"           \
	"allow(?:s|ed)?|authorise[sd]?|authorize[sd]?|prohibit(?:s|ed)?|"         \
	"forbid(?:s|den)?|disallow(?:s|ed)?|state[sd]?|specif(?:y|ies|ied)|"      \
	"define[sd]?|dictate[sd]?|stipulate[sd]?|says?|"                          \
	"(?:shall|must|may|can)\\s+be)"

/* The standard as the subject of that verb, in its generic names. */

#define GENERIC_SUBJECT "(?:the|this)\\s+(?:bound\\s+)?(?:standard|specification|spec)"

/*
 * Between subject and verb. Bounded, so a subject in one clause of a sentence
 * does not capture a verb belonging to another.
 */

#define GAP "(?:\\s+[\\w.,§\\-()]+){0,4}?\\s+"

/* What makes the sentence a statement of absence rather than of requirement. */

#define NEGATED                                                          \
	"\\b(?:not|never|no|nothing|neither|nor|without|unless|"         \
	"isn't|aren't|doesn't|don't|does\\s+not|do\\s+not|"              \
	"silent|absent|unspecified|undefined|leaves?\\s+open)\\b"

#define INTERROGATIVE "\\?\\s*$"

/* A heading names what follows and an indirect question asks it. */

#define HEADING "^\\s*#{1,6}\\s"
#define INDIRECT "\\b(?:what|how|whether|where|which|when)\\s+$"

/*
 * How far back a citation still carries: far enough to reach the bullet that
 * stated the rule from the conclusion drawn two sentences later, not across a
 * section of an answer.
 */

#define CONTEXT_SENTENCES 3

static struct sp_strv *sentences_of(const char *text);

/**
 * @brief Builds the pattern for "the standard, as the thing making the statement".
 *
 * @param binding  Standard binding, for the standard's own names; may be NULL.
 * @return The compiled pattern; NULL with a pending error when a name cannot
 *         be compiled.
 */

static struct sp_re *subject(const sp_val *binding)
{
	const char *spelled = conformance_guard_standard_names(binding);
	const char *names;

	if (sp_err())
		return NULL;

	names = sp_empty(spelled) ? "" : sp_cat("|", spelled, NULL);

	return sp_re_compile(sp_cat("\\b(?:", GENERIC_SUBJECT, names, ")\\b", GAP, STATES, "\\b",
				    NULL),
			     SP_RE_I);
}

/**
 * @brief Tells whether a clause of the standard speaks in a sentence.
 *
 * "Rule 8.4.1.1-2 requires exactly one bit" states what the standard requires
 * just as much as "the standard requires...", and it is the form a repeated
 * comment usually takes, because comments cite.
 *
 * @param sentence  Sentence to read.
 * @return true when it names a clause and uses a stating verb.
 */

static bool clause_voiced(const char *sentence)
{
	return sp_set_len(conformance_guard_clauses_in(sentence)) > 0 &&
	       sp_re_search_p(STATES, SP_RE_I, sentence) != NULL;
}

/**
 * @brief Tells whether a sentence says what the standard requires.
 *
 * The one test for it, shared by every reader of the question. A question, a
 * heading, an indirect question and a statement of absence state nothing.
 * Otherwise the sentence speaks for the standard when the standard, under a
 * generic name or one of the binding's names, is the subject of a stating
 * verb, or when a clause number and a stating verb occur together.
 *
 * @param sentence  One sentence of an answer.
 * @param binding   Standard binding as a dict, for the standard's own names;
 *                  may be NULL.
 * @return true when the sentence states a requirement of the standard.
 */

bool normative_precedence_states_a_requirement(const char *sentence, const sp_val *binding)
{
	struct sp_match *spoken;
	struct sp_re *pattern;

	if (sp_re_search_p(INTERROGATIVE, 0, sentence) ||
	    sp_re_search_p(NEGATED, SP_RE_I, sentence) || sp_re_match_p(HEADING, 0, sentence))
		return false;

	pattern = subject(binding);

	if (!pattern)
		return false;

	spoken = sp_re_search(pattern, sentence);

	if (spoken) {
		const char *text = sp_or(sentence, "");
		const char *before = sp_strndup(text, (size_t)sp_match_start(spoken, 0));

		if (sp_re_search_p(INDIRECT, SP_RE_I, before) &&
		    !strchr(text + sp_match_end(spoken, 0), ':'))
			spoken = NULL;
	}

	return spoken || clause_voiced(sentence);
}

/**
 * @brief Gives what a sentence says the standard requires, defines or permits.
 *
 * "fooHandler shall set one bit, as Rule 4-1 requires" applies the rule to
 * fooHandler; "Rule 4-1 requires fooHandler to set one bit" says the rule
 * names it. Only the words after the statement are credited to the document.
 *
 * @param sentence  One sentence of an answer.
 * @param binding   Standard binding as a dict; may be NULL.
 * @return The words after the statement, or "" when the sentence states nothing.
 */

const char *normative_precedence_stated_content(const char *sentence, const sp_val *binding)
{
	struct sp_match *spoken;
	struct sp_re *pattern;

	if (!normative_precedence_states_a_requirement(sentence, binding))
		return "";

	pattern = subject(binding);

	if (!pattern)
		return "";

	spoken = sp_re_search(pattern, sentence);

	if (!spoken)
		spoken = sp_re_search_p("\\b" STATES "\\b", SP_RE_I, sentence);

	return spoken ? sp_strdup(sp_or(sentence, "") + sp_match_end(spoken, 0)) : "";
}

/**
 * @brief Splits an answer the way the guards read it.
 *
 * @param text  Answer; NULL reads as empty.
 * @return The non-blank parts between sentence ends and line breaks, in order.
 */

struct sp_strv *normative_precedence_sentences(const char *text)
{
	return sentences_of(text);
}

/**
 * @brief Lists every statement of what the standard requires that nothing backs.
 *
 * Grounded means a clause the ledger covers, cited in the sentence or in one
 * of the three sentences before it: a conclusion drawn from the rule quoted
 * two lines above carries its citation without repeating it.
 *
 * @param answer   Answer to read; NULL reads as empty.
 * @param ledger   Clauses the normative tools returned this turn.
 * @param binding  Standard binding as a dict; may be NULL.
 * @return List of dicts {"kind": NORMATIVE_PRECEDENCE_UNGROUNDED_REQUIREMENT,
 *         "sentence": str, "clauses": sorted list of the clause numbers the
 *         sentence itself names}, in answer order.
 */

sp_val *normative_precedence_findings(const char *answer, const struct clause_ledger *ledger,
				      const sp_val *binding)
{
	struct sp_strv *sentences = sentences_of(answer);
	sp_val *found = spv_list();

	for (size_t index = 0; index < sentences->len; index++) {
		const char *sentence = sentences->items[index];
		struct sp_set *cited = sp_set_new();
		struct sp_strv *sections;
		bool grounded = false;
		size_t first;

		if (!normative_precedence_states_a_requirement(sentence, binding)) {
			if (sp_err())
				return NULL;

			continue;
		}

		/*
		 * The sentence and what it follows: a conclusion drawn from the
		 * clause quoted two lines above is grounded in it.
		 */

		first = index > CONTEXT_SENTENCES ? index - CONTEXT_SENTENCES : 0;

		for (size_t near = first; near <= index; near++)
			sp_set_update(cited, conformance_guard_clauses_in(sentences->items[near]));

		sections = sp_set_items(cited);

		for (size_t i = 0; i < sections->len && !grounded; i++)
			grounded = clause_ledger_covers(ledger, sections->items[i]);

		if (grounded)
			continue;

		sections = sp_set_sorted(conformance_guard_clauses_in(sentence));
		spv_append(found, spv_dict_of(
			"kind", spv_str(NORMATIVE_PRECEDENCE_UNGROUNDED_REQUIREMENT),
			"sentence", spv_str(sentence), "clauses", spv_from_strv(sections), NULL));
	}

	return found;
}

/**
 * @brief Splits a text into the parts the guards read as sentences.
 *
 * @param text  Text; NULL reads as empty.
 * @return The non-blank parts, in order.
 */

static struct sp_strv *sentences_of(const char *text)
{
	struct sp_strv *parts = sp_re_split_p("(?<=[.!?])\\s+|\\n+", 0, sp_or(text, ""), 0);
	struct sp_strv *kept = sp_strv_new();

	for (size_t i = 0; parts && i < parts->len; i++) {
		if (!sp_empty(sp_strip(parts->items[i])))
			sp_strv_push(kept, parts->items[i]);
	}

	return kept;
}

/**
 * @brief Names the bound standards, the active one first, for a reader.
 *
 * @param standard_id  Active standard; may be NULL or "".
 * @param revision     Its revision; may be NULL or "".
 * @param binding      Standard binding, for its companions; may be NULL.
 * @return The names joined by " or ", or "the bound standard" without any.
 */

static const char *names_of(const char *standard_id, const char *revision, const sp_val *binding)
{
	static const char *const keys[] = { "standard_id", "revision" };
	struct sp_strv *names = sp_strv_new();
	struct sp_strv *active = sp_strv_new();
	const char *joined;
	sp_val *item;

	if (!sp_empty(standard_id))
		sp_strv_push(active, standard_id);

	if (!sp_empty(revision))
		sp_strv_push(active, revision);

	if (active->len)
		sp_strv_push(names, sp_join(" ", active));

	if (spv_is_dict(binding)) {
		const sp_val *companions = spv_get(binding, "companions");

		SPV_LIST_FOREACH(companions, item) {
			struct sp_strv *parts = sp_strv_new();
			const char *name;

			if (!spv_is_dict(item))
				continue;

			for (size_t i = 0; i < SP_ARRAY_LEN(keys); i++) {
				const sp_val *value = spv_get(item, keys[i]);

				sp_strv_push(parts, spv_truthy(value) ? spv_to_str(value) : "");
			}

			name = sp_strip(sp_join(" ", parts));

			if (!sp_empty(name))
				sp_strv_push(names, name);
		}
	}

	joined = sp_join(" or ", names);

	return sp_empty(joined) ? "the bound standard" : joined;
}

/**
 * @brief Orders two section numbers by their numeric parts.
 *
 * @param a    First section (const char *).
 * @param b    Second section (const char *).
 * @param ctx  Unused.
 * @return Negative, zero or positive; a section that is a prefix of the other
 *         comes first.
 */

static int section_cmp(const void *a, const void *b, void *ctx)
{
	struct sp_strv *left = sp_split(static_cast<const char*>(a), ".");
	struct sp_strv *right = sp_split(static_cast<const char*>(b), ".");

	for (size_t i = 0; i < left->len && i < right->len; i++) {
		int64_t x = 0, y = 0;

		sp_parse_int(left->items[i], &x);
		sp_parse_int(right->items[i], &y);

		if (x != y)
			return x < y ? -1 : 1;
	}

	return (left->len > right->len) - (left->len < right->len);
}

/**
 * @brief Writes what is put in place of a requirement nothing retrieved supports.
 *
 * @param ledger       Clauses read this turn.
 * @param standard_id  Active standard.
 * @param revision     Its revision.
 * @param binding      Standard binding; may be NULL.
 * @return The note; NULL with a pending error when a section is not numeric.
 * @exception ValueError when a section of the ledger has a part that is not a number.
 */

static char *replacement(const struct clause_ledger *ledger, const char *standard_id,
			 const char *revision, const sp_val *binding)
{
	const char *name = names_of(standard_id, revision, binding);
	struct sp_strv *sections = sp_set_items(ledger->sections);
	struct sp_vec *read = sp_vec_new();
	struct sp_strv *listed = sp_strv_new();
	char *text;

	for (size_t i = 0; i < sections->len; i++) {
		struct sp_strv *parts = sp_split(sections->items[i], ".");

		for (size_t j = 0; j < parts->len; j++) {
			sp_to_int(parts->items[j]);

			if (sp_err())
				return NULL;
		}

		sp_vec_push(read, (void *)sections->items[i]);
	}

	sp_vec_sort(read, section_cmp, NULL);

	if (!read->len)
		return sp_fmt("No requirement of %s is stated here: no clause of it was "
			      "read this turn, and nothing else establishes what it requires.",
			      name);

	for (size_t i = 0; i < read->len && i < 12; i++)
		sp_strv_push(listed, sp_cat("§", SP_VEC_AT(const char, read, i), NULL));

	text = sp_join(", ", listed);

	if (read->len > 12)
		text = sp_fmt("%s and %zu more", text, read->len - 12);

	return sp_fmt("No requirement of %s is stated here: the clauses read "
		      "this turn are %s, and none of them was cited for it. "
		      "Only the document establishes what it requires -- code, "
		      "comments and notes describe the implementation.",
		      name, text);
}

/**
 * @brief Replaces each unbacked requirement of an answer by the record, once.
 *
 * The first unbacked sentence found in the text becomes a note naming the
 * bound standards and the clauses read this turn; the others are removed.
 * Trailing blanks and runs of empty lines left behind are collapsed.
 *
 * @param answer       Answer; NULL reads as empty.
 * @param ledger       Clauses the normative tools returned this turn.
 * @param standard_id  Active standard, for the note; NULL reads as "".
 * @param revision     Its revision; NULL reads as "".
 * @param binding      Standard binding as a dict, for its names and its
 *                     companions; may be NULL.
 * @param replaced     Receives the sentences taken out, in order; an empty
 *                     vector when there was nothing to replace.
 * @return The cleaned text, or the answer unchanged when nothing was unbacked.
 */

char *normative_precedence_sanitize(const char *answer, const struct clause_ledger *ledger,
				    const char *standard_id, const char *revision,
				    const sp_val *binding, struct sp_strv **replaced)
{
	char *text = sp_strdup(sp_or(answer, ""));
	struct sp_strv *taken = sp_strv_new();
	sp_val *problems = normative_precedence_findings(text, ledger, binding);
	bool placed = false;
	const char *note;
	sp_val *problem;

	if (replaced)
		*replaced = taken;

	if (!problems)
		return NULL;

	if (!spv_len(problems))
		return text;

	note = replacement(ledger, sp_or(standard_id, ""), sp_or(revision, ""), binding);

	if (!note)
		return NULL;

	SPV_LIST_FOREACH(problems, problem) {
		const char *sentence = spv_get_str(problem, "sentence");

		if (!sp_contains(text, sentence))
			continue;

		text = sp_replace_n(text, sentence, placed ? "" : note, 1);
		placed = true;
		sp_strv_push(taken, sentence);
	}

	text = sp_re_sub_p("[ \\t]+\\n", 0, "\n", text, 0);
	text = sp_re_sub_p("\\n{3,}", 0, "\n\n", text, 0);

	return sp_strip(text);
}

/**
 * @brief Returns the answer, or the same answer without its unbacked requirements.
 *
 * @param answer       Answer; returned as given, NULL included, when nothing
 *                     is unbacked.
 * @param ledger       Clauses the normative tools returned this turn.
 * @param standard_id  Active standard; NULL reads as "".
 * @param revision     Its revision; NULL reads as "".
 * @param binding      Standard binding as a dict; may be NULL.
 * @return The decision; problems and replaced are empty when it did not fire.
 */

struct normative_precedence_guard_result *
normative_precedence_guard(const char *answer, const struct clause_ledger *ledger,
			   const char *standard_id, const char *revision,
			   const sp_val *binding)
{
	struct normative_precedence_guard_result *result;
	sp_val *problems = normative_precedence_findings(answer, ledger, binding);

	if (!problems)
		return NULL;

	result = SP_NEW(struct normative_precedence_guard_result);
	result->answer = answer;
	result->problems = problems;
	result->replaced = sp_strv_new();

	if (!spv_len(problems))
		return result;

	result->answer = normative_precedence_sanitize(answer, ledger, standard_id, revision,
						       binding, &result->replaced);

	if (!result->answer)
		return NULL;

	result->fired = true;

	return result;
}
