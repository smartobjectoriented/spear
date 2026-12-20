/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Commands SPEARKA answers itself, from the coding core's terminal.
 *
 * The core's surface is six tools and stays six. What a turn may reach beyond
 * them (external capabilities, the workspace's recorded knowledge) it reaches
 * with one command that the control plane answers and never hands to a shell.
 *
 * A name is recognised lexically, without parsing the shell: where a shell
 * would run it, that is as the command's first word, or as the first word
 * after a control operator, a newline, an opening parenthesis, a backquote or
 * "$(". Anywhere else (an argument to grep, a path such as ./spearka-knowledge)
 * it is ordinary text and the command an ordinary one. Once recognised, the
 * command is answered, with a result or a refusal, whatever is wrong with it:
 * it must stand alone on one line under a size bound, and its words are split
 * with punctuation kept apart, never expanded.
 */

#ifndef HARNESS_HOST_COMMANDS_H
#define HARNESS_HOST_COMMANDS_H

#include <common/sp.h>

class CommandOutcome;

/**
 * @brief Gives the names of the host commands.
 *
 * "spearka-capability", "spearka-knowledge" and "spearka-status".
 *
 * @return The shared list: do not modify it.
 */

const Strv *host_commands_names(void);

/**
 * @brief Longest command answered, in code points; arguments are at most one
 *        JSON object.
 */

#define HOST_COMMANDS_MAX_COMMAND_CHARS 65536

/**
 * @brief Finds the host command a terminal command addresses.
 *
 * When several names appear where a shell would run them, the one that comes
 * first in the text wins.
 *
 * @param command  The terminal command; NULL reads as "".
 * @return One of host_commands_names(), or NULL for an ordinary command.
 */

const char *host_commands_recognised(const char *command);

/**
 * @brief Splits one plain host command into its words.
 *
 * The words are split as a shell would quote them, with the characters
 * `;&|()<>` kept apart, and nothing is expanded. The command must be no
 * longer than HOST_COMMANDS_MAX_COMMAND_CHARS, hold no line break, start with
 * @p name and contain no word made of punctuation alone.
 *
 * @param command  The terminal command.
 * @param name     The host command it was recognised as.
 * @param problem  Receives "" with the words, or why this is not one plain
 *                 @p name command.
 * @return The words, @p name first; an empty list when @p problem is set.
 */

Strv *host_commands_words(const char *command, const char *name,
				    const char **problem);

/**
 * @brief Wraps an answer in the session format the core's terminal reads.
 *
 * An exit code, the output's size and the output, and no change of directory.
 *
 * @param code  Exit code of the answer.
 * @param text  What the model reads.
 * @return An "ok" outcome carrying the framed answer and @p code.
 */

CommandOutcome *host_commands_session_outcome(int64_t code, const char *text);

#endif
