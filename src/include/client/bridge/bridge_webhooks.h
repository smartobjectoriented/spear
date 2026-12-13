/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Signed webhook delivery for the bridge's MCP event subscriptions.
 *
 * Delivery follows the Events extension (io.modelcontextprotocol/events) as
 * ChatGPT receives it: Standard Webhooks HMAC-SHA256 over
 * "<webhook-id>.<webhook-timestamp>.<body>", the subscription id in
 * X-MCP-Subscription-Id, one event per POST of at most 256 KiB.
 *
 * The callback URL is the subscriber's, so it is untrusted: it must be
 * https, carry no credentials or fragment, and resolve only to globally
 * routable addresses. The check is made at every connection, and the
 * connection goes to the address that was checked, with the URL's host name
 * kept for the Host header, SNI and certificate verification, so a DNS
 * answer cannot change between the check and the connection. No redirect is
 * followed. An endpoint's answer is reduced to a category (timeout,
 * http_5xx, ...): no body, header or status line of it is ever logged or
 * returned to a client.
 */

#ifndef BRIDGE_BRIDGE_WEBHOOKS_H
#define BRIDGE_BRIDGE_WEBHOOKS_H

#include <common/sp.h>

struct sp_cond;

/**
 * @brief Limits and identity of one delivery attempt.
 */

#define BRIDGE_WEBHOOKS_USER_AGENT "spear-bridge-events/1"
#define BRIDGE_WEBHOOKS_MAX_BODY (256 * 1024)
#define BRIDGE_WEBHOOKS_MAX_RESPONSE (64 * 1024)
#define BRIDGE_WEBHOOKS_MAX_URL 2048
#define BRIDGE_WEBHOOKS_TIMEOUT 5.0

/**
 * @brief Shape of a Standard Webhooks secret: a prefix, then 24 to 64 bytes
 *        in base64.
 */

#define BRIDGE_WEBHOOKS_SECRET_PREFIX "whsec_"
#define BRIDGE_WEBHOOKS_SECRET_MIN 24
#define BRIDGE_WEBHOOKS_SECRET_MAX 64

/**
 * @brief The categories an endpoint failure is reported as.
 *
 * They are all that deliveryStatus.lastError and a CallbackEndpointError's
 * data.reason ever say: nothing of the endpoint's answer.
 */

#define BRIDGE_WEBHOOKS_CONNECTION_REFUSED "connection_refused"
#define BRIDGE_WEBHOOKS_TIMEOUT_ERROR "timeout"
#define BRIDGE_WEBHOOKS_TLS_ERROR "tls_error"
#define BRIDGE_WEBHOOKS_HTTP_4XX "http_4xx"
#define BRIDGE_WEBHOOKS_HTTP_5XX "http_5xx"
#define BRIDGE_WEBHOOKS_CHALLENGE_FAILED "challenge_failed"

/**
 * @brief Bounds of the delivery schedule.
 */

#define BRIDGE_WEBHOOKS_MAX_PENDING 1024
#define BRIDGE_WEBHOOKS_WORKERS 2

/**
 * @brief Seconds waited before attempts 2 to 5 of one delivery.
 *
 * Five attempts within about eleven minutes, never indefinitely.
 */

#define BRIDGE_WEBHOOKS_BACKOFF_LEN 4
extern const double bridge_webhooks_backoff[BRIDGE_WEBHOOKS_BACKOFF_LEN];

/**
 * @brief Lists the failure categories.
 *
 * @return The six BRIDGE_WEBHOOKS_ category values; shared, never modified.
 */

const struct sp_strv *bridge_webhooks_categories(void);

/**
 * @brief One attempt that reached no 2xx.
 *
 * The message is the category, which is all that is told. The payload is a
 * dict: "category" (str), "detail" (str, for the bridge's own log), and
 * "status" (int) only when the endpoint answered with an HTTP status.
 */

SP_EXC_DECLARE(DeliveryError);

/**
 * @brief Extracts the signing key of a whsec_ secret.
 *
 * @param value  The secret as the subscriber gave it; NULL when it gave
 *               something that is not a string.
 * @return The key, 24 to 64 bytes; NULL with a pending error otherwise.
 * @exception ValueError when the value is not a whsec_ secret, is not valid
 *            base64, or decodes to a key of another length.
 */

struct sp_bytes *bridge_webhooks_parse_secret(const char *value);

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

char *bridge_webhooks_sign(const struct sp_vec *keys, const char *message_id,
			   const char *timestamp, const struct sp_bytes *body);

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

sp_val *bridge_webhooks_signed_headers(const struct sp_vec *keys, const char *message_id,
				       const char *subscription_id,
				       const struct sp_bytes *body, const sp_val *now);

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

bool bridge_webhooks_host_allowed(const char *host, const struct sp_strv *hosts);

/**
 * @brief The parts of a callback URL that a delivery uses.
 */

struct bridge_webhooks_url {
	const char *scheme;
	const char *hostname;	/**< Lower case, without the brackets of an IPv6 literal. */
	int64_t port;		/**< 0 when the URL names none. */
	const char *path;	/**< "" when the URL has none. */
	const char *query;	/**< "" when the URL has none. */
};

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
							       const struct sp_strv *hosts);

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

bool bridge_webhooks_address_allowed(const char *address, bool allow_private);

/**
 * @brief Resolves a host name for a delivery.
 *
 * @param ctx   The resolver's own state.
 * @param host  The name to resolve.
 * @param port  The port the connection will go to.
 * @return Every address answered, as literals, in the order answered; NULL
 *         with a pending OSError when the name does not resolve.
 */

typedef struct sp_strv *(*bridge_webhooks_resolver_fn)(void *ctx, const char *host,
							int64_t port);

/**
 * @brief What a 2xx endpoint answered.
 */

struct bridge_webhooks_post_result {
	int64_t status;
	struct sp_bytes answer;	/**< At most BRIDGE_WEBHOOKS_MAX_RESPONSE bytes. */
};

/**
 * @brief Posts one body in place of the transport's own HTTPS exchange.
 *
 * @param ctx      The replacement's own state.
 * @param url      The callback URL.
 * @param body     The bytes to post.
 * @param headers  Dict of header name to value.
 * @return The 2xx answer; NULL with a pending DeliveryError otherwise.
 */

typedef struct bridge_webhooks_post_result *(*bridge_webhooks_post_fn)(
	void *ctx, const char *url, const struct sp_bytes *body, const sp_val *headers);

/**
 * @brief What a transport is built with; a zeroed one gives the defaults.
 */

struct bridge_webhooks_transport_opts {
	bool allow_private;			/**< Test receivers only. */
	const char *ca_file;			/**< NULL: the system's trust store. */
	double timeout;				/**< 0: BRIDGE_WEBHOOKS_TIMEOUT. */
	bridge_webhooks_resolver_fn resolver;	/**< NULL: the system's resolver. */
	void *resolver_ctx;
	const struct sp_strv *hosts;		/**< Allowed hosts; NULL for any. */
};

/**
 * @brief One POST at a time to a subscriber's endpoint, checked against
 *        request forgery at every connection.
 */

struct bridge_webhooks_transport {
	bool allow_private;
	const char *ca_file;		/**< CA bundle certificates are checked against. */
	double timeout;			/**< Seconds, for the connection and the answer. */
	bridge_webhooks_resolver_fn resolver;
	void *resolver_ctx;
	struct sp_strv *hosts;
	bridge_webhooks_post_fn post;	/**< Replaces the HTTPS exchange; NULL normally. */
	void *post_ctx;
};

/**
 * @brief Creates a transport.
 *
 * @param opts  Its settings; NULL for the defaults.
 * @return The transport.
 */

struct bridge_webhooks_transport *
bridge_webhooks_transport_new(const struct bridge_webhooks_transport_opts *opts);

/**
 * @brief Picks the address a delivery connects to.
 *
 * Every address the name resolves to must be allowed, so that a mixed answer
 * cannot slip an internal one past the check. An IP literal is its own
 * answer.
 *
 * @param self  The transport.
 * @param host  The URL's host name or IP literal.
 * @param port  The port the connection will go to.
 * @return The first address; NULL with a pending error.
 * @exception DeliveryError "connection_refused" when the name does not
 *            resolve or an answer is not an allowed address.
 */

char *bridge_webhooks_transport_resolve(struct bridge_webhooks_transport *self,
					const char *host, int64_t port);

/**
 * @brief Posts one body to a callback URL.
 *
 * The URL is validated again, its host resolved and checked, and the
 * connection pinned to the checked address. A redirect is not followed: it
 * is the endpoint's failure.
 *
 * @param self     The transport.
 * @param url      The callback URL.
 * @param body     The bytes to post, at most BRIDGE_WEBHOOKS_MAX_BODY.
 * @param headers  Dict of header name to value; User-Agent is added.
 * @return The answer of a 2xx; NULL with a pending error for anything else.
 * @exception DeliveryError with the category of the failure, and the HTTP
 *            status in its payload when the endpoint answered.
 */

struct bridge_webhooks_post_result *
bridge_webhooks_transport_post(struct bridge_webhooks_transport *self, const char *url,
			       const struct sp_bytes *body, const sp_val *headers);

/**
 * @brief One unit of scheduled work.
 *
 * A task that wants another attempt schedules itself again. An error it
 * leaves pending is counted and logged by its type only, then dropped.
 *
 * @param ctx  The task's own state.
 */

typedef void (*bridge_webhooks_task_fn)(void *ctx);

/**
 * @brief A bounded schedule of tasks, run when due by a few worker threads.
 *
 * Scheduling never blocks: it is done from the thread that observed a turn's
 * end, under the session's lock. A full schedule refuses the task, and the
 * refusal is counted, never waited on.
 */

struct dispatcher {
	struct sp_vec *heap;	/**< Pending tasks, earliest due first. */
	int64_t seq;		/**< Orders tasks due at the same time. */
	struct sp_cond *lock;	/**< Guards all of it; notified when the schedule changes. */
	int64_t limit;
	bool stopping;
	int64_t running;	/**< Tasks being run right now. */
	int64_t dropped;	/**< Tasks refused: schedule full, or closing. */
	int64_t failed;		/**< Tasks that ended with an error. */
	struct sp_vec *threads;	/**< The workers (struct sp_thread *). */
};

/**
 * @brief Creates a schedule and starts its workers.
 *
 * @param workers  Number of worker threads; BRIDGE_WEBHOOKS_WORKERS usually.
 * @param limit    Most tasks pending at once; BRIDGE_WEBHOOKS_MAX_PENDING
 *                 usually.
 * @param name     Prefix of the workers' thread names; NULL for "events".
 * @return The schedule.
 */

struct dispatcher *dispatcher_new(int64_t workers, int64_t limit, const char *name);

/**
 * @brief Schedules a task to run after a delay.
 *
 * @param self   The schedule.
 * @param task   The work.
 * @param ctx    Passed to the task.
 * @param delay  Seconds from now; a negative one reads as 0.
 * @return False when the schedule is full or closing: the task is dropped.
 */

bool dispatcher_schedule(struct dispatcher *self, bridge_webhooks_task_fn task, void *ctx,
			 double delay);

/**
 * @brief Counts the tasks waiting or running.
 *
 * @param self  The schedule.
 * @return Their number.
 */

int64_t dispatcher_pending(struct dispatcher *self);

/**
 * @brief Waits until nothing is due or running.
 *
 * Work scheduled for later is not waited on.
 *
 * @param self     The schedule.
 * @param timeout  Seconds to wait at most (10 for a test, a few at shutdown).
 * @return False when the wait timed out with work still due or running.
 */

bool dispatcher_idle(struct dispatcher *self, double timeout);

/**
 * @brief Stops the workers and drops what is still pending.
 *
 * @param self     The schedule.
 * @param timeout  Seconds each worker is given to end its task (2 usually).
 */

void dispatcher_close(struct dispatcher *self, double timeout);

#endif
