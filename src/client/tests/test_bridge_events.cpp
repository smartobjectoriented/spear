/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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
	TurnTracker *tracker = TurnTracker::create("s1", SP_TEMP(struct turn_tracker_opts, {
		.sink = count_sink, .sink_ctx = &delivered ,
		.limit = 2, .clock = fixed_clock, .group = "g"}));
	sp_val *event, *description;

	SP_EXPECT(!tracker->finish(BRIDGE_EVENTS_OUTCOME_IDLE, NULL, NULL, NULL));
	tracker->start_turn(NULL);
	tracker->mark_interrupted();
	SP_EXPECT(tracker->marked_interrupted());
	event = tracker->finish(BRIDGE_EVENTS_OUTCOME_IDLE, NULL, NULL, "task-1");
	spv_del(event, "duration_ms");
	SP_EXPECT_STR(sp_json_dumps_ex(event, SP_JSON_COMPACT, -1),
		      "{\"id\":\"spear.turn.finished:s1:1\",\"type\":\"spear.turn.finished\","
		      "\"session\":\"s1\",\"group\":\"g\",\"turn\":1,\"state\":\"interrupted\","
		      "\"outcome\":\"interrupted\",\"started_at\":\"T\",\"finished_at\":\"T\","
		      "\"task_id\":\"task-1\"}");

	tracker->start_turn(NULL);
	SP_EXPECT(!tracker->finish("bogus", NULL, NULL, NULL));
	tracker->finish(BRIDGE_EVENTS_OUTCOME_EXITED, NULL, NULL, NULL);
	tracker->start_turn(NULL);
	tracker->finish(BRIDGE_EVENTS_OUTCOME_IDLE, NULL, NULL, NULL);
	SP_EXPECT_INT(delivered, 3);
	SP_EXPECT_INT(spv_len(tracker->get_events()), 2);
	SP_EXPECT_INT(spv_get_int(spv_at(tracker->get_events(), 0), "turn", 0), 2);
	SP_EXPECT_INT(Set::len(tracker->known_ids()), 2);
	SP_EXPECT(!Set::has(tracker->known_ids(), "spear.turn.finished:s1:1"));

	tracker->start_turn(NULL);
	description = tracker->describe();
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
