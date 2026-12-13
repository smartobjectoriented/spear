/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a bound answer may say about compliance, checked against what it read.
 *
 * An affirmative verdict survives only when it names a clause, that clause
 * was retrieved this turn, and its subject is not the standard or the
 * implementation as a whole. An unscoped verdict is replaced by a statement
 * built from the turn's own ledger of what was read.
 */

#include <client/evidence/conformance_guard.h>

#include <stdlib.h>

#include <common/sp_re.h>

#include <client/normative/provision_identity.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_scope.h>

/*
 * A clause identifier as the standards write them: "Rule 8.4.1.1-2", "§8.4",
 * "Section 8.3.1.5", "Table 8.4.1-1". The section part alone is what the
 * ledger keys on, so a verdict citing Rule 8.4.1.1-2 is backed by a
 * retrieval of §8.4.1.1.
 */

#define CLAUSE                                                                            \
	"(?:\\b(?:rule|observation|recommendation|permission|definition|table|"          \
	"figure|section|sect\\.?|clause)\\s*|§\\s*)"                                      \
	"(\\d+(?:\\.\\d+)+)(?:-\\d+)?"

/*
 * An affirmative verdict. Negations are looked for separately and exempt the
 * sentence: "is not compliant" is a different claim with a different cost.
 */

#define ACT "(?:follows?|implements?|handles?|echo(?:es|ing)?|sets?|encodes?|manages?|matches)"

/*
 * The adverb after the verb is as common as before it, and the gap between
 * them is [\w.\-]+ because a standard's name carries dots. "is satisfied"
 * and "is met" are how a rule is reported as done.
 */

#define VERDICT                                                                           \
	"\\b(?:compliant|compliance|conformant|conforms?|conformance|"                    \
	"(?:correctly|properly)\\s+" ACT                                                  \
	"|" ACT "\\s+(?:[\\w.\\-]+\\s+){0,5}?(?:correctly|properly)"                      \
	"|adheres?\\s+to|in\\s+accordance\\s+with|satisf(?:ies|ied)|"                     \
	"(?:is|are|was|were)\\s+met|meets\\s+the|"                                        \
	"follows\\s+the\\s+(?:standard|spec(?:ification)?)|"                              \
	"no\\s+(?:adaptations?|changes?|modifications?|fixes?)\\s+"                       \
	"(?:are|is|were)?\\s*needed|"                                                     \
	"fully\\s+(?:compliant|conformant|implements?))\\b"

/*
 * What turns a verdict into its opposite. A bare "no" is not here: "No
 * adaptations are needed -- the current implementation is compliant" is a
 * clearance.
 */

#define NEGATED                                                                           \
	"\\b(?:not|never|isn't|aren't|doesn't|does\\s+not|is\\s+not|are\\s+not|"          \
	"non-?compliant|non-?conformant|fails?\\s+to|violates?|breaks?|"                  \
	"partially|incomplete)\\b"

/*
 * Subjects that quantify over everything. A sentence with one of these and a
 * verdict is unscoped even if a clause appears somewhere else in it. Any
 * adjective before the noun, not a list of them.
 */

#define GLOBAL_SUBJECT                                                                    \
	"\\b(?:(?:the|this|our|its)\\s+(?:\\w+\\s+){0,2}?"                                \
	"(?:implementation|code(?:base)?|converter|controllee|design|system)|"            \
	"the\\s+(?:standard|spec(?:ification)?)(?:'s)?\\s+"                               \
	"(?:as\\s+a\\s+whole|requirements?|in\\s+(?:full|general))|"                      \
	"(?:all|every)\\s+(?:of\\s+)?(?:the\\s+)?(?:rules?|requirements?|clauses?))\\b"

/* Naming the bound standard as the thing complied with, without a clause narrowing it. */

#define CLAIMS "(?:with|to|of|follows?|per|against)"

/*
 * A clause identifier sitting immediately before the standard's name, which
 * is what makes the name attributive rather than the thing being claimed.
 */

#define ATTRIBUTIVE                                                                       \
	"(?:\\b(?:rule|observation|recommendation|permission|definition|table|"          \
	"figure|section|sect\\.?|clause)\\s*|§\\s*)\\d+(?:\\.\\d+)+(?:-\\d+)?"            \
	"[\\s,]*(?:of|in|from|per)?\\s*$"

static struct sp_strv *identity_terms(const sp_val *binding);

static int longest_first(const void *a, const void *b, void *ctx);

static char *loose(const char *term);

/**
 * @brief Builds the pattern of a sentence naming the bound standard itself, whole.
 *
 * "compliant with <standard>", "follows the <standard> specification": the
 * names come from the binding, never from a list.
 *
 * @param binding  The binding: a dict carrying "standard_id", "revision" and
 *                 optionally "companions", or an opaque pointer to the
 *                 operator plane's binding object; NULL for none.
 * @return The compiled pattern; with no binding, or one that yields no name,
 *         a pattern that matches nothing. NULL with a pending error on failure.
 */

struct sp_re *conformance_guard_bare_standard(const sp_val *binding)
{
	const char *spelled = conformance_guard_standard_names(binding);

	if (sp_empty(spelled))
		return sp_re_compile("(?!x)x", 0);

	return sp_re_compile(sp_cat("\\b", CLAIMS, "\\s+(?:the\\s+)?(?:", spelled, ")",
				    "(?:\\s+(?:standard|spec(?:ification)?))?\\b", NULL),
			     SP_RE_I);
}

/**
 * @brief Gives the names this standard goes by, as one alternation, longest first.
 *
 * Each name is spelled loosely, so the writer's punctuation does not decide
 * the match. Shared by the guards that ask whether a sentence claims
 * conformance to the standard and whether a sentence speaks for it, so both
 * recognise the same subject.
 *
 * @param binding  The binding, as for conformance_guard_bare_standard().
 * @return The alternation, as pattern source; "" without a usable name.
 */

const char *conformance_guard_standard_names(const sp_val *binding)
{
	struct sp_strv *terms = identity_terms(binding);
	struct sp_vec *ordered = sp_vec_new();
	struct sp_strv *spelled = sp_strv_new();
	size_t i;

	if (!terms->len)
		return "";

	for (i = 0; i < terms->len; i++)
		sp_vec_push(ordered, (void *)terms->items[i]);

	sp_vec_sort(ordered, longest_first, NULL);

	for (i = 0; i < ordered->len; i++)
		sp_strv_push(spelled, loose(static_cast<const char*>(ordered->items[i])));

	return sp_join("|", spelled);
}

/**
 * @brief Orders two identity terms longest first.
 *
 * @param a    One term, a const char *
 * @param b    The other.
 * @param ctx  Unused.
 * @return Negative when a is longer, in code points.
 */

static int longest_first(const void *a, const void *b, void *ctx)
{
	size_t la = sp_cplen((const char *)a);
	size_t lb = sp_cplen((const char *)b);

	return la > lb ? -1 : la < lb ? 1 : 0;
}

/**
 * @brief Spells one identity term so that it matches however the writer punctuated it.
 *
 * @param term  The term.
 * @return Pattern source: its escaped parts joined by optional separators.
 */

static char *loose(const char *term)
{
	struct sp_strv *parts = sp_re_split_p("[\\s\\-/.]+", 0, term, 0);
	struct sp_strv *escaped = sp_strv_new();
	size_t i;

	for (i = 0; i < parts->len; i++) {
		if (*parts->items[i])
			sp_strv_push(escaped, sp_re_escape(parts->items[i]));
	}

	return sp_join("[\\s\\-/.]*", escaped);
}

/**
 * @brief Gives the names this standard goes by, from the binding and nowhere else.
 *
 * A binding travels as a dict through the runtime and as a binding object
 * inside the operator plane; both shapes are accepted here rather than at
 * every call site. Companions bound beside the active standard travel inside
 * its dict, and a sentence naming any of them speaks for a bound standard.
 *
 * @param binding  A dict, an SPV_PTR to a struct standard_binding, or NULL.
 * @return The terms longer than three characters, each once, in the order found.
 */

static struct sp_strv *identity_terms(const sp_val *binding)
{
	struct sp_strv *terms = sp_strv_new();
	sp_val *subjects;
	sp_val *item;

	if (!spv_truthy(binding))
		return terms;

	subjects = spv_list_of(1, (sp_val *)binding);

	if (spv_is_dict(binding)) {
		sp_val *companion;

		SPV_LIST_FOREACH(spv_get(binding, "companions"), companion) {
			if (spv_is_dict(companion))
				spv_append(subjects, companion);
		}
	}

	SPV_LIST_FOREACH(subjects, item) {
		const char *standard_id = "", *revision = "";
		struct sp_strv *found;
		size_t i;

		if (spv_is_dict(item)) {
			sp_val *id = spv_get(item, "standard_id");
			sp_val *rev = spv_get(item, "revision");

			standard_id = spv_truthy(id) ? spv_to_str(id) : "";
			revision = spv_truthy(rev) ? spv_to_str(rev) : "";
		} else if (spv_as_ptr(item)) {
			const struct standard_binding *bound = static_cast<const struct standard_binding*>(spv_as_ptr(item));

			standard_id = bound->standard_id;
			revision = bound->revision;
		}

		found = sp_set_items(standard_scope_identity_terms(standard_id, revision));

		for (i = 0; i < found->len; i++) {
			if (sp_cplen(found->items[i]) > 3 && !sp_strv_contains(terms, found->items[i]))
				sp_strv_push(terms, found->items[i]);
		}
	}

	return terms;
}

/**
 * @brief Tells whether the bound standard is what a sentence claims conformance to.
 *
 * "conforms to <standard>, see Rule 8.4.1.1-2" claims the whole document.
 * "Rule 8.4.1.1-2 of <standard> is satisfied" claims the rule, and names the
 * standard only to say which rule it is. The difference is positional: in
 * the second, a clause identifier ends immediately before the name.
 *
 * @param sentence  Sentence to read; NULL reads as "".
 * @param pattern   Pattern from conformance_guard_bare_standard().
 * @return true when one match of the pattern is not preceded by a clause identifier.
 */

bool conformance_guard_names_standard_as_object(const char *sentence,
						const struct sp_re *pattern)
{
	struct sp_vec *found;
	size_t i;

	sentence = sentence ? sentence : "";
	found = sp_re_finditer(pattern, sentence);

	for (i = 0; found && i < found->len; i++) {
		ssize_t start = sp_match_start(static_cast<const struct sp_match*>(found->items[i]), 0);

		if (!sp_re_search_p(ATTRIBUTIVE, SP_RE_I, sp_strndup(sentence, (size_t)start)))
			return true;
	}

	return false;
}

/**
 * @brief Splits a text into its non-blank sentences.
 *
 * @param text  Text to split; NULL reads as "".
 * @return The parts between sentence ends and line breaks, blank ones dropped.
 */

static struct sp_strv *sentences(const char *text)
{
	struct sp_strv *parts = sp_re_split_p("(?<=[.!?])\\s+|\\n+", 0, text ? text : "", 0);
	struct sp_strv *kept = sp_strv_new();
	size_t i;

	for (i = 0; i < parts->len; i++) {
		if (!sp_empty(sp_strip(parts->items[i])))
			sp_strv_push(kept, parts->items[i]);
	}

	return kept;
}

/**
 * @brief Collects the section numbers named in a text, as the standard numbers them.
 *
 * "Rule 8.4.1.1-2", "§8.4", "Section 8.3.1.5", "Table 8.4.1-1": the section
 * part alone is kept, without the rule suffix.
 *
 * @param text  Text to read; NULL reads as "".
 * @return The set of sections.
 */

struct sp_set *conformance_guard_clauses_in(const char *text)
{
	struct sp_set *found = sp_set_new();
	struct sp_vec *matches = sp_re_finditer_p(CLAUSE, SP_RE_I, text ? text : "");
	size_t i;

	for (i = 0; matches && i < matches->len; i++)
		sp_set_add(found, sp_match_group(static_cast<const struct sp_match*>(matches->items[i]), 1));

	return found;
}

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

struct clause_ledger *clause_ledger_new(void)
{
	struct clause_ledger *self = SP_NEW(struct clause_ledger);

	self->sections = sp_set_new();
	self->provisions = provision_ledger_new();

	return self;
}

/**
 * @brief Collects the sections a payload names in its own metadata, at any depth.
 *
 * A "section" that is a dotted number counts as it is; "text", "snippet",
 * "rendered" and "heading_path" are searched for clause identifiers.
 *
 * @param self  Ledger to extend.
 * @param node  A dict, a list, or anything else (ignored).
 */

static void walk(struct clause_ledger *self, const sp_val *node)
{
	static const char *const keys[] = { "text", "snippet", "rendered", "heading_path" };
	const char *key;
	sp_val *value;
	size_t i;

	if (spv_is_dict(node)) {
		sp_val *section = spv_get(node, "section");

		if (spv_is_str(section) &&
		    sp_re_fullmatch_p("\\d+(?:\\.\\d+)*", 0, sp_strip(spv_as_str(section))))
			sp_set_add(self->sections, sp_strip(spv_as_str(section)));

		for (i = 0; i < SP_ARRAY_LEN(keys); i++) {
			sp_val *found = spv_get(node, keys[i]);
			sp_val *item;

			if (spv_is_str(found)) {
				sp_set_update(self->sections,
					      conformance_guard_clauses_in(spv_as_str(found)));
			} else if (spv_is_list(found)) {
				SPV_LIST_FOREACH(found, item) {
					if (spv_is_str(item))
						sp_set_update(self->sections,
							      conformance_guard_clauses_in(
								      spv_as_str(item)));
				}
			}
		}

		SPV_DICT_FOREACH(node, key, value) {
			(void)key;

			if (spv_is_dict(value) || spv_is_list(value))
				walk(self, value);
		}
	} else if (spv_is_list(node)) {
		SPV_LIST_FOREACH(node, value)
			walk(self, value);
	}
}

/**
 * @brief Reads one tool result.
 *
 * Sections come from the payload's own metadata first -- the retrieval names
 * its section -- and from clause identifiers in the text second. Nothing is
 * derived, and the payload is not modified.
 *
 * @param self     Ledger to extend.
 * @param payload  Parsed result; anything but a dict contributes nothing.
 * @param text     The result as the model was shown it; NULL or "" for none.
 * @return `self`; NULL with a pending error on failure.
 */

struct clause_ledger *clause_ledger_observe(struct clause_ledger *self, const sp_val *payload,
					    const char *text)
{
	if (spv_is_dict(payload))
		walk(self, payload);

	if (!sp_empty(text))
		sp_set_update(self->sections, conformance_guard_clauses_in(text));

	if (spv_is_dict(payload) && !provision_ledger_observe(self->provisions, payload))
		return NULL;

	return self;
}

/**
 * @brief Tells whether this very provision was retrieved.
 *
 * Provision-level grounding. clause_ledger_covers() is section-level and
 * must never stand in for this: a section holds many provisions.
 *
 * @param self  Ledger to ask.
 * @param key   Printed citation key of the provision.
 * @return true when the label was retrieved and names one declaration.
 */

bool clause_ledger_covers_provision(const struct clause_ledger *self, struct provision_key *key)
{
	return provision_ledger_has(self->provisions, &key->base);
}

/**
 * @brief Lists every provision kind retrieved under one section and ordinal.
 *
 * @param self     Ledger to ask.
 * @param section  Section number.
 * @param ordinal  Ordinal within the section, an int; NULL for none.
 * @return The kinds, sorted.
 */

struct sp_strv *clause_ledger_kinds_sharing(const struct clause_ledger *self,
					    const char *section, const sp_val *ordinal)
{
	return provision_ledger_kinds_for(self->provisions, section, ordinal);
}

/**
 * @brief Tells whether a retrieval backs a verdict on this section.
 *
 * A retrieval of §8.4.1 covers a verdict on Rule 8.4.1-2, and one of
 * §8.4.1.1 covers a verdict on §8.4.1; a retrieval of the parent §8.4 alone
 * does not cover a child clause, because the child's text was never in front
 * of the model.
 *
 * @param self     Ledger to ask.
 * @param section  Section number.
 * @return true when the section, or one below it, was read.
 */

bool clause_ledger_covers(const struct clause_ledger *self, const char *section)
{
	struct sp_strv *known = sp_set_items(self->sections);
	char *below = sp_cat(section, ".", NULL);
	size_t i;

	for (i = 0; i < known->len; i++) {
		if (sp_streq(known->items[i], section) || sp_startswith(known->items[i], below))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether any section was read.
 *
 * @param self  Ledger to ask.
 * @return true when the ledger holds a section.
 */

bool clause_ledger_knows_anything(const struct clause_ledger *self)
{
	return sp_set_len(self->sections) > 0;
}

/**
 * @brief Builds one finding.
 *
 * @param kind      CONFORMANCE_GUARD_UNSCOPED_VERDICT or CONFORMANCE_GUARD_UNREAD_CLAUSE.
 * @param sentence  The sentence concerned.
 * @param clauses   The sections concerned, already sorted.
 * @return The dict.
 */

static sp_val *finding(const char *kind, const char *sentence, const struct sp_strv *clauses)
{
	return spv_dict_of("kind", spv_str(kind), "sentence", spv_str(sentence), "clauses",
			   spv_from_strv(clauses), NULL);
}

/**
 * @brief Finds every affirmative verdict the turn is not entitled to.
 *
 * @param answer   Answer to read; NULL reads as "".
 * @param ledger   Clauses read this turn.
 * @param binding  The binding, as for conformance_guard_bare_standard().
 * @return A list of dicts, in sentence order: "kind"
 *         (CONFORMANCE_GUARD_UNSCOPED_VERDICT or CONFORMANCE_GUARD_UNREAD_CLAUSE),
 *         "sentence" and "clauses", the sorted sections concerned. NULL with
 *         a pending error on failure.
 */

sp_val *conformance_guard_findings(const char *answer, const struct clause_ledger *ledger,
				   const sp_val *binding)
{
	sp_val *found = spv_list();
	struct sp_re *named_standard = conformance_guard_bare_standard(binding);
	struct sp_strv *parts = sentences(answer);
	size_t i, j;

	if (!named_standard)
		return NULL;

	for (i = 0; i < parts->len; i++) {
		const char *sentence = parts->items[i];
		struct sp_set *named;
		struct sp_strv *sections, *unread;

		if (!sp_re_search_p(VERDICT, SP_RE_I, sentence) ||
		    sp_re_search_p(NEGATED, SP_RE_I, sentence))
			continue;

		named = conformance_guard_clauses_in(sentence);
		sections = sp_set_sorted(named);

		if (sp_re_search_p(GLOBAL_SUBJECT, SP_RE_I, sentence) ||
		    conformance_guard_names_standard_as_object(sentence, named_standard)) {
			spv_append(found, finding(CONFORMANCE_GUARD_UNSCOPED_VERDICT, sentence,
						  sections));
			continue;
		}

		if (!sp_set_len(named)) {
			spv_append(found, finding(CONFORMANCE_GUARD_UNSCOPED_VERDICT, sentence,
						  sp_strv_new()));
			continue;
		}

		unread = sp_strv_new();

		for (j = 0; j < sections->len; j++) {
			if (!clause_ledger_covers(ledger, sections->items[j]))
				sp_strv_push(unread, sections->items[j]);
		}

		if (unread->len)
			spv_append(found, finding(CONFORMANCE_GUARD_UNREAD_CLAUSE, sentence, unread));
	}

	return found;
}

/**
 * @brief Orders two dotted section numbers part by part, as numbers.
 *
 * @param a    One section, a const char *
 * @param b    The other.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison of the lists of parts.
 */

static int section_order(const void *a, const void *b, void *ctx)
{
	struct sp_strv *left = sp_split((const char *)a, ".");
	struct sp_strv *right = sp_split((const char *)b, ".");
	size_t i;

	for (i = 0; i < left->len && i < right->len; i++) {
		long long l = strtoll(left->items[i], NULL, 10);
		long long r = strtoll(right->items[i], NULL, 10);

		if (l != r)
			return l < r ? -1 : 1;
	}

	return left->len < right->len ? -1 : left->len > right->len ? 1 : 0;
}

/**
 * @brief Writes the record of what was read that replaces an unentitled verdict.
 *
 * @param ledger       Clauses read this turn.
 * @param standard_id  Name of the bound standard; NULL or "" when unknown.
 * @param revision     Its revision; NULL or "" when unknown.
 * @return The statement.
 */

static char *replacement(const struct clause_ledger *ledger, const char *standard_id,
			 const char *revision)
{
	struct sp_strv *parts = sp_strv_new();
	struct sp_vec *read = sp_vec_new();
	struct sp_strv *shown = sp_strv_new();
	struct sp_strv *sections = sp_set_items(ledger->sections);
	const char *name;
	char *listed;
	size_t i;

	if (!sp_empty(standard_id))
		sp_strv_push(parts, standard_id);

	if (!sp_empty(revision))
		sp_strv_push(parts, revision);

	name = parts->len ? sp_join(" ", parts) : "the bound standard";

	for (i = 0; i < sections->len; i++)
		sp_vec_push(read, (void *)sections->items[i]);

	sp_vec_sort(read, section_order, NULL);

	if (read->len) {
		for (i = 0; i < read->len && i < 12; i++)
			sp_strv_push(shown, sp_cat("§", read->items[i], NULL));

		listed = sp_join(", ", shown);

		if (read->len > 12)
			listed = sp_fmt("%s and %zu more", listed, read->len - 12);

		return sp_fmt("No compliance verdict is issued. Clauses read this turn: %s. "
			      "Conformance with %s as a whole was not established by them.",
			      listed, name);
	}

	return sp_fmt("No compliance verdict is issued: no clause of %s was read this turn.", name);
}

/**
 * @brief Replaces each unentitled verdict, once, by the record of what was read.
 *
 * A second unentitled sentence is cut rather than repeating the record.
 *
 * @param answer       Answer to clean; NULL reads as "".
 * @param ledger       Clauses read this turn.
 * @param standard_id  Name of the bound standard; NULL or "" when unknown.
 * @param revision     Its revision; NULL or "" when unknown.
 * @param binding      The binding, as for conformance_guard_bare_standard().
 * @param replaced     Receives the sentences taken out, in order; may be NULL.
 * @return The cleaned answer, or the answer unchanged when it holds no such
 *         verdict; NULL with a pending error on failure.
 */

const char *conformance_guard_sanitize(const char *answer, const struct clause_ledger *ledger,
				       const char *standard_id, const char *revision,
				       const sp_val *binding, struct sp_strv **replaced)
{
	const char *text = answer ? answer : "";
	sp_val *problems = conformance_guard_findings(text, ledger, binding);
	struct sp_strv *taken = sp_strv_new();
	char *note;
	bool placed = false;
	sp_val *problem;

	if (replaced)
		*replaced = taken;

	if (!problems)
		return NULL;

	if (!spv_len(problems))
		return text;

	note = replacement(ledger, standard_id, revision);

	SPV_LIST_FOREACH(problems, problem) {
		const char *sentence = spv_get_str(problem, "sentence");

		if (!sp_contains(text, sentence))
			continue;

		text = sp_replace_n(text, sentence, placed ? "" : note, 1);
		placed = true;
		sp_strv_push(taken, sentence);
	}

	text = sp_re_sub_p("[ \\t]+\\n", 0, "\n", text, 0);
	text = sp_strip(sp_re_sub_p("\\n{3,}", 0, "\n\n", text, 0));

	return text;
}

/**
 * @brief Gives the answer, or the same answer without its unentitled verdicts.
 *
 * @param answer       Answer to guard; handed back untouched, NULL included,
 *                     when nothing is found.
 * @param ledger       Clauses read this turn.
 * @param standard_id  Name of the bound standard; NULL or "" when unknown.
 * @param revision     Its revision; NULL or "" when unknown.
 * @param binding      The binding, as for conformance_guard_bare_standard().
 * @return The decision; NULL with a pending error on failure.
 */

struct conformance_guard_guard_result *conformance_guard_guard(const char *answer,
								const struct clause_ledger *ledger,
								const char *standard_id,
								const char *revision,
								const sp_val *binding)
{
	struct conformance_guard_guard_result *result =
		SP_NEW(struct conformance_guard_guard_result);
	sp_val *problems = conformance_guard_findings(answer, ledger, binding);

	if (!problems)
		return NULL;

	result->answer = answer;
	result->findings = problems;
	result->replaced = sp_strv_new();

	if (!spv_len(problems))
		return result;

	result->answer = conformance_guard_sanitize(answer, ledger, standard_id, revision, binding,
						    &result->replaced);

	if (!result->answer)
		return NULL;

	result->fired = true;

	return result;
}
