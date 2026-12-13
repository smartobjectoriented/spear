/* SPDX-License-Identifier: Apache-2.0 */
/*
 * MCP Events for the ChatGPT bridge: spear.turn.finished, over webhooks.
 *
 * The bridge offers one event type, the end of a turn of a supervised SPEAR
 * session, through the Events extension (io.modelcontextprotocol/events) in
 * the form ChatGPT subscribes to it: events/list, events/subscribe (create
 * and refresh), events/unsubscribe, webhook delivery only.
 *
 * Who may subscribe to what is the operator's: a session is supervised when
 * it is started in a supervision group the operator authorized, and a
 * subscription names one such group (and, optionally, one session of it).
 * The subscriber is the principal of the bridge's token; a subscription made
 * under another token is not delivered, and is terminated when the bridge
 * starts.
 *
 * A subscription is kept, secret included, in a file only the bridge's user
 * can read, so a granted lifetime survives a restart; a finite one always.
 * Nothing is delivered to a callback URL before it echoed a signed
 * challenge. The event says that a turn ended and how, with its session,
 * group, turn number and times: never the message, the console, the code or
 * the model's reasoning.
 */

#ifndef BRIDGE_BRIDGE_SUBSCRIPTIONS_H
#define BRIDGE_BRIDGE_SUBSCRIPTIONS_H

#include <common/sp.h>

#include <client/bridge/bridge_events.h>

struct sp_re;
struct sp_lock;
struct bridge_webhooks_transport;
struct dispatcher;

/**
 * @brief The extension's capability key, and the event it offers.
 */

#define BRIDGE_SUBSCRIPTIONS_EXTENSION "io.modelcontextprotocol/events"
#define BRIDGE_SUBSCRIPTIONS_EVENT_NAME BRIDGE_EVENTS_EVENT_TURN_FINISHED

/**
 * @brief The extension's JSON-RPC error codes.
 */

#define BRIDGE_SUBSCRIPTIONS_INVALID_PARAMS (-32602)
#define BRIDGE_SUBSCRIPTIONS_NOT_FOUND (-32023)
#define BRIDGE_SUBSCRIPTIONS_FORBIDDEN (-32024)
#define BRIDGE_SUBSCRIPTIONS_RESOURCE_EXHAUSTED (-32025)
#define BRIDGE_SUBSCRIPTIONS_UNSUPPORTED (-32026)
#define BRIDGE_SUBSCRIPTIONS_CALLBACK_ENDPOINT_ERROR (-32027)

/**
 * @brief Lifetimes, in seconds.
 *
 * A subscription without ttlMs gets the default one, and one asked without
 * expiry the longest: no subscription is granted for ever. A verified
 * callback URL stays so for a day, and a replaced secret still signs for the
 * rotation grace.
 */

#define BRIDGE_SUBSCRIPTIONS_DEFAULT_TTL 3600.0
#define BRIDGE_SUBSCRIPTIONS_MIN_TTL 60.0
#define BRIDGE_SUBSCRIPTIONS_MAX_TTL 86400.0
#define BRIDGE_SUBSCRIPTIONS_VERIFIED_FOR 86400.0
#define BRIDGE_SUBSCRIPTIONS_ROTATION_GRACE 300.0

/**
 * @brief Bounds on what the service keeps and sends.
 */

#define BRIDGE_SUBSCRIPTIONS_MAX_SUBSCRIPTIONS 64
#define BRIDGE_SUBSCRIPTIONS_VERIFICATIONS_PER_MINUTE 6
#define BRIDGE_SUBSCRIPTIONS_DEDUPE_LIMIT 4096

/**
 * @brief Lists the events/ methods the extension defines.
 *
 * @return events/list, subscribe, unsubscribe, poll, stream; shared, never
 *         modified.
 */

const struct sp_strv *bridge_subscriptions_methods(void);

/**
 * @brief Lists the events/ methods whose params name an event.
 *
 * @return events/subscribe, unsubscribe, poll, stream; shared, never
 *         modified.
 */

const struct sp_strv *bridge_subscriptions_named_methods(void);

/**
 * @brief Pattern of a supervision group name: 1 to 64 of [A-Za-z0-9_.-].
 *
 * @return The compiled pattern, shared and never modified.
 */

const struct sp_re *bridge_subscriptions_group(void);

/**
 * @brief Pattern of a bridge session id: 1 to 128 of [A-Za-z0-9_.-].
 *
 * @return The compiled pattern, shared and never modified.
 */

const struct sp_re *bridge_subscriptions_session(void);

/**
 * @brief JSON Schema of an event's data.
 *
 * @return The schema dict; shared, never modified.
 */

sp_val *bridge_subscriptions_payload_schema(void);

/**
 * @brief Keys an event's data may carry: the schema's properties, in order.
 *
 * @return The key names; shared, never modified.
 */

const struct sp_strv *bridge_subscriptions_data_fields(void);

/**
 * @brief An events/ request the service refuses.
 *
 * The message is the JSON-RPC error message. The payload is a dict: "code"
 * (int), "message" (str) and "data" (any value, None when there is none).
 */

SP_EXC_DECLARE(EventError);

/**
 * @brief Names the subject of the bridge's token.
 *
 * Stable for a token, and nothing of it that would let the token be
 * recovered.
 *
 * @param token  The bridge's token.
 * @return "bridge-token:" and 16 hex digits.
 */

char *bridge_subscriptions_principal_for(const char *token);

/**
 * @brief Serialises a value the one way an identifier is derived from.
 *
 * @param value  Any JSON value.
 * @return Its JSON text: keys sorted, no spaces, non-ASCII kept.
 */

char *bridge_subscriptions_canonical(const sp_val *value);

/**
 * @brief Derives the id of a subscription from what defines it.
 *
 * @param principal  The subscriber.
 * @param url        The callback URL.
 * @param name       The event name.
 * @param arguments  The subscription's arguments dict.
 * @return "sub_" and 24 hex digits.
 */

char *bridge_subscriptions_subscription_id(const char *principal, const char *url,
					   const char *name, const sp_val *arguments);

/**
 * @brief Derives the eventId of a tracker event, also its webhook-id.
 *
 * Stable for a turn, in the webhook-id alphabet.
 *
 * @param tracker_event  An event of a turn tracker.
 * @return "evt_" and 32 hex digits; NULL with a pending error.
 * @exception KeyError when the event has no "id".
 */

char *bridge_subscriptions_event_id(const sp_val *tracker_event);

/**
 * @brief Formats a moment as a UTC timestamp, seconds precision.
 *
 * @param moment  Seconds since the epoch.
 * @return E.g. "2026-12-05T09:00:00Z".
 */

char *bridge_subscriptions_iso(double moment);

/**
 * @brief Builds the EventOccurrence of a tracker event: its metadata only.
 *
 * @param tracker_event  An event of a turn tracker.
 * @return A dict: eventId, name, timestamp, data, cursor (None); NULL with a
 *         pending error.
 * @exception KeyError when the event lacks "id" or "finished_at".
 */

sp_val *bridge_subscriptions_occurrence(const sp_val *tracker_event);

/**
 * @brief Serialises a webhook body.
 *
 * @param body  The envelope to post.
 * @return Its compact UTF-8 JSON; NULL with a pending error.
 * @exception ValueError when it is over 256 KiB or holds a number JSON
 *            cannot carry (NaN, an infinity).
 */

struct sp_bytes *bridge_subscriptions_encode(const sp_val *body);

/**
 * @brief Builds the events/list catalog for a set of groups.
 *
 * @param groups  The supervision groups the operator authorized.
 * @return A list of the one event definition, its input schema naming the
 *         groups in sorted order.
 */

sp_val *bridge_subscriptions_catalog(const struct sp_set *groups);

/**
 * @brief Tells the current time, in seconds since the epoch.
 *
 * @param ctx  The clock's own state.
 * @return The time.
 */

typedef double (*bridge_subscriptions_clock_fn)(void *ctx);

/**
 * @brief Tells the supervision group of a live session.
 *
 * @param ctx      The answerer's own state.
 * @param session  A bridge session id.
 * @return The group; NULL for a session it does not know, or one in no
 *         group.
 */

typedef const char *(*bridge_subscriptions_session_group_fn)(void *ctx, const char *session);

/**
 * @brief What an event service is built with besides what it requires.
 */

struct event_service_opts {
	struct bridge_webhooks_transport *transport;	/**< NULL: one for callback_hosts. */
	struct dispatcher *dispatcher;			/**< NULL: a default one. */
	bridge_subscriptions_clock_fn clock;		/**< NULL: the wall clock. */
	void *clock_ctx;
	const double *backoff;		/**< NULL: bridge_webhooks_backoff. */
	size_t backoff_len;		/**< Read only when backoff is not NULL. */
	const struct sp_strv *callback_hosts;	/**< Allowed hosts; NULL for any. */
};

/**
 * @brief The subscriptions of one bridge, and the delivery of its events.
 *
 * The lock guards the subscriptions, the verifications and the counters. It
 * is never held across a network exchange.
 */

struct event_service {
	struct sp_set *groups;		/**< Groups the operator authorized. */
	const char *path;		/**< The store file. */
	const char *principal;		/**< The only subscriber served. */
	struct sp_strv *callback_hosts;
	struct bridge_webhooks_transport *transport;
	struct dispatcher *dispatcher;
	bridge_subscriptions_clock_fn clock;
	void *clock_ctx;
	const double *backoff;
	size_t backoff_len;
	struct sp_lock *lock;
	sp_val *subscriptions;		/**< Subscription id -> its record dict. */
	sp_val *verified;		/**< "(principal, url)" -> {principal, url, until}. */
	bridge_subscriptions_session_group_fn session_group;
	void *session_group_ctx;
	struct sp_map *sent;		/**< "(sub id, event id)" keys, oldest first. */
	struct sp_map *verifications;	/**< Host -> sp_val list of recent attempt times. */
	int64_t delivered;
	int64_t abandoned;
};

/**
 * @brief Creates the service and loads its stored subscriptions.
 *
 * Expired subscriptions are forgotten. Those of another principal, or of a
 * group no longer authorized, are sent a "terminated" envelope and dropped.
 * An unreadable store starts the service empty.
 *
 * @param groups     The supervision groups the operator authorized.
 * @param path       The store file; created, with its directory, on the
 *                   first save.
 * @param principal  The subscriber the bridge's token names.
 * @param opts       Transport, schedule, clock, retry waits and allowed
 *                   callback hosts; NULL for the defaults.
 * @return The service; NULL with a pending error.
 * @exception OSError when the pruned store cannot be written back.
 */

struct event_service *event_service_new(const struct sp_set *groups, const char *path,
					const char *principal,
					const struct event_service_opts *opts);

/**
 * @brief Tells the service how to learn a live session's group.
 *
 * @param self           The service.
 * @param session_group  The lookup; it answers NULL for an unknown session.
 * @param ctx            Passed to the lookup.
 */

void event_service_attach(struct event_service *self,
			  bridge_subscriptions_session_group_fn session_group, void *ctx);

/**
 * @brief Gives what initialize and server/discover announce.
 *
 * @param self  The service.
 * @return {"events": {}, "extensions": {<extension key>: {}}}.
 */

sp_val *event_service_capabilities(const struct event_service *self);

/**
 * @brief Answers one events/ request.
 *
 * @param self       The service.
 * @param method     One of bridge_subscriptions_methods().
 * @param params     The request's params dict.
 * @param principal  The authenticated caller; NULL for none.
 * @return The result dict; NULL with a pending error.
 * @exception EventError Unsupported for poll and stream, Forbidden for a
 *            caller that is not the service's principal, -32601 for another
 *            method, and whatever subscribe or unsubscribe refuse with.
 */

sp_val *event_service_handle(struct event_service *self, const char *method,
			     const sp_val *params, const char *principal);

/**
 * @brief Creates a subscription, or refreshes the one already there.
 *
 * An unverified callback URL is first sent a signed challenge it must echo;
 * that exchange is made with no lock held. A refresh with another secret
 * keeps the previous one valid for the rotation grace.
 *
 * @param self       The service.
 * @param params     name, arguments (group, session), delivery (mode, url,
 *                   secret) and ttlMs.
 * @param principal  The authenticated caller.
 * @return {resultType, id, refreshBefore, cursor, truncated}, and
 *         deliveryStatus on a refresh; NULL with a pending error.
 * @exception EventError NotFound, InvalidParams, Unsupported, Forbidden,
 *            ResourceExhausted or CallbackEndpointError, by what is wrong.
 * @exception OSError when the store cannot be written.
 */

sp_val *event_service_subscribe(struct event_service *self, const sp_val *params,
				const char *principal);

/**
 * @brief Removes a subscription; one already gone is not an error.
 *
 * @param self       The service.
 * @param params     name, arguments and delivery.url, as subscribed.
 * @param principal  The authenticated caller.
 * @return {"resultType": "complete"}; NULL with a pending error.
 * @exception EventError NotFound or InvalidParams, by what is wrong.
 * @exception OSError when the store cannot be written.
 */

sp_val *event_service_unsubscribe(struct event_service *self, const sp_val *params,
				  const char *principal);

/**
 * @brief Takes the end of a turn and schedules its delivery.
 *
 * Called under the session's lock: it never waits. An event of a group the
 * operator did not authorize is ignored.
 *
 * @param self           The service.
 * @param tracker_event  The event of a turn tracker.
 * @return True when the fan-out was scheduled.
 */

bool event_service_publish(struct event_service *self, const sp_val *tracker_event);

/**
 * @brief Counts what the service holds and did.
 *
 * @param self  The service.
 * @return {subscriptions, delivered, abandoned, dropped, pending}.
 */

sp_val *event_service_status(struct event_service *self);

/**
 * @brief Lets due deliveries leave, then stops the schedule.
 *
 * The ends of the sessions the bridge just stopped get a short chance to
 * leave; what is still due later is dropped.
 *
 * @param self   The service.
 * @param drain  Seconds given to what is due now (3 usually).
 */

void event_service_close(struct event_service *self, double drain);

#endif
