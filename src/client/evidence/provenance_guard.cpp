/* SPDX-License-Identifier: Apache-2.0 */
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

struct provenance_ledger *provenance_ledger_new(void)
{
	struct provenance_ledger *self = SP_NEW(struct provenance_ledger);

	self->source_ids = sp_set_new();
	self->urls = sp_set_new();
	self->paths = sp_set_new();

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

static void add_all(struct sp_set *into, const char *pattern, int flags, const char *text)
{
	struct sp_strv *found = sp_re_findall_p(pattern, flags, text);
	size_t i;

	for (i = 0; found && i < found->len; i++)
		sp_set_add(into, found->items[i]);
}

/**
 * @brief Records one tool result, verbatim.
 *
 * Nothing is derived from it: if the tool did not print a value, the session
 * never saw it.
 *
 * @param self  The ledger.
 * @param text  The result; NULL or "" records nothing.
 * @return `self`.
 */

struct provenance_ledger *provenance_ledger_observe(struct provenance_ledger *self,
						    const char *text)
{
	if (sp_empty(text))
		return self;

	add_all(self->source_ids, IDENT, 0, text);
	add_all(self->urls, URL, SP_RE_I, text);
	add_all(self->paths, UNIX_PATH, 0, text);
	add_all(self->paths, WIN_PATH, 0, text);

	return self;
}

/**
 * @brief Tells whether a tool result carried this value.
 *
 * @param self   The ledger.
 * @param value  An identifier, a URL or a path.
 * @return true when it is in one of the three sets.
 */

bool provenance_ledger_knows(const struct provenance_ledger *self, const char *value)
{
	return value && (sp_set_has(self->source_ids, value) || sp_set_has(self->urls, value) ||
			 sp_set_has(self->paths, value));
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

static const char *trim(const struct sp_match *match)
{
	return sp_rstrip_chars(sp_match_group(match, 0), SENTENCE_TAIL);
}

/**
 * @brief Gives the findings of an answer, in span order.
 *
 * @param text    The answer.
 * @param ledger  The turn's ledger.
 * @return The findings (struct finding *).
 */

static struct sp_vec *find_all(const char *text, const struct provenance_ledger *ledger)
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
	const struct sp_set *known[] = { ledger->source_ids, ledger->urls, ledger->paths,
					 ledger->paths };
	struct sp_vec *found = sp_vec_new();
	size_t i, j;

	for (i = 0; i < SP_ARRAY_LEN(checks); i++) {
		struct sp_vec *matches = sp_re_finditer_p(checks[i].pattern, checks[i].flags, text);

		for (j = 0; j < matches->len; j++) {
			const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[j]);
			const char *value = trim(match);
			struct finding *item;

			if (sp_empty(value) || sp_set_has(known[i], value))
				continue;

			item = SP_NEW(struct finding);
			item->kind = checks[i].kind;
			item->value = value;
			item->start = (size_t)sp_match_start(match, 0);
			item->end = item->start + strlen(value);
			sp_vec_push(found, item);
		}
	}

	sp_vec_sort(found, by_span, NULL);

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

sp_val *provenance_guard_findings(const char *answer, const struct provenance_ledger *ledger)
{
	const char *text = sp_or(answer, "");
	struct sp_vec *found = find_all(text, ledger);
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
	text = sp_re_sub_p(EMPTY_BRACKETS, 0, "", text, 0);
	text = sp_re_sub_p(LOOSE_PUNCT, 0, "\\1", text, 0);
	text = sp_re_sub_p(TRAILING, SP_RE_M, "", text, 0);

	return sp_re_sub_p(BLANK_RUN, 0, "\n\n", text, 0);
}

/**
 * @brief What the link replacement reads and records.
 */

struct drop_ctx {
	const struct provenance_ledger *ledger;
	struct sp_strv *removed; /**< Targets removed so far. */
};

/**
 * @brief Replaces a markdown link to a fabricated target by its visible text.
 *
 * @param match  The link.
 * @param ctx    The struct drop_ctx.
 * @return The replacement: the link as it was, or its visible text.
 */

static char *drop_link(const struct sp_match *match, void *ctx)
{
	struct drop_ctx *drop = static_cast<struct drop_ctx*>(ctx);
	const char *target = sp_rstrip_chars(sp_or(sp_match_group(match, 2), ""), SENTENCE_TAIL);

	if (sp_empty(target) || provenance_ledger_knows(drop->ledger, target) ||
	    !(sp_re_fullmatch_p(URL, SP_RE_I, target) || sp_re_fullmatch_p(UNIX_PATH, 0, target) ||
	      sp_re_fullmatch_p(WIN_PATH, 0, target) || sp_re_fullmatch_p(IDENT, 0, target)))
		return sp_strdup(sp_match_group(match, 0));

	sp_strv_push(drop->removed, target);

	return sp_strdup(sp_or(sp_match_group(match, 1), ""));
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

char *provenance_guard_sanitize(const char *answer, const struct provenance_ledger *ledger,
				struct sp_strv **removed, struct sp_strv **retained)
{
	const char *text = sp_or(answer, "");
	struct sp_vec *problems = find_all(text, ledger);
	struct drop_ctx drop = { ledger, sp_strv_new() };
	struct sp_strv *idents;
	struct sp_set *kept;
	char *cleaned;
	size_t i;

	if (removed)
		*removed = sp_strv_new();

	if (retained)
		*retained = sp_strv_new();

	if (!problems->len)
		return sp_strdup(text);

	cleaned = sp_re_sub_fn_p(LINK, 0, drop_link, &drop, text, 0);

	for (i = 0; i < problems->len; i++) {
		const struct finding *problem = static_cast<const struct finding*>(problems->items[i]);

		if (sp_contains(cleaned, problem->value)) {
			cleaned = sp_replace(cleaned, problem->value, "");
			sp_strv_push(drop.removed, problem->value);
		}
	}

	cleaned = tidy(cleaned);
	idents = sp_re_findall_p(IDENT, 0, cleaned);
	kept = sp_set_new();

	for (i = 0; idents && i < idents->len; i++) {
		if (sp_set_has(ledger->source_ids, idents->items[i]))
			sp_set_add(kept, idents->items[i]);
	}

	if (removed)
		*removed = sp_set_sorted(sp_set_from_strv(drop.removed));

	if (retained)
		*retained = sp_set_sorted(kept);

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

const char *provenance_guard_guard(const char *answer, const struct provenance_ledger *ledger,
				   sp_val **problems, struct sp_strv **removed, bool *fired)
{
	sp_val *found = provenance_guard_findings(answer, ledger);

	if (problems)
		*problems = found;

	if (removed)
		*removed = sp_strv_new();

	if (fired)
		*fired = false;

	if (!spv_len(found))
		return answer;

	if (fired)
		*fired = true;

	return provenance_guard_sanitize(answer, ledger, removed, NULL);
}
