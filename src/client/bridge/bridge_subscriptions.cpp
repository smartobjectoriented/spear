/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * MCP Events for the ChatGPT bridge: the catalog of spearka.turn.finished, the
 * subscriptions a principal makes to it (kept on disk, secrets included),
 * the signed challenge a callback URL must echo, and the fan-out of each
 * turn's end to the subscriptions it matches, each delivery retried on its
 * own.
 */

#include <client/bridge/bridge_subscriptions.h>

#include <fcntl.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <common/sp_thread.h>
#include <common/sp_time.h>

#include <client/bridge/bridge_webhooks.h>

SP_EXC_DEFINE(EventError, Exception);

/**
 * @brief Lists the events/ methods the extension defines.
 *
 * @return events/list, subscribe, unsubscribe, poll, stream; shared, never
 *         modified.
 */

const Strv *bridge_subscriptions_methods(void)
{
	static const Strv *methods;

	if (!methods)
		methods = Strv::of("events/list", "events/subscribe", "events/unsubscribe",
				     "events/poll", "events/stream", NULL);

	return methods;
}

/**
 * @brief Lists the events/ methods whose params name an event.
 *
 * @return events/subscribe, unsubscribe, poll, stream; shared, never
 *         modified.
 */

const Strv *bridge_subscriptions_named_methods(void)
{
	static const Strv *methods;

	if (!methods)
		methods = Strv::of("events/subscribe", "events/unsubscribe", "events/poll",
				     "events/stream", NULL);

	return methods;
}

/**
 * @brief Pattern of a supervision group name: 1 to 64 of [A-Za-z0-9_.-].
 *
 * @return The compiled pattern, shared and never modified.
 */

const Re *bridge_subscriptions_group(void)
{
	static const Re *pattern;

	if (!pattern)
		pattern = Re::compile("^[A-Za-z0-9_.-]{1,64}$", 0);

	return pattern;
}

/**
 * @brief Pattern of a bridge session id: 1 to 128 of [A-Za-z0-9_.-].
 *
 * @return The compiled pattern, shared and never modified.
 */

const Re *bridge_subscriptions_session(void)
{
	static const Re *pattern;

	if (!pattern)
		pattern = Re::compile("^[A-Za-z0-9_.-]{1,128}$", 0);

	return pattern;
}

/**
 * @brief JSON Schema of an event's data.
 *
 * @return The schema dict; shared, never modified.
 */

sp_val *bridge_subscriptions_payload_schema(void)
{
	static sp_val *schema;
	sp_val *outcomes;

	if (schema)
		return schema;

	outcomes = spv_from_strv(bridge_events_outcomes());
	schema = spv_dict_of(
		"type", spv_str("object"),
		"properties", spv_dict_of(
			"session", spv_dict_of("type", spv_str("string"),
					       "description", spv_str("The bridge session id."),
					       NULL),
			"group", spv_dict_of("type", spv_str("string"),
					     "description", spv_str("Its supervision group."),
					     NULL),
			"turn", spv_dict_of("type", spv_str("integer"), "minimum", spv_int(1),
					    "description",
					    spv_str("The submitted turn's position in the session."),
					    NULL),
			"outcome", spv_dict_of("type", spv_str("string"), "enum", outcomes,
					       "description",
					       spv_str("What the bridge observed: the prompt came "
						       "back (idle), the turn was interrupted, or "
						       "the session exited. Not a verdict on the "
						       "work."),
					       NULL),
			"state", spv_dict_of("type", spv_str("string"), NULL),
			"started_at", spv_dict_of("type", spv_str("string"),
						  "format", spv_str("date-time"), NULL),
			"finished_at", spv_dict_of("type", spv_str("string"),
						   "format", spv_str("date-time"), NULL),
			"duration_ms", spv_dict_of("type", spv_str("integer"),
						   "minimum", spv_int(0), NULL),
			"task_id", spv_dict_of("type", spv_str("string"), NULL),
			NULL),
		"required", spv_list_of(8, spv_str("session"), spv_str("group"), spv_str("turn"),
					spv_str("outcome"), spv_str("state"),
					spv_str("started_at"), spv_str("finished_at"),
					spv_str("duration_ms")),
		"additionalProperties", spv_bool(false), NULL);

	return schema;
}

/**
 * @brief Keys an event's data may carry: the schema's properties, in order.
 *
 * @return The key names; shared, never modified.
 */

const Strv *bridge_subscriptions_data_fields(void)
{
	static const Strv *fields;

	if (!fields)
		fields = spv_keys(spv_get(bridge_subscriptions_payload_schema(), "properties"));

	return fields;
}

/**
 * @brief Raises an EventError.
 *
 * @param code     The JSON-RPC error code.
 * @param message  The error message.
 * @param data     The error's data; NULL for none.
 * @return NULL, always.
 */

static void *event_error(int64_t code, const char *message, sp_val *data)
{
	return sp_raise_with(&EventError,
			     spv_dict_of("code", spv_int(code), "message", spv_str(message),
					 "data", data, NULL),
			     "%s", message);
}

/**
 * @brief Names the subject of the bridge's token.
 *
 * Stable for a token, and nothing of it that would let the token be
 * recovered.
 *
 * @param token  The bridge's token.
 * @return "bridge-token:" and 16 hex digits.
 */

char *bridge_subscriptions_principal_for(const char *token)
{
	return sp_cat("bridge-token:", sp_slice(sp_sha256_hex(token), 0, 16), NULL);
}

/**
 * @brief Serialises a value the one way an identifier is derived from.
 *
 * @param value  Any JSON value.
 * @return Its JSON text: keys sorted, no spaces, non-ASCII kept.
 */

char *bridge_subscriptions_canonical(const sp_val *value)
{
	return sp_json_dumps_ex(value, SP_JSON_SORT_KEYS | SP_JSON_COMPACT | SP_JSON_UNICODE, -1);
}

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
					   const char *name, const sp_val *arguments)
{
	char *key = bridge_subscriptions_canonical(
		spv_list_of(4, spv_str(principal), spv_str(url), spv_str(name),
			    spv_copy(arguments)));

	return sp_cat("sub_", sp_slice(sp_sha256_hex(key), 0, 24), NULL);
}

/**
 * @brief Derives the eventId of a tracker event, also its webhook-id.
 *
 * Stable for a turn, in the webhook-id alphabet.
 *
 * @param tracker_event  An event of a turn tracker.
 * @return "evt_" and 32 hex digits; NULL with a pending error.
 * @exception KeyError when the event has no "id".
 */

char *bridge_subscriptions_event_id(const sp_val *tracker_event)
{
	if (!spv_has(tracker_event, "id"))
		return static_cast<char*>(sp_raise(&KeyError, "'id'"));

	return sp_cat("evt_",
		      sp_slice(sp_sha256_hex(spv_to_str(spv_get(tracker_event, "id"))), 0, 32),
		      NULL);
}

/**
 * @brief Formats a moment as a UTC timestamp, seconds precision.
 *
 * @param moment  Seconds since the epoch.
 * @return E.g. "2026-12-05T09:00:00Z".
 */

char *bridge_subscriptions_iso(double moment)
{
	return sp_time_strftime("%Y-%m-%dT%H:%M:%SZ", moment, false);
}

/**
 * @brief Builds the EventOccurrence of a tracker event: its metadata only.
 *
 * @param tracker_event  An event of a turn tracker.
 * @return A dict: eventId, name, timestamp, data, cursor (None); NULL with a
 *         pending error.
 * @exception KeyError when the event lacks "id" or "finished_at".
 */

sp_val *bridge_subscriptions_occurrence(const sp_val *tracker_event)
{
	const Strv *fields = bridge_subscriptions_data_fields();
	sp_val *data = spv_dict();
	char *id;

	for (size_t i = 0; i < fields->len; i++) {
		if (spv_has(tracker_event, fields->items[i]))
			spv_set(data, fields->items[i], spv_get(tracker_event, fields->items[i]));
	}

	id = bridge_subscriptions_event_id(tracker_event);

	if (!id)
		return NULL;

	if (!spv_has(tracker_event, "finished_at"))
		return static_cast<sp_val*>(sp_raise(&KeyError, "'finished_at'"));

	return spv_dict_of("eventId", spv_str(id), "name", spv_str(BRIDGE_SUBSCRIPTIONS_EVENT_NAME),
			   "timestamp", spv_get(tracker_event, "finished_at"), "data", data,
			   "cursor", NULL, NULL);
}

/**
 * @brief Serialises a webhook body.
 *
 * @param body  The envelope to post.
 * @return Its compact UTF-8 JSON; NULL with a pending error.
 * @exception ValueError when it is over 256 KiB or holds a number JSON
 *            cannot carry (NaN, an infinity).
 */

struct sp_bytes *bridge_subscriptions_encode(const sp_val *body)
{
	struct sp_bytes *raw;
	char *text = sp_json_dumps_ex(body, SP_JSON_UNICODE | SP_JSON_COMPACT | SP_JSON_NO_NAN,
				      -1);

	if (!text)
		return NULL;

	if (strlen(text) > BRIDGE_WEBHOOKS_MAX_BODY)
		return static_cast<struct sp_bytes*>(sp_raise(&ValueError, "event body over 256 KiB"));

	raw = SP_NEW(struct sp_bytes);
	raw->data = (const uint8_t *)text;
	raw->len = strlen(text);

	return raw;
}

/**
 * @brief Builds the events/list catalog for a set of groups.
 *
 * @param groups  The supervision groups the operator authorized.
 * @return A list of the one event definition, its input schema naming the
 *         groups in sorted order.
 */

sp_val *bridge_subscriptions_catalog(const Set *groups)
{
	sp_val *input = spv_dict_of(
		"type", spv_str("object"),
		"properties", spv_dict_of(
			"group", spv_dict_of("type", spv_str("string"),
					     "enum", spv_from_strv(groups->sorted()),
					     "description",
					     spv_str("The supervision group: sessions started "
						     "with this group."),
					     NULL),
			"session", spv_dict_of("type", spv_str("string"),
					       "pattern",
					       spv_str(Re::get_pattern(bridge_subscriptions_session())),
					       "description",
					       spv_str("Only this session of the group."), NULL),
			NULL),
		"required", spv_list_of(1, spv_str("group")),
		"additionalProperties", spv_bool(false), NULL);

	return spv_list_of(1, spv_dict_of(
		"name", spv_str(BRIDGE_SUBSCRIPTIONS_EVENT_NAME),
		"description",
		spv_str("A submitted turn of a supervised SPEARKA session ended: its prompt "
			"came back, it was interrupted, or the session exited. Carries "
			"the session, group, turn number, outcome and times, never the "
			"console or the conversation: read those with read_output, "
			"transcript and tool_results. A finished turn is not a validated one."),
		"delivery", spv_list_of(1, spv_str("webhook")),
		"inputSchema", input,
		"payloadSchema", bridge_subscriptions_payload_schema(), NULL));
}

/**
 * @brief Writes one line of the event service's log to the standard error.
 *
 * @param fmt  The line, printf style, without its prefix.
 */

static void SP_PRINTF(1, 2) log_line(const char *fmt, ...)
{
	va_list ap;
	char *text;

	va_start(ap, fmt);
	text = sp_vfmt(fmt, ap);
	va_end(ap);
	fprintf(stderr, "[spearka-chat bridge] events %s\n", text);
	fflush(stderr);
}

/**
 * @brief One body for one subscription, retried on its own.
 *
 * An event looks its subscription up at every attempt: an expired,
 * unsubscribed or revoked one is not delivered to. A control envelope
 * (terminated) carries the destination it was made for.
 */

struct delivery {
	EventService *service;
	const char *sub_id;
	const char *message_id;
	struct sp_bytes *body;
	const char *label;
	sp_val *fixed;		/**< {url, secret} of a control envelope; NULL otherwise. */
	int64_t attempts;
};

/**
 * @brief Creates a delivery.
 *
 * @param service     The service it belongs to.
 * @param sub_id      The subscription it is for.
 * @param message_id  Its webhook-id.
 * @param body        The bytes to post.
 * @param label       "event" or "terminated", for the log.
 * @param fixed       The destination of a control envelope; NULL for an event.
 * @return The delivery, not attempted yet.
 */

static struct delivery *delivery_new(EventService *service, const char *sub_id,
				     const char *message_id, struct sp_bytes *body,
				     const char *label, sp_val *fixed)
{
	struct delivery *self = SP_NEW(struct delivery);

	self->service = service;
	self->sub_id = sub_id;
	self->message_id = message_id;
	self->body = body;
	self->label = label;
	self->fixed = fixed;
	self->attempts = 0;

	return self;
}

/**
 * @brief The default clock of a service: the wall clock.
 *
 * @param ctx  Unused.
 * @return Epoch seconds.
 */

static double wall_clock(void *ctx)
{
	return sp_time_now();
}

/**
 * @brief The default session lookup: no session is known.
 *
 * @param ctx      Unused.
 * @param session  A bridge session id.
 * @return NULL.
 */

static const char *no_session_group(void *ctx, const char *session)
{
	return NULL;
}

/**
 * @brief Reads the service's clock.
 *
 * @param self  The service.
 * @return Epoch seconds.
 */

static double now_of(EventService *self)
{
	return self->clock(self->clock_ctx);
}

/**
 * @brief Gives the key a verification is remembered under.
 *
 * @param principal  The subscriber.
 * @param url        The callback URL.
 * @return The key.
 */

static char *verified_key(const char *principal, const char *url)
{
	return bridge_subscriptions_canonical(spv_list_of(2, spv_str(principal), spv_str(url)));
}

static int load(EventService *self);
static void terminate(EventService *self, const sp_val *record, const char *reason);
static void attempt(void *ctx);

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

EventService *EventService::create(const Set *groups, const char *path,
					   const char *principal,
					   const struct event_service_opts *opts)
{
	EventService *self = SP_NEW(EventService);
	const Strv *hosts = opts ? opts->callback_hosts : NULL;

	self->groups = groups->copy();
	self->path = path;
	self->principal = principal;
	self->callback_hosts = hosts ? hosts->copy() : Strv::create();

	if (opts && opts->transport)
		self->transport = opts->transport;
	else
		self->transport = BridgeWebhooksTransport::create(
			SP_TEMP(struct bridge_webhooks_transport_opts, { .hosts = hosts }));

	self->dispatcher = opts && opts->dispatcher ?
				   opts->dispatcher :
				   Dispatcher::create(BRIDGE_WEBHOOKS_WORKERS,
						  BRIDGE_WEBHOOKS_MAX_PENDING, "events");
	self->clock = opts && opts->clock ? opts->clock : wall_clock;
	self->clock_ctx = opts && opts->clock ? opts->clock_ctx : NULL;

	if (opts && opts->backoff) {
		self->backoff = opts->backoff;
		self->backoff_len = opts->backoff_len;
	} else {
		self->backoff = bridge_webhooks_backoff;
		self->backoff_len = BRIDGE_WEBHOOKS_BACKOFF_LEN;
	}

	self->lock = Lock::create();
	self->subscriptions = spv_dict();
	self->verified = spv_dict();
	self->session_group = no_session_group;
	self->session_group_ctx = NULL;
	self->sent = Map::create();
	self->verifications = Map::create();
	self->delivered = 0;
	self->abandoned = 0;

	if (load(self) < 0)
		return NULL;

	return self;
}

/**
 * @brief Tells the service how to learn a live session's group.
 *
 * @param session_group  The lookup; it answers NULL for an unknown session.
 * @param ctx            Passed to the lookup.
 */

void EventService::attach(bridge_subscriptions_session_group_fn session_group, void *ctx)
{
	this->session_group = session_group;
	this->session_group_ctx = ctx;
}

static int save_locked(EventService *self);

/**
 * @brief Loads the stored subscriptions and verifications.
 *
 * Expired ones are forgotten; those of another principal or of a group no
 * longer authorized are terminated. The store is written back when it lost
 * any.
 *
 * @param self  The service.
 * @return 0; -1 with a pending error when the store cannot be written back.
 */

static int load(EventService *self)
{
	sp_val *stored, *record, *entry;
	sp_val *ended = spv_list();
	char *text = sp_fs_read_text(self->path);
	double now;
	int status;

	if (text) {
		stored = sp_json_loads(text);
	} else {
		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();

			return 0;
		}

		stored = NULL;
	}

	if (!stored) {
		const char *kind;

		if (!sp_err_is(&OSError) && !sp_err_is(&ValueError))
			return -1;

		kind = sp_err_type()->name;
		sp_err_clear();
		log_line("store unreadable, starting empty (%s)", kind);

		return 0;
	}

	now = now_of(self);

	SPV_LIST_FOREACH(spv_get(stored, "subscriptions"), record) {
		sp_val *expires;

		if (!spv_is_dict(record) || !spv_has(record, "id"))
			continue;

		expires = spv_has(record, "expires_at") ? spv_get(record, "expires_at") :
							  spv_int(0);

		if (spv_as_float(expires, 0) <= now)
			continue;

		if (!sp_streq(spv_get_str(record, "principal"), self->principal) ||
		    !spv_get_str(spv_get(record, "arguments"), "group") ||
		    !Set::has(self->groups, spv_get_str(spv_get(record, "arguments"), "group"))) {
			spv_append(ended, record);
			continue;
		}

		spv_set(self->subscriptions, spv_to_str(spv_get(record, "id")), record);
	}

	SPV_LIST_FOREACH(spv_get(stored, "verified"), entry) {
		if (sp_streq(spv_get_str(entry, "principal"), self->principal) &&
		    spv_get_float(entry, "until", 0) > now) {
			sp_val *url = spv_get(entry, "url");

			spv_set(self->verified,
				verified_key(self->principal, url ? spv_to_str(url) : "None"),
				spv_dict_of("principal", spv_str(self->principal), "url", url,
					    "until", spv_get(entry, "until"), NULL));
		}
	}

	SPV_LIST_FOREACH(ended, record)
		terminate(self, record, "access revoked");

	if (spv_len(ended) ||
	    spv_len(self->subscriptions) != spv_len(spv_get(stored, "subscriptions"))) {
		Lock::acquire(self->lock);
		status = save_locked(self);
		Lock::release(self->lock);

		if (status < 0)
			return -1;
	}

	log_line("loaded %zu subscription(s), terminated %zu", spv_len(self->subscriptions),
		 spv_len(ended));

	return 0;
}

/**
 * @brief Writes the store, with the lock held.
 *
 * Atomically, and readable by the bridge's user only: the secrets are in it,
 * and the bridge needs them to sign after a restart. Expired verifications
 * are dropped on the way.
 *
 * @param self  The service.
 * @return 0; -1 with a pending OSError.
 */

static int save_locked(EventService *self)
{
	sp_val *kept = spv_dict(), *stored, *subscriptions = spv_list(), *verified = spv_list();
	char *temporary, *text;
	const char *key;
	sp_val *value;
	double now;
	int fd;

	if (sp_fs_mkdir(sp_path_dirname(self->path), 0700, true, true) < 0)
		return -1;

	now = now_of(self);

	SPV_DICT_FOREACH(self->verified, key, value) {
		if (spv_get_float(value, "until", 0) > now)
			spv_set(kept, key, value);
	}

	self->verified = kept;

	SPV_DICT_FOREACH(self->subscriptions, key, value)
		spv_append(subscriptions, value);

	SPV_DICT_FOREACH(self->verified, key, value)
		spv_append(verified, spv_dict_of("principal", spv_get(value, "principal"),
						 "url", spv_get(value, "url"),
						 "until", spv_get(value, "until"), NULL));

	stored = spv_dict_of("version", spv_int(1), "subscriptions", subscriptions,
			     "verified", verified, NULL);
	text = sp_json_dumps_ex(stored, 0, 1);

	if (!text)
		return -1;

	temporary = sp_cat(self->path, ".tmp", NULL);
	fd = sp_fd_open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0600);

	if (fd < 0)
		return -1;

	if (sp_fd_write_all(fd, text, strlen(text)) < 0 || sp_fd_fsync(fd) < 0) {
		struct sp_err_state *error = sp_err_fetch();

		sp_fd_close(fd);
		sp_err_restore(error);

		return -1;
	}

	if (sp_fd_close(fd) < 0)
		return -1;

	return sp_fs_replace(temporary, self->path);
}

/**
 * @brief Finds a subscription that may still be delivered to, lock held.
 *
 * An expired one is forgotten on the way. Access is checked again: the
 * principal and the group must still be those the operator authorized.
 *
 * @param self    The service.
 * @param sub_id  The subscription id.
 * @param now     Epoch seconds.
 * @return The record; NULL when there is none (test sp_err(): the store may
 *         have failed to be written).
 */

static sp_val *live_locked(EventService *self, const char *sub_id, double now)
{
	sp_val *record = spv_get(self->subscriptions, sub_id);

	if (!record)
		return NULL;

	if (spv_get_float(record, "expires_at", 0) <= now) {
		spv_del(self->subscriptions, sub_id);

		if (save_locked(self) < 0)
			return NULL;

		log_line("%s expired", sub_id);

		return NULL;
	}

	if (!sp_streq(spv_get_str(record, "principal"), self->principal) ||
	    !spv_get_str(spv_get(record, "arguments"), "group") ||
	    !Set::has(self->groups, spv_get_str(spv_get(record, "arguments"), "group")))
		return NULL;

	return record;
}

/**
 * @brief Gives the keys a delivery is signed with, lock held.
 *
 * The current secret, and the previous one while its rotation grace lasts.
 *
 * @param self    The service.
 * @param record  The subscription.
 * @param now     Epoch seconds.
 * @return The keys (struct sp_bytes *); NULL with a pending ValueError.
 */

static Vec *keys_locked(EventService *self, const sp_val *record, double now)
{
	Vec *keys = Vec::create();
	struct sp_bytes *key = bridge_webhooks_parse_secret(spv_get_str(record, "secret"));

	if (!key)
		return NULL;

	keys->push(key);

	if (spv_truthy(spv_get(record, "previous_secret")) &&
	    spv_get_float(record, "previous_until", 0) > now) {
		key = bridge_webhooks_parse_secret(spv_get_str(record, "previous_secret"));

		if (!key)
			return NULL;

		keys->push(key);
	}

	return keys;
}

/**
 * @brief Gives what initialize and server/discover announce.
 *
 * @return {"events": {}, "extensions": {<extension key>: {}}}.
 */

sp_val *EventService::capabilities() const
{
	return spv_dict_of("events", spv_dict(),
			   "extensions", spv_dict_of(BRIDGE_SUBSCRIPTIONS_EXTENSION, spv_dict(), NULL),
			   NULL);
}

/**
 * @brief Answers one events/ request.
 *
 * @param method     One of bridge_subscriptions_methods().
 * @param params     The request's params dict.
 * @param principal  The authenticated caller; NULL for none.
 * @return The result dict; NULL with a pending error.
 * @exception EventError Unsupported for poll and stream, Forbidden for a
 *            caller that is not the service's principal, -32601 for another
 *            method, and whatever subscribe or unsubscribe refuse with.
 */

sp_val *EventService::handle(const char *method, const sp_val *params, const char *principal)
{
	if (sp_streq(method, "events/list"))
		return spv_dict_of("resultType", spv_str("complete"),
				   "events", bridge_subscriptions_catalog(this->groups), NULL);

	if (sp_streq(method, "events/poll") || sp_streq(method, "events/stream"))
		return static_cast<sp_val*>(event_error(BRIDGE_SUBSCRIPTIONS_UNSUPPORTED, "Unsupported",
				   spv_dict_of("feature", spv_str("deliveryMode"),
					       "value", spv_str(sp_streq(method, "events/poll") ?
								"poll" : "push"),
					       NULL)));

	if (!principal || !sp_streq(principal, this->principal))
		return static_cast<sp_val*>(event_error(BRIDGE_SUBSCRIPTIONS_FORBIDDEN, "Forbidden",
				   spv_dict_of("reason",
					       spv_str("an authenticated principal is required"),
					       NULL)));

	if (sp_streq(method, "events/subscribe"))
		return this->subscribe(params, principal);

	if (sp_streq(method, "events/unsubscribe"))
		return this->unsubscribe(params, principal);

	return static_cast<sp_val*>(event_error(-32601, "Method not found", NULL));
}

/**
 * @brief Checks the event a request names and its arguments.
 *
 * @param params  The request's params.
 * @return {group, session}, session only when given; NULL with a pending
 *         EventError.
 */

static sp_val *arguments_of(const sp_val *params)
{
	sp_val *arguments, *group, *session, *out;
	Strv *keys;

	if (!sp_streq(spv_get_str(params, "name"), BRIDGE_SUBSCRIPTIONS_EVENT_NAME) &&
	    !sp_streq(spv_get_str(params, "name"), BRIDGE_SUBSCRIPTIONS_FORMER_EVENT_NAME))
		return static_cast<sp_val*>(event_error(BRIDGE_SUBSCRIPTIONS_NOT_FOUND, "NotFound",
				   spv_dict_of("kind", spv_str("event"), NULL)));

	arguments = spv_has(params, "arguments") ? spv_get(params, "arguments") : spv_dict();

	if (!arguments)
		arguments = spv_dict();

	if (!spv_is_dict(arguments))
		return static_cast<sp_val*>(event_error(BRIDGE_SUBSCRIPTIONS_INVALID_PARAMS,
				   "arguments may name only group and session", NULL));

	keys = spv_keys(arguments);

	for (size_t i = 0; i < keys->len; i++) {
		if (!sp_streq(keys->items[i], "group") && !sp_streq(keys->items[i], "session"))
			return static_cast<sp_val*>(event_error(BRIDGE_SUBSCRIPTIONS_INVALID_PARAMS,
					   "arguments may name only group and session", NULL));
	}

	group = spv_get(arguments, "group");
	session = spv_get(arguments, "session");

	if (!spv_is_str(group) || !bridge_subscriptions_group()->match(spv_as_str(group)))
		return static_cast<sp_val*>(event_error(BRIDGE_SUBSCRIPTIONS_INVALID_PARAMS,
				   "arguments.group is required", NULL));

	if (session && (!spv_is_str(session) ||
			!bridge_subscriptions_session()->match(spv_as_str(session))))
		return static_cast<sp_val*>(event_error(BRIDGE_SUBSCRIPTIONS_INVALID_PARAMS,
				   "arguments.session is not a session id", NULL));

	out = spv_dict_of("group", group, NULL);

	if (session)
		spv_set(out, "session", session);

	return out;
}

/**
 * @brief Checks the callback URL of a delivery.
 *
 * @param self      The service.
 * @param delivery  The request's delivery.
 * @return The URL; NULL with a pending EventError.
 */

static const char *url_of(EventService *self, const sp_val *delivery)
{
	if (!spv_is_dict(delivery))
		return static_cast<const char*>(event_error(BRIDGE_SUBSCRIPTIONS_INVALID_PARAMS, "delivery is required",
				   NULL));

	if (!bridge_webhooks_check_callback_url(spv_get_str(delivery, "url"),
						self->callback_hosts)) {
		char *message;

		if (!sp_err_is(&ValueError))
			return NULL;

		message = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<const char*>(event_error(BRIDGE_SUBSCRIPTIONS_INVALID_PARAMS, message, NULL));
	}

	return spv_get_str(delivery, "url");
}

/**
 * @brief Decides the lifetime granted to a subscription.
 *
 * No expiry is never granted: the longest finite lifetime instead.
 *
 * @param params  The request's params.
 * @param ttl     Set to the lifetime, in seconds.
 * @return 0; -1 with a pending EventError.
 */

static int ttl_of(const sp_val *params, double *ttl)
{
	sp_val *given;
	double seconds;

	if (!spv_has(params, "ttlMs")) {
		*ttl = BRIDGE_SUBSCRIPTIONS_DEFAULT_TTL;

		return 0;
	}

	given = spv_get(params, "ttlMs");

	if (!given) {
		*ttl = BRIDGE_SUBSCRIPTIONS_MAX_TTL;

		return 0;
	}

	if (spv_is_bool(given) || !spv_is_number(given) || spv_as_float(given, 0) < 0) {
		event_error(BRIDGE_SUBSCRIPTIONS_INVALID_PARAMS,
			    "ttlMs must be a number of milliseconds", NULL);

		return -1;
	}

	seconds = spv_as_float(given, 0) / 1000.0;

	if (seconds < BRIDGE_SUBSCRIPTIONS_MIN_TTL)
		seconds = BRIDGE_SUBSCRIPTIONS_MIN_TTL;

	*ttl = seconds < BRIDGE_SUBSCRIPTIONS_MAX_TTL ? seconds : BRIDGE_SUBSCRIPTIONS_MAX_TTL;

	return 0;
}

static int verify(EventService *self, const char *url, struct sp_bytes *key,
		  const char *sub_id, double now);

/**
 * @brief Describes how a subscription's deliveries went, lock held.
 *
 * @param record  The subscription.
 * @return {active, lastDeliveryAt, lastError, failedSince}, the last three
 *         only when set.
 */

static sp_val *status_locked(const sp_val *record)
{
	static const char *const fields[] = { "lastDeliveryAt", "lastError", "failedSince" };
	sp_val *status = spv_dict_of("active", spv_has(record, "active") ?
						       spv_get(record, "active") : spv_bool(true),
				     NULL);

	for (size_t i = 0; i < SP_ARRAY_LEN(fields); i++) {
		if (spv_get(record, fields[i]))
			spv_set(status, fields[i], spv_get(record, fields[i]));
	}

	return status;
}

/**
 * @brief Creates a subscription, or refreshes the one already there.
 *
 * An unverified callback URL is first sent a signed challenge it must echo;
 * that exchange is made with no lock held. A refresh with another secret
 * keeps the previous one valid for the rotation grace.
 *
 * @param params     name, arguments (group, session), delivery (mode, url,
 *                   secret) and ttlMs.
 * @param principal  The authenticated caller.
 * @return {resultType, id, refreshBefore, cursor, truncated}, and
 *         deliveryStatus on a refresh; NULL with a pending error.
 * @exception EventError NotFound, InvalidParams, Unsupported, Forbidden,
 *            ResourceExhausted or CallbackEndpointError, by what is wrong.
 * @exception OSError when the store cannot be written.
 */

sp_val *EventService::subscribe(const sp_val *params, const char *principal)
{
	sp_val *arguments, *delivery, *record, *existing, *status = NULL, *result;
	const char *url, *group, *session, *secret;
	struct sp_bytes *key;
	char *sub_id;
	bool verified, refresh;
	double ttl, now;

	arguments = arguments_of(params);

	if (!arguments)
		return NULL;

	delivery = spv_get(params, "delivery");

	if (spv_is_dict(delivery)) {
		sp_val *mode = spv_has(delivery, "mode") ? spv_get(delivery, "mode") :
							   spv_str("webhook");

		if (!spv_eq(mode, spv_str("webhook")))
			return static_cast<sp_val*>(event_error(BRIDGE_SUBSCRIPTIONS_UNSUPPORTED, "Unsupported",
					   spv_dict_of("feature", spv_str("deliveryMode"),
						       "value",
						       spv_str(sp_cpslice(mode ? spv_to_str(mode) :
										 "None",
									  0, 32)),
						       NULL)));
	}

	url = url_of(this, delivery);

	if (!url)
		return NULL;

	key = bridge_webhooks_parse_secret(spv_get_str(delivery, "secret"));

	if (!key) {
		char *message;

		if (!sp_err_is(&ValueError))
			return NULL;

		message = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<sp_val*>(event_error(BRIDGE_SUBSCRIPTIONS_INVALID_PARAMS, message, NULL));
	}

	if (ttl_of(params, &ttl) < 0)
		return NULL;

	group = spv_get_str(arguments, "group");

	if (!Set::has(this->groups, group))
		return static_cast<sp_val*>(event_error(BRIDGE_SUBSCRIPTIONS_FORBIDDEN, "Forbidden",
				   spv_dict_of("reason",
					       spv_str("not a supervision group the operator "
						       "authorized"),
					       NULL)));

	session = spv_get_str(arguments, "session");

	if (session) {
		const char *known = this->session_group(this->session_group_ctx, session);

		if (!known || !sp_streq(known, group))
			return static_cast<sp_val*>(event_error(BRIDGE_SUBSCRIPTIONS_FORBIDDEN, "Forbidden",
					   spv_dict_of("reason",
						       spv_str("not a supervised session of this "
							       "group"),
						       NULL)));
	}

	sub_id = bridge_subscriptions_subscription_id(principal, url,
						      BRIDGE_SUBSCRIPTIONS_EVENT_NAME, arguments);
	now = now_of(this);

	Lock::acquire(this->lock);
	existing = live_locked(this, sub_id, now);

	if (sp_err()) {
		Lock::release(this->lock);

		return NULL;
	}

	verified = spv_get_float(spv_get(this->verified, verified_key(principal, url)), "until",
				 0) > now;

	if (!existing &&
	    (int64_t)spv_len(this->subscriptions) >= BRIDGE_SUBSCRIPTIONS_MAX_SUBSCRIPTIONS) {
		Lock::release(this->lock);

		return static_cast<sp_val*>(event_error(BRIDGE_SUBSCRIPTIONS_RESOURCE_EXHAUSTED, "ResourceExhausted",
				   spv_dict_of("limit", spv_str("subscriptions"),
					       "max", spv_int(BRIDGE_SUBSCRIPTIONS_MAX_SUBSCRIPTIONS),
					       NULL)));
	}

	Lock::release(this->lock);

	/* The handshake goes out with no lock held: it may take seconds. */

	if (!verified && verify(this, url, key, sub_id, now) < 0)
		return NULL;

	secret = spv_get_str(delivery, "secret");
	Lock::acquire(this->lock);
	record = spv_get(this->subscriptions, sub_id);
	refresh = record != NULL;

	if (!record) {
		record = spv_dict_of("id", spv_str(sub_id), "principal", spv_str(principal),
				     "name", spv_str(BRIDGE_SUBSCRIPTIONS_EVENT_NAME),
				     "arguments", arguments, "url", spv_str(url),
				     "created_at", spv_float(now), NULL);
		spv_set(this->subscriptions, sub_id, record);
	} else if (!sp_streq(spv_get_str(record, "secret"), secret)) {
		spv_set(record, "previous_secret", spv_get(record, "secret"));
		spv_set_float(record, "previous_until", now + BRIDGE_SUBSCRIPTIONS_ROTATION_GRACE);
	}

	spv_set_str(record, "secret", secret);
	spv_set_float(record, "expires_at", now + ttl);
	spv_set_bool(record, "active", true);

	if (!verified)
		spv_set(this->verified, verified_key(principal, url),
			spv_dict_of("principal", spv_str(principal), "url", spv_str(url),
				    "until", spv_float(now + BRIDGE_SUBSCRIPTIONS_VERIFIED_FOR),
				    NULL));

	if (save_locked(this) < 0) {
		Lock::release(this->lock);

		return NULL;
	}

	if (refresh)
		status = status_locked(record);

	Lock::release(this->lock);

	log_line("%s %s group=%s ttl=%llds", refresh ? "refresh" : "subscribe", sub_id, group,
		 (long long)ttl);
	result = spv_dict_of("resultType", spv_str("complete"), "id", spv_str(sub_id),
			     "refreshBefore", spv_str(bridge_subscriptions_iso(now + ttl)),
			     "cursor", NULL, "truncated", spv_bool(false), NULL);

	if (status)
		spv_set(result, "deliveryStatus", status);

	return result;
}

/**
 * @brief Removes a subscription; one already gone is not an error.
 *
 * @param params     name, arguments and delivery.url, as subscribed.
 * @param principal  The authenticated caller.
 * @return {"resultType": "complete"}; NULL with a pending error.
 * @exception EventError NotFound or InvalidParams, by what is wrong.
 * @exception OSError when the store cannot be written.
 */

sp_val *EventService::unsubscribe(const sp_val *params, const char *principal)
{
	sp_val *arguments = arguments_of(params), *delivery;
	const char *url;
	char *sub_id;
	int status = 0;

	if (!arguments)
		return NULL;

	delivery = spv_get(params, "delivery");

	if (!spv_is_dict(delivery) || !spv_is_str(spv_get(delivery, "url")))
		return static_cast<sp_val*>(event_error(BRIDGE_SUBSCRIPTIONS_INVALID_PARAMS, "delivery.url is required",
				   NULL));

	url = spv_get_str(delivery, "url");
	sub_id = bridge_subscriptions_subscription_id(principal, url,
						      BRIDGE_SUBSCRIPTIONS_EVENT_NAME, arguments);

	/* Idempotent, as ChatGPT calls it: no subscription is already gone. */

	Lock::acquire(this->lock);

	if (spv_pop_key(this->subscriptions, sub_id)) {
		status = save_locked(this);

		if (status == 0)
			log_line("unsubscribe %s", sub_id);
	}

	Lock::release(this->lock);

	if (status < 0)
		return NULL;

	return spv_dict_of("resultType", spv_str("complete"), NULL);
}

/**
 * @brief Sends the signed challenge a callback URL must echo first.
 *
 * Nothing else is sent to an endpoint before it echoed one. Verifications
 * are rate-limited per host; a failure is told as a category only.
 *
 * @param self    The service.
 * @param url     The callback URL, already checked.
 * @param key     The subscription's signing key.
 * @param sub_id  The subscription id.
 * @param now     Epoch seconds.
 * @return 0; -1 with a pending EventError (ResourceExhausted or
 *         CallbackEndpointError), or another error of the transport.
 */

static int verify(EventService *self, const char *url, struct sp_bytes *key,
		  const char *sub_id, double now)
{
	struct bridge_webhooks_url *parts = bridge_webhooks_check_callback_url(url, NULL);
	struct bridge_webhooks_post_result *posted;
	struct sp_bytes *body;
	Vec *keys;
	sp_val *recent, *headers, *answer, *echoed;
	char *challenge;

	if (!parts)
		return -1;

	Lock::acquire(self->lock);
	recent = static_cast<sp_val*>(self->verifications->get(parts->hostname));

	if (!recent) {
		recent = spv_list();
		self->verifications->set(parts->hostname, recent);
	}

	while (spv_len(recent) && spv_as_float(spv_at(recent, 0), 0) < now - 60)
		spv_pop(recent, 0);

	if ((int64_t)spv_len(recent) >= BRIDGE_SUBSCRIPTIONS_VERIFICATIONS_PER_MINUTE) {
		Lock::release(self->lock);
		event_error(BRIDGE_SUBSCRIPTIONS_RESOURCE_EXHAUSTED, "ResourceExhausted",
			    spv_dict_of("limit", spv_str("verifications"),
					"max", spv_int(BRIDGE_SUBSCRIPTIONS_VERIFICATIONS_PER_MINUTE),
					NULL));

		return -1;
	}

	spv_append(recent, spv_float(now));
	Lock::release(self->lock);

	challenge = sp_token_urlsafe(32);
	body = bridge_subscriptions_encode(spv_dict_of("type", spv_str("verification"),
						       "challenge", spv_str(challenge), NULL));

	if (!body)
		return -1;

	keys = Vec::create();
	keys->push(key);
	headers = bridge_webhooks_signed_headers(keys, sp_cat("msg_verification_",
							      sp_token_hex(12), NULL),
						 sub_id, body, NULL);
	posted = self->transport->post(url, body, headers);

	if (!posted) {
		const char *category, *reason;

		if (!sp_err_is(&DeliveryError))
			return -1;

		category = spv_get_str(sp_err_payload(), "category");
		reason = sp_streq(category, BRIDGE_WEBHOOKS_HTTP_4XX) ||
					 sp_streq(category, BRIDGE_WEBHOOKS_HTTP_5XX) ?
				 BRIDGE_WEBHOOKS_CHALLENGE_FAILED : category;
		sp_err_clear();
		log_line("verification %s failed: %s", sub_id, reason);
		event_error(BRIDGE_SUBSCRIPTIONS_CALLBACK_ENDPOINT_ERROR, "CallbackEndpointError",
			    spv_dict_of("reason", spv_str(reason), NULL));

		return -1;
	}

	answer = sp_json_loads(sp_strndup((const char *)posted->answer.data, posted->answer.len));

	if (!answer && sp_err()) {
		if (!sp_err_is(&ValueError))
			return -1;

		sp_err_clear();
	}

	echoed = spv_get(answer, "challenge");

	if (!spv_is_str(echoed) || !sp_compare_digest_str(spv_as_str(echoed), challenge)) {
		log_line("verification %s failed: %s", sub_id, BRIDGE_WEBHOOKS_CHALLENGE_FAILED);
		event_error(BRIDGE_SUBSCRIPTIONS_CALLBACK_ENDPOINT_ERROR, "CallbackEndpointError",
			    spv_dict_of("reason", spv_str(BRIDGE_WEBHOOKS_CHALLENGE_FAILED), NULL));

		return -1;
	}

	return 0;
}

/**
 * @brief What a scheduled fan-out is given: the service and its own copy of
 *        the event.
 */

struct fan_out_task {
	EventService *service;
	sp_val *tracker_event;
};

static void fan_out(void *ctx);

/**
 * @brief Takes the end of a turn and schedules its delivery.
 *
 * Called under the session's lock: it never waits. An event of a group the
 * operator did not authorize is ignored.
 *
 * @param tracker_event  The event of a turn tracker.
 * @return True when the fan-out was scheduled.
 */

bool EventService::publish(const sp_val *tracker_event)
{
	struct fan_out_task *task;
	const char *group = spv_get_str(tracker_event, "group");

	if (!group || !Set::has(this->groups, group))
		return false;

	task = SP_NEW(struct fan_out_task);
	task->service = this;
	task->tracker_event = spv_copy(tracker_event);

	return this->dispatcher->schedule(fan_out, task, 0.0);
}

/**
 * @brief Schedules one delivery per subscription an event matches.
 *
 * One delivery per subscription and event, however often the end was
 * published. Runs on a worker of the schedule.
 *
 * @param ctx  The struct fan_out_task.
 */

static void fan_out(void *ctx)
{
	struct fan_out_task *task = static_cast<struct fan_out_task*>(ctx);
	EventService *self = task->service;
	const sp_val *event = task->tracker_event;
	Strv *targets = Strv::create(), *ids;
	struct sp_bytes *body;
	sp_val *occurred = bridge_subscriptions_occurrence(event);
	char *message_id;
	double now;

	if (!occurred)
		return;

	body = bridge_subscriptions_encode(occurred);

	if (!body)
		return;

	message_id = bridge_subscriptions_event_id(event);
	now = now_of(self);

	Lock::acquire(self->lock);
	ids = spv_keys(self->subscriptions);

	for (size_t i = 0; i < ids->len; i++) {
		const char *sub_id = ids->items[i];
		sp_val *record = live_locked(self, sub_id, now), *arguments, *wanted;
		char *key;

		if (sp_err()) {
			Lock::release(self->lock);

			return;
		}

		if (!record)
			continue;

		arguments = spv_get(record, "arguments");
		wanted = spv_has(arguments, "session") ? spv_get(arguments, "session") :
							 spv_get(event, "session");

		if (!spv_eq(spv_get(arguments, "group"), spv_get(event, "group")) ||
		    !spv_eq(wanted, spv_get(event, "session")))
			continue;

		key = bridge_subscriptions_canonical(spv_list_of(2, spv_str(sub_id),
								 spv_str(message_id)));

		if (self->sent->has(key))
			continue;

		self->sent->set(key, NULL);

		while (Map::get_len(self->sent) > BRIDGE_SUBSCRIPTIONS_DEDUPE_LIMIT)
			self->sent->del(self->sent->entries[0].key);

		targets->push(sub_id);
	}

	Lock::release(self->lock);

	for (size_t i = 0; i < targets->len; i++) {
		struct delivery *delivery = delivery_new(self, targets->items[i], message_id, body,
							 "event", NULL);

		if (!self->dispatcher->schedule(attempt, delivery, 0.0))
			log_line("%s %s dropped: schedule full", targets->items[i], message_id);
	}
}

/**
 * @brief Tells a subscriber its subscription ended, at the destination it
 *        had.
 *
 * @param self    The service.
 * @param record  The subscription record.
 * @param reason  Why, as the envelope's error data says it.
 */

static void terminate(EventService *self, const sp_val *record, const char *reason)
{
	sp_val *envelope = spv_dict_of(
		"type", spv_str("terminated"),
		"error", spv_dict_of("code", spv_int(BRIDGE_SUBSCRIPTIONS_FORBIDDEN),
				     "message", spv_str("Forbidden"),
				     "data", spv_dict_of("reason", spv_str(reason), NULL), NULL),
		NULL);
	struct sp_bytes *body = bridge_subscriptions_encode(envelope);
	sp_val *fixed = spv_dict_of("url", spv_get(record, "url"),
				    "secret", spv_get(record, "secret"), NULL);
	struct delivery *delivery;

	if (!body)
		return;

	delivery = delivery_new(self, spv_to_str(spv_get(record, "id")),
				sp_cat("msg_terminated_", sp_token_hex(12), NULL), body,
				"terminated", fixed);
	self->dispatcher->schedule(attempt, delivery, 0.0);
}

static void failed(struct delivery *delivery, sp_val *record, const sp_val *error,
		   double now);

/**
 * @brief Makes one attempt of a delivery.
 *
 * Runs on a worker of the schedule. An event whose subscription is gone is
 * abandoned; a failed attempt is retried or abandoned by failed().
 *
 * @param ctx  The struct delivery.
 */

static void attempt(void *ctx)
{
	struct delivery *delivery = static_cast<struct delivery*>(ctx);
	EventService *self = delivery->service;
	Vec *keys;
	sp_val *record = NULL, *headers, *error;
	const char *url;
	double now = now_of(self);

	Lock::acquire(self->lock);

	if (delivery->fixed) {
		struct sp_bytes *key;

		url = spv_get_str(delivery->fixed, "url");
		key = bridge_webhooks_parse_secret(spv_get_str(delivery->fixed, "secret"));

		if (!key) {
			Lock::release(self->lock);

			return;
		}

		keys = Vec::create();
		keys->push(key);
	} else {
		record = live_locked(self, delivery->sub_id, now);

		if (!record) {
			if (!sp_err()) {
				self->abandoned += 1;
				log_line("%s %s abandoned: no live subscription", delivery->sub_id,
					 delivery->message_id);
			}

			Lock::release(self->lock);

			return;
		}

		url = spv_get_str(record, "url");
		keys = keys_locked(self, record, now);

		if (!keys) {
			Lock::release(self->lock);

			return;
		}
	}

	Lock::release(self->lock);

	delivery->attempts += 1;
	headers = bridge_webhooks_signed_headers(keys, delivery->message_id, delivery->sub_id,
						 delivery->body, NULL);

	if (!self->transport->post(url, delivery->body, headers)) {
		if (!sp_err_is(&DeliveryError))
			return;

		error = sp_err_payload();
		sp_err_clear();
		failed(delivery, record, error, now);

		return;
	}

	Lock::acquire(self->lock);

	if (record) {
		spv_set_str(record, "lastDeliveryAt", bridge_subscriptions_iso(now));
		spv_set(record, "lastError", NULL);
		spv_set(record, "failedSince", NULL);
	}

	self->delivered += 1;
	Lock::release(self->lock);

	log_line("%s %s %s delivered (attempt %lld)", delivery->sub_id, delivery->label,
		 delivery->message_id, (long long)delivery->attempts);
}

/**
 * @brief Records a failed attempt, and retries or abandons the delivery.
 *
 * 410 and 413 are final for this delivery; the rest is retried, a bounded
 * number of times.
 *
 * @param delivery  The delivery.
 * @param record    Its subscription; NULL for a control envelope.
 * @param error     The DeliveryError's payload: category and status.
 * @param now       Epoch seconds of the attempt.
 */

static void failed(struct delivery *delivery, sp_val *record, const sp_val *error, double now)
{
	EventService *self = delivery->service;
	const char *category = spv_get_str(error, "category");
	int64_t status = spv_get_int(error, "status", 0);
	bool final, retry;

	Lock::acquire(self->lock);

	if (record) {
		spv_set_str(record, "lastError", category);

		if (!spv_truthy(spv_get(record, "failedSince")))
			spv_set_str(record, "failedSince", bridge_subscriptions_iso(now));
	}

	Lock::release(self->lock);

	final = status == 410 || status == 413;
	retry = !final && delivery->attempts <= (int64_t)self->backoff_len;
	log_line("%s %s %s attempt %lld failed: %s%s", delivery->sub_id, delivery->label,
		 delivery->message_id, (long long)delivery->attempts, category,
		 retry ? "" : ", abandoned");

	if (retry) {
		self->dispatcher->schedule(attempt, delivery,
				    self->backoff[delivery->attempts - 1]);
	} else {
		Lock::acquire(self->lock);
		self->abandoned += 1;
		Lock::release(self->lock);
	}
}

/**
 * @brief Counts what the service holds and did.
 *
 * @return {subscriptions, delivered, abandoned, dropped, pending}.
 */

sp_val *EventService::status()
{
	sp_val *status;

	Lock::acquire(this->lock);
	status = spv_dict_of("subscriptions", spv_int((int64_t)spv_len(this->subscriptions)),
			     "delivered", spv_int(this->delivered),
			     "abandoned", spv_int(this->abandoned),
			     "dropped", spv_int(this->dispatcher->dropped),
			     "pending", spv_int(this->dispatcher->pending()), NULL);
	Lock::release(this->lock);

	return status;
}

/**
 * @brief Lets due deliveries leave, then stops the schedule.
 *
 * The ends of the sessions the bridge just stopped get a short chance to
 * leave; what is still due later is dropped.
 *
 * @param drain  Seconds given to what is due now (3 usually).
 */

void EventService::close(double drain)
{
	this->dispatcher->idle(drain);
	this->dispatcher->close(2.0);
}
