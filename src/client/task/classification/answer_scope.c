/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What the current message asked for, and therefore what to go and look at.
 *
 * Scope is read from the message in front of us. A turn inherits the previous
 * turn's subject only when it cannot be understood without it, and a turn
 * that asked about the document is offered neither the tools that read a
 * working tree nor the project's own material from earlier turns.
 */

#include <client/task/classification/answer_scope.h>

#include <client/harness/tool_registry.h>
#include <client/models/model_backend.h>

/*
 * Something local: a working tree, its files, the things in them.
 * Deliberately ordinary words, no project's own symbol names.
 */

#define LOCAL_SUBJECT \
	sp_re_compile( \
		"\\b(?:implementation|implementations|code|codebase|source|sources|reposi" \
		"tory|repositories|repo|file|files|module|modules|function|functions|meth" \
		"od|methods|class|classes|script|scripts|program|build|tests?|driver|firm" \
		"ware|encoder|decoder|parser|implémentation|impl[ée]menter|fichiers?|fonc" \
		"tions?|our\\s+\\w+|this\\s+project|the\\s+project)\\b", \
		SP_RE_I)

#define CODE_SHAPED \
	sp_re_compile( \
		"(?<![\\w.])[\\w/-]{2,}\\.(?:c|h|cc|cpp|cxx|hh|hpp|py|rs|go|js|ts|java|kt" \
		"|sh|S|s|ld|lds|dts|dtsi|cmake|mk|bb|bbappend|bbclass|conf|ya?ml|json|tom" \
		"l|ini)\\b|\\b[A-Za-z_]\\w*\\(\\)|\\b(?:Makefile|CMakeLists\\.txt|Kconfig" \
		"|Dockerfile)\\b", \
		0)

/*
 * The document, as the thing being asked about. Measuring something against
 * the document ("does that comply") names it as surely as saying its name.
 */

#define DOCUMENT_SUBJECT \
	sp_re_compile( \
		"\\b(?:standard|specification|spec|clause|rule|rules|provision|provisions" \
		"|requirement|requirements|normative|norme|exigences?|compl(?:y|ies|iant|" \
		"iance)|conform(?:s|ant|ance|e)?)\\b(?!\\.\\w)", \
		SP_RE_I)

/*
 * A message that cannot be read on its own. Only counted at the start of the
 * message, where a referent stands in for the thing just discussed;
 * mid-sentence "that" is usually a conjunction.
 */

#define REFERENT \
	sp_re_compile( \
		"^\\s*(?:and\\s+|but\\s+|so\\s+|then\\s+)?(?:what\\s+about|how\\s+about|d" \
		"oes\\s+(?:that|it|this)|is\\s+(?:that|it|this)|are\\s+(?:those|these)|(?" \
		":that|it|this|these|those|its|their)\\b)", \
		SP_RE_I)

/*
 * Asking for something to be changed is asking about a working tree,
 * whatever else the sentence mentions.
 */

#define CHANGE \
	sp_re_compile( \
		"\\b(?:implement|implements?|add|change|fix|modify|update|refactor|rewrit" \
		"e|patch|correct|migrate|rename|delete|remove)\\b", \
		SP_RE_I)

/*
 * An explicit request about the agent itself is not a request about the
 * project from which it happens to be invoked. Not inferred from a generic
 * "improve" or "your" alone.
 */

#define SELF_IMPROVEMENT \
	sp_re_compile( \
		"\\b(?:improve|upgrade|fix|enhance|optimi[sz]e|am[ée]liorer|corriger)\\s+" \
		"(?:yourself|your own (?:search|web|tools?|harness|agent|code|runtime)|to" \
		"i[- ]m[êe]me|tes propres (?:outils|capacit[ée]s))\\b", \
		SP_RE_I)

#define EXPLICIT_HISTORY \
	sp_re_compile( \
		"\\b(?:previous|earlier|last (?:turn|task|session|search)|above|pr[ée]c[é" \
		"e]dent[es]?|derni[èe]re (?:recherche|session)|ci-dessus)\\b", \
		SP_RE_I)

/*
 * The machine payload a finished turn appends to what the operator typed:
 * the transcript of what its tools returned. It is neither something a
 * person said nor something the model concluded.
 */

#define TOOL_TRANSCRIPT \
	sp_re_compile( \
		"\\n\\n\\[Tools executed during this turn.*", \
		SP_RE_S)

/**
 * @brief Pattern of a name only a working tree has.
 *
 * A file, by its extension, or a function, by its call: syntax rather than
 * vocabulary, so it holds for any codebase. A one-letter stem is not a file.
 *
 * @return The compiled pattern, shared and never modified.
 */

const struct sp_re *answer_scope_code_shaped(void)
{
	return CODE_SHAPED;
}

/**
 * @brief Categories of the tools that reach a working tree.
 *
 * @return The category values ("command", "file_read", "file_write"), shared
 *         and never modified.
 */

const struct sp_set *answer_scope_local_categories(void)
{
	static struct sp_set *categories;

	if (!categories)
		categories = sp_set_of(tool_category_str(TOOL_CATEGORY_COMMAND),
				       tool_category_str(TOOL_CATEGORY_FILE_READ),
				       tool_category_str(TOOL_CATEGORY_FILE_WRITE), NULL);

	return categories;
}

/**
 * @brief Tells whether a message asks the agent to improve itself, on its own.
 *
 * An explicit request about the agent is not a request about the project it
 * is invoked from. It does not count when the message points back at an
 * earlier turn or names history.
 *
 * @param message  The operator's message; NULL reads as "".
 * @return true when the message stands alone and is about the agent itself.
 */

bool answer_scope_standalone_self_improvement(const char *message)
{
	const char *text = sp_strip(message);

	return sp_re_search(SELF_IMPROVEMENT, text) && !sp_re_match(REFERENT, text) &&
	       !sp_re_search(EXPLICIT_HISTORY, text);
}

/**
 * @brief Gives the scope of this turn, from its own words.
 *
 * @param message         The operator's message; NULL reads as "".
 * @param prior           Scope of the previous turn, consulted only where the
 *                        message refers back instead of naming its subject;
 *                        NULL when there is none.
 * @param standard_bound  A document is bound to the session: a message naming
 *                        no subject is then about that document.
 * @param project_bound   The session runs in a project of a declared family:
 *                        a message naming no subject is then about its tree.
 * @return One of the ANSWER_SCOPE_* names, or `prior` itself when the message
 *         only refers back.
 */

const char *answer_scope_of(const char *message, const char *prior, bool standard_bound,
			    bool project_bound)
{
	const char *text = sp_strip(message);
	bool local, document, refers_back;

	if (!standard_bound && answer_scope_standalone_self_improvement(text))
		return ANSWER_SCOPE_GENERAL;

	local = sp_re_search(LOCAL_SUBJECT, text) || sp_re_search(CHANGE, text) ||
		sp_re_search(CODE_SHAPED, text);
	document = sp_re_search(DOCUMENT_SUBJECT, text) != NULL;
	refers_back = !sp_empty(prior) && sp_re_match(REFERENT, text);

	/*
	 * A message that points at the last turn is about whatever that was,
	 * even when it also names the document: the thing it points at is not
	 * in this sentence.
	 */

	if (refers_back && (sp_streq(prior, ANSWER_SCOPE_IMPLEMENTATION) ||
			    sp_streq(prior, ANSWER_SCOPE_MIXED)))
		return document ? ANSWER_SCOPE_MIXED : prior;

	if (local && document)
		return ANSWER_SCOPE_MIXED;

	if (local)
		return ANSWER_SCOPE_IMPLEMENTATION;

	if (document)
		return ANSWER_SCOPE_NORMATIVE;

	if (refers_back)
		return prior;

	/*
	 * Names no subject of its own. With a document bound, that is a
	 * question about the document; in a project of a declared family,
	 * about its tree; otherwise there is nothing for this to mean.
	 */

	if (standard_bound)
		return ANSWER_SCOPE_NORMATIVE;

	return project_bound ? ANSWER_SCOPE_IMPLEMENTATION : ANSWER_SCOPE_GENERAL;
}

/**
 * @brief Tells whether a message can be read without the turn before it.
 *
 * @param message  The operator's message; NULL reads as "".
 * @return false when the message opens on a referent ("does that ...").
 */

bool answer_scope_self_contained(const char *message)
{
	return !sp_re_match(REFERENT, sp_strip(message));
}

/**
 * @brief Gives what was actually said, without the appended tool transcript.
 *
 * @param text  A stored user message; NULL reads as "".
 * @return The text up to the transcript marker.
 */

char *answer_scope_spoken_part(const char *text)
{
	return sp_re_sub(TOOL_TRANSCRIPT, "", sp_or(text, ""), 0);
}

/**
 * @brief Tells whether the prior turns' payload is kept from this turn.
 *
 * @param scope           Scope of the turn (answer_scope_of()).
 * @param standard_bound  A document is bound to the session.
 * @param self_contained  The message stands on its own words
 *                        (answer_scope_self_contained()); true by default.
 * @return true on a self-contained normative turn with a bound document.
 */

bool answer_scope_withholds_history_payload(const char *scope, bool standard_bound,
					    bool self_contained)
{
	return standard_bound && sp_streq(scope, ANSWER_SCOPE_NORMATIVE) && self_contained;
}

/**
 * @brief Gives the prior exchange, as far as this turn may use it.
 *
 * History for interpretation is not history for evidence: on a turn that
 * stands on its own words and asks about the document, the exchanges that
 * were about the project's code are replaced by the elided markers and the
 * tool transcripts are cut from every user message.
 *
 * @param history         List of {"role", "content"} dicts; NULL reads as
 *                        empty.
 * @param scope           Scope of the turn (answer_scope_of()).
 * @param standard_bound  A document is bound to the session.
 * @param self_contained  The message stands on its own words; true by
 *                        default.
 * @return A new list: the same messages when nothing is withheld, else new
 *         {"role", "content"} dicts.
 */

sp_val *answer_scope_carried(const sp_val *history, const char *scope, bool standard_bound,
			     bool self_contained)
{
	sp_val *kept = spv_list();
	sp_val *message, *role, *content;
	const char *said, *exchange;

	/*
	 * Whether the exchange currently being read was about the project's
	 * code. An assistant message belongs to the question it answered.
	 */

	bool local_exchange = false;

	if (!answer_scope_withholds_history_payload(scope, standard_bound, self_contained)) {
		SPV_LIST_FOREACH(history, message)
			spv_append(kept, message);

		return kept;
	}

	SPV_LIST_FOREACH(history, message) {
		role = spv_get(message, "role");
		content = spv_get(message, "content");

		if (!spv_truthy(content))
			content = spv_str("");

		if (sp_streq(spv_as_str(role), "user")) {
			said = answer_scope_spoken_part(spv_as_str(content));
			exchange = answer_scope_of(said, NULL, standard_bound, false);
			local_exchange = sp_streq(exchange, ANSWER_SCOPE_IMPLEMENTATION) ||
					 sp_streq(exchange, ANSWER_SCOPE_MIXED);
			spv_append(kept, spv_dict_of("role", role, "content",
						     spv_str(local_exchange ?
							     ANSWER_SCOPE_ELIDED_ASK : said),
						     NULL));
		} else {
			spv_append(kept, spv_dict_of("role", role, "content",
						     local_exchange ?
						     spv_str(ANSWER_SCOPE_ELIDED_REPLY) : content,
						     NULL));
		}
	}

	return kept;
}

/**
 * @brief Tells whether the tools that read a working tree are kept from this turn.
 *
 * @param scope           Scope of the turn (answer_scope_of()).
 * @param standard_bound  A document is bound to the session.
 * @return true on a normative turn with a bound document.
 */

bool answer_scope_withholds_local_tools(const char *scope, bool standard_bound)
{
	return standard_bound && sp_streq(scope, ANSWER_SCOPE_NORMATIVE);
}

/**
 * @brief Gives the tools this turn puts on the table.
 *
 * @param tools           Vector of `struct tool_spec *`.
 * @param scope           Scope of the turn (answer_scope_of()).
 * @param standard_bound  A document is bound to the session.
 * @return `tools` itself when nothing is withheld, else a new vector without
 *         the tools of a local category.
 */

struct sp_vec *answer_scope_offered(struct sp_vec *tools, const char *scope, bool standard_bound)
{
	const struct sp_set *local = answer_scope_local_categories();
	struct sp_vec *kept;
	struct tool_spec *tool;
	size_t i;

	if (!answer_scope_withholds_local_tools(scope, standard_bound))
		return tools;

	kept = sp_vec_new();

	for (i = 0; tools && i < tools->len; i++) {
		tool = SP_VEC_AT(struct tool_spec, tools, i);

		if (!tool || !sp_set_has(local, tool_category_str(tool->category)))
			sp_vec_push(kept, tool);
	}

	return kept;
}

/**
 * @brief Gives what the operator actually typed, oldest first.
 *
 * Harness-authored turns carry the user role too and are left out, so a nudge
 * cannot decide the scope of a question nobody asked.
 *
 * @param conversation  Vector of `struct conversation_message *`; NULL reads
 *                      as empty.
 * @return One string per operator message, its text blocks joined by "\n".
 */

struct sp_strv *answer_scope_operator_messages(const struct sp_vec *conversation)
{
	struct sp_strv *said = sp_strv_new();
	struct sp_strv *parts;
	struct conversation_message *message;
	struct content_block *block;
	const char *text;
	size_t i, j;

	for (i = 0; conversation && i < conversation->len; i++) {
		message = SP_VEC_AT(struct conversation_message, conversation, i);

		if (!message || !sp_streq(message->role, "user"))
			continue;

		if (message->authored_by && !sp_streq(message->authored_by, "operator"))
			continue;

		parts = sp_strv_new();

		for (j = 0; message->content && j < message->content->len; j++) {
			block = SP_VEC_AT(struct content_block, message->content, j);

			if (!block || block->kind != CONTENT_BLOCK_TEXT)
				continue;

			text = ((struct text_block *)block)->text;

			if (!sp_empty(text))
				sp_strv_push(parts, text);
		}

		if (parts->len)
			sp_strv_push(said, sp_join("\n", parts));
	}

	return said;
}

/**
 * @brief Gives the scope of the turn before this one, read from the conversation.
 *
 * @param conversation    Vector of `struct conversation_message *`; NULL reads
 *                        as empty.
 * @param standard_bound  A document is bound to the session.
 * @param project_bound   The session runs in a project of a declared family.
 * @return The scope of the operator message before the last one; NULL when
 *         the operator has said fewer than two things.
 */

const char *answer_scope_prior_scope(const struct sp_vec *conversation, bool standard_bound,
				     bool project_bound)
{
	struct sp_strv *said = answer_scope_operator_messages(conversation);

	if (said->len < 2)
		return NULL;

	return answer_scope_of(sp_strv_at(said, -2), NULL, standard_bound, project_bound);
}
