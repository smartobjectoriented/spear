/* SPDX-License-Identifier: Apache-2.0 */
/*
 * One-shot statistics on a SPEAR session the ChatGPT bridge drives: the
 * session picked, its recorded tool calls counted by status, and the summary
 * printed. It reads through the bridge's read-only tools and never acts.
 */

#include <client/bridge/bridge_stats.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_time.h>

#include <client/bridge/bridge_watch.h>

SP_EXC_DEFINE(StatsError, Exception);

/**
 * @brief Writes a value as text, None included.
 *
 * @param value  Any value; NULL is None.
 * @return The text a format would show.
 */

static char *text_of(const sp_val *value)
{
	return value ? spv_to_str(value) : sp_strdup("None");
}

/**
 * @brief Picks the session to show.
 *
 * The one named; else the newest running; else the newest at all.
 *
 * @param sessions   List of session dicts, as list_sessions gives them.
 * @param requested  A bridge session id; NULL to let it choose.
 * @return The session dict; NULL with a pending error.
 * @exception StatsError when the named session is not there, or the bridge
 *            has started none.
 */

sp_val *bridge_stats_select_session(const sp_val *sessions, const char *requested)
{
	sp_val *item, *found = NULL;

	if (requested) {
		SPV_LIST_FOREACH(sessions, item) {
			if (sp_streq(spv_get_str(item, "session"), requested))
				return item;
		}

		return static_cast<sp_val*>(sp_raise(&StatsError, "the bridge has no session %s", requested));
	}

	found = bridge_watch_newest_running(sessions);

	if (!found) {
		sp_val *best_key = NULL;

		SPV_LIST_FOREACH(sessions, item) {
			sp_val *key = spv_has(item, "started") ? spv_get(item, "started") :
								  spv_str("");

			if (!found || spv_cmp(key, best_key) > 0) {
				found = item;
				best_key = key;
			}
		}
	}

	if (!found)
		return static_cast<sp_val*>(sp_raise(&StatsError, "no bridge session: the bridge has started none"));

	return found;
}

/**
 * @brief Counts a session's recorded tool calls by their recorded status.
 *
 * Reads every page of the bridge's tool_results. A call without a status
 * counts under "no status recorded".
 *
 * @param client      The bridge's tools.
 * @param session     The bridge session id.
 * @param has_record  Set when any audit session is recorded for it.
 * @param total       Set to the number of calls.
 * @param counts      Set to a dict of status to count, in order of first
 *                    occurrence.
 * @return 0; -1 with a pending error.
 * @exception WatchError, BridgeUnreachable as client_call().
 * @exception JSONDecodeError when the pages do not join into JSON.
 */

int bridge_stats_tool_call_counts(struct client *client, const char *session,
				  bool *has_record, int64_t *total, sp_val **counts)
{
	struct sp_strv *pages = sp_strv_new();
	sp_val *cursor = spv_int(0);
	sp_val *recorded, *entry, *call;
	int64_t sum = 0;

	*counts = spv_dict();

	for (;;) {
		sp_val *arguments = spv_dict_of("session", spv_str(session), "cursor", cursor,
						"max_chars", spv_int(200000), NULL);
		sp_val *page = client_call(client, "tool_results", arguments);

		if (!page)
			return -1;

		sp_strv_push(pages, spv_has(page, "json") ? text_of(spv_get(page, "json")) : "");

		if (spv_has(page, "cursor"))
			cursor = spv_get(page, "cursor");

		if (!spv_truthy(spv_get(page, "more")))
			break;
	}

	recorded = sp_json_loads(sp_join("", pages));

	if (!recorded && sp_err())
		return -1;

	if (!spv_truthy(recorded))
		recorded = spv_list();

	SPV_LIST_FOREACH(recorded, entry) {
		SPV_LIST_FOREACH(spv_get(entry, "calls"), call) {
			sp_val *given = spv_get(call, "status");
			const char *status = spv_truthy(given) ? text_of(given) :
								 "no status recorded";

			spv_set_int(*counts, status, spv_get_int(*counts, status, 0) + 1);
			sum += 1;
		}
	}

	*has_record = spv_truthy(recorded);
	*total = sum;

	return 0;
}

/**
 * @brief Tells how long a session has run, from its recorded start.
 *
 * @param started  The recorded start, "YYYY-MM-DDTHH:MM:SS" local time.
 * @param state    The session's state.
 * @return "1h 02m 03s", "2m 03s" or "3s"; BRIDGE_STATS_UNAVAILABLE when the
 *         start cannot be read; NULL, with no error, for an exited session:
 *         its record keeps no end time.
 */

char *bridge_stats_elapsed(const sp_val *started, const sp_val *state)
{
	struct tm fields = { 0 };
	int64_t seconds, minutes, hours;
	double since, delta;

	if (sp_startswith(text_of(state), "exited"))
		return NULL;

	if (sp_time_strptime(text_of(started), "%Y-%m-%dT%H:%M:%S", &fields, NULL) < 0) {
		if (!sp_err_is(&ValueError) && !sp_err_is(&TypeError))
			return NULL;

		sp_err_clear();

		return sp_strdup(BRIDGE_STATS_UNAVAILABLE);
	}

	fields.tm_isdst = -1;
	since = sp_time_mktime(&fields);

	if (since == -1 && sp_err())
		return NULL;

	delta = sp_time_now() - since;
	seconds = delta > 0 ? (int64_t)delta : 0;
	hours = seconds / 60 / 60;
	minutes = seconds / 60 % 60;
	seconds %= 60;

	if (hours)
		return sp_fmt("%lldh %02lldm %02llds", (long long)hours, (long long)minutes,
			      (long long)seconds);

	if (minutes)
		return sp_fmt("%lldm %02llds", (long long)minutes, (long long)seconds);

	return sp_fmt("%llds", (long long)seconds);
}

/**
 * @brief Orders two status counts: the larger count first, then by name.
 *
 * @param a    First item, a [status, count] list.
 * @param b    Second item.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_count(const void *a, const void *b, void *ctx)
{
	int64_t left = spv_as_int(spv_at(static_cast<const sp_val*>(a), 1), 0), right = spv_as_int(spv_at(static_cast<const sp_val*>(b), 1), 0);

	if (left != right)
		return left > right ? -1 : 1;

	return strcmp(spv_as_str(spv_at(static_cast<const sp_val*>(a), 0)), spv_as_str(spv_at(static_cast<const sp_val*>(b), 0)));
}

/**
 * @brief Lays the summary out.
 *
 * @param record      The session dict.
 * @param has_record  Whether an audit session is recorded for it.
 * @param total       Number of recorded tool calls.
 * @param counts      Dict of status to count.
 * @return The lines, statuses by decreasing count then by name.
 */

struct sp_strv *bridge_stats_render(const sp_val *record, bool has_record, int64_t total,
				    const sp_val *counts)
{
	struct sp_strv *lines = sp_strv_new();
	char *running;

	sp_strv_push(lines, sp_cat("session   ", text_of(spv_get(record, "session")), NULL));
	sp_strv_push(lines, sp_cat("state     ", text_of(spv_get(record, "state")), NULL));
	sp_strv_push(lines, sp_cat("started   ", text_of(spv_get(record, "started")), NULL));
	running = bridge_stats_elapsed(spv_get(record, "started"), spv_get(record, "state"));

	if (!running)
		sp_strv_push(lines, "elapsed   " BRIDGE_STATS_UNAVAILABLE
			     " (the record keeps the start, not the end)");
	else if (sp_streq(running, BRIDGE_STATS_UNAVAILABLE))
		sp_strv_push(lines, "elapsed   " BRIDGE_STATS_UNAVAILABLE
			     " (no recorded start time)");
	else
		sp_strv_push(lines, sp_cat("elapsed   ", running, " since the start", NULL));

	sp_strv_push(lines, sp_cat("cwd       ", text_of(spv_get(record, "cwd")), NULL));
	sp_strv_push(lines, sp_cat("messages  ", text_of(spv_get(record, "messages_sent")),
				   " sent", NULL));

	if (!has_record) {
		sp_strv_push(lines, "tool calls  unavailable "
			     "(no recorded audit session for this bridge session)");
	} else if (total == 0) {
		sp_strv_push(lines, "tool calls  0 recorded");
	} else {
		struct sp_strv *parts = sp_strv_new();
		sp_val *items = spv_list(), *item;
		const char *status;
		sp_val *count;

		SPV_DICT_FOREACH(counts, status, count)
			spv_append(items, spv_list_of(2, spv_str(status), count));

		spv_sort(items, by_count, NULL);

		SPV_LIST_FOREACH(items, item)
			sp_strv_push(parts, sp_fmt("%lld %s", (long long)spv_as_int(spv_at(item, 1), 0),
						   spv_as_str(spv_at(item, 0))));

		sp_strv_push(lines, sp_fmt("tool calls  %lld recorded: %s", (long long)total,
					   sp_join(", ", parts)));
	}

	return lines;
}

/**
 * @brief Prints the summary of a session, or of the one selected for it.
 *
 * @param client   The bridge's tools.
 * @param session  A bridge session id; NULL to let it choose.
 * @param out      Where to print; NULL for the standard output.
 * @return 0; -1 with a pending error.
 * @exception StatsError as bridge_stats_select_session().
 * @exception WatchError, BridgeUnreachable as client_call().
 */

int bridge_stats_stats(struct client *client, const char *session, FILE *out)
{
	sp_val *listed, *sessions, *record, *counts;
	bool has_record = false;
	int64_t total = 0;

	out = out ? out : stdout;
	listed = client_call(client, "list_sessions", spv_dict());

	if (!listed)
		return -1;

	sessions = spv_get(listed, "bridge_sessions");
	record = bridge_stats_select_session(spv_truthy(sessions) ? sessions : spv_list(),
					     session);

	if (!record)
		return -1;

	if (bridge_stats_tool_call_counts(client, spv_get_str(record, "session"), &has_record,
					  &total, &counts) < 0)
		return -1;

	fputs(sp_cat(sp_join("\n", bridge_stats_render(record, has_record, total, counts)), "\n",
		     NULL),
	      out);

	return 0;
}

/**
 * @brief Runs "spear-connect stats".
 *
 * @param argc  Number of arguments, the program name included.
 * @param argv  [SESSION_ID] [--state-dir DIR] [--url URL].
 * @return 0; 1 on a statistics or bridge error; 2 on a usage error.
 */

int bridge_stats_main(int argc, char **argv)
{
	struct sp_args_parser_opt popts = {
		.prog = "spear-connect stats",
		.description = "One-shot statistics on a SPEAR session the bridge drives "
			       "(read-only).",
	};
	struct sp_args *parser = sp_args_new(&popts);
	const char *session, *state_dir, *url, *token;
	struct client *client;
	sp_val *args;

	sp_args_add(parser, "session", SP_TEMP(struct sp_args_opt, {
		.nargs = SP_ARGS_NARGS_OPTIONAL,
		.help = "a bridge session id; default: the newest running one, else the "
			"newest one at all" }));
	sp_args_add(parser, "--state-dir", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(sp_env_get("SPEAR_STATE_DIR", "/state")) }));
	sp_args_add(parser, "--url", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(sp_env_get("SPEAR_BRIDGE_URL", bridge_watch_default_url())) }));
	args = sp_args_parse_argv(parser, argc, argv);

	if (!args)
		return sp_args_exit_code();

	session = sp_args_get_str(args, "session");

	if (session && !sp_isalnum(sp_replace(session, "-", ""))) {
		sp_args_error(parser, "a session id is letters and digits");

		return sp_args_exit_code();
	}

	state_dir = sp_args_get_str(args, "state_dir");
	url = sp_args_get_str(args, "url");
	token = bridge_watch_load_token(state_dir);

	if (token) {
		client = client_new(url, token);

		if (bridge_stats_stats(client, session, NULL) == 0)
			return 0;
	}

	if (sp_err_is(&StatsError) || sp_err_is(&WatchError)) {
		fprintf(stderr, "spear-connect stats: %s\n", sp_err_msg());
		sp_err_clear();

		return 1;
	}

	return 1;
}
