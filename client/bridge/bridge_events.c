/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Structured completion events for the sessions the ChatGPT bridge drives:
 * the turn tracker, its bounded journal and its sink.
 */

#include "bridge/bridge_events.h"

#include "sp_time.h"

static void journal(struct turn_tracker *self);
static void deliver(struct turn_tracker *self, const sp_val *event);

const struct sp_strv *bridge_events_outcome_fields(void)
{
	static const struct sp_strv *fields;

	if (!fields)
		fields = sp_strv_of("turn", "outcome", "state", "id", "task_id", NULL);

	return fields;
}

const struct sp_strv *bridge_events_outcomes(void)
{
	static const struct sp_strv *outcomes;

	if (!outcomes)
		outcomes = sp_strv_of(BRIDGE_EVENTS_OUTCOME_IDLE,
				      BRIDGE_EVENTS_OUTCOME_INTERRUPTED,
				      BRIDGE_EVENTS_OUTCOME_EXITED, NULL);

	return outcomes;
}

const struct sp_strv *bridge_events_payload_fields(void)
{
	static const struct sp_strv *fields;

	if (!fields)
		fields = sp_strv_of("id", "type", "session", "group", "turn", "state",
				    "outcome", "started_at", "finished_at", "duration_ms",
				    "task_id", NULL);

	return fields;
}

char *bridge_events_stamp(const sp_val *moment)
{
	double when = moment ? spv_as_float(moment, 0.0) : sp_time_now();
	char *zone = sp_time_strftime("%z", when, true);

	return sp_cat(sp_time_strftime("%Y-%m-%dT%H:%M:%S", when, true), sp_slice(zone, 0, 3),
		      ":", sp_slice(zone, 3, SP_END), NULL);
}

char *bridge_events_make_event_id(const char *session, int64_t turn)
{
	return sp_fmt("%s:%s:%lld", BRIDGE_EVENTS_EVENT_TURN_FINISHED, session,
		      (long long)turn);
}

/**
 * @brief The default clock of a tracker: the local timestamp of a moment.
 *
 * @param ctx     Unused.
 * @param moment  Seconds since the epoch; NULL for now.
 * @return The timestamp.
 */

static char *stamp_clock(void *ctx, const sp_val *moment)
{
	return bridge_events_stamp(moment);
}

struct turn_tracker *turn_tracker_new(const char *session_id,
				      const struct turn_tracker_opts *opts)
{
	struct turn_tracker *self = SP_NEW(struct turn_tracker);

	self->session = session_id;
	self->group = opts ? opts->group : NULL;
	self->sink = opts ? opts->sink : NULL;
	self->sink_ctx = opts ? opts->sink_ctx : NULL;
	self->limit = opts && opts->limit ? opts->limit : BRIDGE_EVENTS_JOURNAL_LIMIT;
	self->clock = opts && opts->clock ? opts->clock : stamp_clock;
	self->clock_ctx = opts && opts->clock ? opts->clock_ctx : NULL;
	self->turn = 0;
	self->open = NULL;
	self->events = spv_list();
	self->ids = sp_set_new();

	return self;
}

int64_t turn_tracker_start_turn(struct turn_tracker *self, const sp_val *moment)
{
	self->turn += 1;
	self->open = spv_dict_of("turn", spv_int(self->turn),
				 "started", spv_float(sp_time_now()),
				 "started_at", spv_str(self->clock(self->clock_ctx, moment)),
				 NULL);

	return self->turn;
}

void turn_tracker_mark_interrupted(struct turn_tracker *self)
{
	if (self->open)
		spv_set_bool(self->open, "interrupted", true);
}

bool turn_tracker_marked_interrupted(const struct turn_tracker *self)
{
	return self->open && spv_truthy(spv_get(self->open, "interrupted"));
}

sp_val *turn_tracker_finish(struct turn_tracker *self, const char *outcome,
			    const sp_val *moment, const char *state, const char *task_id)
{
	sp_val *event;
	int64_t turn;
	double elapsed;

	if (!self->open || !outcome || !sp_strv_contains(bridge_events_outcomes(), outcome))
		return NULL;

	if (spv_truthy(spv_pop_key(self->open, "interrupted")) &&
	    sp_streq(outcome, BRIDGE_EVENTS_OUTCOME_IDLE))
		outcome = BRIDGE_EVENTS_OUTCOME_INTERRUPTED;

	turn = spv_get_int(self->open, "turn", 0);
	event = spv_dict();
	spv_set_str(event, "id", bridge_events_make_event_id(self->session, turn));
	spv_set_str(event, "type", BRIDGE_EVENTS_EVENT_TURN_FINISHED);
	spv_set_str(event, "session", self->session);

	if (!sp_empty(self->group))
		spv_set_str(event, "group", self->group);

	spv_set_int(event, "turn", turn);
	spv_set_str(event, "state", sp_empty(state) ? outcome : state);
	spv_set_str(event, "outcome", outcome);
	spv_set(event, "started_at", spv_get(self->open, "started_at"));
	spv_set_str(event, "finished_at", self->clock(self->clock_ctx, moment));
	elapsed = (sp_time_now() - spv_get_float(self->open, "started", 0.0)) * 1000;
	spv_set_int(event, "duration_ms", elapsed > 0 ? (int64_t)elapsed : 0);

	if (!sp_empty(task_id))
		spv_set_str(event, "task_id", task_id);

	/*
	 * The end of a turn is its: a later end of the same turn, or an end
	 * with no turn open, changes nothing.
	 */

	self->open = NULL;
	spv_append(self->events, event);
	sp_set_add(self->ids, spv_get_str(event, "id"));
	journal(self);

	if (self->sink)
		deliver(self, event);

	return event;
}

sp_val *turn_tracker_events(const struct turn_tracker *self)
{
	return spv_copy(self->events);
}

sp_val *turn_tracker_describe(const struct turn_tracker *self)
{
	sp_val *out = spv_dict_of("turns_seen", spv_int(self->turn), NULL);
	const struct sp_strv *fields = bridge_events_outcome_fields();

	if (spv_len(self->events)) {
		sp_val *last = spv_at(self->events, -1);
		sp_val *kept = spv_dict();

		for (size_t i = 0; i < fields->len; i++) {
			if (spv_has(last, fields->items[i]))
				spv_set(kept, fields->items[i], spv_get(last, fields->items[i]));
		}

		spv_set(out, "last_outcome", kept);
	}

	if (self->open)
		spv_set(out, "open_turn", spv_get(self->open, "turn"));

	return out;
}

struct sp_set *turn_tracker_known_ids(const struct turn_tracker *self)
{
	return sp_set_copy(self->ids);
}

/**
 * @brief Keeps the journal within its limit, forgetting the oldest events.
 *
 * @param self  The tracker.
 */

static void journal(struct turn_tracker *self)
{
	int64_t count = (int64_t)spv_len(self->events);
	sp_val *dropped, *event;

	if (count <= self->limit)
		return;

	dropped = spv_slice(self->events, 0, count - self->limit);
	self->events = spv_slice(self->events, -self->limit, SP_END);

	SPV_LIST_FOREACH(dropped, event)
		sp_set_del(self->ids, spv_get_str(event, "id"));
}

/**
 * @brief Hands the sink a copy of what the journal keeps.
 *
 * Called on the thread that saw the turn end, under the session's lock. A
 * failure of the sink is not the session's: the turn is finished either way.
 *
 * @param self   The tracker.
 * @param event  The event just journalled.
 */

static void deliver(struct turn_tracker *self, const sp_val *event)
{
	self->sink(self->sink_ctx, spv_copy(event));

	if (sp_err_is(&Exception))
		sp_err_clear();
}
