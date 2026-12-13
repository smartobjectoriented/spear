/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the turn tracker: its events, its journal and its description. */

#include <stdlib.h>
#include <time.h>

#include <client/bridge/bridge_events.h>
#include <common/sp_test.h>

/**
 * @brief A clock that always says "T".
 *
 * @param ctx     Unused.
 * @param moment  Unused.
 * @return "T".
 */

static char *fixed_clock(void *ctx, const sp_val *moment)
{
	return sp_strdup("T");
}

/**
 * @brief Counts the events a sink is given.
 *
 * @param ctx    An int counter.
 * @param event  The event.
 */

static void count_sink(void *ctx, sp_val *event)
{
	(*(int *)ctx)++;
}

/**
 * @brief Timestamps name the local zone, with a colon in its offset.
 */

static void test_stamp(void)
{
	setenv("TZ", "Europe/Zurich", 1);
	tzset();
	SP_EXPECT_STR(bridge_events_stamp(spv_int(1700000000)), "2023-11-14T23:13:20+01:00");
	SP_EXPECT_STR(bridge_events_stamp(spv_float(1690000000.5)), "2023-07-22T06:26:40+02:00");
	SP_EXPECT_STR(bridge_events_make_event_id("s1", 3), "spear.turn.finished:s1:3");
}

/**
 * @brief One event per opened turn, the interrupt mark, the bounded journal.
 */

static void test_tracker(void)
{
	int delivered = 0;
	struct turn_tracker *tracker = turn_tracker_new("s1", SP_TEMP(struct turn_tracker_opts, {
		.sink = count_sink, .sink_ctx = &delivered ,
		.limit = 2, .clock = fixed_clock, .group = "g"}));
	sp_val *event, *description;

	SP_EXPECT(!turn_tracker_finish(tracker, BRIDGE_EVENTS_OUTCOME_IDLE, NULL, NULL, NULL));
	turn_tracker_start_turn(tracker, NULL);
	turn_tracker_mark_interrupted(tracker);
	SP_EXPECT(turn_tracker_marked_interrupted(tracker));
	event = turn_tracker_finish(tracker, BRIDGE_EVENTS_OUTCOME_IDLE, NULL, NULL, "task-1");
	spv_del(event, "duration_ms");
	SP_EXPECT_STR(sp_json_dumps_ex(event, SP_JSON_COMPACT, -1),
		      "{\"id\":\"spear.turn.finished:s1:1\",\"type\":\"spear.turn.finished\","
		      "\"session\":\"s1\",\"group\":\"g\",\"turn\":1,\"state\":\"interrupted\","
		      "\"outcome\":\"interrupted\",\"started_at\":\"T\",\"finished_at\":\"T\","
		      "\"task_id\":\"task-1\"}");

	turn_tracker_start_turn(tracker, NULL);
	SP_EXPECT(!turn_tracker_finish(tracker, "bogus", NULL, NULL, NULL));
	turn_tracker_finish(tracker, BRIDGE_EVENTS_OUTCOME_EXITED, NULL, NULL, NULL);
	turn_tracker_start_turn(tracker, NULL);
	turn_tracker_finish(tracker, BRIDGE_EVENTS_OUTCOME_IDLE, NULL, NULL, NULL);
	SP_EXPECT_INT(delivered, 3);
	SP_EXPECT_INT(spv_len(turn_tracker_events(tracker)), 2);
	SP_EXPECT_INT(spv_get_int(spv_at(turn_tracker_events(tracker), 0), "turn", 0), 2);
	SP_EXPECT_INT(sp_set_len(turn_tracker_known_ids(tracker)), 2);
	SP_EXPECT(!sp_set_has(turn_tracker_known_ids(tracker), "spear.turn.finished:s1:1"));

	turn_tracker_start_turn(tracker, NULL);
	description = turn_tracker_describe(tracker);
	SP_EXPECT_STR(sp_json_dumps_ex(description, SP_JSON_COMPACT, -1),
		      "{\"turns_seen\":4,\"last_outcome\":{\"turn\":3,\"outcome\":\"idle\","
		      "\"state\":\"idle\",\"id\":\"spear.turn.finished:s1:3\"},\"open_turn\":4}");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_stamp);
	SP_RUN(test_tracker);

	return sp_test_report();
}
