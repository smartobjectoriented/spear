/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Structured completion events for the sessions the ChatGPT bridge drives.
 *
 * The bridge watches each session it starts: a turn it sends ends when the
 * next prompt comes back, or when the session leaves (interrupted, exited,
 * stopped). A turn tracker says so, in structure: a bounded journal the
 * bridge keeps, and a sink (the MCP event service, or one a test injects).
 *
 * Each finished turn yields one event, named spear.turn.finished: a stable
 * id fixed by the session and the turn's position in it, and a payload of
 * metadata only (session, supervision group, turn, state, outcome,
 * timestamps, and the task id when the audit names one). The console is
 * never in the payload. The outcome names what the bridge observed, and
 * nothing more: a finished turn is not a validated one.
 */

#ifndef BRIDGE_BRIDGE_EVENTS_H
#define BRIDGE_BRIDGE_EVENTS_H

#include <common/sp.h>

/**
 * @brief Name of the one event type: the end of a submitted turn.
 */

#define BRIDGE_EVENTS_EVENT_TURN_FINISHED "spear.turn.finished"

/**
 * @brief The ways a turn is observed to end.
 *
 * Each names what the bridge saw (a prompt, a stop), not how the work went.
 */

#define BRIDGE_EVENTS_OUTCOME_IDLE "idle"
#define BRIDGE_EVENTS_OUTCOME_INTERRUPTED "interrupted"
#define BRIDGE_EVENTS_OUTCOME_EXITED "exited"

/**
 * @brief Number of events a journal keeps: a recent ring, not a record.
 */

#define BRIDGE_EVENTS_JOURNAL_LIMIT 512

/**
 * @brief Keys of an event that a session description repeats for its last turn.
 *
 * @return "turn", "outcome", "state", "id", "task_id"; shared, never modified.
 */

const struct sp_strv *bridge_events_outcome_fields(void);

/**
 * @brief The outcomes a turn may end with.
 *
 * @return "idle", "interrupted", "exited"; shared, never modified.
 */

const struct sp_strv *bridge_events_outcomes(void);

/**
 * @brief Every key an event may carry, in the order it is written.
 *
 * Nothing of the console, the question or the reasoning is among them.
 *
 * @return The key names; shared, never modified.
 */

const struct sp_strv *bridge_events_payload_fields(void);

/**
 * @brief Takes a copy of each finished turn's event.
 *
 * Called on the thread that saw the turn end, under the session's lock, so
 * it must not block. An error it leaves pending is dropped: the turn is
 * finished either way.
 *
 * @param ctx    The sink's own state.
 * @param event  The event dict; the sink owns this copy.
 */

typedef void (*bridge_events_sink_fn)(void *ctx, sp_val *event);

/**
 * @brief Gives the timestamp text of a moment.
 *
 * @param ctx     The clock's own state.
 * @param moment  Seconds since the epoch; NULL for now.
 * @return The timestamp.
 */

typedef char *(*bridge_events_clock_fn)(void *ctx, const sp_val *moment);

/**
 * @brief Formats an RFC 3339 timestamp, seconds precision, local zone named.
 *
 * @param moment  Seconds since the epoch (int or float); NULL for now.
 * @return E.g. "2026-12-05T10:00:00+01:00".
 */

char *bridge_events_stamp(const sp_val *moment);

/**
 * @brief Builds the one id a session and a submitted-turn position give.
 *
 * @param session  The bridge session id.
 * @param turn     Position of the turn in the session, from 1.
 * @return "spear.turn.finished:<session>:<turn>".
 */

char *bridge_events_make_event_id(const char *session, int64_t turn);

/**
 * @brief What a tracker is built with besides its session.
 */

struct turn_tracker_opts {
	bridge_events_sink_fn sink;	/**< NULL: the journal only. */
	void *sink_ctx;
	int64_t limit;			/**< 0: BRIDGE_EVENTS_JOURNAL_LIMIT. */
	bridge_events_clock_fn clock;	/**< NULL: bridge_events_stamp(). */
	void *clock_ctx;
	const char *group;		/**< Supervision group; NULL for none. */
};

/**
 * @brief The submitted turns of one session, and what each of them ended in.
 *
 * Not locked: every call is made under the lock of the session it tracks.
 */

struct turn_tracker {
	const char *session;
	const char *group;		/**< NULL when the session has none. */
	bridge_events_sink_fn sink;
	void *sink_ctx;
	int64_t limit;
	bridge_events_clock_fn clock;
	void *clock_ctx;
	int64_t turn;			/**< Turns opened so far. */
	sp_val *open;			/**< The open turn's dict; NULL when none. */
	sp_val *events;			/**< Journal: list of event dicts, oldest first. */
	struct sp_set *ids;		/**< Ids of the events still in the journal. */
};

/**
 * @brief Creates the tracker of one session.
 *
 * @param session_id  The bridge session id.
 * @param opts        Sink, journal size, clock and group; NULL for defaults.
 * @return The tracker, with no turn opened.
 */

struct turn_tracker *turn_tracker_new(const char *session_id,
				      const struct turn_tracker_opts *opts);

/**
 * @brief Records that a submitted turn of the session begins.
 *
 * @param self    The tracker.
 * @param moment  When it began, in epoch seconds; NULL for now.
 * @return The turn's position in the session, from 1.
 */

int64_t turn_tracker_start_turn(struct turn_tracker *self, const sp_val *moment);

/**
 * @brief Marks the open turn as interrupted by the bridge.
 *
 * When the turn then ends, its end says so. With no turn open (the interrupt
 * met the prompt) nothing is marked.
 *
 * @param self  The tracker.
 */

void turn_tracker_mark_interrupted(struct turn_tracker *self);

/**
 * @brief Tells whether a turn is open and was marked interrupted.
 *
 * @param self  The tracker.
 * @return True when the open turn carries the mark.
 */

bool turn_tracker_marked_interrupted(const struct turn_tracker *self);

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
			    const sp_val *moment, const char *state, const char *task_id);

/**
 * @brief Lists the finished turns of the session, oldest first, bounded.
 *
 * @param self  The tracker.
 * @return A new list holding the journal's event dicts.
 */

sp_val *turn_tracker_events(const struct turn_tracker *self);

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

sp_val *turn_tracker_describe(const struct turn_tracker *self);

/**
 * @brief Gives the ids of the events still in the journal.
 *
 * @param self  The tracker.
 * @return A copy of the id set.
 */

struct sp_set *turn_tracker_known_ids(const struct turn_tracker *self);

#endif
