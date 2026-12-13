/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the webhook signature, the callback URL and address checks, and the schedule. */

#include <client/bridge/bridge_webhooks.h>
#include <common/sp_hash.h>
#include <common/sp_test.h>
#include <common/sp_time.h>

/**
 * @brief Builds a whsec_ secret over a repeated byte.
 *
 * @param byte   The byte.
 * @param count  How many of it.
 * @return The secret.
 */

static char *secret_of(char byte, size_t count)
{
	char *raw = sp_repeat(SP_ARRAY(char, { byte, 0 }), count);

	return sp_cat("whsec_", sp_b64encode(raw, count), NULL);
}

/**
 * @brief Secrets accepted and refused, and the signatures of one and two keys.
 */

static void test_secret_and_signature(void)
{
	struct sp_bytes *key = bridge_webhooks_parse_secret(secret_of('k', 32));
	struct sp_bytes second = { (const uint8_t *)"xxxxxxxxxxxxxxxxxxxxxxxx", 24 };
	struct sp_bytes body = { (const uint8_t *)"{\"a\":1}", 7 };
	struct sp_vec *keys = sp_vec_new();

	SP_EXPECT(key && key->len == 32);
	sp_vec_push(keys, key);
	SP_EXPECT_STR(bridge_webhooks_sign(keys, "msg_1", "1700000000", &body),
		      "v1,tDnYFrCIK4MQWDoOot4FXQ7/xKQ3Ta7J5hEfw60KmoA=");
	sp_vec_push(keys, &second);
	SP_EXPECT_STR(bridge_webhooks_sign(keys, "msg_1", "1700000000", &body),
		      "v1,tDnYFrCIK4MQWDoOot4FXQ7/xKQ3Ta7J5hEfw60KmoA= "
		      "v1,Ya51lQvXb/4bznHJJJatAsTxhhQO1AyCPgq/ZHvOaok=");

	SP_EXPECT(!bridge_webhooks_parse_secret("whsec_abc"));
	SP_EXPECT_STR(sp_err_msg(), "delivery.secret is not valid base64");
	sp_err_clear();
	SP_EXPECT(!bridge_webhooks_parse_secret("nope"));
	SP_EXPECT_STR(sp_err_msg(), "delivery.secret must be a whsec_ secret");
	sp_err_clear();
	SP_EXPECT(!bridge_webhooks_parse_secret(secret_of('k', 10)));
	SP_EXPECT_STR(sp_err_msg(), "delivery.secret must decode to 24 to 64 bytes");
	sp_err_clear();
}

/**
 * @brief Allowed hosts, callback URLs and addresses.
 */

static void test_url_and_address(void)
{
	struct sp_strv *hosts = sp_strv_of(".example.com", NULL);
	struct bridge_webhooks_url *parts;

	SP_EXPECT(bridge_webhooks_host_allowed("Hooks.Example.com.", hosts));
	SP_EXPECT(bridge_webhooks_host_allowed("example.com", hosts));
	SP_EXPECT(!bridge_webhooks_host_allowed("badexample.com", hosts));

	SP_EXPECT(!bridge_webhooks_check_callback_url("http://x.com/a", NULL));
	SP_EXPECT_STR(sp_err_msg(), "delivery.url must be an absolute https URL");
	sp_err_clear();
	SP_EXPECT(!bridge_webhooks_check_callback_url("https://u:p@x.com/", NULL));
	SP_EXPECT_STR(sp_err_msg(), "delivery.url must not carry credentials or a fragment");
	sp_err_clear();
	SP_EXPECT(!bridge_webhooks_check_callback_url("https://x.com/a b", NULL));
	SP_EXPECT_STR(sp_err_msg(), "delivery.url must be plain ASCII without spaces");
	sp_err_clear();
	SP_EXPECT(!bridge_webhooks_check_callback_url("https://x.com:99999/", NULL));
	SP_EXPECT_STR(sp_err_msg(), "delivery.url is not a valid URL");
	sp_err_clear();
	parts = bridge_webhooks_check_callback_url("https://x.com/ok?q=1", NULL);
	SP_EXPECT(parts && parts->port == 0);
	SP_EXPECT_STR(parts ? parts->path : NULL, "/ok");
	SP_EXPECT_STR(parts ? parts->query : NULL, "q=1");

	SP_EXPECT(bridge_webhooks_address_allowed("8.8.8.8", false));
	SP_EXPECT(!bridge_webhooks_address_allowed("10.0.0.1", false));
	SP_EXPECT(bridge_webhooks_address_allowed("10.0.0.1", true));
	SP_EXPECT(!bridge_webhooks_address_allowed("::ffff:10.0.0.1", false));
	SP_EXPECT(!bridge_webhooks_address_allowed("0.0.0.0", true));
	SP_EXPECT(!bridge_webhooks_address_allowed("224.0.0.1", true));
	SP_EXPECT(bridge_webhooks_address_allowed("2001:4860::8888", false));
	SP_EXPECT(!bridge_webhooks_address_allowed("fe80::1%eth0", false));
	SP_EXPECT(bridge_webhooks_address_allowed("fe80::1%eth0", true));
	SP_EXPECT(!bridge_webhooks_address_allowed("100.64.0.1", false));
	SP_EXPECT(!sp_err());
}

/**
 * @brief Counts the runs of a task.
 *
 * @param ctx  An int counter.
 */

static void count_run(void *ctx)
{
	(*(int *)ctx)++;
}

/**
 * @brief A schedule runs what is due, and refuses what overflows it.
 */

static void test_dispatcher(void)
{
	struct dispatcher *dispatcher = dispatcher_new(2, 2, "test");
	int runs = 0;

	SP_EXPECT(dispatcher_schedule(dispatcher, count_run, &runs, 0));
	SP_EXPECT(dispatcher_idle(dispatcher, 5));
	SP_EXPECT_INT(runs, 1);
	SP_EXPECT(dispatcher_schedule(dispatcher, count_run, &runs, 60));
	SP_EXPECT(dispatcher_schedule(dispatcher, count_run, &runs, 60));
	SP_EXPECT(!dispatcher_schedule(dispatcher, count_run, &runs, 0));
	SP_EXPECT_INT(dispatcher->dropped, 1);
	SP_EXPECT(dispatcher_idle(dispatcher, 5));
	SP_EXPECT_INT(dispatcher_pending(dispatcher), 2);
	dispatcher_close(dispatcher, 2);
	SP_EXPECT_INT(runs, 1);
}

/**
 * @brief An answer that cannot be reached is a connection_refused failure.
 */

static void test_transport_refusals(void)
{
	struct bridge_webhooks_transport *transport = bridge_webhooks_transport_new(NULL);
	struct sp_bytes body = { (const uint8_t *)"{}", 2 };

	SP_EXPECT(!bridge_webhooks_transport_post(transport, "https://127.0.0.1:9/x", &body,
						  spv_dict()));
	SP_EXPECT(sp_err_is(&DeliveryError));
	SP_EXPECT_STR(spv_get_str(sp_err_payload(), "category"),
		      BRIDGE_WEBHOOKS_CONNECTION_REFUSED);
	SP_EXPECT_STR(spv_get_str(sp_err_payload(), "detail"), "blocked address");
	sp_err_clear();

	transport = bridge_webhooks_transport_new(
		SP_TEMP(struct bridge_webhooks_transport_opts, { .allow_private = true, .timeout = 2 }));
	SP_EXPECT(!bridge_webhooks_transport_post(transport, "https://127.0.0.1:9/x", &body,
						  spv_dict()));
	SP_EXPECT(sp_err_is(&DeliveryError));
	SP_EXPECT_STR(sp_err_msg(), BRIDGE_WEBHOOKS_CONNECTION_REFUSED);
	sp_err_clear();
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_secret_and_signature);
	SP_RUN(test_url_and_address);
	SP_RUN(test_dispatcher);
	SP_RUN(test_transport_refusals);

	return sp_test_report();
}
