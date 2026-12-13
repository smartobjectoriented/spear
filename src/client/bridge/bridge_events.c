/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Structured completion events for the sessions the ChatGPT bridge drives:
 * the turn tracker, its bounded journal and its sink.
 */

#include <client/bridge/bridge_events.h>

#include <common/sp_time.h>

static void journal(struct turn_tracker *self);
static void deliver(struct turn_tracker *self, const sp_val *event);

/**
 * @brief Keys of an event that a session description repeats for its last turn.
 *
 * @return "turn", "outcome", "state", "id", "task_id"; shared, never modified.
 */

const struct sp_strv *bridge_events_outcome_fields(void)
{
	static const struct sp_strv *fields;

	if (!fields)
		fields = sp_strv_of("turn", "outcome", "state", "id", "task_id", NULL);

	return fields;
}

/**
 * @brief The outcomes a turn may end with.
 *
 * @return "idle", "interrupted", "exited"; shared, never modified.
 */

const struct sp_strv *bridge_events_outcomes(void)
{
	static const struct sp_strv *outcomes;

	if (!outcomes)
		outcomes = sp_strv_of(BRIDGE_EVENTS_OUTCOME_IDLE,
				      BRIDGE_EVENTS_OUTCOME_INTERRUPTED,
				      BRIDGE_EVENTS_OUTCOME_EXITED, NULL);

	return outcomes;
}

/**
 * @brief Every key an event may carry, in the order it is written.
 *
 * Nothing of the console, the question or the reasoning is among them.
 *
 * @return The key names; shared, never modified.
 */

const struct sp_strv *bridge_events_payload_fields(void)
{
	static const struct sp_strv *fields;

	if (!fields)
		fields = sp_strv_of("id", "type", "session", "group", "turn", "state",
				    "outcome", "started_at", "finished_at", "duration_ms",
				    "task_id", NULL);

	return fields;
}

/**
 * @brief Formats an RFC 3339 timestamp, seconds precision, local zone named.
 *
 * @param moment  Seconds since the epoch (int or float); NULL for now.
 * @return E.g. "2026-12-05T10:00:00+01:00".
 */

char *bridge_events_stamp(const sp_val *moment)
{
	double when = moment ? spv_as_float(moment, 0.0) : sp_time_now();
	char *zone = sp_time_strftime("%z", when, true);

	return sp_cat(sp_time_strftime("%Y-%m-%dT%H:%M:%S", when, true), sp_slice(zone, 0, 3),
		      ":", sp_slice(zone, 3, SP_END), NULL);
}

/**
 * @brief Builds the one id a session and a submitted-turn position give.
 *
 * @param session  The bridge session id.
 * @param turn     Position of the turn in the session, from 1.
 * @return "spear.turn.finished:<session>:<turn>".
 */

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

/**
 * @brief Creates the tracker of one session.
 *
 * @param session_id  The bridge session id.
 * @param opts        Sink, journal size, clock and group; NULL for defaults.
 * @return The tracker, with no turn opened.
 */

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

/**
 * @brief Records that a submitted turn of the session begins.
 *
 * @param self    The tracker.
 * @param moment  When it began, in epoch seconds; NULL for now.
 * @return The turn's position in the session, from 1.
 */

int64_t turn_tracker_start_turn(struct turn_tracker *self, const sp_val *moment)
{
	self->turn += 1;
	self->open = spv_dict_of("turn", spv_int(self->turn),
				 "started", spv_float(sp_time_now()),
				 "started_at", spv_str(self->clock(self->clock_ctx, moment)),
				 NULL);

	return self->turn;
}

/**
 * @brief Marks the open turn as interrupted by the bridge.
 *
 * When the turn then ends, its end says so. With no turn open (the interrupt
 * met the prompt) nothing is marked.
 *
 * @param self  The tracker.
 */

void turn_tracker_mark_interrupted(struct turn_tracker *self)
{
	if (self->open)
		spv_set_bool(self->open, "interrupted", true);
}

/**
 * @brief Tells whether a turn is open and was marked interrupted.
 *
 * @param self  The tracker.
 * @return True when the open turn carries the mark.
 */

bool turn_tracker_marked_interrupted(const struct turn_tracker *self)
{
	return self->open && spv_truthy(spv_get(self->open, "interrupted"));
}

/**
 * @brief Ends the open turn and emits its event.
 *
 * One event per turn actually opened: an end with no turn open, or with an
 * outcome that is not one of bridge_events_outcomes(), yields nothing. A
 * prompt that came back after an interrupt was marked ends the turn as
 * "interrupted", not "idle". The event joins the journal and a copy of it
 * goes to the sink.
 *
 * @param self     The tracker.
 * @param outcome  One of the BRIDGE_EVENTS_OUTCOME_ values.
 * @param moment   When it ended, in epoch seconds; NULL for now.
 * @param state    The state to report; NULL or "" for the outcome itself.
 * @param task_id  The task the turn ran, when known; NULL or "" otherwise.
 * @return The event dict; NULL, with no error, when nothing ended.
 */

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

/**
 * @brief Lists the finished turns of the session, oldest first, bounded.
 *
 * @param self  The tracker.
 * @return A new list holding the journal's event dicts.
 */

sp_val *turn_tracker_events(const struct turn_tracker *self)
{
	return spv_copy(self->events);
}

/**
 * @brief Summarises what the bridge observed of the turns.
 *
 * "turns_seen" always; "last_outcome" (the bridge_events_outcome_fields()
 * keys of the most recent event) once a turn has finished; "open_turn" while
 * one is open. Metadata only, as the events are.
 *
 * @param self  The tracker.
 * @return The summary dict.
 */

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

/**
 * @brief Gives the ids of the events still in the journal.
 *
 * @param self  The tracker.
 * @return A copy of the id set.
 */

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
