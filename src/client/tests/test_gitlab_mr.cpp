/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks of the GitLab merge request adapter against a scripted transport. */

#include <common/sp_test.h>

#include <client/harness/gitlab_mr.h>

#define SHA "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"

/**
 * @brief A transport that answers from a list and records what it was sent.
 */

class Scripted : public GitlabMrTransport {
public:
	Vec *replies;          /**< TransportReply *, in answer order. */
	Strv *calls;           /**< "METHOD url body" per request. */

	TransportReply *request(const char *method, const char *url, const sp_val *headers,
				const struct sp_bytes *body, double timeout) override;
};

/**
 * @brief Answers the next scripted reply.
 *
 * @param method   HTTP method.
 * @param url      The URL.
 * @param headers  Unused.
 * @param body     The body, or NULL.
 * @param timeout  Unused.
 * @return The reply.
 */

TransportReply *Scripted::request(const char *method, const char *url, const sp_val *headers,
				   const struct sp_bytes *body, double timeout)
{
	Scripted *script = this;

	script->calls->push(sp_fmt("%s %s %s", method, url,
					   body ? (const char *)body->data : "-"));

	return static_cast<TransportReply*>(script->replies->pop(0));
}

/**
 * @brief Queues one reply whose body is a JSON document.
 *
 * @param script  The transport.
 * @param status  HTTP status.
 * @param doc     The body.
 */

static void queue(Scripted *script, int status, const sp_val *doc)
{
	char *text = const_cast<char*>(doc ? sp_json_dumps(doc) : "");

	script->replies->push(TransportReply::create(status, (const uint8_t *)text,
							 strlen(text)));
}

/**
 * @brief A merge request that fails most preconditions.
 *
 * @return The merge request.
 */

static sp_val *bad_mr(void)
{
	return sp_json_loads(
		"{\"iid\":5,\"project_id\":9,\"target_project_id\":9,\"source_project_id\":9,"
		"\"state\":\"opened\",\"title\":\"Draft: x\",\"source_branch\":\"main\","
		"\"target_branch\":\"dev\",\"sha\":\"" SHA "\",\"head_pipeline\":{\"sha\":"
		"\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\",\"status\":\"failed\"},"
		"\"detailed_merge_status\":\"not_approved\","
		"\"web_url\":\"https://gitlab.com/x/y/-/merge_requests/5?x=1\","
		"\"references\":{\"full\":\"grp/proj!5\"}}");
}

/**
 * @brief Status, refusals and a merge, as the reference produced them.
 */

static void test_client(void)
{
	Scripted *script = new Scripted();
	struct gitlab_mr_client_merge_opts opts = { 0 };
	GitlabMrClient *client;
	sp_val *good, *result;

	script->replies = Vec::create();
	script->calls = Strv::create();
	client = GitlabMrClient::create("grp/proj", " tok ", "https://gitlab.com/api/v4/",
				      script);
	SP_EXPECT(client != NULL);

	queue(script, 200, bad_mr());
	result = client->status(spv_int(5), false);
	SP_EXPECT_STR(sp_json_dumps(result),
		      "{\"iid\": 5, \"state\": \"opened\", \"source_branch\": \"main\", "
		      "\"target_branch\": \"dev\", \"sha\": \"" SHA "\", "
		      "\"detailed_merge_status\": \"not_approved\", \"pipeline_status\": \"failed\", "
		      "\"pipeline_sha\": \"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\", "
		      "\"web_url\": null, \"merged_commit_sha\": null}");
	SP_EXPECT_STR(script->calls->items[0],
		      "GET https://gitlab.com/api/v4/projects/grp%2Fproj/merge_requests/5 -");

	queue(script, 200, bad_mr());
	opts.mode = "AUTO";
	opts.capability = true;
	SP_EXPECT(!client->merge(spv_int(5), sp_upper(SHA), &opts));
	SP_EXPECT(sp_err_is(&GitLabMRBlocked));
	SP_EXPECT_STR(sp_err_msg(),
		      "merge blocked; no mutation was made: merge request is a draft; source branch "
		      "is not a feature/fix/feat branch (source=main); target branch is not main "
		      "(target=dev); the pipeline does not belong to the expected head SHA "
		      "(pipeline sha=bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb); merge request is not "
		      "mergeable (detailed_merge_status=not_approved); approvals, conflicts and "
		      "branch protection must resolve on the GitLab side");
	sp_err_clear();

	good = bad_mr();
	spv_set_str(good, "title", "ok");
	spv_set_str(good, "source_branch", "feature/x");
	spv_set_str(good, "target_branch", "main");
	spv_set(good, "head_pipeline", spv_dict_of("sha", spv_str(SHA), "status",
						   spv_str("success"), NULL));
	spv_set_str(good, "detailed_merge_status", "mergeable");
	spv_set_str(good, "web_url", "https://gitlab.com/x");
	queue(script, 200, good);
	queue(script, 200, NULL);
	good = spv_deepcopy(good);
	spv_set_str(good, "state", "merged");
	spv_set_str(good, "merge_commit_sha", "CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC");
	queue(script, 200, good);
	opts.mode = "ask";
	opts.capability = false;
	opts.operator_confirmed = true;
	result = client->merge(spv_int(5), SHA, &opts);
	SP_EXPECT_STR(sp_json_dumps(result),
		      "{\"iid\": 5, \"accepted\": true, \"merged\": true, \"pending\": false, "
		      "\"state\": \"merged\", \"detailed_merge_status\": \"mergeable\", "
		      "\"merged_commit_sha\": \"cccccccccccccccccccccccccccccccccccccccc\", "
		      "\"web_url\": \"https://gitlab.com/x\", \"message\": \"merge request merged\"}");
	SP_EXPECT_STR(script->calls->items[script->calls->len - 2],
		      "PUT https://gitlab.com/api/v4/projects/grp%2Fproj/merge_requests/5/merge "
		      "{\"sha\": \"" SHA "\"}");

	opts.mode = "bogus";
	SP_EXPECT(!client->merge(spv_int(5), SHA, &opts));
	SP_EXPECT_STR(sp_err_msg(), "unknown execution mode; merge is denied");
	sp_err_clear();
	SP_EXPECT(!client->merge(spv_int(5), SHA, NULL));
	SP_EXPECT_STR(sp_err_msg(), "merge is denied in safe mode");
	sp_err_clear();

	queue(script, 403, NULL);
	SP_EXPECT(!client->status(spv_int(5), false));
	SP_EXPECT(sp_err_is(&GitLabMRAuthError));
	SP_EXPECT_STR(sp_err_msg(), "the GitLab API rejected the configured credentials (HTTP 403)");
	sp_err_clear();
	SP_EXPECT(!client->status(spv_bool(true), false));
	SP_EXPECT(sp_err_is(&ValueError));
	sp_err_clear();
}

/**
 * @brief Base URLs the constructor refuses.
 */

static void test_base_url(void)
{
	static const char *const cases[][2] = {
		{ "http://x/api", "SPEARKA_GITLAB_BASE_URL must use the https scheme" },
		{ "https://u:p@x/api", "SPEARKA_GITLAB_BASE_URL must be a bare HTTPS host with a path" },
		{ "https://x/", "SPEARKA_GITLAB_BASE_URL must include an API path such as /api/v4" },
		{ "https://x/api?q=1", "SPEARKA_GITLAB_BASE_URL must not carry a query or fragment" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		SP_EXPECT(!GitlabMrClient::create("grp/proj", "t", cases[i][0], NULL));
		SP_EXPECT_STR(sp_err_msg(), cases[i][1]);
		sp_err_clear();
	}

	SP_EXPECT(!GitlabMrClient::create("proj", "t", NULL, NULL));
	SP_EXPECT(sp_err_is(&GitLabMRConfigError));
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
	SP_RUN(test_client);
	SP_RUN(test_base_url);

	return sp_test_report();
}
