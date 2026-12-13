/* SPDX-License-Identifier: Apache-2.0 */
/* What the history keeps of a turn that ended without its answer. */

#include "cli/cut_turn.h"

char *cut_turn_cut_turn_reply(const char *response, const struct sp_strv *tool_log,
			      const char *reason)
{
	char *stripped = sp_strip(response);
	char *done;

	if (stripped[0])
		return stripped;

	if (!tool_log || !tool_log->len)
		return NULL;

	done = sp_cpslice(sp_join("\n", sp_strv_slice(tool_log, -3, SP_END)), 0, 1200);

	return sp_fmt("[turn cut: %s after %zu tool calls. Work already done this turn:\n%s\n]",
		      sp_or(reason, ""), tool_log->len, done);
}
