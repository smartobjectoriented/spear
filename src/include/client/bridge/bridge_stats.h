/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * One-shot statistics on a SPEARKA session the ChatGPT bridge drives.
 *
 * Prints, and exits: the session's id, its state, its recorded start, how
 * long it has run while it is not exited (the record keeps the start, not
 * the end), the messages the bridge sent to it, and its recorded tool calls,
 * counted by their recorded status. Without a session id it shows the newest
 * one still running, or the newest one at all when none is running.
 *
 * It reads, and never acts: list_sessions and tool_results, the bridge's
 * read-only tools, over its loopback endpoint and with its token. What the
 * record does not keep (an end time, a per-model time, any token usage) is
 * labelled unavailable, never guessed.
 */

#ifndef BRIDGE_BRIDGE_STATS_H
#define BRIDGE_BRIDGE_STATS_H

#include <common/sp.h>

class Client;

/**
 * @brief What is printed for a figure the record does not keep.
 */

#define BRIDGE_STATS_UNAVAILABLE "unavailable"

/**
 * @brief No session can be shown.
 */

SP_EXC_DECLARE(StatsError);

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

sp_val *bridge_stats_select_session(const sp_val *sessions, const char *requested);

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
 * @exception WatchError, BridgeUnreachable as Client::get_call().
 * @exception JSONDecodeError when the pages do not join into JSON.
 */

int bridge_stats_tool_call_counts(Client *client, const char *session,
				  bool *has_record, int64_t *total, sp_val **counts);

/**
 * @brief Tells how long a session has run, from its recorded start.
 *
 * @param started  The recorded start, "YYYY-MM-DDTHH:MM:SS" local time.
 * @param state    The session's state.
 * @return "1h 02m 03s", "2m 03s" or "3s"; BRIDGE_STATS_UNAVAILABLE when the
 *         start cannot be read; NULL, with no error, for an exited session:
 *         its record keeps no end time.
 */

char *bridge_stats_elapsed(const sp_val *started, const sp_val *state);

/**
 * @brief Lays the summary out.
 *
 * @param record      The session dict.
 * @param has_record  Whether an audit session is recorded for it.
 * @param total       Number of recorded tool calls.
 * @param counts      Dict of status to count.
 * @return The lines, statuses by decreasing count then by name.
 */

Strv *bridge_stats_render(const sp_val *record, bool has_record, int64_t total,
				    const sp_val *counts);

/**
 * @brief Prints the summary of a session, or of the one selected for it.
 *
 * @param client   The bridge's tools.
 * @param session  A bridge session id; NULL to let it choose.
 * @param out      Where to print; NULL for the standard output.
 * @return 0; -1 with a pending error.
 * @exception StatsError as bridge_stats_select_session().
 * @exception WatchError, BridgeUnreachable as Client::get_call().
 */

int bridge_stats_stats(Client *client, const char *session, FILE *out);

/**
 * @brief Runs "spearka-connect stats".
 *
 * @param argc  Number of arguments, the program name included.
 * @param argv  [SESSION_ID] [--state-dir DIR] [--url URL].
 * @return 0; 1 on a statistics or bridge error; 2 on a usage error.
 */

int bridge_stats_main(int argc, char **argv);

#endif
