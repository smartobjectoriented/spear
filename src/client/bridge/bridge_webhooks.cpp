/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Signed webhook delivery for the bridge's MCP event subscriptions: the
 * Standard Webhooks signature, the callback URL and address checks, one
 * pinned HTTPS POST, and the bounded schedule the deliveries run on.
 */

#include <client/bridge/bridge_webhooks.h>

#include <common/sp_hash.h>
#include <common/sp_http.h>
#include <common/sp_net.h>
#include <common/sp_thread.h>
#include <common/sp_time.h>
#include <common/sp_url.h>

SP_EXC_DEFINE(DeliveryError, Exception);

const double bridge_webhooks_backoff[BRIDGE_WEBHOOKS_BACKOFF_LEN] = { 5.0, 30.0, 120.0, 480.0 };

/**
 * @brief Lists the failure categories.
 *
 * @return The six BRIDGE_WEBHOOKS_ category values; shared, never modified.
 */

const Strv *bridge_webhooks_categories(void)
{
	static const Strv *categories;

	if (!categories)
		categories = Strv::of(BRIDGE_WEBHOOKS_CONNECTION_REFUSED,
					BRIDGE_WEBHOOKS_TIMEOUT_ERROR, BRIDGE_WEBHOOKS_TLS_ERROR,
					BRIDGE_WEBHOOKS_HTTP_4XX, BRIDGE_WEBHOOKS_HTTP_5XX,
					BRIDGE_WEBHOOKS_CHALLENGE_FAILED, NULL);

	return categories;
}

/**
 * @brief Records a delivery failure as the pending error.
 *
 * @param category  One of the BRIDGE_WEBHOOKS_ category values.
 * @param detail    What failed, for the bridge's own use; "" for nothing.
 * @param status    The endpoint's HTTP status; 0 when it gave none.
 * @return NULL, always.
 */

static void *delivery_error(const char *category, const char *detail, int64_t status)
{
	sp_val *payload = spv_dict_of("category", spv_str(category), "detail", spv_str(detail),
				      NULL);

	if (status)
		spv_set_int(payload, "status", status);

	return sp_raise_with(&DeliveryError, payload, "%s", category);
}

/**
 * @brief Extracts the signing key of a whsec_ secret.
 *
 * @param value  The secret as the subscriber gave it; NULL when it gave
 *               something that is not a string.
 * @return The key, 24 to 64 bytes; NULL with a pending error otherwise.
 * @exception ValueError when the value is not a whsec_ secret, is not valid
 *            base64, or decodes to a key of another length.
 */

struct sp_bytes *bridge_webhooks_parse_secret(const char *value)
{
	struct sp_bytes *key;
	struct sp_bytes decoded;

	if (!value || !sp_startswith(value, BRIDGE_WEBHOOKS_SECRET_PREFIX))
		return static_cast<struct sp_bytes*>(sp_raise(&ValueError, "delivery.secret must be a whsec_ secret"));

	decoded = sp_b64decode(value + strlen(BRIDGE_WEBHOOKS_SECRET_PREFIX), true);

	if (sp_err()) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return static_cast<struct sp_bytes*>(sp_raise(&ValueError, "delivery.secret is not valid base64"));
	}

	if (decoded.len < BRIDGE_WEBHOOKS_SECRET_MIN || decoded.len > BRIDGE_WEBHOOKS_SECRET_MAX)
		return static_cast<struct sp_bytes*>(sp_raise(&ValueError, "delivery.secret must decode to %d to %d bytes",
				BRIDGE_WEBHOOKS_SECRET_MIN, BRIDGE_WEBHOOKS_SECRET_MAX));

	key = SP_NEW(struct sp_bytes);
	*key = decoded;

	return key;
}

/**
 * @brief Computes the webhook-signature header value.
 *
 * One v1 signature per key, space-separated, so a receiver holding either
 * secret of a rotation verifies it.
 *
 * @param keys        Signing keys (struct sp_bytes *).
 * @param message_id  The webhook-id.
 * @param timestamp   The webhook-timestamp, as sent.
 * @param body        The exact bytes posted.
 * @return "v1,<base64>" for each key, joined by one space.
 */

char *bridge_webhooks_sign(const Vec *keys, const char *message_id,
			   const char *timestamp, const struct sp_bytes *body)
{
	Strv *parts = Strv::create();
	Buf *signed_ = Buf::create();

	signed_->addf("%s.%s.", message_id, timestamp);

	if (body && body->len)
		signed_->addn((const char *)body->data, body->len);

	for (size_t i = 0; keys && i < keys->len; i++) {
		const struct sp_bytes *key = static_cast<const struct sp_bytes*>(keys->items[i]);
		struct sp_bytes mac = Hmac::bytes(SP_HASH_SHA256, key->data, key->len,
						    signed_->data, signed_->len);

		parts->push(sp_cat("v1,", sp_b64encode(mac.data, mac.len), NULL));
	}

	return sp_join(" ", parts);
}

/**
 * @brief Builds the headers of one attempt: a fresh timestamp and its
 *        signature.
 *
 * @param keys             Signing keys (struct sp_bytes *).
 * @param message_id       The webhook-id.
 * @param subscription_id  The subscription the body is for.
 * @param body             The exact bytes posted.
 * @param now              Epoch seconds to stamp with; NULL for the clock.
 * @return A dict of header name to value: Content-Type, webhook-id,
 *         webhook-timestamp, webhook-signature, X-MCP-Subscription-Id.
 */

sp_val *bridge_webhooks_signed_headers(const Vec *keys, const char *message_id,
				       const char *subscription_id,
				       const struct sp_bytes *body, const sp_val *now)
{
	double moment = now ? spv_as_float(now, 0.0) : sp_time_now();
	char *timestamp = sp_int_str((int64_t)moment);

	return spv_dict_of("Content-Type", spv_str("application/json"),
			   "webhook-id", spv_str(message_id),
			   "webhook-timestamp", spv_str(timestamp),
			   "webhook-signature",
			   spv_str(bridge_webhooks_sign(keys, message_id, timestamp, body)),
			   "X-MCP-Subscription-Id", spv_str(subscription_id), NULL);
}

/**
 * @brief Tells whether the operator's list lets callbacks go to a host.
 *
 * No list allows any host; otherwise the host itself, or a subdomain of an
 * entry written with a leading dot. Case and a trailing dot are ignored.
 *
 * @param host   The URL's host name.
 * @param hosts  The allowed hosts; NULL or empty for any.
 * @return True when the host is allowed.
 */

bool bridge_webhooks_host_allowed(const char *host, const Strv *hosts)
{
	if (!hosts || !hosts->len)
		return true;

	host = sp_rstrip_chars(sp_lower(host), ".");

	for (size_t i = 0; i < hosts->len; i++) {
		const char *entry = sp_rstrip_chars(sp_lower(hosts->items[i]), ".");

		if (sp_streq(host, sp_lstrip_chars(entry, ".")) ||
		    (sp_startswith(entry, ".") && sp_endswith(host, entry)))
			return true;
	}

	return false;
}

/**
 * @brief Validates the URL a subscription may deliver to, and splits it.
 *
 * It must be an absolute https URL of at most BRIDGE_WEBHOOKS_MAX_URL
 * characters, in printable ASCII without spaces, with no credentials and no
 * fragment, and to a host the operator allows.
 *
 * @param url    The URL as the subscriber gave it; NULL when it gave
 *               something that is not a string.
 * @param hosts  The allowed hosts; NULL or empty for any.
 * @return The split URL; NULL with a pending error when it is refused.
 * @exception ValueError naming the rule the URL breaks.
 */

struct bridge_webhooks_url *bridge_webhooks_check_callback_url(const char *url,
							       const Strv *hosts)
{
	struct bridge_webhooks_url *out;
	Url *parts;
	const char *hostname;
	int port;

	if (sp_empty(url) || sp_cplen(url) > BRIDGE_WEBHOOKS_MAX_URL)
		return static_cast<struct bridge_webhooks_url*>(sp_raise(&ValueError, "delivery.url must be an absolute https URL"));

	parts = Url::split(url);
	port = parts ? parts->port() : -1;

	if (sp_err()) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return static_cast<struct bridge_webhooks_url*>(sp_raise(&ValueError, "delivery.url is not a valid URL"));
	}

	hostname = parts->hostname();

	if (!sp_streq(parts->scheme, "https") || sp_empty(hostname))
		return static_cast<struct bridge_webhooks_url*>(sp_raise(&ValueError, "delivery.url must be an absolute https URL"));

	if (parts->username() || parts->password() || !sp_empty(parts->fragment))
		return static_cast<struct bridge_webhooks_url*>(sp_raise(&ValueError,
				"delivery.url must not carry credentials or a fragment"));

	for (const unsigned char *c = (const unsigned char *)url; *c; c++) {
		if (*c < 33 || *c > 126)
			return static_cast<struct bridge_webhooks_url*>(sp_raise(&ValueError,
					"delivery.url must be plain ASCII without spaces"));
	}

	if (!bridge_webhooks_host_allowed(hostname, hosts))
		return static_cast<struct bridge_webhooks_url*>(sp_raise(&ValueError, "delivery.url host is not one the operator allows"));

	out = SP_NEW(struct bridge_webhooks_url);
	out->scheme = parts->scheme;
	out->hostname = hostname;
	out->port = port > 0 ? port : 0;
	out->path = sp_or(parts->path, "");
	out->query = sp_or(parts->query, "");

	return out;
}

/**
 * @brief Tells whether a delivery may connect to an address.
 *
 * A globally routable unicast address, by the IANA special-purpose
 * registries; an IPv4-mapped IPv6 address is judged as its IPv4 one. With
 * allow_private, any address but the unspecified and multicast ones: for a
 * test receiver the operator runs.
 *
 * @param address        An IPv4 or IPv6 literal; a zone suffix is ignored.
 * @param allow_private  Accept private and loopback addresses too.
 * @return True when allowed; false also on error, so test sp_err().
 * @exception ValueError when the text is not an IP address.
 */

bool bridge_webhooks_address_allowed(const char *address, bool allow_private)
{
	Ip *ip, *mapped;
	char *plain;

	sp_partition(address, "%", &plain, NULL);
	ip = Ip::parse(plain);

	if (!ip)
		return false;

	mapped = ip->version == 6 ? ip->ipv4_mapped() : NULL;

	if (mapped)
		ip = mapped;

	if (ip->is_unspecified() || ip->is_multicast())
		return false;

	return allow_private ? true : ip->is_global();
}

/**
 * @brief The system's resolver, as a transport's default one.
 *
 * @param ctx   Unused.
 * @param host  The name to resolve.
 * @param port  The port the connection will go to.
 * @return The addresses; NULL with a pending error.
 */

static Strv *system_resolver(void *ctx, const char *host, int64_t port)
{
	return sp_net_resolve(host, (int)port);
}

/**
 * @brief Creates a transport.
 *
 * @param opts  Its settings; NULL for the defaults.
 * @return The transport.
 */

BridgeWebhooksTransport *BridgeWebhooksTransport::create(const struct bridge_webhooks_transport_opts *opts)
{
	BridgeWebhooksTransport *self = new BridgeWebhooksTransport();

	self->setup(opts);

	return self;
}

/**
 * @brief Applies a transport's settings.
 *
 * @param opts  Its settings; NULL for the defaults.
 */

void BridgeWebhooksTransport::setup(const struct bridge_webhooks_transport_opts *opts)
{
	this->allow_private = opts ? opts->allow_private : false;
	this->ca_file = opts ? opts->ca_file : NULL;
	this->timeout = opts && opts->timeout > 0 ? opts->timeout : BRIDGE_WEBHOOKS_TIMEOUT;
	this->resolver = opts && opts->resolver ? opts->resolver : system_resolver;
	this->resolver_ctx = opts && opts->resolver ? opts->resolver_ctx : NULL;
	this->hosts = opts && opts->hosts ? opts->hosts->copy() : Strv::create();

}

/**
 * @brief Picks the address a delivery connects to.
 *
 * Every address the name resolves to must be allowed, so that a mixed answer
 * cannot slip an internal one past the check. An IP literal is its own
 * answer.
 *
 * @param host  The URL's host name or IP literal.
 * @param port  The port the connection will go to.
 * @return The first address; NULL with a pending error.
 * @exception DeliveryError "connection_refused" when the name does not
 *            resolve or an answer is not an allowed address.
 */

char *BridgeWebhooksTransport::resolve(const char *host, int64_t port)
{
	Strv *addresses;
	Ip *literal = Ip::parse(host);

	if (literal) {
		addresses = Strv::of(literal->str(), NULL);
	} else {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();
		addresses = this->resolver(this->resolver_ctx, host, port);

		if (!addresses) {
			if (!sp_err() || sp_err_is(&OSError) || sp_err_is(&UnicodeError) ||
			    sp_err_is(&NetResolveError)) {
				sp_err_clear();

				return static_cast<char*>(delivery_error(BRIDGE_WEBHOOKS_CONNECTION_REFUSED,
						      "resolve", 0));
			}

			return NULL;
		}
	}

	if (!addresses->len)
		return static_cast<char*>(delivery_error(BRIDGE_WEBHOOKS_CONNECTION_REFUSED, "resolve", 0));

	/*
	 * Every answer must be allowed, so that a mixed answer cannot slip an
	 * internal address past the check.
	 */

	for (size_t i = 0; i < addresses->len; i++) {
		bool allowed = bridge_webhooks_address_allowed(addresses->items[i],
							      this->allow_private);

		SP_PROPAGATE(NULL);

		if (!allowed)
			return static_cast<char*>(delivery_error(BRIDGE_WEBHOOKS_CONNECTION_REFUSED,
					      "blocked address", 0));
	}

	return sp_strdup(addresses->items[0]);
}

/**
 * @brief Makes one HTTPS POST to a checked address.
 *
 * The connection goes to the address, while the host name stays the one of
 * the URL for the Host header, SNI and the certificate check. No proxy is
 * used, no redirect is followed and the answer is read up to the response
 * cap.
 *
 * @param self     The transport.
 * @param parts    The validated callback URL.
 * @param port     The port to connect to.
 * @param address  The checked address.
 * @param body     The bytes to post.
 * @param headers  Dict of header name to value.
 * @param status   Set to the HTTP status.
 * @param answer   Set to the first bytes of the answer.
 * @return 0; -1 with a pending DeliveryError when the exchange failed, or
 *         KeyboardInterrupt.
 */

static int pinned_post(BridgeWebhooksTransport *self,
		       const struct bridge_webhooks_url *parts, int64_t port,
		       const char *address, const struct sp_bytes *body, const sp_val *headers,
		       int64_t *status, struct sp_bytes *answer)
{
	const char *host = sp_contains(parts->hostname, ":") ?
		sp_cat("[", parts->hostname, "]", NULL) : parts->hostname;
	const char *target = sp_cat(sp_empty(parts->path) ? "/" : parts->path,
				    sp_empty(parts->query) ? "" : "?", parts->query, NULL);
	HttpReq *request;
	HttpResp *response;
	bool has_kind = false;
	const char *name;
	sp_val *value;

	request = HttpReq::create("POST", sp_fmt("https://%s:%lld%s", host, (long long)port,
						 target));

	SPV_DICT_FOREACH(headers, name, value) {
		if (sp_streq(sp_lower(name), "content-type"))
			has_kind = true;

		if (!sp_streq(name, "User-Agent"))
			request->header(name, spv_to_str(value));
	}

	request->header("User-Agent", BRIDGE_WEBHOOKS_USER_AGENT);
	request->header("Accept-Encoding", "identity");
	request->headers->push("Accept:");
	request->headers->push("Expect:");

	if (!has_kind)
		request->headers->push("Content-Type:");

	request->body = body->len ? (const void *)body->data : "";
	request->body_len = body->len;
	request->resolve_ip = address;
	request->proxy = "";
	request->ca_file = self->ca_file;
	request->max_bytes = BRIDGE_WEBHOOKS_MAX_RESPONSE;
	request->truncate = true;

	/*
	 * The timeout bounds each wait rather than the whole exchange: the
	 * connection, then any stall of the answer.
	 */

	request->connect_timeout = self->timeout;
	request->read_timeout = self->timeout;
	response = sp_http_request(request);

	if (!response) {
		const char *category = BRIDGE_WEBHOOKS_CONNECTION_REFUSED;

		if (!sp_err_is(&OSError) && !sp_err_is(&ValueError))
			return -1;

		if (sp_err_is(&HTTPTimeoutError) || sp_err_is(&TimeoutError))
			category = BRIDGE_WEBHOOKS_TIMEOUT_ERROR;
		else if (sp_err_is(&HTTPTLSError))
			category = BRIDGE_WEBHOOKS_TLS_ERROR;

		sp_err_clear();
		delivery_error(category, "", 0);

		return -1;
	}

	*status = response->status;
	answer->data = (const uint8_t *)response->body;
	answer->len = response->body_len;

	return 0;
}

/**
 * @brief Posts one body to a callback URL.
 *
 * The URL is validated again, its host resolved and checked, and the
 * connection pinned to the checked address. A redirect is not followed: it
 * is the endpoint's failure.
 *
 * @param url      The callback URL.
 * @param body     The bytes to post, at most BRIDGE_WEBHOOKS_MAX_BODY.
 * @param headers  Dict of header name to value; User-Agent is added.
 * @return The answer of a 2xx; NULL with a pending error for anything else.
 * @exception DeliveryError with the category of the failure, and the HTTP
 *            status in its payload when the endpoint answered.
 */

struct bridge_webhooks_post_result *BridgeWebhooksTransport::post(const char *url,
								  const struct sp_bytes *body,
								  const sp_val *headers)
{
	struct bridge_webhooks_post_result *out;
	struct bridge_webhooks_url *parts;
	const char *address;
	int64_t port;

	if (body->len > BRIDGE_WEBHOOKS_MAX_BODY)
		return static_cast<struct bridge_webhooks_post_result*>(delivery_error(BRIDGE_WEBHOOKS_HTTP_4XX, "body over 256 KiB", 0));

	parts = bridge_webhooks_check_callback_url(url, this->hosts);

	if (!parts) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return static_cast<struct bridge_webhooks_post_result*>(delivery_error(BRIDGE_WEBHOOKS_CONNECTION_REFUSED, "url", 0));
	}

	port = parts->port ? parts->port : 443;
	address = this->resolve(parts->hostname, port);

	if (!address)
		return NULL;

	out = SP_NEW(struct bridge_webhooks_post_result);

	if (pinned_post(this, parts, port, address, body, headers, &out->status, &out->answer) <
	    0)
		return NULL;

	if (out->status >= 200 && out->status < 300)
		return out;

	/* A redirect is not followed: it is the endpoint's failure. */

	return static_cast<struct bridge_webhooks_post_result*>(delivery_error(out->status >= 500 ? BRIDGE_WEBHOOKS_HTTP_5XX :
						   BRIDGE_WEBHOOKS_HTTP_4XX,
			      "", out->status));
}

/**
 * @brief One task waiting in a schedule.
 */

struct dispatcher_entry {
	double due;	/**< Monotonic time it may run from. */
	int64_t seq;	/**< Scheduling order, which breaks ties. */
	bridge_webhooks_task_fn task;
	void *ctx;
};

static void work(void *ctx);

/**
 * @brief Creates a schedule and starts its workers.
 *
 * @param workers  Number of worker threads; BRIDGE_WEBHOOKS_WORKERS usually.
 * @param limit    Most tasks pending at once; BRIDGE_WEBHOOKS_MAX_PENDING
 *                 usually.
 * @param name     Prefix of the workers' thread names; NULL for "events".
 * @return The schedule.
 */

Dispatcher *Dispatcher::create(int64_t workers, int64_t limit, const char *name)
{
	Dispatcher *self = SP_NEW(Dispatcher);

	self->heap = Vec::create();
	self->seq = 0;
	self->lock = Cond::create();
	self->limit = limit;
	self->stopping = false;
	self->running = 0;
	self->dropped = 0;
	self->failed = 0;
	self->threads = Vec::create();

	for (int64_t index = 0; index < workers; index++) {
		Thread *thread = Thread::create(
			work, self, sp_fmt("%s-%lld", sp_or(name, "events"), (long long)index),
			true);

		self->threads->push(thread);
	}

	for (size_t i = 0; i < self->threads->len; i++)
		Thread::start(static_cast<Thread*>(self->threads->items[i]));

	return self;
}

/**
 * @brief Schedules a task to run after a delay.
 *
 * @param task   The work.
 * @param ctx    Passed to the task.
 * @param delay  Seconds from now; a negative one reads as 0.
 * @return False when the schedule is full or closing: the task is dropped.
 */

bool Dispatcher::schedule(bridge_webhooks_task_fn task, void *ctx, double delay)
{
	struct dispatcher_entry *entry;
	size_t at;

	Cond::acquire(this->lock);

	if (this->stopping || (int64_t)this->heap->len >= this->limit) {
		this->dropped += 1;
		Cond::release(this->lock);

		return false;
	}

	entry = SP_NEW(struct dispatcher_entry);
	entry->due = sp_time_monotonic() + (delay > 0.0 ? delay : 0.0);
	entry->seq = this->seq++;
	entry->task = task;
	entry->ctx = ctx;

	/* Kept in order of (due, seq), so the first entry is the next to run. */

	for (at = this->heap->len; at > 0; at--) {
		const struct dispatcher_entry *before = static_cast<const struct dispatcher_entry*>(this->heap->items[at - 1]);

		if (before->due <= entry->due)
			break;
	}

	this->heap->insert((int64_t)at, entry);
	Cond::notify(this->lock, 1);
	Cond::release(this->lock);

	return true;
}

/**
 * @brief Counts the tasks waiting or running.
 *
 * @return Their number.
 */

int64_t Dispatcher::pending()
{
	int64_t count;

	Cond::acquire(this->lock);
	count = (int64_t)this->heap->len + this->running;
	Cond::release(this->lock);

	return count;
}

/**
 * @brief Waits until nothing is due or running.
 *
 * Work scheduled for later is not waited on.
 *
 * @param timeout  Seconds to wait at most (10 for a test, a few at shutdown).
 * @return False when the wait timed out with work still due or running.
 */

bool Dispatcher::idle(double timeout)
{
	double deadline = sp_time_monotonic() + timeout;

	Cond::acquire(this->lock);

	while (this->heap->len || this->running) {
		const struct dispatcher_entry *first = static_cast<const struct dispatcher_entry*>(this->heap->len ? this->heap->items[0] :
									 NULL);
		double left;

		/* Work scheduled for later is not waited on. */

		if (!this->running && first && first->due > sp_time_monotonic() + 0.05) {
			Cond::release(this->lock);

			return true;
		}

		left = deadline - sp_time_monotonic();

		if (left <= 0) {
			Cond::release(this->lock);

			return false;
		}

		Cond::wait(this->lock, left < 0.05 ? left : 0.05);

		if (sp_err()) {
			Cond::release(this->lock);

			return false;
		}
	}

	Cond::release(this->lock);

	return true;
}

/**
 * @brief Stops the workers and drops what is still pending.
 *
 * @param timeout  Seconds each worker is given to end its task (2 usually).
 */

void Dispatcher::close(double timeout)
{
	Cond::acquire(this->lock);
	this->stopping = true;
	this->heap->clear();
	this->lock->notify_all();
	Cond::release(this->lock);

	for (size_t i = 0; i < this->threads->len; i++) {
		Thread::join_timeout(static_cast<Thread*>(this->threads->items[i]), timeout);
		SP_PROPAGATE_VOID();
	}
}

/**
 * @brief Body of a worker: runs each task when it is due, until closed.
 *
 * @param ctx  The Dispatcher.
 */

static void work(void *ctx)
{
	Dispatcher *self = static_cast<Dispatcher*>(ctx);

	for (;;) {
		struct dispatcher_entry *entry;
		bool fatal;

		Cond::acquire(self->lock);

		while (!self->stopping) {
			if (self->heap->len) {
				const struct dispatcher_entry *first = static_cast<const struct dispatcher_entry*>(self->heap->items[0]);
				double wait = first->due - sp_time_monotonic();

				if (wait <= 0)
					break;

				Cond::wait(self->lock, wait < 1.0 ? wait : 1.0);
			} else {
				Cond::wait(self->lock, SP_NO_TIMEOUT);
			}
		}

		if (self->stopping) {
			Cond::release(self->lock);

			return;
		}

		entry = static_cast<struct dispatcher_entry*>(self->heap->pop(0));
		self->running += 1;
		Cond::release(self->lock);

		entry->task(entry->ctx);

		if (sp_err_is(&Exception)) {
			self->failed += 1;
			fprintf(stderr, "[spear-chat bridge] events task failed: %s\n",
				sp_err_type()->name);
			sp_err_clear();
		}

		fatal = sp_err();
		Cond::acquire(self->lock);
		self->running -= 1;
		self->lock->notify_all();
		Cond::release(self->lock);

		if (fatal)
			return;
	}
}
