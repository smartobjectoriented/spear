/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Does this question engage the bound standard? Decided per turn, from the
 * standard's own names, from the concrete vocabulary of a data-format
 * standard, from what the operator put in front of the model, and from
 * whether the session already engaged it.
 */

#include <client/standard/standard_scope.h>

#include <common/sp.h>
#include <common/sp_re.h>
#include <client/standard/standard_schema.h>

/**
 * @brief Gives the pattern of the identifier forms the structure tool resolves directly.
 *
 * Unambiguous: nothing else in a sentence looks like one.
 *
 * @return The compiled pattern.
 */

static struct sp_re *structure_id(void)
{
	return sp_re_compile("\\b(?:bfd|fld|pkg|vgr|bit)-[0-9a-f]{8,}\\b", 0);
}

/*
 * The subject matter of a data-format standard. This list decides the
 * binding, so "standard", "revision", "rule" and "section" are left out on
 * purpose: they are ordinary English.
 */

static const char *const subject[] = {
	"bit",       "bits",      "word",       "words",     "octet",    "octets",
	"offset",    "offsets",   "field",      "fields",    "structure", "structures",
	"struct",    "layout",    "width",      "encoding",  "encodings", "enum",
	"reserved",  "register",  "registers",  "packet",    "packets",  "record",
	"records",   "normative", "conformance",
};

/**
 * @brief Gives the pattern of a question that asks what something means or how it works.
 *
 * Not a question that asks for something to be done: a request for an action
 * binds nothing.
 *
 * @return The compiled pattern.
 */

static struct sp_re *asks_meaning(void)
{
	return sp_re_compile("\\b(?:explain|explique|describe|clarify|compare)\\b"
			     "|\\bwhat\\s+(?:is|are|does|do)\\b"
			     "|\\bhow\\s+(?:do|does|is|are|should|to)\\b"
			     "|\\bdifferences?\\s+between\\b"
			     "|\\bmeaning\\s+of\\b"
			     "|\\bcomment\\s+(?:fonctionne|marche)\\b",
			     SP_RE_I);
}

/**
 * @brief Gives the pattern of what one asks about the way data is written and read back.
 *
 * Only ever consulted together with a question that asks for an explanation.
 *
 * @return The compiled pattern.
 */

static struct sp_re *about_format(void)
{
	return sp_re_compile(
		"\\b(?:pars(?:e|es|ed|ing)|decod(?:e|es|ed|ing)|encod(?:e|es|ed|ing)|"
		"serial(?:is|iz)(?:e|es|ed|ation)|interpret(?:s|ed|ation)?|"
		"laid\\s+out|lay\\s+out|structured?|format(?:s|ted|ting)?|"
		"works?|mean(?:s|ing)?|differ(?:s|ent)?|compos(?:ed|ition))\\b",
		SP_RE_I);
}

/**
 * @brief Gives the pattern of a subject that is a name and not an ordinary word.
 *
 * An acronym, or a word carrying a digit: the document's own vocabulary,
 * which no maintained noun list can contain. A number is not a name, nor is
 * a C integer type.
 *
 * @return The compiled pattern.
 */

static struct sp_re *names_a_term(void)
{
	return sp_re_compile(
		"(?<![\\w.])(?!(?:[us](?:8|16|32|64)|u?int(?:8|16|32|64)(?:_t)?)(?![\\w]))"
		"(?:[A-Z]{2,8}[0-9]*s?|\\w*[A-Za-z_]\\w*\\d\\w*|\\d+[A-Za-z_]\\w*)(?![\\w])",
		0);
}

/**
 * @brief Gives the pattern of the document named as the authority being asked about.
 *
 * "standard" alone is ordinary English; with a verb of stating or requiring
 * beside it, it is a question about what the document says.
 *
 * @return The compiled pattern.
 */

static struct sp_re *says_document(void)
{
	return sp_re_compile(
		"\\b(?:standard|specification|spec|norme)\\b"
		"(?!\\s+(?:library|libraries|input|output|error|deviation|template))[^.?!]{0,60}?"
		"\\b(?:requires?|required|says?|state[sd]?|defines?|mandates?|"
		"specif(?:y|ies|ied)|allows?|forbids?|prescribes?)\\b"
		"|\\b(?:according\\s+to|per|under)\\s+the\\s+"
		"(?:standard|specification|spec)\\b",
		SP_RE_I);
}

/**
 * @brief Tells whether a turn asks what the bound document defines or how it works.
 *
 * Two shapes, both needing a question that asks to be told something: an
 * explanation of how a named technical term works, is composed or is to be
 * parsed, the term being an acronym or a word carrying a digit; or a question
 * about what the document itself requires or says.
 *
 * @param text  The question in its original casing; NULL reads as "".
 * @return true when the question is one the document settles.
 */

bool standard_scope_asks_what_the_document_settles(const char *text)
{
	const char *lowered = sp_or(text, "");

	if (!sp_re_search(asks_meaning(), lowered))
		return false;

	if (sp_re_search(says_document(), lowered))
		return true;

	return sp_re_search(about_format(), lowered) && sp_re_search(names_a_term(), lowered);
}

/**
 * @brief Tells whether any character of a text is a digit.
 *
 * @param text  Text to look in.
 * @return true when one of its characters is a digit.
 */

static bool has_digit(const char *text)
{
	const char *p = text;

	while (*p) {
		char one[5] = { 0 };
		uint32_t cp = sp_utf8_next(&p);

		sp_utf8_encode(cp, one);

		if (sp_isdigit(one))
			return true;
	}

	return false;
}

/**
 * @brief Gives every way a user might name a standard, taken from its binding.
 *
 * The identifier and the revision in lower case, their parts, and adjacent
 * pairs of parts joined by "-" and by " ". Single parts of three characters
 * or fewer with no digit are dropped: they are initials.
 *
 * Only the two names of a binding are read, so they are what is passed: a
 * caller holding a binding struct or a binding dict gives its fields.
 *
 * @param standard_id  Identifier of the standard; NULL reads as "".
 * @param revision     Revision of the standard; NULL reads as "".
 * @return The terms, all in lower case.
 */

struct sp_set *standard_scope_identity_terms(const char *standard_id, const char *revision)
{
	struct sp_set *terms = sp_set_new();
	const char *raws[2] = { standard_id, revision };
	size_t r, i;

	for (r = 0; r < 2; r++) {
		const char *value = sp_lower(sp_strip(sp_or(raws[r], "")));
		struct sp_strv *pieces, *parts;

		if (!*value)
			continue;

		sp_set_add(terms, value);
		pieces = sp_re_split_p("[-_/\\s]+", 0, value, 0);
		parts = sp_strv_new();

		for (i = 0; i < pieces->len; i++) {
			if (!sp_empty(pieces->items[i]))
				sp_strv_push(parts, pieces->items[i]);
		}

		/* A short part with no digit is an initial: matching it binds on noise. */

		for (i = 0; i < parts->len; i++) {
			if (sp_cplen(parts->items[i]) > 3 || has_digit(parts->items[i]))
				sp_set_add(terms, parts->items[i]);
		}

		/*
		 * Adjacent pairs, so both spellings of a compound name land even
		 * though the identifier writes it with one separator.
		 */

		for (i = 0; i + 1 < parts->len; i++) {
			sp_set_add(terms, sp_fmt("%s-%s", parts->items[i], parts->items[i + 1]));
			sp_set_add(terms, sp_fmt("%s %s", parts->items[i], parts->items[i + 1]));
		}
	}

	return terms;
}

/**
 * @brief Tells whether a text names the standard by one of its terms.
 *
 * A term may end in a digit or a dot, where a word boundary sits in the wrong
 * place, so the term is delimited by what may not surround it instead.
 *
 * @param terms  Identity terms of the binding.
 * @param text   Lower-case text to look in.
 * @return true when one of the terms stands on its own in the text.
 */

static bool names_standard(const struct sp_set *terms, const char *text)
{
	struct sp_strv *items = sp_set_items(terms);
	size_t i;

	for (i = 0; i < items->len; i++) {
		const char *pattern =
			sp_fmt("(?<![\\w.])%s(?![\\w])", sp_re_escape(items->items[i]));

		if (sp_re_search_p(pattern, 0, text))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether this turn should carry the bound standard.
 *
 * @param binding         The binding; NULL engages nothing.
 * @param question        The question; NULL or blank engages nothing.
 * @param engaged_before  A previous turn of this session engaged the
 *                        standard and the session was not cleared since: the
 *                        session is then bound whatever this turn says.
 * @param context         Text the operator put in front of the model for
 *                        this turn without typing it; NULL reads as "". Only
 *                        the standard's own name counts there, never the
 *                        subject nouns.
 * @return true when the turn engages the binding.
 */

bool standard_scope_engages(const struct standard_binding *binding, const char *question,
			    bool engaged_before, const char *context)
{
	const char *text;
	size_t i;

	if (!binding)
		return false;

	text = sp_lower(sp_or(question, ""));

	if (!*sp_strip(text))
		return false;

	/*
	 * Once a session has engaged the standard, it stays engaged until it
	 * is cleared: the words a follow-up can take are not enumerable, the
	 * session is.
	 */

	if (engaged_before)
		return true;

	if (!sp_empty(context)) {
		if (names_standard(standard_scope_identity_terms(binding->standard_id,
								 binding->revision),
				   sp_lower(context)))
			return true;
	}

	if (sp_re_search(structure_id(), text))
		return true;

	/*
	 * A request that names the document as its authority, whether it asks
	 * to be told something or for something to be done.
	 */

	if (sp_re_search(says_document(), sp_or(question, "")))
		return true;

	/* Checked against the original casing: an acronym is recognised by being one. */

	if (standard_scope_asks_what_the_document_settles(sp_or(question, "")))
		return true;

	if (names_standard(standard_scope_identity_terms(binding->standard_id, binding->revision),
			   text))
		return true;

	for (i = 0; i < SP_ARRAY_LEN(subject); i++) {
		if (sp_re_search_p(sp_fmt("\\b%s\\b", subject[i]), 0, text))
			return true;
	}

	return false;
}
