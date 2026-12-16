/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Structured completion events for the sessions the ChatGPT bridge drives:
 * the turn tracker, its bounded journal and its sink.
 */

#include <client/bridge/bridge_events.h>

#include <common/sp_time.h>

static void journal(TurnTracker *self);
static void deliver(TurnTracker *self, const sp_val *event);

/**
 * @brief Keys of an event that a session description repeats for its last turn.
 *
 * @return "turn", "outcome", "state", "id", "task_id"; shared, never modified.
 */

const Strv *bridge_events_outcome_fields(void)
{
	static const Strv *fields;

	if (!fields)
		fields = Strv::of("turn", "outcome", "state", "id", "task_id", NULL);

	return fields;
}

/**
 * @brief The outcomes a turn may end with.
 *
 * @return "idle", "interrupted", "exited"; shared, never modified.
 */

const Strv *bridge_events_outcomes(void)
{
	static const Strv *outcomes;

	if (!outcomes)
		outcomes = Strv::of(BRIDGE_EVENTS_OUTCOME_IDLE,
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

const Strv *bridge_events_payload_fields(void)
{
	static const Strv *fields;

	if (!fields)
		fields = Strv::of("id", "type", "session", "group", "turn", "state",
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

TurnTracker *TurnTracker::create(const char *session_id,
					 const struct turn_tracker_opts *opts)
{
	TurnTracker *self = SP_NEW(TurnTracker);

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
	self->ids = Set::create();

	return self;
}

/**
 * @brief Records that a submitted turn of the session begins.
 *
 * @param moment  When it began, in epoch seconds; NULL for now.
 * @return The turn's position in the session, from 1.
 */

int64_t TurnTracker::start_turn(const sp_val *moment)
{
	this->turn += 1;
	this->open = spv_dict_of("turn", spv_int(this->turn),
				 "started", spv_float(sp_time_now()),
				 "started_at", spv_str(this->clock(this->clock_ctx, moment)),
				 NULL);

	return this->turn;
}

/**
 * @brief Marks the open turn as interrupted by the bridge.
 *
 * When the turn then ends, its end says so. With no turn open (the interrupt
 * met the prompt) nothing is marked.
 *
 */

void TurnTracker::mark_interrupted()
{
	if (this->open)
		spv_set_bool(this->open, "interrupted", true);
}

/**
 * @brief Tells whether a turn is open and was marked interrupted.
 *
 * @return True when the open turn carries the mark.
 */

bool TurnTracker::marked_interrupted() const
{
	return this->open && spv_truthy(spv_get(this->open, "interrupted"));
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
 * @param outcome  One of the BRIDGE_EVENTS_OUTCOME_ values.
 * @param moment   When it ended, in epoch seconds; NULL for now.
 * @param state    The state to report; NULL or "" for the outcome itself.
 * @param task_id  The task the turn ran, when known; NULL or "" otherwise.
 * @return The event dict; NULL, with no error, when nothing ended.
 */

sp_val *TurnTracker::finish(const char *outcome, const sp_val *moment, const char *state,
			    const char *task_id)
{
	sp_val *event;
	int64_t turn;
	double elapsed;

	if (!this->open || !outcome || !bridge_events_outcomes()->contains(outcome))
		return NULL;

	if (spv_truthy(spv_pop_key(this->open, "interrupted")) &&
	    sp_streq(outcome, BRIDGE_EVENTS_OUTCOME_IDLE))
		outcome = BRIDGE_EVENTS_OUTCOME_INTERRUPTED;

	turn = spv_get_int(this->open, "turn", 0);
	event = spv_dict();
	spv_set_str(event, "id", bridge_events_make_event_id(this->session, turn));
	spv_set_str(event, "type", BRIDGE_EVENTS_EVENT_TURN_FINISHED);
	spv_set_str(event, "session", this->session);

	if (!sp_empty(this->group))
		spv_set_str(event, "group", this->group);

	spv_set_int(event, "turn", turn);
	spv_set_str(event, "state", sp_empty(state) ? outcome : state);
	spv_set_str(event, "outcome", outcome);
	spv_set(event, "started_at", spv_get(this->open, "started_at"));
	spv_set_str(event, "finished_at", this->clock(this->clock_ctx, moment));
	elapsed = (sp_time_now() - spv_get_float(this->open, "started", 0.0)) * 1000;
	spv_set_int(event, "duration_ms", elapsed > 0 ? (int64_t)elapsed : 0);

	if (!sp_empty(task_id))
		spv_set_str(event, "task_id", task_id);

	/*
	 * The end of a turn is its: a later end of the same turn, or an end
	 * with no turn open, changes nothing.
	 */

	this->open = NULL;
	spv_append(this->events, event);
	Set::add(this->ids, spv_get_str(event, "id"));
	journal(this);

	if (this->sink)
		deliver(this, event);

	return event;
}

/**
 * @brief Lists the finished turns of the session, oldest first, bounded.
 *
 * @return A new list holding the journal's event dicts.
 */

sp_val *TurnTracker::get_events() const
{
	return spv_copy(this->events);
}

/**
 * @brief Summarises what the bridge observed of the turns.
 *
 * "turns_seen" always; "last_outcome" (the bridge_events_outcome_fields()
 * keys of the most recent event) once a turn has finished; "open_turn" while
 * one is open. Metadata only, as the events are.
 *
 * @return The summary dict.
 */

sp_val *TurnTracker::describe() const
{
	sp_val *out = spv_dict_of("turns_seen", spv_int(this->turn), NULL);
	const Strv *fields = bridge_events_outcome_fields();

	if (spv_len(this->events)) {
		sp_val *last = spv_at(this->events, -1);
		sp_val *kept = spv_dict();

		for (size_t i = 0; i < fields->len; i++) {
			if (spv_has(last, fields->items[i]))
				spv_set(kept, fields->items[i], spv_get(last, fields->items[i]));
		}

		spv_set(out, "last_outcome", kept);
	}

	if (this->open)
		spv_set(out, "open_turn", spv_get(this->open, "turn"));

	return out;
}

/**
 * @brief Gives the ids of the events still in the journal.
 *
 * @return A copy of the id set.
 */

Set *TurnTracker::known_ids() const
{
	return this->ids->copy();
}

/**
 * @brief Keeps the journal within its limit, forgetting the oldest events.
 *
 * @param self  The tracker.
 */

static void journal(TurnTracker *self)
{
	int64_t count = (int64_t)spv_len(self->events);
	sp_val *dropped, *event;

	if (count <= self->limit)
		return;

	dropped = spv_slice(self->events, 0, count - self->limit);
	self->events = spv_slice(self->events, -self->limit, SP_END);

	SPV_LIST_FOREACH(dropped, event)
		Set::del(self->ids, spv_get_str(event, "id"));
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

static void deliver(TurnTracker *self, const sp_val *event)
{
	self->sink(self->sink_ctx, spv_copy(event));

	if (sp_err_is(&Exception))
		sp_err_clear();
}
