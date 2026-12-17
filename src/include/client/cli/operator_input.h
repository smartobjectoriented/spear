/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Operator input outside the agent loop: !commands, hints, completion.
 */

#ifndef CLI_OPERATOR_INPUT_H
#define CLI_OPERATOR_INPUT_H

#include <common/sp.h>

/**
 * @brief Prompt of the input line.
 *
 * The escape sequences sit between the markers that keep the line editor from
 * counting them as visible characters.
 */

#define OPERATOR_INPUT_PROMPT "\001\033[1m\002> \001\033[0m\002"

/**
 * @brief Names a registered corpus the question mentions but the tools are not in.
 *
 * Strictly informational: no phrase in a question may move where writes land.
 * Longest name first, and once per name per session.
 *
 * @param user_input  The operator's message.
 * @param projects    The corpus registry: a dict of name to specification dict.
 * @param current     Name of the session's corpus.
 * @return The hint, or NULL when there is nothing to say.
 */

char *operator_input_corpus_mention_hint(const char *user_input, const sp_val *projects,
					 const char *current);

/**
 * @brief Runs the tool a message plainly asks for, before the model sees it.
 *
 * Recognises a web search, a reference to a past conversation, a question
 * about a latest release, and a request to read, list, search or fix a file.
 *
 * @param user_msg     The operator's message.
 * @param collection   The session's retrieval set (CorpusSearchCorpus *);
 *                     not consulted.
 * @param description  Receives a one-line description of what was run; NULL
 *                     when nothing was.
 * @return The text to add to the model's context; NULL when nothing was
 *         recognised, or with a pending error.
 */

char *operator_input_auto_detect_and_run(const char *user_msg, const Vec *collection,
					 char **description);

/**
 * @brief Tells a real interactive terminal from a bridge or piped input.
 *
 * Only such a terminal may select the local shell route.
 *
 * @return True on a terminal at both ends, outside a bridge session.
 */

bool operator_input_local_operator_terminal(void);

/**
 * @brief Dispatches an explicit operator command; the default route is agent policy.
 *
 * @param cmd_line     The line, its leading `!` included.
 * @param local_shell  The caller allows the local shell; honoured on a local
 *                     operator terminal only.
 * @return What the command produced, for the model's context; NULL when it
 *         produced nothing to carry, or with a pending error.
 */

char *operator_input_handle_bang_command(const char *cmd_line, bool local_shell);

/**
 * @brief The session's slash commands, as the banner lists them and Tab completes them.
 *
 * @return The commands, in display order.
 */

const Strv *operator_input_session_commands(void);

/**
 * @brief The operator-only slash commands.
 *
 * @return The commands, in display order.
 */

const Strv *operator_input_operator_commands(void);

/**
 * @brief What Tab offers for the word being typed.
 *
 * Only commands are completed: anything else is a question to the model, and
 * a completion there would be a guess at what the user means.
 *
 * @param line  The input line up to the cursor.
 * @param text  The word being typed at its end.
 * @return The candidates; NULL with a pending error.
 */

Strv *operator_input_completion_candidates(const char *line, const char *text);

/**
 * @brief File the input history is kept in, under the state directory.
 *
 * @return Its path.
 */

const char *operator_input_input_history(void);

/**
 * @brief Sets up line editing: history kept across sessions, Tab completion.
 */

void operator_input_init_readline(void);

#endif
