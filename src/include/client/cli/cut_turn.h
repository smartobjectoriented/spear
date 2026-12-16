/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* What the history keeps of a turn that ended without its answer. */

#ifndef CLI_CUT_TURN_H
#define CLI_CUT_TURN_H

#include <common/sp.h>

/**
 * @brief Gives the assistant entry a cut or interrupted turn leaves.
 *
 * Without one, the next turn starts from nothing and /fix finds no exchange
 * to correct, though a turn that ran many tool calls and concluded nothing is
 * the one most worth a correction.
 *
 * @param response  What the turn had answered so far; NULL reads as "".
 * @param tool_log  One line per tool call of the turn; NULL reads as empty.
 * @param reason    Why the turn ended, quoted in the entry.
 * @return The stripped response when it is not blank; else a note naming the
 *         reason, the number of tool calls and the last three log lines
 *         (1200 characters at most); NULL when the turn left neither.
 */

char *cut_turn_cut_turn_reply(const char *response, const Strv *tool_log,
			      const char *reason);

#endif
