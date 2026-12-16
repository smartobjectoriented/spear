/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

const Set *code_evidence_grounding_tools(void)
{
	static Set *tools;

	if (!tools)
		tools = Set::of("read_file", "search_corpus", "bash", NULL);

	return tools;
}

/**
 * @brief Gives the lines of a tool result that are content, with their file if named.
 *
 * @param text  The tool result; NULL reads as "".
 * @return The lines (struct content_line *), in order.
 */

static Vec *content_lines(const char *text)
{
	Vec *found = Vec::create();
	Strv *lines = sp_splitlines(text, false);
	size_t i;

	for (i = 0; i < lines->len; i++) {
		const char *line = lines->items[i];
		Match *located = (Re::compile(LOCATED, 0))->match(line);
		struct content_line *item;

		if (located) {
			item = SP_NEW(struct content_line);
			item->path = Match::named(located, "path");
			item->body = Match::named(located, "body");
			found->push(item);
			continue;
		}

		/*
		 * A bare path is a listing. Checked after the located form, so
		 * `src/a.c:12:x` is read as content and `src/a.c` is not.
		 */

		if (sp_empty(sp_strip(line)) || (Re::compile(LISTED, 0))->match(line))
			continue;

		item = SP_NEW(struct content_line);
		item->path = "";
		item->body = (Re::compile(EMBEDDED_PATH, 0))->sub(" ", line, 0);
		found->push(item);
	}

	return found;
}

/**
 * @brief Creates an identifier seen nowhere yet.
 *
 * @param form  The spelling as the tool result printed it.
 * @return The identifier, with empty `files` and `tools`.
 */

CodeIdentifier *CodeIdentifier::create(const char *form)
{
	CodeIdentifier *self = SP_NEW(CodeIdentifier);

	self->form = form;
	self->files = Set::create();
	self->tools = Set::create();

	return self;
}

/**
 * @brief Gives the audit form of one identifier.
 *
 * @return A dict with "identifier", then "files" and "tools" as sorted lists.
 */

sp_val *CodeIdentifier::to_val() const
{
	return spv_dict_of("identifier", spv_str(this->form),
			   "files", spv_from_strv(this->files->sorted()),
			   "tools", spv_from_strv(this->tools->sorted()), NULL);
}

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

CodeEvidenceLedger *CodeEvidenceLedger::create()
{
	CodeEvidenceLedger *self = SP_NEW(CodeEvidenceLedger);

	self->seen = Map::create();
	self->located = Set::create();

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
 * @param name  Tool that produced the result.
 * @param text  The result; NULL or "" records nothing.
 * @return `self`.
 */

CodeEvidenceLedger *CodeEvidenceLedger::observe(const char *name, const char *text)
{
	Vec *lines;
	size_t i, j;

	if (!name || !Set::has(code_evidence_grounding_tools(), name) || sp_empty(text))
		return this;

	lines = content_lines(text);

	for (i = 0; i < lines->len; i++) {
		struct content_line *line = static_cast<struct content_line*>(lines->items[i]);
		Strv *forms = normative_claims_identifiers_in(line->body);

		if (!sp_empty(line->path))
			Set::add(this->located, line->path);

		for (j = 0; forms && j < forms->len; j++) {
			const char *form = forms->items[j];
			const char *key = normative_claims_normalise(form);
			CodeIdentifier *entry = static_cast<CodeIdentifier*>(this->seen->get(key));

			if (!entry) {
				entry = CodeIdentifier::create(form);
				this->seen->set(key, entry);
			}

			Set::add(entry->tools, name);

			if (!sp_empty(line->path))
				Set::add(entry->files, line->path);
		}
	}

	return this;
}

/**
 * @brief Gives the spellings, for the identifier check to permit.
 *
 * @return The `form` of every identifier seen.
 */

Set *CodeEvidenceLedger::identifiers() const
{
	Set *found = Set::create();
	size_t i;

	for (i = 0; i < this->seen->len; i++)
		Set::add(found, ((CodeIdentifier *)this->seen->entries[i].value)->form);

	return found;
}

/**
 * @brief Gives the files whose content a tool result named, line by line.
 *
 * Every `path:line:body` a result carried is content of that file, whatever
 * the call's arguments named.
 *
 * @return `located` plus the files of every identifier.
 */

Set *CodeEvidenceLedger::files() const
{
	Set *found = this->located->copy();
	size_t i;

	for (i = 0; i < this->seen->len; i++)
		found->update(
			      ((CodeIdentifier *)this->seen->entries[i].value)->files);

	return found;
}

/**
 * @brief Tells whether a name was put in front of the model this turn.
 *
 * @param token  The name, in any spelling the normalisation folds together.
 * @return true when its normalised spelling was seen.
 */

bool CodeEvidenceLedger::knows(const char *token) const
{
	return this->seen->has(normative_claims_normalise(token));
}

/**
 * @brief Gives the audit's record, ordered so two runs write the same bytes.
 *
 * @return A list of CodeIdentifier::to_val() dicts, by sorted normalised spelling.
 */

sp_val *CodeEvidenceLedger::provenance() const
{
	Strv *keys = (Map::keys(this->seen))->sorted();
	sp_val *found = spv_list();
	size_t i;

	for (i = 0; i < keys->len; i++)
		spv_append(found, (static_cast<const CodeIdentifier*>(this->seen->get(keys->items[i])))->to_val());

	return found;
}
