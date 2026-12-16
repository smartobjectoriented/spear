/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* What the history keeps of a turn that ended without its answer. */

#include <client/cli/cut_turn.h>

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
			      const char *reason)
{
	char *stripped = sp_strip(response);
	char *done;

	if (stripped[0])
		return stripped;

	if (!tool_log || !tool_log->len)
		return NULL;

	done = sp_cpslice(sp_join("\n", Strv::slice(tool_log, -3, SP_END)), 0, 1200);

	return sp_fmt("[turn cut: %s after %zu tool calls. Work already done this turn:\n%s\n]",
		      sp_or(reason, ""), tool_log->len, done);
}
