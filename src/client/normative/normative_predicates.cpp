/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Deterministic predicates: a constraint decided from the final source alone,
 * where the packet states the value and the source assigns it in a form whose
 * value can be read off.
 */

#include <errno.h>
#include <stdlib.h>

#include <client/normative/normative_predicates.h>

#include <client/normative/normative_constraints.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>

#define EXACT                                                                       \
	"\\b(?:exactly|one\\s+and\\s+only)\\s+(one|two|three|four|five|six|"        \
	"seven|eight|nine|ten|\\d+)\\b"
#define LITERAL "0x[0-9A-Fa-f]+|-?\\d+|'[^'\\n]{0,40}'|\"[^\"\\n]{0,40}\""
#define VALUE                                                                           \
	"^(?P<subject>.+?)\\b(?:shall|must)\\s+(?:be\\s+set\\s+to|be\\s+equal\\s+to|"   \
	"equal|be)\\s+(?P<value>" LITERAL ")(?P<rest>.*)$"
#define MODAL "\\b(?:shall|must)\\b"
#define CONDITION                                                     \
	"^(?:when|if|whenever)\\s+(?P<name>.+?)\\s+is\\s+"            \
	"(?:set|true|enabled|non-?zero)$"
#define SEVERAL ",|\\bor\\b|\\band\\b"

#define ASSIGNMENT                                                                   \
	"(?<!\\w)(?P<target>[A-Za-z_]\\w*(?:[ \\t]*(?:\\.|->)[ \\t]*[A-Za-z_]\\w*)*)"   \
	"[ \\t]*(?P<size>\\[[^\\]\\n]*\\])?[ \\t]*(?<![=!<>+\\-*/%&|^~])=(?!=)"
#define END "^[ \\t]*(?:;|,|\\)|\\r?\\n|$|#|//|/\\*)"

/* What may follow a mention of the subject that only reads it. */

#define READ                                                                           \
	"[ \\t]*(?:[)\\]};,]|:(?![^\\n]*?(?<![=!<>])=(?!=))|\\r?\\n|$|==|!=|<=|>=|<(?![<=])|" \
	">(?![>=])|\\+(?![+=])|-(?![-=>])|\\*(?![*=])|/(?![/=])|%(?!=)|&&|\\|\\||\\?|"      \
	"(?:and|or|if|else|in|is|not)\\b)"
#define WRITES_BEFORE                                                       \
	"(?:(?<!&)&|\\+\\+|--|\\b(?:for|as|global|nonlocal|del)"            \
	"[ \\t]+(?:[\\w, \\t]*,)?)[ \\t]*$"
#define CONTROL                                                                       \
	"\\b(?:if|elif|else|for|while|do|switch|case|default|try|except|"            \
	"finally|with|match|lambda)\\b|\\?"
#define PLAIN_ASSIGN "(?<![=!<>+\\-*/%&|^~])=(?!=)"

/**
 * @brief One plain assignment to a name the subject spells.
 */

struct site {
	const char *path;
	int64_t line;
	const char *text;   /**< the whole line, as written */
	const char *target; /**< the name assigned */
	const char *rhs;    /**< the source after the "=", to the end of the file */
	const char *size;   /**< the declared size "[...]", or NULL */
};

/**
 * @brief Creates a source fact from its fields, taken as given.
 *
 * @param path      File, relative to the project root.
 * @param line      Line number, or NULL.
 * @param excerpt   Text of the place.
 * @param digest    Digest of the excerpt.
 * @param symbol    Name assigned there; NULL reads as "".
 * @param observed  Value read there; NULL reads as "".
 * @return The fact.
 */

struct source_fact *source_fact_new(const char *path, sp_val *line, const char *excerpt,
				    const char *digest, const char *symbol,
				    const char *observed)
{
	struct source_fact *self = SP_NEW(struct source_fact);

	self->path = sp_or(path, "");
	self->line = line;
	self->excerpt = sp_or(excerpt, "");
	self->digest = sp_or(digest, "");
	self->symbol = sp_or(symbol, "");
	self->observed = sp_or(observed, "");

	return self;
}

/**
 * @brief Gives a source fact as a dict.
 *
 * @param self  Fact.
 * @return {"path", "line", "excerpt", "digest", "symbol", "observed"}.
 */

sp_val *source_fact_to_val(const struct source_fact *self)
{
	return spv_dict_of("path", spv_str(self->path), "line", self->line,
			   "excerpt", spv_str(self->excerpt), "digest", spv_str(self->digest),
			   "symbol", spv_str(self->symbol), "observed", spv_str(self->observed),
			   NULL);
}

/**
 * @brief Builds the fact for one place of the source.
 *
 * The excerpt is normalised (whitespace runs become one blank, then cut to
 * 200 code points) and the digest is computed from the result, so two
 * readings of the same line give the same fact.
 *
 * @param path      File, relative to the project root.
 * @param line      Line number, or NULL.
 * @param excerpt   Text of the place, as read.
 * @param symbol    Name assigned there; NULL reads as "".
 * @param observed  Value read there; NULL reads as "".
 * @return The fact.
 */

struct source_fact *normative_predicates_fact(const char *path, sp_val *line,
					      const char *excerpt, const char *symbol,
					      const char *observed)
{
	char *text = sp_cpslice(sp_join(" ", sp_split(sp_or(excerpt, ""), NULL)), 0, 200);

	return source_fact_new(path, line, text, sp_slice(sp_sha256_hex(text), 0, 16), symbol,
			       observed);
}

/**
 * @brief Creates a predicate result from its fields.
 *
 * @param predicate  One of the NORMATIVE_PREDICATES_* names.
 * @param expected   What the provision states.
 * @param observed   What the final source gives.
 * @param holds      Whether they agree.
 * @param facts      Vector of struct source_fact *; NULL gives an empty one.
 * @return The result.
 */

struct predicate_result *predicate_result_new(const char *predicate, const char *expected,
					      const char *observed, bool holds,
					      struct sp_vec *facts)
{
	struct predicate_result *self = SP_NEW(struct predicate_result);

	self->predicate = sp_or(predicate, "");
	self->expected = sp_or(expected, "");
	self->observed = sp_or(observed, "");
	self->holds = holds;
	self->facts = facts ? facts : sp_vec_new();

	return self;
}

static const char *sentence_of(const struct constraint *constraint);
static struct sp_set *keys_of(const char *subject);
static char *norm(const char *name);
static int64_t number_of(const char *word);
static sp_val *literal_of(const char *text);
static struct predicate_result *decide_count(int64_t expected, const struct sp_set *keys,
					     const struct sp_map *files);
static struct predicate_result *decide_value(const sp_val *expected, const struct sp_set *keys,
					     const struct sp_map *files);
static struct predicate_result *decide_conditional(const sp_val *expected,
						   const char *condition,
						   const struct sp_set *keys,
						   const struct sp_map *files);

/**
 * @brief Decides a constraint from the final files, where it can be decided.
 *
 * Only a resolved SHALL constraint whose statement is a single affirmative
 * sentence is read. The subject it names is searched in every file, with
 * comments and string contents blanked; each plain, unconditional assignment
 * to it must give the same count or literal. Any other way of changing the
 * subject (compound assignment, increment, address taken, call argument,
 * unpacking) leaves the constraint undecided.
 *
 * @param constraint  Constraint of the packet.
 * @param files       Final text of the changed files: map from a path to its
 *                    content (const char *).
 * @return The decision, or NULL without a pending error when the constraint
 *         cannot be decided.
 */

struct predicate_result *normative_predicates_evaluate(const struct constraint *constraint,
						       const struct sp_map *files)
{
	struct sp_match *count, *modal, *value, *condition;
	const char *sentence, *rest, *name;
	struct sp_set *keys;
	sp_val *expected;

	if (!sp_streq(constraint->modality, "SHALL") || !constraint->resolved)
		return NULL;

	sentence = sentence_of(constraint);

	if (sp_empty(sentence) ||
	    sp_re_search_p("\\b(?:shall|must)\\s+not\\b", SP_RE_I, sentence))
		return NULL;

	count = sp_re_search_p(EXACT, SP_RE_I, sentence);

	if (count && sp_empty(constraint->condition)) {
		modal = sp_re_search_p(MODAL, SP_RE_I, sentence);

		if (!modal || sp_match_start(modal, 0) > sp_match_start(count, 0))
			return NULL;

		keys = keys_of(sp_strndup(sentence, (size_t)sp_match_start(modal, 0)));

		if (!sp_set_len(keys))
			return NULL;

		return decide_count(number_of(sp_match_group(count, 1)), keys, files);
	}

	value = sp_re_match_p(VALUE, SP_RE_I, sentence);

	if (!value)
		return NULL;

	rest = sp_strip(sp_rstrip_chars(sp_strip(sp_match_named(value, "rest")), "."));

	if (!sp_empty(constraint->condition))
		rest = sp_strip(sp_replace(rest, constraint->condition, ""));

	keys = keys_of(sp_match_named(value, "subject"));

	if (!sp_empty(rest) || !sp_set_len(keys))
		return NULL;

	expected = literal_of(sp_match_named(value, "value"));

	if (!expected)
		return NULL;

	if (sp_empty(constraint->condition))
		return decide_value(expected, keys, files);

	condition = sp_re_match_p(CONDITION, SP_RE_I,
				  sp_rstrip_chars(sp_strip(constraint->condition), "."));

	if (!condition)
		return NULL;

	name = sp_match_named(condition, "name");

	if (sp_re_search_p(SEVERAL, 0, name))
		return NULL;

	return decide_conditional(expected, norm(name), keys, files);
}

/**
 * @brief Gives the provision's statement, without its printed label.
 *
 * @param constraint  Constraint of the packet.
 * @return Its one sentence carrying a modal verb, or "" when it has none or several.
 */

static const char *sentence_of(const struct constraint *constraint)
{
	const char *text = sp_join(" ", sp_split(sp_or(constraint->requirement, ""), NULL));
	struct sp_strv *parts, *kept = sp_strv_new();

	if (!sp_empty(constraint->provision) && sp_startswith(text, constraint->provision))
		text = sp_lstrip_chars(text + strlen(constraint->provision), " :.-");

	parts = sp_re_split_p("(?<=\\.)\\s+(?=[A-Z])", 0, text, 0);

	for (size_t i = 0; parts && i < parts->len; i++) {
		if (sp_re_search_p(MODAL, SP_RE_I, parts->items[i]))
			sp_strv_push(kept, parts->items[i]);
	}

	return kept->len == 1 ? sp_strip(kept->items[0]) : "";
}

/**
 * @brief Tells whether a word says what kind of thing a subject is, not which one.
 *
 * @param word  Word, in lower case.
 * @return true for articles, connectives and generic nouns.
 */

static bool generic(const char *word)
{
	static const char *const words[] = {
		"a", "an", "the", "this", "that", "its", "their", "each", "every", "any",
		"all", "of", "in", "for", "to", "field", "fields", "value", "values", "entry",
		"entries", "element", "elements", "item", "items", "list", "array", "member",
		"members", "bit", "bits", "flag", "register", "parameter", "parameters",
		"setting", "number", "only", "one", "two", "three", "four", "five", "six",
		"seven", "eight", "nine", "ten", "rule", "permission", "requirement",
		"recommendation", "observation", "note",
	};

	for (size_t i = 0; i < SP_ARRAY_LEN(words); i++) {
		if (sp_streq(word, words[i]))
			return true;
	}

	return false;
}

/**
 * @brief Gives the names a single-thing subject can be spelled as in code.
 *
 * @param subject  Subject of the statement.
 * @return Normalised names of at least three characters: each word, and each
 *         run of two or three words joined; empty when the subject names
 *         several things.
 */

static struct sp_set *keys_of(const char *subject)
{
	struct sp_set *found = sp_set_new();
	struct sp_strv *words = sp_strv_new();
	struct sp_strv *all;

	if (sp_re_search_p(SEVERAL, 0, subject))
		return found;

	all = sp_re_findall_p("[A-Za-z][A-Za-z0-9_]*", 0, subject);

	for (size_t i = 0; all && i < all->len; i++) {
		if (!generic(sp_lower(all->items[i])))
			sp_strv_push(words, all->items[i]);
	}

	for (size_t i = 0; i < words->len; i++) {
		const char *key = norm(words->items[i]);

		if (strlen(key) >= 3)
			sp_set_add(found, key);
	}

	for (size_t size = 2; size <= 3; size++) {
		for (size_t start = 0; start + size <= words->len; start++) {
			const char *key = norm(sp_join("", sp_strv_slice(words, (int64_t)start,
									 (int64_t)(start + size))));

			if (strlen(key) >= 3)
				sp_set_add(found, key);
		}
	}

	return found;
}

/**
 * @brief Normalises a name for comparison: lower case, letters and digits only.
 *
 * @param name  Name.
 * @return The normalised name.
 */

static char *norm(const char *name)
{
	const char *lowered = sp_lower(name);
	struct sp_buf *buf = sp_buf_new();

	for (const char *p = lowered; *p; p++) {
		if ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9'))
			sp_buf_addc(buf, *p);
	}

	return sp_buf_str(buf);
}

/**
 * @brief Reads a count written as digits or as a word from one to ten.
 *
 * @param word  The count.
 * @return Its value.
 */

static int64_t number_of(const char *word)
{
	static const char *const numbers[] = { "one", "two", "three", "four", "five",
					       "six", "seven", "eight", "nine", "ten" };
	const char *lowered = sp_lower(word);

	if (sp_isdigit(word))
		return sp_to_int(word);

	for (size_t i = 0; i < SP_ARRAY_LEN(numbers); i++) {
		if (sp_streq(lowered, numbers[i]))
			return (int64_t)i + 1;
	}

	return 0;
}

/**
 * @brief Reads a literal: a quoted text, a hexadecimal or a decimal integer.
 *
 * @param text  Literal as matched.
 * @return A str or int value; NULL when the integer does not fit in 64 bits.
 */

static sp_val *literal_of(const char *text)
{
	const char *body = sp_strip(text);
	int64_t value;
	char *end;

	if (!*body || *body == '\'' || *body == '"')
		return spv_str(sp_slice(body, 1, -1));

	if (sp_startswith(sp_lower(body), "0x")) {
		errno = 0;
		value = (int64_t)strtoull(body + 2, &end, 16);

		if (errno || *end || strlen(body + 2) > 16 || value < 0)
			return NULL;

		return spv_int(value);
	}

	if (!sp_parse_int(body, &value))
		return NULL;

	return spv_int(value);
}

/**
 * @brief Blanks a range of a masked text, newlines kept.
 *
 * @param out    Masked text.
 * @param size   Its length.
 * @param start  First byte to blank.
 * @param end    Byte after the last; clamped to size.
 */

static void blank(char *out, size_t size, size_t start, size_t end)
{
	for (size_t position = start; position < end && position < size; position++) {
		if (out[position] != '\n')
			out[position] = ' ';
	}
}

/**
 * @brief Blanks the comments and the inside of string literals of a source text.
 *
 * Every offset and line is kept: a name in a comment is not a use of it.
 *
 * @param path  File name, which says whether "#" opens a comment everywhere.
 * @param text  Source.
 * @return The masked copy, the same length as text.
 */

static char *masked_of(const char *path, const char *text)
{
	size_t size = strlen(text), index = 0;
	bool c_like = !sp_endswith(path, ".py");
	char *out = sp_strdup(text);

	while (index < size) {
		char c = text[index];
		bool line_start = index == 0 || text[index - 1] == '\n';

		if ((c_like && strncmp(text + index, "//", 2) == 0) || (!c_like && c == '#') ||
		    (c_like && c == '#' && line_start)) {
			const char *nl = strchr(text + index, '\n');
			size_t end = nl ? (size_t)(nl - text) : size;

			blank(out, size, index, end);
			index = end;
		} else if (c_like && strncmp(text + index, "/*", 2) == 0) {
			ssize_t found = sp_find_from(text, "*/", index + 2);
			size_t end = found < 0 ? size : (size_t)found + 2;

			blank(out, size, index, end);
			index = end;
		} else if (c == '\'' || c == '"') {
			size_t quote = 1, end;

			if (strncmp(text + index, "'''", 3) == 0 ||
			    strncmp(text + index, "\"\"\"", 3) == 0)
				quote = 3;

			end = index + quote;

			while (end < size && strncmp(text + end, text + index, quote) != 0) {
				if (text[end] == '\\')
					end++;
				else if (quote == 1 && text[end] == '\n')
					break;

				end++;
			}

			blank(out, size, index + quote, end);
			index = end + quote;
		} else {
			index++;
		}
	}

	return out;
}

/**
 * @brief Finds the innermost bracket open around a position.
 *
 * @param masked    Masked source.
 * @param position  Offset to look around.
 * @param at        Receives the offset of the bracket; -1 when there is none.
 * @return The bracket, or 0 when none is open.
 */

static char opener_of(const char *masked, size_t position, ssize_t *at)
{
	int depth = 0;

	for (ssize_t index = (ssize_t)position - 1; index >= 0; index--) {
		char c = masked[index];

		if (c == ')' || c == ']' || c == '}') {
			depth++;
		} else if (c == '(' || c == '[' || c == '{') {
			if (depth == 0) {
				*at = index;

				return c;
			}

			depth--;
		}
	}

	*at = -1;

	return 0;
}

/**
 * @brief Gives the offset just past the last statement boundary before a position.
 *
 * @param masked  Masked source.
 * @param end     Offset to look before.
 * @return One past the last ";", "{" or "}" before end, or 0.
 */

static size_t statement_start(const char *masked, size_t end)
{
	for (size_t index = end; index > 0; index--) {
		char c = masked[index - 1];

		if (c == ';' || c == '{' || c == '}')
			return index;
	}

	return 0;
}

/**
 * @brief Measures the indentation of one line of a masked source.
 *
 * Counted in characters of the original text, so a blanked character that
 * took several bytes still counts once.
 *
 * @param masked  Masked source.
 * @param text    Original source.
 * @param start   Offset of the line.
 * @param end     Offset of its end.
 * @param empty   Receives whether the line is blank.
 * @return The number of leading blank characters.
 */

static size_t indent_of(const char *masked, const char *text, size_t start, size_t end,
			bool *empty)
{
	const char *line = sp_strndup(masked + start, end - start);
	const char *stripped = sp_lstrip(line);
	size_t blank_bytes = strlen(line) - strlen(stripped);

	if (empty)
		*empty = !*stripped;

	return sp_cplen(sp_strndup(text + start, blank_bytes));
}

/**
 * @brief Tells whether the statement at an offset runs whenever its function does.
 *
 * Not in a branch, a loop or a handler: a value assigned only on some paths
 * is not the value.
 *
 * @param path    File name, which says how blocks are written.
 * @param masked  Masked source.
 * @param text    Original source.
 * @param start   Offset of the statement.
 * @return true when nothing conditions it.
 */

static bool unconditional(const char *path, const char *masked, const char *text, size_t start)
{
	size_t position = start;

	if (sp_endswith(path, ".py")) {
		size_t line_start = start, indent;

		while (line_start > 0 && masked[line_start - 1] != '\n')
			line_start--;

		if (sp_re_search_p(CONTROL, 0, sp_strndup(masked + line_start, start - line_start)))
			return false;

		indent = indent_of(masked, text, line_start, start, NULL);

		while (line_start > 0) {
			size_t end = line_start - 1, begin = end, width;
			bool empty;

			while (begin > 0 && masked[begin - 1] != '\n')
				begin--;

			line_start = begin;
			width = indent_of(masked, text, begin, end, &empty);

			if (empty || width >= indent)
				continue;

			if (sp_re_match_p(CONTROL, 0, sp_lstrip(sp_strndup(masked + begin,
									    end - begin))))
				return false;

			indent = width;

			if (indent == 0)
				break;
		}

		return true;
	}

	if (sp_re_search_p(CONTROL, 0, sp_strndup(masked + statement_start(masked, start),
						  start - statement_start(masked, start))))
		return false;

	for (;;) {
		ssize_t at;
		char opener = opener_of(masked, position, &at);

		if (!opener)
			return true;

		if (opener == '{') {
			size_t from = statement_start(masked, (size_t)at);

			if (sp_re_search_p(CONTROL, 0, sp_strndup(masked + from, (size_t)at - from)))
				return false;
		}

		position = (size_t)at;
	}
}

/**
 * @brief Gives the name called by the "(" at an offset.
 *
 * @param masked  Masked source.
 * @param opener  Offset of the "(".
 * @return The name; "?" for a call on an expression; NULL when it is not a call.
 */

static const char *callee_of(const char *masked, size_t opener)
{
	static const char *const keywords[] = { "if", "while", "for", "switch", "return",
						"and", "or", "not", "elif", "in", "assert",
						"sizeof" };
	const char *head = sp_rstrip(sp_strndup(masked, opener));
	size_t len = strlen(head), run = len;
	struct sp_match *match;
	const char *name;

	/* Only the trailing run of word characters can hold the name. */

	while (run > 0) {
		unsigned char c = (unsigned char)head[run - 1];

		if (!(c == '_' || c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
		      (c >= 'A' && c <= 'Z')))
			break;

		run--;
	}

	match = sp_re_search_p("([A-Za-z_]\\w*)$", 0, head + run);

	if (match) {
		name = sp_match_group(match, 1);

		for (size_t i = 0; i < SP_ARRAY_LEN(keywords); i++) {
			if (sp_streq(name, keywords[i]))
				return NULL;
		}

		return name;
	}

	if (!len || head[len - 1] == ')' || head[len - 1] == ']')
		return "?";

	return NULL;
}

/**
 * @brief Tells whether a call reads its argument and cannot change it.
 *
 * @param name  Name called.
 * @return true for the pure calls.
 */

static bool pure(const char *name)
{
	static const char *const names[] = { "len", "sizeof", "ARRAY_SIZE", "countof",
					     "_countof", "print" };

	for (size_t i = 0; i < SP_ARRAY_LEN(names); i++) {
		if (sp_streq(name, names[i]))
			return true;
	}

	return false;
}

/**
 * @brief Gives the line of a source a 1-based number designates.
 *
 * @param lines  The source's lines, as split on every line boundary.
 * @param line   Line number.
 * @return The line, "" past the end.
 */

static const char *line_at(const struct sp_strv *lines, int64_t line)
{
	return line >= 1 && (size_t)line <= lines->len ? lines->items[line - 1] : "";
}

/**
 * @brief Collects every plain assignment to a name the subject spells.
 *
 * Fails when the subject is changed anywhere in a way a literal cannot show:
 * a compound assignment, an increment, a method call, its address taken, a
 * call argument, an unpacking.
 *
 * @param keys   Names the subject can be spelled as.
 * @param files  Map from a path to its content.
 * @param found  Receives the sites (struct site *).
 * @return false when the subject is changed in a way that cannot be read.
 */

static bool sites_of(const struct sp_set *keys, const struct sp_map *files, struct sp_vec **found)
{
	*found = sp_vec_new();

	for (size_t f = 0; f < files->len; f++) {
		const char *path = files->entries[f].key;
		const char *text = sp_or(static_cast<const char*>(files->entries[f].value), "");
		const char *masked = masked_of(path, text);
		struct sp_vec *matches = sp_re_finditer_p(ASSIGNMENT, 0, masked);
		struct sp_vec *names;
		struct sp_strv *lines = NULL;
		struct sp_set *starts = sp_set_new();

		for (size_t i = 0; i < matches->len; i++) {
			const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[i]);
			const char *whole = sp_match_named(match, "target");
			struct sp_strv *parts = sp_re_split_p("[ \\t]*(?:\\.|->)[ \\t]*", 0, whole, 0);
			const char *target = parts->items[parts->len - 1];
			size_t target_at = (size_t)sp_match_start_named(match, "target");
			size_t start, line_start;
			const char *head, *segment;
			struct site *site;
			ssize_t at, equals;

			if (!sp_set_has(keys, norm(target)))
				continue;

			start = target_at + (size_t)sp_rfind(whole, target);
			line_start = start;

			while (line_start > 0 && masked[line_start - 1] != '\n')
				line_start--;

			head = sp_strndup(masked + line_start,
					  target_at > line_start ? target_at - line_start : 0);
			equals = sp_rfind(head, "=");
			segment = equals >= 0 ? head + equals + 1 : head;

			if (opener_of(masked, start, &at) == '(' || strchr(segment, ',') ||
			    !unconditional(path, masked, text, start))
				return false;

			sp_set_add(starts, sp_fmt("%zu", start));

			if (!lines)
				lines = sp_splitlines(text, false);

			site = SP_NEW(struct site);
			site->path = path;
			site->line = (int64_t)sp_count(sp_strndup(text, start), "\n") + 1;
			site->text = line_at(lines, site->line);
			site->target = target;
			site->rhs = text + sp_match_end(match, 0);
			site->size = sp_match_named(match, "size");
			sp_vec_push(*found, site);
		}

		names = sp_re_finditer_p("[A-Za-z_]\\w*", 0, masked);

		for (size_t i = 0; i < names->len; i++) {
			const struct sp_match *match = static_cast<const struct sp_match*>(names->items[i]);
			size_t name_at = (size_t)sp_match_start(match, 0);
			const char *after = masked + sp_match_end(match, 0);
			size_t line_start = name_at;
			const char *before, *follower;
			ssize_t at;
			char opener;

			if (!sp_set_has(keys, norm(sp_match_group(match, 0))) ||
			    sp_set_has(starts, sp_fmt("%zu", name_at)))
				continue;

			while (line_start > 0 && masked[line_start - 1] != '\n')
				line_start--;

			before = sp_strndup(masked + line_start, name_at - line_start);

			if (sp_re_search_p(WRITES_BEFORE, 0, before) || !sp_re_match_p(READ, 0, after))
				return false;

			follower = after + strspn(after, " \t");
			opener = opener_of(masked, name_at, &at);

			if ((*follower == ',' || *follower == ')' || !*follower) && opener == '(') {
				const char *callee = callee_of(masked, (size_t)at);

				if (callee && !pure(callee))
					return false;
			}

			if (*follower == ',' && !opener &&
			    sp_re_search_p(PLAIN_ASSIGN, 0, sp_strndup(after, strcspn(after, "\n"))))
				return false;
		}
	}

	return true;
}

/**
 * @brief Counts the elements of the literal a right-hand side starts with.
 *
 * @param rhs  Source after the "=".
 * @return The count, or -1 when it does not start with a readable literal.
 */

static int64_t elements_of(const char *rhs)
{
	const char *body = sp_lstrip(rhs);
	struct sp_strv *parts = sp_strv_new();
	struct sp_buf *current = sp_buf_new();
	char quote = 0, closing;
	int depth = 0;

	if (!*body || !strchr("[{(", *body))
		return -1;

	closing = *body == '[' ? ']' : *body == '{' ? '}' : ')';

	for (size_t index = 0; body[index]; index++) {
		char c = body[index];

		if (quote) {
			sp_buf_addc(current, c);

			if (c == quote)
				quote = 0;

			continue;
		}

		if (c == '\'' || c == '"') {
			quote = c;
		} else if (c == '[' || c == '{' || c == '(') {
			depth++;

			if (depth == 1)
				continue;
		} else if (c == ']' || c == '}' || c == ')') {
			depth--;

			if (depth == 0) {
				struct sp_strv *items = sp_strv_new();

				if (c != closing || !sp_re_match_p(END, 0, body + index + 1))
					return -1;

				sp_strv_push(parts, sp_buf_str(current));

				for (size_t i = 0; i < parts->len; i++)
					sp_strv_push(items, sp_strip(parts->items[i]));

				if (items->len && sp_empty(items->items[items->len - 1]))
					items->len--;

				for (size_t i = 0; i < items->len; i++) {
					const char *item = items->items[i];

					if (sp_empty(item) || item[0] == '*' || sp_streq(item, "...") ||
					    sp_re_search_p("\\bfor\\b", 0, item))
						return -1;
				}

				return (int64_t)items->len;
			}
		} else if (c == ',' && depth == 1) {
			sp_strv_push(parts, sp_buf_str(current));
			current = sp_buf_new();
			continue;
		}

		sp_buf_addc(current, c);
	}

	return -1;
}

/**
 * @brief Reads the literal a right-hand side consists of.
 *
 * @param rhs  Source after the "=".
 * @return The value, or NULL when the statement is not a lone literal.
 */

static sp_val *scalar_of(const char *rhs)
{
	struct sp_match *match = sp_re_match_p("\\s*(" LITERAL ")", 0, rhs);

	if (match && sp_re_match_p(END, 0, rhs + sp_match_end(match, 0)))
		return literal_of(sp_match_group(match, 1));

	return NULL;
}

/**
 * @brief Reads a conditional literal: "V if name else W" or "name ? V : W".
 *
 * @param rhs        Source after the "=".
 * @param name       Receives the name the condition tests.
 * @param when_true  Receives the value when it holds.
 * @return true when the right-hand side is such an expression and nothing else.
 */

static bool ternary_of(const char *rhs, const char **name, sp_val **when_true)
{
	struct sp_match *inline_if = sp_re_match_p(
		"\\s*(" LITERAL ")\\s+if\\s+([A-Za-z_][\\w.]*)\\s+else\\s+(" LITERAL ")", 0, rhs);
	struct sp_match *c_like = sp_re_match_p(
		"\\s*\\(?\\s*([A-Za-z_][\\w.>-]*)\\s*\\)?\\s*\\?\\s*(" LITERAL ")\\s*:\\s*("
		LITERAL ")", 0, rhs);

	if (inline_if && sp_re_match_p(END, 0, rhs + sp_match_end(inline_if, 0))) {
		*name = sp_match_group(inline_if, 2);
		*when_true = literal_of(sp_match_group(inline_if, 1));

		return literal_of(sp_match_group(inline_if, 3)) && *when_true;
	}

	if (c_like && sp_re_match_p(END, 0, rhs + sp_match_end(c_like, 0))) {
		*name = sp_match_group(c_like, 1);
		*when_true = literal_of(sp_match_group(c_like, 2));

		return literal_of(sp_match_group(c_like, 3)) && *when_true;
	}

	return false;
}

/**
 * @brief Adds a value to a list of distinct values.
 *
 * @param values  List.
 * @param value   Value to add when not already there.
 */

static void add_distinct(sp_val *values, sp_val *value)
{
	sp_val *item;

	SPV_LIST_FOREACH(values, item) {
		if (spv_eq(item, value))
			return;
	}

	spv_append(values, value);
}

/**
 * @brief Decides an exact count from the element count of every assignment.
 *
 * A declared size counts only with an initializer: "a[2] = 5" writes one
 * element, "int a[4] = {0}" declares four.
 *
 * @param expected  Count the provision states.
 * @param keys      Names the subject can be spelled as.
 * @param files     Map from a path to its content.
 * @return The decision, or NULL when the sites do not give one count.
 */

static struct predicate_result *decide_count(int64_t expected, const struct sp_set *keys,
					     const struct sp_map *files)
{
	struct sp_vec *facts = sp_vec_new(), *sites;
	sp_val *counts = spv_list();
	int64_t observed;

	if (!sites_of(keys, files, &sites))
		return NULL;

	for (size_t i = 0; i < sites->len; i++) {
		const struct site *site = static_cast<const struct site*>(sites->items[i]);
		const char *inner = site->size ? sp_strip(sp_slice(site->size, 1, -1)) : "";
		int64_t count = elements_of(site->rhs);

		if (count < 0 || (!sp_empty(inner) && !sp_isdigit(inner)))
			return NULL;

		if (!sp_empty(inner)) {
			count = sp_to_int(inner);

			if (sp_err()) {
				sp_err_clear();

				return NULL;
			}
		}

		add_distinct(counts, spv_int(count));
		sp_vec_push(facts, normative_predicates_fact(site->path, spv_int(site->line),
							     site->text, site->target,
							     sp_int_str(count)));
	}

	if (spv_len(counts) != 1)
		return NULL;

	observed = spv_as_int(spv_at(counts, 0), 0);

	return predicate_result_new(NORMATIVE_PREDICATES_EXACT_COUNT, sp_int_str(expected),
				    sp_int_str(observed), observed == expected, facts);
}

/**
 * @brief Decides a value from the literal of every assignment.
 *
 * @param expected  Value the provision states.
 * @param keys      Names the subject can be spelled as.
 * @param files     Map from a path to its content.
 * @return The decision, or NULL when the sites do not give one literal.
 */

static struct predicate_result *decide_value(const sp_val *expected, const struct sp_set *keys,
					     const struct sp_map *files)
{
	struct sp_vec *facts = sp_vec_new(), *sites;
	sp_val *values = spv_list();
	sp_val *observed;

	if (!sites_of(keys, files, &sites))
		return NULL;

	for (size_t i = 0; i < sites->len; i++) {
		const struct site *site = static_cast<const struct site*>(sites->items[i]);
		sp_val *value = site->size ? NULL : scalar_of(site->rhs);

		if (!value)
			return NULL;

		add_distinct(values, value);
		sp_vec_push(facts, normative_predicates_fact(site->path, spv_int(site->line),
							     site->text, site->target,
							     spv_to_str(value)));
	}

	if (spv_len(values) != 1)
		return NULL;

	observed = spv_at(values, 0);

	return predicate_result_new(NORMATIVE_PREDICATES_VALUE_EQUALS, spv_to_str(expected),
				    spv_to_str(observed), spv_eq(observed, expected), facts);
}

/**
 * @brief Decides the subject's value wherever the condition holds.
 *
 * @param expected   Value the provision states.
 * @param condition  Normalised name of the symbol the condition tests.
 * @param keys       Names the subject can be spelled as.
 * @param files      Map from a path to its content.
 * @return The decision, or NULL when the sites do not give one value.
 */

static struct predicate_result *decide_conditional(const sp_val *expected,
						   const char *condition,
						   const struct sp_set *keys,
						   const struct sp_map *files)
{
	struct sp_vec *facts = sp_vec_new(), *sites;
	sp_val *values = spv_list();
	sp_val *observed;

	if (!sites_of(keys, files, &sites))
		return NULL;

	for (size_t i = 0; i < sites->len; i++) {
		const struct site *site = static_cast<const struct site*>(sites->items[i]);
		sp_val *value = NULL, *when_true = NULL;
		const char *name = NULL;
		bool ternary = false;

		if (!site->size) {
			value = scalar_of(site->rhs);
			ternary = ternary_of(site->rhs, &name, &when_true);
		}

		if (!value && ternary) {
			struct sp_strv *dotted = sp_split(name, ".");
			struct sp_strv *arrowed = sp_split(dotted->items[dotted->len - 1], ">");

			if (sp_streq(norm(arrowed->items[arrowed->len - 1]), condition))
				value = when_true;
		}

		if (!value)
			return NULL;

		add_distinct(values, value);
		sp_vec_push(facts, normative_predicates_fact(site->path, spv_int(site->line),
							     site->text, site->target,
							     spv_to_str(value)));
	}

	if (spv_len(values) != 1)
		return NULL;

	observed = spv_at(values, 0);

	return predicate_result_new(NORMATIVE_PREDICATES_CONDITIONAL_VALUE, spv_to_str(expected),
				    spv_to_str(observed), spv_eq(observed, expected), facts);
}
