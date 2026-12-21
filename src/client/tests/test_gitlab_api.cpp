/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks of the general GitLab API against a scripted transport. */

#include <common/sp_test.h>

#include <client/harness/gitlab_api.h>

#define TOKEN "glpat-secret-token-value"

/**
 * @brief A transport that answers from a list and records what it was sent.
 */

class Scripted : public GitlabMrTransport {
public:
	Vec *replies; /**< TransportReply *, in answer order. */
	Strv *calls;  /**< "METHOD url body" per request. */
	Strv *tokens; /**< The PRIVATE-TOKEN header of each request. */

	TransportReply *request(const char *method, const char *url, const sp_val *headers,
				const struct sp_bytes *body, double timeout) override;
};

/**
 * @brief Answers the next scripted reply.
 *
 * @param method   HTTP method.
 * @param url      The URL.
 * @param headers  The headers; the token one is recorded.
 * @param body     The body, or NULL.
 * @param timeout  Unused.
 * @return The reply.
 */

TransportReply *Scripted::request(const char *method, const char *url, const sp_val *headers,
				  const struct sp_bytes *body, double timeout)
{
	this->calls->push(sp_fmt("%s %s %s", method, url, body ? (const char *)body->data : "-"));
	this->tokens->push(spv_str_or(spv_get(headers, "PRIVATE-TOKEN"), ""));

	return static_cast<TransportReply *>(this->replies->pop(0));
}

/**
 * @brief Queues one reply.
 *
 * @param script     The transport.
 * @param status     HTTP status.
 * @param text       The body.
 * @param next_page  The X-Next-Page header.
 */

static void queue(Scripted *script, int status, const char *text, const char *next_page)
{
	TransportReply *reply = TransportReply::create(status, (const uint8_t *)text, strlen(text));

	reply->next_page = next_page;
	script->replies->push(reply);
}

/**
 * @brief A client of grp/sub/proj over a new scripted transport.
 *
 * @param script  Receives the transport.
 * @return The client.
 */

static GitlabMrClient *client_of(Scripted **script)
{
	GitlabMrClient *client;

	*script = new Scripted();
	(*script)->replies = Vec::create();
	(*script)->calls = Strv::create();
	(*script)->tokens = Strv::create();
	client = GitlabMrClient::create("grp/sub/proj", TOKEN, NULL, *script);
	client->group = "grp";

	return client;
}

/**
 * @brief Path expansion and the paths refused.
 */

static void test_paths(void)
{
	static const char *const refused[] = {
		"https://evil.example/x", "//evil.example/x", "projects/../x", "projects/%2e%2E/x",
		"projects/a%2F..%2Fb", "a b", "x#frag", "user@evil/x", "a\\b", "projects//x",
		"", "projects/%00",
	};
	Scripted *script;
	GitlabMrClient *client = client_of(&script);
	sp_val *env;
	size_t i;

	SP_EXPECT_STR(gitlab_api_expand_path(client, ":id/pipelines?ref=main"),
		      "projects/grp%2Fsub%2Fproj/pipelines?ref=main");
	SP_EXPECT_STR(gitlab_api_expand_path(client, "/api/v4/projects/:id/pages"),
		      "projects/grp%2Fsub%2Fproj/pages");
	SP_EXPECT_STR(gitlab_api_expand_path(client, "pipelines?ref=main"),
		      "projects/grp%2Fsub%2Fproj/pipelines?ref=main");
	SP_EXPECT_STR(gitlab_api_expand_path(client, "groups/:group/epics"), "groups/grp/epics");
	SP_EXPECT_STR(gitlab_api_expand_path(client, "projects/other%2Fx/issues"),
		      "projects/other%2Fx/issues");
	SP_EXPECT_STR(gitlab_api_expand_path(client, "user"), "user");

	for (i = 0; i < SP_ARRAY_LEN(refused); i++) {
		SP_EXPECT(!gitlab_api_expand_path(client, refused[i]));
		SP_EXPECT(sp_err_is(&ValueError));
		sp_err_clear();
	}

	/* Without a configured project, only paths naming theirs work. */

	env = spv_dict_of("SPEARKA_GITLAB_TOKEN", spv_str(TOKEN), NULL);
	client = GitlabMrClient::api_from_env(env);
	SP_EXPECT(client && !client->project && !client->group);
	SP_EXPECT(!gitlab_api_expand_path(client, ":id/pipelines"));
	SP_EXPECT(sp_err_is(&GitLabMRConfigError));
	sp_err_clear();
	SP_EXPECT_STR(gitlab_api_expand_path(client, "projects/a%2Fb"), "projects/a%2Fb");
	SP_EXPECT(!GitlabMrClient::from_env(env));
	SP_EXPECT_STR(sp_err_msg(), "SPEARKA_GITLAB_PROJECT is not configured");
	sp_err_clear();
	spv_set_str(env, "SPEARKA_GITLAB_PROJECT", "top/proj");
	SP_EXPECT_STR(GitlabMrClient::api_from_env(env)->group, "top");
}

/**
 * @brief Which methods and GraphQL documents write.
 */

static void test_classification(void)
{
	SP_EXPECT_STR(gitlab_api_method(NULL), "GET");
	SP_EXPECT_STR(gitlab_api_method("post"), "POST");
	SP_EXPECT(!gitlab_api_method_writes("GET"));
	SP_EXPECT(gitlab_api_method_writes("POST") && gitlab_api_method_writes("PUT") &&
		  gitlab_api_method_writes("PATCH") && gitlab_api_method_writes("DELETE"));
	SP_EXPECT(!gitlab_api_method("TRACE"));
	SP_EXPECT(sp_err_is(&ValueError));
	sp_err_clear();

	SP_EXPECT(!gitlab_api_graphql_writes("query { project(fullPath: \"a/b\") { id } }"));
	SP_EXPECT(!gitlab_api_graphql_writes("# mutation\n{ a(s: \"mutation\") { mutations } }"));
	SP_EXPECT(gitlab_api_graphql_writes("  mutation M { workItemCreate(input: {}) { errors } }"));
	SP_EXPECT(gitlab_api_graphql_writes("query Q { a } mutation { b }"));
}

/**
 * @brief Pages followed, output cut, token kept out of text and audit.
 */

static void test_request(void)
{
	Scripted *script;
	GitlabMrClient *client = client_of(&script);
	GitlabApiReply *reply;
	char *text;

	queue(script, 200, "[{\"id\":1},{\"id\":2}]", "2");
	queue(script, 200, "[{\"id\":3,\"note\":\"" TOKEN "\"}]", "");
	reply = gitlab_api_request(client, "get", ":id/jobs?page=1&per_page=2", NULL, 5);
	SP_EXPECT(reply && reply->ok());
	SP_EXPECT_INT(reply->pages, 2);
	SP_EXPECT_INT((int64_t)spv_len(reply->data), 3);
	SP_EXPECT_STR(script->calls->items[1],
		      "GET https://gitlab.com/api/v4/projects/grp%2Fsub%2Fproj/jobs?per_page=2&page=2 -");
	SP_EXPECT_STR(script->tokens->items[0], TOKEN);
	text = reply->render(client, GITLAB_API_OUTPUT_BYTES);
	SP_EXPECT(!sp_contains(text, TOKEN) && sp_contains(text, "[REDACTED]"));
	SP_EXPECT(sp_startswith(text, "OK: GET projects/grp%2Fsub%2Fproj/jobs?page=1&per_page=2 "
				      "— HTTP 200, 3 items from 2 pages\n"));
	SP_EXPECT_STR(reply->audit_summary(),
		      "GET projects/grp%2Fsub%2Fproj/jobs HTTP 200 in=63 out=0 pages=2");

	/* One page asked: the next one is named, and the output is cut. */

	queue(script, 200, "[{\"id\":1},{\"id\":2}]", "2");
	reply = gitlab_api_request(client, "GET", "projects/:id/jobs", NULL, 1);
	text = reply->render(client, 8);
	SP_EXPECT(sp_contains(text, "more remain: next page 2"));
	SP_EXPECT(sp_contains(text, "\n[{\"id\":1\n[... output cut: 8 of 19 bytes shown"));

	/* A write sends its body; a GET refuses one. */

	queue(script, 201, "{\"iid\":7}", "");
	reply = gitlab_api_request(client, "POST", ":id/issues",
				   sp_json_loads("{\"title\":\"t\"}"), 1);
	SP_EXPECT(reply && reply->ok() && reply->bytes_out == 13);
	SP_EXPECT_STR(script->calls->items[script->calls->len - 1],
		      "POST https://gitlab.com/api/v4/projects/grp%2Fsub%2Fproj/issues "
		      "{\"title\":\"t\"}");
	SP_EXPECT(!gitlab_api_request(client, "GET", ":id", sp_json_loads("{}"), 1));
	SP_EXPECT(sp_err_is(&ValueError));
	sp_err_clear();

	/* Text bodies stay text, control characters made harmless. */

	queue(script, 200, "raw\x1b]0;x\x07 file", "");
	reply = gitlab_api_request(client, "GET", ":id/repository/files/a/raw?ref=main", NULL, 1);
	SP_EXPECT(!reply->data);
	SP_EXPECT_STR(reply->text, "raw ]0;x  file");
}

/**
 * @brief Error statuses: GitLab's message, a hint, the reports' exceptions.
 */

static void test_errors(void)
{
	Scripted *script;
	GitlabMrClient *client = client_of(&script);
	GitlabApiReply *reply;

	queue(script, 404, "{\"message\":\"404 Project Not Found\"}", "");
	reply = gitlab_api_request(client, "GET", ":id/pages", NULL, 1);
	SP_EXPECT(reply && !reply->ok());
	SP_EXPECT_STR(reply->render(client, 100),
		      "ERROR gitlab_api: GET projects/grp%2Fsub%2Fproj/pages — HTTP 404: 404 Project "
		      "Not Found. Not found, or not visible to the token. Check the path (a project "
		      "path must be URL-encoded, or use :id).");

	queue(script, 403, "{\"error\":\"insufficient_scope\"}", "");
	reply = gitlab_api_request(client, "POST", ":id/issues", NULL, 1);
	SP_EXPECT(sp_contains(reply->render(client, 100), "HTTP 403: insufficient_scope. The token's scope"));

	queue(script, 401, "{\"message\":\"401 Unauthorized " TOKEN "\"}", "");
	reply = gitlab_api_request(client, "GET", ":id", NULL, 1);
	SP_EXPECT(!sp_contains(reply->render(client, 100), TOKEN));
	SP_EXPECT(sp_contains(reply->render(client, 100), "expired or revoked"));

	queue(script, 403, "", "");
	SP_EXPECT(!gitlab_api_pipeline_report(client, "main"));
	SP_EXPECT(sp_err_is(&GitLabMRAuthError));
	sp_err_clear();

	/* GraphQL: the sibling endpoint, and errors in a 200 are a failure. */

	queue(script, 200, "{\"errors\":[{\"message\":\"Field 'x' doesn't exist\"}]}", "");
	reply = gitlab_api_graphql(client, "{ x }", NULL);
	SP_EXPECT(reply && !reply->ok());
	SP_EXPECT_STR(script->calls->items[script->calls->len - 1],
		      "POST https://gitlab.com/api/graphql {\"query\":\"{ x }\"}");
	SP_EXPECT(sp_startswith(reply->render(client, 1000),
				"ERROR gitlab_api: POST graphql — HTTP 200, GraphQL error: Field 'x' "
				"doesn't exist"));
}

/**
 * @brief The three reports from scripted replies.
 */

static void test_reports(void)
{
	Scripted *script;
	GitlabMrClient *client = client_of(&script);
	char *text;

	queue(script, 200, "{\"default_branch\":\"main\"}", "");
	queue(script, 200, "[{\"id\":42}]", "");
	queue(script, 200, "{\"id\":42,\"status\":\"failed\",\"sha\":\"0123456789abcdef\"}", "");
	queue(script, 200, "[{\"id\":9,\"name\":\"test\",\"stage\":\"test\",\"status\":\"failed\"},"
			   "{\"id\":8,\"name\":\"build\",\"stage\":\"build\",\"status\":\"success\","
			   "\"duration\":12.5}]", "");
	text = gitlab_api_pipeline_report(client, NULL);
	SP_EXPECT(sp_startswith(text, "Pipeline #42 on main (0123456789ab): status=failed"));
	SP_EXPECT(sp_contains(text, "\n  [build] build: success (job 8, 12.5s)\n  [test] test: "
				    "failed (job 9, -s)\n"));
	SP_EXPECT_STR(script->calls->items[1],
		      "GET https://gitlab.com/api/v4/projects/grp%2Fsub%2Fproj/pipelines?ref=main&per_page=1 -");

	for (int round = 0; round < 2; round++) {
		queue(script, 200, "{\"name\":\"pages\",\"status\":\"success\"}", "");
		queue(script, 200, "one\nsection_start:1:step\r\x1b[0Ktwo\x1b[31m red\x1b[0m\n"
				   "progress 1\rprogress 2\nsection_end:1:step\r\x1b[0K\n"
				   "2026-12-17T11:22:54.31Z 00O section_end:17:upload\n"
				   "2026-12-17T11:22:54.66Z 00O Job succeeded\n\nlast", "");
	}

	text = gitlab_api_job_log(client, 5, 9);
	SP_EXPECT(sp_contains(text, "Job 5 pages [-] on -: status=success"));
	SP_EXPECT(sp_endswith(text, "earlier bytes of the log omitted ...]\n\nlast"));
	text = gitlab_api_job_log(client, 5, 1000);
	SP_EXPECT(sp_endswith(text, "\none\ntwo red\nprogress 2\n2026-12-17T11:22:54.66Z 00O Job succeeded\n\nlast"));

	queue(script, 200, "{\"path_with_namespace\":\"grp/sub/proj\",\"pages_access_level\":"
			   "\"enabled\",\"visibility\":\"private\",\"default_branch\":\"main\"}", "");
	queue(script, 403, "{\"message\":\"403 Forbidden\"}", "");
	queue(script, 200, "[{\"id\":3,\"name\":\"build\"},{\"id\":2,\"name\":\"pages\",\"status\":"
			   "\"failed\"},{\"id\":1,\"name\":\"pages\",\"status\":\"success\","
			   "\"ref\":\"main\"}]", "");
	text = gitlab_api_pages_report(client);
	SP_EXPECT(sp_contains(text, "Pages are access-controlled"));
	SP_EXPECT(sp_contains(text, "Pages API: HTTP 403: 403 Forbidden"));
	SP_EXPECT(sp_contains(text, "Conventional address (unverified): https://grp.gitlab.io/sub/proj"));
	SP_EXPECT(sp_contains(text, "Latest pages job 2: status=failed"));
	SP_EXPECT(sp_contains(text, "Last successful pages job 1: ref main"));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_paths);
	SP_RUN(test_classification);
	SP_RUN(test_request);
	SP_RUN(test_errors);
	SP_RUN(test_reports);

	return sp_test_report();
}
