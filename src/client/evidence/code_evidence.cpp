/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Identifiers the turn read out of a repository, and nothing more.
 *
 * See code_evidence.h for the rule this implements: a name is grounded when a
 * code-reading tool returned it to the model during the turn.
 */

#include <client/evidence/code_evidence.h>

#include <client/normative/normative_claims.h>
#include <common/sp_re.h>

/*
 * `path:12:  some code`: one matched line of one file, as every grep-like
 * tool prints it. The prefix names the file; the body is the content.
 */

#define LOCATED "^\\s*(?P<path>[^\\s:]+):(?P<line>\\d+):(?P<body>.*)$"

/*
 * A lone path on a line of its own: listing a file is not reading it, so
 * such a line contributes nothing.
 *
 * A path, though, and not merely a lone word: a header prints an enum member
 * on a line by itself, and reading that as a directory listing would throw
 * away the one place some names are ever written.
 */

#define LISTED                                   \
	"^\\s*(?:"                               \
	"\\.{0,2}/?(?:[\\w.\\-]+/)+[\\w.\\-]*/?" \
	"|[\\w.\\-]+\\.[A-Za-z0-9]{1,5}"         \
	")\\s*$"

/*
 * A path inside a line that also carries content, so the words of a filename
 * cannot be mistaken for the words of the file.
 */

#define EMBEDDED_PATH "(?:[\\w.\\-]*/)+[\\w.\\-]*"

/**
 * @brief One content line of a tool result.
 */

struct content_line {
	const char *path; /**< File the line came from; "" when the result did not say. */
	const char *body;
};

/**
 * @brief Gives the tools whose results may ground an identifier.
 *
 * `edit_file` is absent on purpose: an edit echoes back what the model wrote,
 * and a draft may not ground itself.
 *
 * @return The shared set ("read_file", "search_corpus", "bash"), never modified.
 */

const struct sp_set *code_evidence_grounding_tools(void)
{
	static struct sp_set *tools;

	if (!tools)
		tools = sp_set_of("read_file", "search_corpus", "bash", NULL);

	return tools;
}

/**
 * @brief Gives the lines of a tool result that are content, with their file if named.
 *
 * @param text  The tool result; NULL reads as "".
 * @return The lines (struct content_line *), in order.
 */

static struct sp_vec *content_lines(const char *text)
{
	struct sp_vec *found = sp_vec_new();
	struct sp_strv *lines = sp_splitlines(text, false);
	size_t i;

	for (i = 0; i < lines->len; i++) {
		const char *line = lines->items[i];
		struct sp_match *located = sp_re_match(sp_re_compile(LOCATED, 0), line);
		struct content_line *item;

		if (located) {
			item = SP_NEW(struct content_line);
			item->path = sp_match_named(located, "path");
			item->body = sp_match_named(located, "body");
			sp_vec_push(found, item);
			continue;
		}

		/*
		 * A bare path is a listing. Checked after the located form, so
		 * `src/a.c:12:x` is read as content and `src/a.c` is not.
		 */

		if (sp_empty(sp_strip(line)) || sp_re_match(sp_re_compile(LISTED, 0), line))
			continue;

		item = SP_NEW(struct content_line);
		item->path = "";
		item->body = sp_re_sub(sp_re_compile(EMBEDDED_PATH, 0), " ", line, 0);
		sp_vec_push(found, item);
	}

	return found;
}

/**
 * @brief Creates an identifier seen nowhere yet.
 *
 * @param form  The spelling as the tool result printed it.
 * @return The identifier, with empty `files` and `tools`.
 */

struct code_identifier *code_identifier_new(const char *form)
{
	struct code_identifier *self = SP_NEW(struct code_identifier);

	self->form = form;
	self->files = sp_set_new();
	self->tools = sp_set_new();

	return self;
}

/**
 * @brief Gives the audit form of one identifier.
 *
 * @param self  The identifier.
 * @return A dict with "identifier", then "files" and "tools" as sorted lists.
 */

sp_val *code_identifier_to_val(const struct code_identifier *self)
{
	return spv_dict_of("identifier", spv_str(self->form),
			   "files", spv_from_strv(sp_set_sorted(self->files)),
			   "tools", spv_from_strv(sp_set_sorted(self->tools)), NULL);
}

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

struct code_evidence_ledger *code_evidence_ledger_new(void)
{
	struct code_evidence_ledger *self = SP_NEW(struct code_evidence_ledger);

	self->seen = sp_map_new();
	self->located = sp_set_new();

	return self;
}

/**
 * @brief Records one tool result, exactly as the model was shown it.
 *
 * The result only: a pattern the model searched for is a name it already
 * believed in, and grounding on it would ground every invention that survives
 * one fruitless search. A result of a tool outside
 * code_evidence_grounding_tools() is ignored.
 *
 * @param self  The ledger.
 * @param name  Tool that produced the result.
 * @param text  The result; NULL or "" records nothing.
 * @return `self`.
 */

struct code_evidence_ledger *code_evidence_ledger_observe(struct code_evidence_ledger *self,
							   const char *name, const char *text)
{
	struct sp_vec *lines;
	size_t i, j;

	if (!name || !sp_set_has(code_evidence_grounding_tools(), name) || sp_empty(text))
		return self;

	lines = content_lines(text);

	for (i = 0; i < lines->len; i++) {
		struct content_line *line = static_cast<struct content_line*>(lines->items[i]);
		struct sp_strv *forms = normative_claims_identifiers_in(line->body);

		if (!sp_empty(line->path))
			sp_set_add(self->located, line->path);

		for (j = 0; forms && j < forms->len; j++) {
			const char *form = forms->items[j];
			const char *key = normative_claims_normalise(form);
			struct code_identifier *entry = static_cast<struct code_identifier*>(sp_map_get(self->seen, key));

			if (!entry) {
				entry = code_identifier_new(form);
				sp_map_set(self->seen, key, entry);
			}

			sp_set_add(entry->tools, name);

			if (!sp_empty(line->path))
				sp_set_add(entry->files, line->path);
		}
	}

	return self;
}

/**
 * @brief Gives the spellings, for the identifier check to permit.
 *
 * @param self  The ledger.
 * @return The `form` of every identifier seen.
 */

struct sp_set *code_evidence_ledger_identifiers(const struct code_evidence_ledger *self)
{
	struct sp_set *found = sp_set_new();
	size_t i;

	for (i = 0; i < self->seen->len; i++)
		sp_set_add(found, ((struct code_identifier *)self->seen->entries[i].value)->form);

	return found;
}

/**
 * @brief Gives the files whose content a tool result named, line by line.
 *
 * Every `path:line:body` a result carried is content of that file, whatever
 * the call's arguments named.
 *
 * @param self  The ledger.
 * @return `located` plus the files of every identifier.
 */

struct sp_set *code_evidence_ledger_files(const struct code_evidence_ledger *self)
{
	struct sp_set *found = sp_set_copy(self->located);
	size_t i;

	for (i = 0; i < self->seen->len; i++)
		sp_set_update(found,
			      ((struct code_identifier *)self->seen->entries[i].value)->files);

	return found;
}

/**
 * @brief Tells whether a name was put in front of the model this turn.
 *
 * @param self   The ledger.
 * @param token  The name, in any spelling the normalisation folds together.
 * @return true when its normalised spelling was seen.
 */

bool code_evidence_ledger_knows(const struct code_evidence_ledger *self, const char *token)
{
	return sp_map_has(self->seen, normative_claims_normalise(token));
}

/**
 * @brief Gives the audit's record, ordered so two runs write the same bytes.
 *
 * @param self  The ledger.
 * @return A list of code_identifier_to_val() dicts, by sorted normalised spelling.
 */

sp_val *code_evidence_ledger_provenance(const struct code_evidence_ledger *self)
{
	struct sp_strv *keys = sp_strv_sorted(sp_map_keys(self->seen));
	sp_val *found = spv_list();
	size_t i;

	for (i = 0; i < keys->len; i++)
		spv_append(found, code_identifier_to_val(static_cast<const struct code_identifier*>(sp_map_get(self->seen, keys->items[i]))));

	return found;
}
