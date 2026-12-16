/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Where an answer says its evidence came from, checked against where it came
 * from.
 *
 * A provenance value may appear in the answer only if it appeared in a tool
 * result this turn. A fabricated reference is deleted, never substituted.
 */

#include <client/evidence/provenance_guard.h>

#include <common/sp_re.h>

/*
 * The identifier families the store actually issues: std, bfd, bit, cel,
 * fld, vgr from the real corpus, plus pkg from the synthetic one.
 */

#define IDENT "\\b(?:std|bfd|fld|pkg|vgr|bit|tbl|cel|evt|lnk)-[0-9a-f]{4,}\\b"

/*
 * A URL of any scheme, and an absolute path that purports to name a
 * document. Both are checked wherever they appear, because a file:// URI is
 * provenance whatever section it sits in.
 */

#define URL "\\b(?:file|https?|ftp|s3|gs)://[^\\s)>\\]\"'`]+"
#define UNIX_PATH                                                    \
	"(?<![\\w.\\-/])/(?:home|Users|mnt|var|opt|tmp|etc|usr|srv|root|data)" \
	"/[^\\s)>\\]\"'`,;]*"
#define WIN_PATH "(?<![\\w])[A-Za-z]:[\\\\/](?:[^\\s)>\\]\"'`,;]*)"

/*
 * A markdown link whose target is the thing being checked. The visible text
 * is the citation a reader reads and is kept; only the target is at issue.
 */

#define LINK "\\[([^\\]\\n]{0,200})\\]\\(([^)\\s]{1,400})\\)"

/* Left behind once a reference is cut out. */

#define EMPTY_BRACKETS "\\(\\s*[,;]?\\s*\\)|\\[\\s*\\]|<\\s*>"
#define LOOSE_PUNCT "[ \\t]+([,.;:)])"
#define BLANK_RUN "\\n{3,}"
#define TRAILING "[ \\t]+$"

/*
 * A reference at the end of a sentence ends with the sentence. Without this,
 * a URL the tools really did return would be read as a different, unknown
 * one purely because a full stop followed it.
 */

#define SENTENCE_TAIL ".,;:!?'\""

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

ProvenanceLedger *ProvenanceLedger::create()
{
	ProvenanceLedger *self = SP_NEW(ProvenanceLedger);

	self->source_ids = Set::create();
	self->urls = Set::create();
	self->paths = Set::create();

	return self;
}

/**
 * @brief Adds every whole match of a pattern in a text to a set.
 *
 * @param into     The set.
 * @param pattern  The pattern, without groups.
 * @param flags    SP_RE_* flags.
 * @param text     The text.
 */

static void add_all(Set *into, const char *pattern, int flags, const char *text)
{
	Strv *found = Re::findall_p(pattern, flags, text);
	size_t i;

	for (i = 0; found && i < found->len; i++)
		Set::add(into, found->items[i]);
}

/**
 * @brief Records one tool result, verbatim.
 *
 * Nothing is derived from it: if the tool did not print a value, the session
 * never saw it.
 *
 * @param text  The result; NULL or "" records nothing.
 * @return `self`.
 */

ProvenanceLedger *ProvenanceLedger::observe(const char *text)
{
	if (sp_empty(text))
		return this;

	add_all(this->source_ids, IDENT, 0, text);
	add_all(this->urls, URL, SP_RE_I, text);
	add_all(this->paths, UNIX_PATH, 0, text);
	add_all(this->paths, WIN_PATH, 0, text);

	return this;
}

/**
 * @brief Tells whether a tool result carried this value.
 *
 * @param value  An identifier, a URL or a path.
 * @return true when it is in one of the three sets.
 */

bool ProvenanceLedger::knows(const char *value) const
{
	return value && (Set::has(this->source_ids, value) || Set::has(this->urls, value) ||
			 Set::has(this->paths, value));
}

/**
 * @brief One reference the answer states and the tools did not.
 */

struct finding {
	const char *kind;
	const char *value;
	size_t start; /**< Byte offset of the value in the answer. */
	size_t end;   /**< Byte offset just past it. */
};

/**
 * @brief Orders two findings by their span.
 *
 * @param a    First finding.
 * @param b    Second finding.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison does.
 */

static int by_span(const void *a, const void *b, void *ctx)
{
	const struct finding *x = static_cast<const struct finding*>(a), *y = static_cast<const struct finding*>(b);

	if (x->start != y->start)
		return x->start < y->start ? -1 : 1;

	if (x->end != y->end)
		return x->end < y->end ? -1 : 1;

	return 0;
}

/**
 * @brief Gives the reference itself, without the punctuation that merely followed it.
 *
 * Its span starts where the match does and is as long as the value.
 *
 * @param match  A match of one of the reference patterns.
 * @return The value.
 */

static const char *trim(const Match *match)
{
	return sp_rstrip_chars(Match::group(match, 0), SENTENCE_TAIL);
}

/**
 * @brief Gives the findings of an answer, in span order.
 *
 * @param text    The answer.
 * @param ledger  The turn's ledger.
 * @return The findings (struct finding *).
 */

static Vec *find_all(const char *text, const ProvenanceLedger *ledger)
{
	static const struct {
		const char *pattern;
		int flags;
		const char *kind;
	} checks[] = {
		{ IDENT, 0, PROVENANCE_GUARD_FABRICATED_SOURCE_ID },
		{ URL, SP_RE_I, PROVENANCE_GUARD_FABRICATED_URL },
		{ UNIX_PATH, 0, PROVENANCE_GUARD_FABRICATED_PATH },
		{ WIN_PATH, 0, PROVENANCE_GUARD_FABRICATED_PATH },
	};
	const Set *known[] = { ledger->source_ids, ledger->urls, ledger->paths,
					 ledger->paths };
	Vec *found = Vec::create();
	size_t i, j;

	for (i = 0; i < SP_ARRAY_LEN(checks); i++) {
		Vec *matches = Re::finditer_p(checks[i].pattern, checks[i].flags, text);

		for (j = 0; j < matches->len; j++) {
			const Match *match = static_cast<const Match*>(matches->items[j]);
			const char *value = trim(match);
			struct finding *item;

			if (sp_empty(value) || Set::has(known[i], value))
				continue;

			item = SP_NEW(struct finding);
			item->kind = checks[i].kind;
			item->value = value;
			item->start = (size_t)Match::start(match, 0);
			item->end = item->start + strlen(value);
			found->push(item);
		}
	}

	found->sort(by_span, NULL);

	return found;
}

/**
 * @brief Gives every provenance value the answer states that the tools did not.
 *
 * Punctuation that merely follows a reference is not part of it.
 *
 * @param answer  The answer; NULL reads as "".
 * @param ledger  The turn's ledger.
 * @return A list of dicts with "kind", "value" and "span" (`[start, end]` in
 *         code points), sorted by span.
 */

sp_val *provenance_guard_findings(const char *answer, const ProvenanceLedger *ledger)
{
	const char *text = sp_or(answer, "");
	Vec *found = find_all(text, ledger);
	sp_val *result = spv_list();
	size_t i;

	for (i = 0; i < found->len; i++) {
		const struct finding *item = static_cast<const struct finding*>(found->items[i]);
		int64_t start = (int64_t)sp_cplen(sp_strndup(text, item->start));
		int64_t length = (int64_t)sp_cplen(item->value);

		spv_append(result, spv_dict_of("kind", spv_str(item->kind),
					       "value", spv_str(item->value),
					       "span", spv_list_of(2, spv_int(start),
								   spv_int(start + length)),
					       NULL));
	}

	return result;
}

/**
 * @brief Closes up the punctuation a removed reference left behind.
 *
 * @param text  The text with references cut out.
 * @return The tidied text.
 */

static char *tidy(const char *text)
{
	text = Re::sub_p(EMPTY_BRACKETS, 0, "", text, 0);
	text = Re::sub_p(LOOSE_PUNCT, 0, "\\1", text, 0);
	text = Re::sub_p(TRAILING, SP_RE_M, "", text, 0);

	return Re::sub_p(BLANK_RUN, 0, "\n\n", text, 0);
}

/**
 * @brief What the link replacement reads and records.
 */

struct drop_ctx {
	const ProvenanceLedger *ledger;
	Strv *removed; /**< Targets removed so far. */
};

/**
 * @brief Replaces a markdown link to a fabricated target by its visible text.
 *
 * @param match  The link.
 * @param ctx    The struct drop_ctx.
 * @return The replacement: the link as it was, or its visible text.
 */

static char *drop_link(const Match *match, void *ctx)
{
	struct drop_ctx *drop = static_cast<struct drop_ctx*>(ctx);
	const char *target = sp_rstrip_chars(sp_or(Match::group(match, 2), ""), SENTENCE_TAIL);

	if (sp_empty(target) || drop->ledger->knows(target) ||
	    !(Re::fullmatch_p(URL, SP_RE_I, target) || Re::fullmatch_p(UNIX_PATH, 0, target) ||
	      Re::fullmatch_p(WIN_PATH, 0, target) || Re::fullmatch_p(IDENT, 0, target)))
		return sp_strdup(Match::group(match, 0));

	drop->removed->push(target);

	return sp_strdup(sp_or(Match::group(match, 1), ""));
}

/**
 * @brief Gives the answer with its ungrounded references removed and nothing else.
 *
 * A link to a fabricated target keeps its visible text, which is where the
 * real citation usually is; a bare fabricated value is cut. No replacement is
 * ever supplied.
 *
 * @param answer    The answer; NULL reads as "".
 * @param ledger    The turn's ledger.
 * @param removed   Receives the values removed, sorted, each once. May be NULL.
 * @param retained  Receives the known identifiers the result still carries,
 *                  sorted; empty when nothing was removed. May be NULL.
 * @return The cleaned text; the answer unchanged when it had no finding.
 */

char *provenance_guard_sanitize(const char *answer, const ProvenanceLedger *ledger,
				Strv **removed, Strv **retained)
{
	const char *text = sp_or(answer, "");
	Vec *problems = find_all(text, ledger);
	struct drop_ctx drop = { ledger, Strv::create() };
	Strv *idents;
	Set *kept;
	char *cleaned;
	size_t i;

	if (removed)
		*removed = Strv::create();

	if (retained)
		*retained = Strv::create();

	if (!problems->len)
		return sp_strdup(text);

	cleaned = Re::sub_fn_p(LINK, 0, drop_link, &drop, text, 0);

	for (i = 0; i < problems->len; i++) {
		const struct finding *problem = static_cast<const struct finding*>(problems->items[i]);

		if (sp_contains(cleaned, problem->value)) {
			cleaned = sp_replace(cleaned, problem->value, "");
			drop.removed->push(problem->value);
		}
	}

	cleaned = tidy(cleaned);
	idents = Re::findall_p(IDENT, 0, cleaned);
	kept = Set::create();

	for (i = 0; idents && i < idents->len; i++) {
		if (Set::has(ledger->source_ids, idents->items[i]))
			Set::add(kept, idents->items[i]);
	}

	if (removed)
		*removed = (Set::from_strv(drop.removed))->sorted();

	if (retained)
		*retained = kept->sorted();

	return cleaned;
}

/**
 * @brief Gives the answer, or the same answer without its invented provenance.
 *
 * @param answer    The answer; may be NULL.
 * @param ledger    The turn's ledger.
 * @param problems  Receives the findings, as provenance_guard_findings()
 *                  gives them; an empty list when there is none.
 * @param removed   Receives the values removed, sorted; empty when there is none.
 * @param fired     Receives whether anything was found.
 * @return The cleaned text when something was found, else `answer` itself.
 */

const char *provenance_guard_guard(const char *answer, const ProvenanceLedger *ledger,
				   sp_val **problems, Strv **removed, bool *fired)
{
	sp_val *found = provenance_guard_findings(answer, ledger);

	if (problems)
		*problems = found;

	if (removed)
		*removed = Strv::create();

	if (fired)
		*fired = false;

	if (!spv_len(found))
		return answer;

	if (fired)
		*fired = true;

	return provenance_guard_sanitize(answer, ledger, removed, NULL);
}
