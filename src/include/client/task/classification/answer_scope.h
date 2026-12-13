/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What the current message asked for, and therefore what to go and look at.
 *
 * A conversation accumulates subjects, and a question about the standard asked
 * after a morning in a codebase gets answered with the codebase. So scope is
 * read from the message in front of us: history still resolves what the
 * message means, but a turn inherits the previous turn's subject only when it
 * cannot be understood without it.
 *
 * Enforcement is by what is offered: on a turn that asked about the document,
 * the tools that read a working tree are not on the table, and neither is the
 * project's own material from earlier turns.
 */

#ifndef TASK_CLASSIFICATION_ANSWER_SCOPE_H
#define TASK_CLASSIFICATION_ANSWER_SCOPE_H

#include <common/sp.h>
#include <common/sp_re.h>

struct tool_spec;
struct conversation_message;

/**
 * @brief What a turn is asking to be told about: the names a scope takes.
 */

#define ANSWER_SCOPE_NORMATIVE "NORMATIVE"
#define ANSWER_SCOPE_IMPLEMENTATION "IMPLEMENTATION"
#define ANSWER_SCOPE_MIXED "MIXED"
#define ANSWER_SCOPE_GENERAL "GENERAL"

/**
 * @brief What a withheld exchange is replaced by.
 *
 * Says that an exchange happened and what kind of thing it was, and quotes
 * nothing an answer could be built out of.
 */

#define ANSWER_SCOPE_ELIDED_ASK "[an earlier turn about this project's own code]"
#define ANSWER_SCOPE_ELIDED_REPLY                                              \
	"[the answer to it, not repeated here: it described this "             \
	"project's code and is not evidence about the document]"

/**
 * @brief Pattern of a name only a working tree has.
 *
 * A file, by its extension, or a function, by its call: syntax rather than
 * vocabulary, so it holds for any codebase. A one-letter stem is not a file.
 *
 * @return The compiled pattern, shared and never modified.
 */

const struct sp_re *answer_scope_code_shaped(void);

/**
 * @brief Categories of the tools that reach a working tree.
 *
 * @return The category values ("command", "file_read", "file_write"), shared
 *         and never modified.
 */

const struct sp_set *answer_scope_local_categories(void);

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

bool answer_scope_standalone_self_improvement(const char *message);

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
			    bool project_bound);

/**
 * @brief Tells whether a message can be read without the turn before it.
 *
 * @param message  The operator's message; NULL reads as "".
 * @return false when the message opens on a referent ("does that ...").
 */

bool answer_scope_self_contained(const char *message);

/**
 * @brief Gives what was actually said, without the appended tool transcript.
 *
 * @param text  A stored user message; NULL reads as "".
 * @return The text up to the transcript marker.
 */

char *answer_scope_spoken_part(const char *text);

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
					    bool self_contained);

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
			     bool self_contained);

/**
 * @brief Tells whether the tools that read a working tree are kept from this turn.
 *
 * @param scope           Scope of the turn (answer_scope_of()).
 * @param standard_bound  A document is bound to the session.
 * @return true on a normative turn with a bound document.
 */

bool answer_scope_withholds_local_tools(const char *scope, bool standard_bound);

/**
 * @brief Gives the tools this turn puts on the table.
 *
 * @param tools           Vector of `struct tool_spec *`.
 * @param scope           Scope of the turn (answer_scope_of()).
 * @param standard_bound  A document is bound to the session.
 * @return `tools` itself when nothing is withheld, else a new vector without
 *         the tools of a local category.
 */

struct sp_vec *answer_scope_offered(struct sp_vec *tools, const char *scope, bool standard_bound);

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

struct sp_strv *answer_scope_operator_messages(const struct sp_vec *conversation);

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
				     bool project_bound);

#endif
