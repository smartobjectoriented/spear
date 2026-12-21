/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the MCP event service: identifiers, catalog, subscriptions and delivery. */

#include <sys/stat.h>

#include <client/bridge/bridge_subscriptions.h>
#include <client/bridge/bridge_webhooks.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_test.h>
#include <common/sp_thread.h>

/**
 * @brief What the fake endpoint received.
 */

struct endpoint {
	Lock *lock;
	sp_val *posts;		/**< List of {url, body, headers}. */
	int64_t status;		/**< Status a delivery is refused with; 0 to accept. */
};

/**
 * @brief A transport that delivers to an in-memory endpoint.
 */

class EndpointTransport : public BridgeWebhooksTransport {
public:
	struct endpoint *endpoint; /**< Where the deliveries land. */

	struct bridge_webhooks_post_result *post(const char *url, const struct sp_bytes *body,
						 const sp_val *headers) override;
};

/**
 * @brief A transport over an endpoint, with the default settings.
 *
 * @param endpoint  Where the deliveries land.
 * @return The transport.
 */

static EndpointTransport *endpoint_transport(struct endpoint *endpoint)
{
	EndpointTransport *transport = new EndpointTransport();

	transport->setup(NULL);
	transport->endpoint = endpoint;

	return transport;
}

/**
 * @brief A callback endpoint that echoes a challenge and accepts events.
 *
 * @param url      The callback URL.
 * @param body     The posted bytes.
 * @param headers  The posted headers.
 * @return The answer; NULL with a DeliveryError when told to refuse.
 */

struct bridge_webhooks_post_result *EndpointTransport::post(const char *url,
							   const struct sp_bytes *body,
							   const sp_val *headers)
{
	struct endpoint *endpoint = this->endpoint;
	struct bridge_webhooks_post_result *out = SP_NEW(struct bridge_webhooks_post_result);
	char *text = sp_strndup((const char *)body->data, body->len);
	sp_val *posted = sp_json_loads(text);
	char *answer = (char*)"";

	Lock::acquire(endpoint->lock);
	spv_append(endpoint->posts, spv_dict_of("url", spv_str(url), "body", posted,
						"headers", spv_copy(headers), NULL));
	Lock::release(endpoint->lock);

	if (sp_streq(spv_get_str(posted, "type"), "verification"))
		answer = sp_json_dumps(spv_dict_of("challenge", spv_get(posted, "challenge"), NULL));
	else if (endpoint->status)
		return static_cast<struct bridge_webhooks_post_result*>(sp_raise_with(&DeliveryError,
				     spv_dict_of("category", spv_str("http_4xx"), "detail",
						 spv_str(""), "status", spv_int(endpoint->status),
						 NULL),
				     "http_4xx"));

	out->status = 200;
	out->answer.data = (const uint8_t *)answer;
	out->answer.len = strlen(answer);

	return out;
}

/**
 * @brief A fixed clock.
 *
 * @param ctx  A double, the time.
 * @return The time.
 */

static double fixed_clock(void *ctx)
{
	return *(double *)ctx;
}

/**
 * @brief Knows one session, in group "g".
 *
 * @param ctx      Unused.
 * @param session  The session asked about.
 * @return "g" for "s1"; NULL otherwise.
 */

static const char *one_session(void *ctx, const char *session)
{
	return sp_streq(session, "s1") ? "g" : NULL;
}

/**
 * @brief Identifiers, the occurrence of an event and the catalog.
 */

static void test_identifiers(void)
{
	sp_val *event = spv_dict_of(
		"id", spv_str("spearka.turn.finished:abc:1"), "type", spv_str("spearka.turn.finished"),
		"session", spv_str("abc"), "group", spv_str("g"), "turn", spv_int(1),
		"state", spv_str("idle"), "outcome", spv_str("idle"),
		"started_at", spv_str("2026-01-01T00:00:00+01:00"),
		"finished_at", spv_str("2026-01-01T00:00:05+01:00"), "duration_ms", spv_int(5000),
		NULL);
	struct sp_bytes *raw;
	sp_val *catalog;

	SP_EXPECT_STR(bridge_subscriptions_principal_for("tok"), "bridge-token:1a7674eb4ee78df7");
	SP_EXPECT_STR(bridge_subscriptions_subscription_id(
			      "p", "https://x/é", BRIDGE_SUBSCRIPTIONS_EVENT_NAME,
			      spv_dict_of("session", spv_str("b"), "group", spv_str("g"), NULL)),
		      "sub_627dfbe5d30d7f7f93c448f1");
	SP_EXPECT_STR(bridge_subscriptions_event_id(event), "evt_710c9e865aff31e69557dd22bb1c67a3");
	raw = bridge_subscriptions_encode(bridge_subscriptions_occurrence(event));
	SP_EXPECT_STR(raw ? (const char *)raw->data : NULL,
		      "{\"eventId\":\"evt_710c9e865aff31e69557dd22bb1c67a3\",\"name\":"
		      "\"spearka.turn.finished\",\"timestamp\":\"2026-01-01T00:00:05+01:00\","
		      "\"data\":{\"session\":\"abc\",\"group\":\"g\",\"turn\":1,\"outcome\":"
		      "\"idle\",\"state\":\"idle\",\"started_at\":\"2026-01-01T00:00:00+01:00\","
		      "\"finished_at\":\"2026-01-01T00:00:05+01:00\",\"duration_ms\":5000},"
		      "\"cursor\":null}");
	SP_EXPECT_STR(bridge_subscriptions_iso(1700000000), "2023-11-14T22:13:20Z");
	catalog = bridge_subscriptions_catalog(Set::of("b", "a", NULL));
	SP_EXPECT_STR(sp_json_dumps_ex(spv_get(spv_get(spv_get(spv_get(spv_at(catalog, 0),
								       "inputSchema"),
							       "properties"),
						       "group"),
					       "enum"),
				       SP_JSON_COMPACT, -1),
		      "[\"a\",\"b\"]");
	SP_EXPECT(!bridge_subscriptions_event_id(spv_dict()));
	SP_EXPECT(sp_err_is(&KeyError));
	sp_err_clear();
}

/**
 * @brief Subscribe, refresh, deliver, unsubscribe, and the refusals between.
 */

static void test_service(void)
{
	char *dir = sp_fs_mkdtemp("bridge-events-", "", NULL);
	char *path = sp_path_join(dir, "events", "subscriptions.json", NULL);
	struct endpoint endpoint = { Lock::create(), spv_list(), 0 };
	BridgeWebhooksTransport *transport = endpoint_transport(&endpoint);
	double now = 1000.0;
	EventService *service;
	char *secret = sp_cat("whsec_", sp_b64encode("kkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkk", 32),
			      NULL);
	sp_val *params, *result, *stored, *event;
	struct stat info;

	service = EventService::create(Set::of("g", NULL), path, "me",
				    SP_TEMP(struct event_service_opts, { .transport = transport,
								  .clock = fixed_clock,
								  .clock_ctx = &now }));
	SP_EXPECT(service != NULL);
	service->attach(one_session, NULL);

	SP_EXPECT(!service->handle("events/poll", spv_dict(), "me"));
	SP_EXPECT_INT(spv_get_int(sp_err_payload(), "code", 0), BRIDGE_SUBSCRIPTIONS_UNSUPPORTED);
	sp_err_clear();
	SP_EXPECT(!service->handle("events/subscribe", spv_dict(), NULL));
	SP_EXPECT_STR(spv_get_str(spv_get(sp_err_payload(), "data"), "reason"),
		      "an authenticated principal is required");
	sp_err_clear();

	params = spv_dict_of("name", spv_str(BRIDGE_SUBSCRIPTIONS_EVENT_NAME),
			     "arguments", spv_dict_of("group", spv_str("other"), NULL),
			     "delivery", spv_dict_of("url", spv_str("https://hooks.example/x"),
						     "secret", spv_str(secret), NULL),
			     NULL);
	SP_EXPECT(!service->handle("events/subscribe", params, "me"));
	SP_EXPECT_STR(spv_get_str(spv_get(sp_err_payload(), "data"), "reason"),
		      "not a supervision group the operator authorized");
	sp_err_clear();

	spv_set(params, "arguments", spv_dict_of("group", spv_str("g"), "session", spv_str("s2"),
						 NULL));
	SP_EXPECT(!service->handle("events/subscribe", params, "me"));
	SP_EXPECT_STR(spv_get_str(spv_get(sp_err_payload(), "data"), "reason"),
		      "not a supervised session of this group");
	sp_err_clear();

	spv_set(params, "arguments", spv_dict_of("group", spv_str("g"), NULL));
	spv_set_int(params, "ttlMs", 1);
	result = service->handle("events/subscribe", params, "me");
	SP_EXPECT(result != NULL);
	SP_EXPECT_STR(spv_get_str(result, "refreshBefore"), "1970-01-01T00:17:40Z");
	SP_EXPECT(!spv_has(result, "deliveryStatus"));
	SP_EXPECT_STR(spv_get_str(spv_get(spv_at(endpoint.posts, 0), "body"), "type"),
		      "verification");
	SP_EXPECT(stat(path, &info) == 0 && (info.st_mode & 0777) == 0600);
	stored = sp_json_loads(sp_fs_read_text(path));
	SP_EXPECT_INT(spv_len(spv_get(stored, "subscriptions")), 1);
	SP_EXPECT_INT(spv_len(spv_get(stored, "verified")), 1);

	result = service->handle("events/subscribe", params, "me");
	SP_EXPECT(spv_get_bool(spv_get(result, "deliveryStatus"), "active"));
	SP_EXPECT_INT(spv_len(endpoint.posts), 1);

	event = spv_dict_of("id", spv_str("spearka.turn.finished:s1:1"), "session", spv_str("s1"),
			    "group", spv_str("g"), "turn", spv_int(1), "outcome", spv_str("idle"),
			    "finished_at", spv_str("2026-01-01T00:00:05+01:00"), NULL);
	SP_EXPECT(service->publish(event));
	SP_EXPECT(service->publish(event));
	SP_EXPECT(!service->publish(spv_dict_of("group", spv_str("x"), NULL)));
	service->dispatcher->idle(5);
	SP_EXPECT_INT(spv_len(endpoint.posts), 2);
	SP_EXPECT_STR(spv_get_str(spv_get(spv_at(endpoint.posts, 1), "headers"), "webhook-id"),
		      bridge_subscriptions_event_id(event));
	SP_EXPECT_INT(spv_get_int(service->status(), "delivered", 0), 1);

	/* A 410 is final: no retry, the delivery is abandoned. */

	endpoint.status = 410;
	spv_set_str(event, "id", "spearka.turn.finished:s1:2");
	service->publish(event);
	service->dispatcher->idle(5);
	SP_EXPECT_INT(spv_get_int(service->status(), "abandoned", 0), 1);

	result = service->handle("events/unsubscribe", params, "me");
	SP_EXPECT_STR(spv_get_str(result, "resultType"), "complete");
	stored = sp_json_loads(sp_fs_read_text(path));
	SP_EXPECT_INT(spv_len(spv_get(stored, "subscriptions")), 0);
	service->close(1);
	sp_fs_rmtree(dir, true);
}

/**
 * @brief A stored subscription of another principal is terminated on load.
 */

static void test_load_terminates(void)
{
	char *dir = sp_fs_mkdtemp("bridge-events-", "", NULL);
	char *path = sp_path_join(dir, "subscriptions.json", NULL);
	struct endpoint endpoint = { Lock::create(), spv_list(), 0 };
	BridgeWebhooksTransport *transport = endpoint_transport(&endpoint);
	char *secret = sp_cat("whsec_", sp_b64encode("kkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkk", 32),
			      NULL);
	EventService *service;
	double now = 1000.0;
	sp_val *store = spv_dict_of(
		"version", spv_int(1),
		"subscriptions",
		spv_list_of(2,
			    spv_dict_of("id", spv_str("sub_a"), "principal", spv_str("other"),
					"arguments", spv_dict_of("group", spv_str("g"), NULL),
					"url", spv_str("https://hooks.example/a"),
					"secret", spv_str(secret), "expires_at", spv_float(5000),
					NULL),
			    spv_dict_of("id", spv_str("sub_b"), "principal", spv_str("me"),
					"arguments", spv_dict_of("group", spv_str("g"), NULL),
					"url", spv_str("https://hooks.example/b"),
					"secret", spv_str(secret), "expires_at", spv_float(10),
					NULL)),
		"verified", spv_list(), NULL);

	sp_fs_write_text(path, sp_json_dumps(store));
	service = EventService::create(Set::of("g", NULL), path, "me",
				    SP_TEMP(struct event_service_opts, { .transport = transport,
								  .clock = fixed_clock,
								  .clock_ctx = &now }));
	SP_EXPECT(service != NULL);
	service->dispatcher->idle(5);
	SP_EXPECT_INT(spv_len(endpoint.posts), 1);
	SP_EXPECT_STR(spv_get_str(spv_get(spv_at(endpoint.posts, 0), "body"), "type"), "terminated");
	SP_EXPECT_STR(spv_get_str(spv_at(endpoint.posts, 0), "url"), "https://hooks.example/a");
	SP_EXPECT_INT(spv_len(service->subscriptions), 0);
	service->close(1);
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_identifiers);
	SP_RUN(test_service);
	SP_RUN(test_load_terminates);

	return sp_test_report();
}
