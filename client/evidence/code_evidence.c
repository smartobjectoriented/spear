/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Identifiers the turn read out of a repository, and nothing more.
 *
 * See code_evidence.h for the rule this implements: a name is grounded when a
 * code-reading tool returned it to the model during the turn.
 */

#include "evidence/code_evidence.h"

#include "normative/normative_claims.h"
#include "sp_re.h"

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

struct code_identifier *code_identifier_new(const char *form)
{
	struct code_identifier *self = SP_NEW(struct code_identifier);

	self->form = form;
	self->files = sp_set_new();
	self->tools = sp_set_new();

	return self;
}

sp_val *code_identifier_to_val(const struct code_identifier *self)
{
	return spv_dict_of("identifier", spv_str(self->form),
			   "files", spv_from_strv(sp_set_sorted(self->files)),
			   "tools", spv_from_strv(sp_set_sorted(self->tools)), NULL);
}

struct code_evidence_ledger *code_evidence_ledger_new(void)
{
	struct code_evidence_ledger *self = SP_NEW(struct code_evidence_ledger);

	self->seen = sp_map_new();
	self->located = sp_set_new();

	return self;
}

struct code_evidence_ledger *code_evidence_ledger_observe(struct code_evidence_ledger *self,
							   const char *name, const char *text)
{
	struct sp_vec *lines;
	size_t i, j;

	if (!name || !sp_set_has(code_evidence_grounding_tools(), name) || sp_empty(text))
		return self;

	lines = content_lines(text);

	for (i = 0; i < lines->len; i++) {
		struct content_line *line = lines->items[i];
		struct sp_strv *forms = normative_claims_identifiers_in(line->body);

		if (!sp_empty(line->path))
			sp_set_add(self->located, line->path);

		for (j = 0; forms && j < forms->len; j++) {
			const char *form = forms->items[j];
			const char *key = normative_claims_normalise(form);
			struct code_identifier *entry = sp_map_get(self->seen, key);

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

struct sp_set *code_evidence_ledger_identifiers(const struct code_evidence_ledger *self)
{
	struct sp_set *found = sp_set_new();
	size_t i;

	for (i = 0; i < self->seen->len; i++)
		sp_set_add(found, ((struct code_identifier *)self->seen->entries[i].value)->form);

	return found;
}

struct sp_set *code_evidence_ledger_files(const struct code_evidence_ledger *self)
{
	struct sp_set *found = sp_set_copy(self->located);
	size_t i;

	for (i = 0; i < self->seen->len; i++)
		sp_set_update(found,
			      ((struct code_identifier *)self->seen->entries[i].value)->files);

	return found;
}

bool code_evidence_ledger_knows(const struct code_evidence_ledger *self, const char *token)
{
	return sp_map_has(self->seen, normative_claims_normalise(token));
}

sp_val *code_evidence_ledger_provenance(const struct code_evidence_ledger *self)
{
	struct sp_strv *keys = sp_strv_sorted(sp_map_keys(self->seen));
	sp_val *found = spv_list();
	size_t i;

	for (i = 0; i < keys->len; i++)
		spv_append(found, code_identifier_to_val(sp_map_get(self->seen, keys->items[i])));

	return found;
}
