/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks of the GitHub pull request adapter against a scripted transport. */

#include <common/sp_test.h>

#include <client/harness/github_mr.h>

#define SHA "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define MERGED_SHA "cccccccccccccccccccccccccccccccccccccccc"
#define TOKEN "ghp_fixture_secret"

/**
 * @brief A transport that answers from a list and records what it was sent.
 */

class Scripted : public GithubMrTransport {
public:
	Vec *replies;		/**< GithubTransportReply *, in answer order. */
	Strv *calls;		/**< "METHOD url body" per request. */
	Strv *auth;		/**< the Authorization header of every request. */
	bool saw_timeout;	/**< whether a request arrived with a timeout. */

	GithubTransportReply *request(const char *method, const char *url, const sp_val *headers,
				      const struct sp_bytes *body, double timeout) override;
};

/**
 * @brief Answers the next scripted reply.
 *
 * @param method   HTTP method.
 * @param url      The URL.
 * @param headers  The request headers.
 * @param body     The body, or NULL.
 * @param timeout  The timeout.
 * @return The reply.
 */

GithubTransportReply *Scripted::request(const char *method, const char *url, const sp_val *headers,
					const struct sp_bytes *body, double timeout)
{
	Scripted *script = this;
	void *next;

	/* Refuse an empty script instead of popping out of range: a missing
	 * fixture is a test defect, never a fabricated answer. */

	if (!script->replies->len) {
		fprintf(stderr, "%s:%d: scripted transport called with an empty reply queue\n",
			__FILE__, __LINE__);
		sp_raise(&ValueError, "scripted transport: no reply queued");
		return NULL;
	}

	script->calls->push(sp_fmt("%s %s %s", method, url,
				   body ? (const char *)body->data : "-"));
	script->auth->push(spv_to_str(spv_get(headers, "Authorization")));
	script->saw_timeout = timeout > 0.0;

	next = script->replies->pop(0);
	sp_err_clear();

	return static_cast<GithubTransportReply*>(next);
}

/**
 * @brief Asserts the scripted queue is drained, so leftovers fail here
 *        rather than poisoning the next scenario.
 *
 * @param script  The transport.
 */

static void assert_queue_empty(Scripted *script)
{
	SP_EXPECT_INT(script->replies->len, 0);
	if (script->replies->len)
		script->replies = Vec::create();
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

	script->replies->push(GithubTransportReply::create(status, (const uint8_t *)text,
							   strlen(text)));
}

/**
 * @brief A check-runs document with the given runs and counted total.
 *
 * @param total  The counted total.
 * @param runs   Its check runs.
 * @return The document.
 */

static sp_val *runs_doc(int64_t total, sp_val *runs)
{
	return spv_dict_of("total_count", spv_int(total), "check_runs", runs, NULL);
}

/**
 * @brief A one-run check-runs document whose run carries the given fields.
 *
 * @param head_sha    The run's head SHA.
 * @param status      The run's status.
 * @param conclusion  The run's conclusion.
 * @return The document.
 */

static sp_val *one_run_doc(const char *head_sha, const char *status, const char *conclusion)
{
	sp_val *runs = spv_list();

	spv_append(runs, spv_dict_of("head_sha", spv_str(head_sha), "status", spv_str(status),
				     "conclusion", conclusion ? spv_str(conclusion) : NULL, NULL));

	return runs_doc(1, runs);
}

/**
 * @brief An empty list of statuses.
 *
 * @return The list.
 */

static sp_val *no_statuses(void)
{
	sp_val *list = spv_list();

	return list;
}

/**
 * @brief One repository side of a pull request, as the API spells it.
 *
 * @param owner   The owner.
 * @param repo    The name.
 * @param ref     The branch.
 * @param sha     The head commit of the side, or NULL.
 * @return The side.
 */

static sp_val *side(const char *owner, const char *repo, const char *ref, const char *sha)
{
	sp_val *dict = spv_dict_of("ref", spv_str(ref),
				   "repo", spv_dict_of("full_name",
						       spv_str(sp_fmt("%s/%s", owner, repo)),
						       NULL),
				   NULL);

	if (sha)
		spv_set_str(dict, "sha", sha);

	return dict;
}

/**
 * @brief A pull request document for one identity and head SHA.
 *
 * @param head_owner  The head repository owner.
 * @param head_ref    The head branch.
 * @param head_sha    The head commit; NULL omits it.
 * @param base_ref    The base branch.
 * @param state       The pull request state.
 * @param merged      The merged boolean.
 * @param draft       The draft boolean.
 * @param mergeable   The mergeable boolean.
 * @param mergeable_state  The mergeable_state string.
 * @return The pull request.
 */

static sp_val *pr_doc(const char *head_owner, const char *head_ref, const char *head_sha,
		      const char *base_ref, const char *state, bool merged, bool draft,
		      bool mergeable, const char *mergeable_state)
{
	return spv_dict_of("number", spv_int(42), "state", spv_str(state),
			   "merged", spv_bool(merged), "draft", spv_bool(draft),
			   "mergeable", spv_bool(mergeable),
			   "mergeable_state", spv_str(mergeable_state),
			   "head", side(head_owner, "widget", head_ref, head_sha),
			   "base", side("acme", "widget", base_ref, NULL),
			   NULL);
}

/**
 * @brief A pull request that passes every precondition.
 *
 * @return The pull request.
 */

static sp_val *good_pr(void)
{
	return pr_doc("acme", "feature/x", SHA, "main", "open", false, false, true, "clean");
}

/**
 * @brief The pull request as the API reports it after a verified merge.
 *
 * @return The pull request.
 */

static sp_val *merged_pr(void)
{
	sp_val *pr = good_pr();

	spv_set_str(pr, "state", "closed");
	spv_set_bool(pr, "merged", true);
	spv_set_str(pr, "merge_commit_sha", MERGED_SHA);

	return pr;
}

/**
 * @brief A combined status document for one state, SHA and counted contexts.
 *
 * The total_count is the length of the contexts, as the API reports it;
 * the deliberate malformed-count cases build their own documents.
 *
 * @param state     The combined state.
 * @param sha       The SHA the document reports.
 * @param contexts  Its status contexts.
 * @return The document.
 */

static sp_val *status_doc(const char *state, const char *sha, sp_val *contexts)
{
	return spv_dict_of("sha", spv_str(sha), "state", spv_str(state),
			   "total_count", spv_int((int64_t)spv_len(contexts)),
			   "statuses", contexts, NULL);
}

/**
 * @brief A green combined status for the expected SHA, with one context.
 *
 * @return The status document.
 */

static sp_val *green_status(void)
{
	return status_doc("success", SHA,
			  spv_list_of(1, spv_dict_of("context", spv_str("ci/test"),
						     "state", spv_str("success"),
						     NULL)));
}

/**
 * @brief The check-runs document with one successful latest run for the SHA.
 *
 * @return The check-runs document.
 */

static sp_val *green_runs(void)
{
	return one_run_doc(SHA, "completed", "success");
}

/**
 * @brief Builds a scripted client.
 *
 * @param script  The transport to inject.
 * @return The client; NULL with a pending error.
 */

static GithubMrClient *make_client(Scripted *script)
{
	return GithubMrClient::create("acme", "widget", " " TOKEN " ", "https://api.github.com/",
				      script);
}

/**
 * @brief Fills a scripted merge: PR, CI evidence, re-read, PUT, post-merge read.
 *
 * @param script  The transport.
 */

static void queue_merge_ok(Scripted *script)
{
	queue(script, 200, good_pr());
	queue(script, 200, green_status());
	queue(script, 200, green_runs());
	queue(script, 200, good_pr());
	queue(script, 200, spv_dict_of("merged", spv_bool(true), "sha", spv_str(MERGED_SHA),
				       NULL));
	queue(script, 200, merged_pr());
}

/**
 * @brief Builds a scripted client with auto mode and the capability granted.
 *
 * @param script  The transport.
 * @param opts    Receives the session gates.
 * @return The client; NULL with a pending error.
 */

static GithubMrClient *auto_client(Scripted *script,
				   struct github_mr_client_merge_opts *opts)
{
	GithubMrClient *client;

	opts->mode = "auto";
	opts->capability = true;
	script->replies = Vec::create();
	script->calls = Strv::create();
	script->auth = Strv::create();
	script->saw_timeout = false;
	client = make_client(script);

	return client;
}

/**
 * @brief A merge that passes every gate and verifies afterwards.
 */

static void test_merge_success(void)
{
	Scripted *script = new Scripted();
	struct github_mr_client_merge_opts opts = { 0 };
	GithubMrClient *client;
	sp_val *result;

	client = auto_client(script, &opts);
	SP_EXPECT(client != NULL);

	queue_merge_ok(script);
	result = client->merge(spv_int(42), sp_upper(SHA), &opts);
	SP_EXPECT(result != NULL);

	if (result)
		SP_EXPECT_STR(sp_json_dumps(result),
			      "{\"number\": 42, \"accepted\": true, \"merged\": true, \"pending\": "
			      "false, \"state\": \"closed\", \"mergeable_state\": null, "
			      "\"merged_commit_sha\": \"" MERGED_SHA "\", \"web_url\": null, "
			      "\"message\": \"pull request merged and verified\"}");

	/* The order is GET PR, GET status, GET runs, GET PR recheck, PUT merge,
	 * GET merged PR. The expected SHA went to the API as its own
	 * precondition, once; no retry. Assert the count before indexing. */

	SP_EXPECT_INT(script->calls->len, 6);

	if (script->calls->len == 6) {
		SP_EXPECT_STR(script->calls->items[0],
			      "GET https://api.github.com/repos/acme/widget/pulls/42 -");
		SP_EXPECT_STR(script->calls->items[1],
			      "GET https://api.github.com/repos/acme/widget/commits/" SHA
			      "/status?per_page=100&page=1 -");
		SP_EXPECT_STR(script->calls->items[2],
			      "GET https://api.github.com/repos/acme/widget/commits/" SHA
			      "/check-runs?filter=latest&per_page=100&page=1 -");
		SP_EXPECT_STR(script->calls->items[3],
			      "GET https://api.github.com/repos/acme/widget/pulls/42 -");
		SP_EXPECT_STR(script->calls->items[4],
			      "PUT https://api.github.com/repos/acme/widget/pulls/42/merge "
			      "{\"sha\": \"" SHA "\"}");
		SP_EXPECT_STR(script->calls->items[5],
			      "GET https://api.github.com/repos/acme/widget/pulls/42 -");
	}

	/* The token went only as the Authorization header, never into a URL;
	 * every request carried it, and no message ever printed it. */

	SP_EXPECT_INT(script->auth->len, 6);

	if (script->auth->len == 6) {
		for (size_t i = 0; i < script->auth->len; i++)
			SP_EXPECT_STR(script->auth->items[i], sp_fmt("token %s", TOKEN));
	}

	for (size_t i = 0; i < script->calls->len; i++)
		SP_EXPECT(!strstr(script->calls->items[i], TOKEN));

	SP_EXPECT(script->saw_timeout);
	assert_queue_empty(script);
}

/**
 * @brief Every mode gate of the adapter.
 */

static void test_gates(void)
{
	Scripted *script = new Scripted();
	struct github_mr_client_merge_opts opts = { 0 };
	GithubMrClient *client;

	client = auto_client(script, &opts);
	SP_EXPECT(client != NULL);

	/* NULL opts and "safe": a merge is denied before any request. */

	SP_EXPECT(!client->merge(spv_int(42), SHA, NULL));
	SP_EXPECT(sp_err_is(&GitHubMRDenied));
	SP_EXPECT_STR(sp_err_msg(), "merge is denied in safe mode");
	sp_err_clear();

	opts.mode = "bogus";
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT_STR(sp_err_msg(), "unknown execution mode; merge is denied");
	sp_err_clear();

	opts.mode = "ask";
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRDenied));
	SP_EXPECT_STR(sp_err_msg(),
		      "merge requires explicit operator confirmation in ask mode; the adapter "
		      "never confirms on its own");
	sp_err_clear();

	/* The capability starts granted for auto; withdraw it for the denial. */

	opts.capability = false;
	opts.mode = "auto";
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT_STR(sp_err_msg(),
		      "merge in auto mode requires the dedicated GitHub merge capability; "
		      "generic remote write authorization is not sufficient");
	sp_err_clear();
	opts.capability = true;
	opts.no_network = true;
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT_STR(sp_err_msg(),
		      "merge is denied because network access is disabled (no-network mode)");
	sp_err_clear();

	/* The no-network flag also refuses the reads. */

	SP_EXPECT(!client->status(spv_int(42), true));
	SP_EXPECT(sp_err_is(&GitHubMRDenied));
	SP_EXPECT_STR(sp_err_msg(), "network access is disabled (no-network mode)");
	sp_err_clear();
	SP_EXPECT(!client->checks(spv_int(42), true));
	SP_EXPECT_STR(sp_err_msg(), "network access is disabled (no-network mode)");
	sp_err_clear();

	/* A denied merge sent nothing, and no reply was ever consumed. */

	assert_queue_empty(script);
	SP_EXPECT_INT(script->calls->len, 0);
}

/**
 * @brief Preconditions that are not the CI evidence.
 *
 * Every refusal is checked by message, so each fixture is a complete
 * otherwise-valid PR: only the field under test differs.
 */

static void test_preconditions(void)
{
	Scripted *script = new Scripted();
	struct github_mr_client_merge_opts opts = { 0 };
	GithubMrClient *client;

	client = auto_client(script, &opts);
	SP_EXPECT(client != NULL);

	/* Wrong SHA: the head moved since the status read. */

	queue(script, 200, good_pr());
	SP_EXPECT(!client->merge(spv_int(42), MERGED_SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	SP_EXPECT_STR(sp_err_msg(),
		      "merge blocked; head SHA does not match the expected one");
	sp_err_clear();

	/* Draft. */

	queue(script, 200, pr_doc("acme", "feature/x", SHA, "main", "open", false, true,
				  true, "clean"));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	SP_EXPECT_STR(sp_err_msg(), "merge blocked; the pull request is a draft");
	sp_err_clear();

	/* Wrong repository on the head side; every other field stays valid. */

	queue(script, 200, pr_doc("evil", "feature/x", SHA, "main", "open", false, false,
				  true, "clean"));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	SP_EXPECT_STR(sp_err_msg(),
		      "the pull request does not belong to the configured repository");
	sp_err_clear();

	/* Not a feature/fix/feat branch. */

	queue(script, 200, pr_doc("acme", "main", SHA, "main", "open", false, false,
				  true, "clean"));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	SP_EXPECT_STR(sp_err_msg(),
		      "merge blocked; the head branch is not from an allowed namespace");
	sp_err_clear();

	/* Not into main. */

	queue(script, 200, pr_doc("acme", "feature/x", SHA, "dev", "open", false, false,
				  true, "clean"));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	SP_EXPECT_STR(sp_err_msg(), "merge blocked; the base branch is not main");
	sp_err_clear();

	/* Not mergeable, or not with a clean mergeable_state. */

	queue(script, 200, pr_doc("acme", "feature/x", SHA, "main", "open", false, false,
				  false, "dirty"));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	SP_EXPECT_STR(sp_err_msg(), "merge blocked; the pull request is not mergeable");
	sp_err_clear();

	queue(script, 200, pr_doc("acme", "feature/x", SHA, "main", "open", false, false,
				  true, "unstable"));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	SP_EXPECT_STR(sp_err_msg(),
		      "merge blocked; the mergeable_state is not clean");
	sp_err_clear();

	/* A closed pull request. */

	queue(script, 200, pr_doc("acme", "feature/x", SHA, "main", "closed", true, false,
				  false, "dirty"));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	SP_EXPECT_STR(sp_err_msg(), "merge blocked; the pull request is not open");
	sp_err_clear();
	assert_queue_empty(script);

	/* The head moved between the first read and the re-check. */

	queue(script, 200, good_pr());
	queue(script, 200, green_status());
	queue(script, 200, green_runs());
	queue(script, 200, pr_doc("acme", "feature/x", MERGED_SHA, "main", "open", false,
				  false, true, "clean"));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	SP_EXPECT_STR(sp_err_msg(), "merge blocked; pull request changed during verification");
	sp_err_clear();

	/* None of the refusals above reached the merge call. */

	for (size_t i = 0; i < script->calls->len; i++)
		SP_EXPECT(!sp_startswith(script->calls->items[i], "PUT"));
	assert_queue_empty(script);
}

/**
 * @brief The CI evidence: red, pending, empty, mismatched and incomplete.
 */

static void test_ci_gates(void)
{
	Scripted *script = new Scripted();
	struct github_mr_client_merge_opts opts = { 0 };
	GithubMrClient *client;

	client = auto_client(script, &opts);
	SP_EXPECT(client != NULL);

	/* A red combined status: the first PR read and the status reply, then
	 * ci_checks() GETs check-runs before evaluating state/context, so a
	 * third reply is needed before the merge is refused. */

	queue(script, 200, good_pr());
	queue(script, 200, status_doc("failure", SHA,
				      spv_list_of(1, spv_dict_of("context", spv_str("ci/test"),
								"state", spv_str("failure"),
								NULL))));
	queue(script, 200, green_runs());
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	SP_EXPECT_STR(sp_err_msg(),
		      "merge blocked; not all CI checks are green at the expected SHA");
	sp_err_clear();
	assert_queue_empty(script);

	/* A status for a different SHA, refused before any check-runs
	 * request. */

	queue(script, 200, good_pr());
	queue(script, 200, status_doc("success", MERGED_SHA, no_statuses()));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	SP_EXPECT_STR(sp_err_msg(), "combined status belongs to a different SHA");
	sp_err_clear();
	assert_queue_empty(script);

	/* Incomplete evidence: the counted total does not match the list. */

	queue(script, 200, good_pr());
	queue(script, 200, spv_dict_of("sha", spv_str(SHA), "state", spv_str("success"),
				       "total_count", spv_int(101), "statuses", no_statuses(),
				       NULL));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	SP_EXPECT_STR(sp_err_msg(),
		      "CI evidence is missing or incomplete (limit: 100 entries per list)");
	sp_err_clear();
	assert_queue_empty(script);

	queue(script, 200, good_pr());
	queue(script, 200, spv_dict_of("sha", spv_str(SHA), "state", spv_str("success"),
				       "total_count", spv_int(2), "statuses",
				       spv_list_of(1, spv_dict_of("context", spv_str("a"),
								  "state", spv_str("success"),
								  NULL)), NULL));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	sp_err_clear();
	assert_queue_empty(script);

	/* Missing evidence entirely. */

	queue(script, 200, good_pr());
	queue(script, 200, spv_dict_of("sha", spv_str(SHA), "state", spv_str("success"), NULL));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	sp_err_clear();
	assert_queue_empty(script);

	/* Zero statuses can pass only with successful check runs; the merge
	 * then reads the PR a third time, PUTs and reads the merged PR. */

	queue(script, 200, good_pr());
	queue(script, 200, status_doc("pending", SHA, no_statuses()));
	queue(script, 200, green_runs());
	queue(script, 200, good_pr());
	queue(script, 200, spv_dict_of("merged", spv_bool(true), "sha", spv_str(MERGED_SHA),
				       NULL));
	queue(script, 200, merged_pr());
	SP_EXPECT(client->merge(spv_int(42), SHA, &opts) != NULL);
	assert_queue_empty(script);

	/* Zero of both: never green. */

	queue(script, 200, good_pr());
	queue(script, 200, status_doc("pending", SHA, no_statuses()));
	queue(script, 200, runs_doc(0, spv_list()));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	sp_err_clear();
	assert_queue_empty(script);

	/* A check run for a different SHA, or not a successful conclusion. */

	queue(script, 200, good_pr());
	queue(script, 200, status_doc("pending", SHA, no_statuses()));
	queue(script, 200, one_run_doc(MERGED_SHA, "completed", "success"));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	sp_err_clear();

	queue(script, 200, good_pr());
	queue(script, 200, status_doc("pending", SHA, no_statuses()));
	queue(script, 200, one_run_doc(SHA, "in_progress", NULL));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	sp_err_clear();

	/* A context that is not success, with a success combined state. The
	 * first PR read, the status reply, then ci_checks() GETs check-runs
	 * before evaluating state/context, so a third reply is needed. */

	queue(script, 200, good_pr());
	queue(script, 200, status_doc("success", SHA,
				      spv_list_of(1, spv_dict_of("context", spv_str("ci/test"),
								"state", spv_str("pending"),
								NULL))));
	queue(script, 200, green_runs());
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	sp_err_clear();
	assert_queue_empty(script);
}

/**
 * @brief The post-merge verification, the HTTP boundary and the input checks.
 */

static void test_post_and_http(void)
{
	Scripted *script = new Scripted();
	struct github_mr_client_merge_opts opts = { 0 };
	GithubMrClient *client;

	client = auto_client(script, &opts);
	SP_EXPECT(client != NULL);

	/* The API accepted the merge but the resulting PR cannot be verified. */

	queue(script, 200, good_pr());
	queue(script, 200, green_status());
	queue(script, 200, green_runs());
	queue(script, 200, good_pr());
	queue(script, 200, spv_dict_of("merged", spv_bool(true), "sha", spv_str(MERGED_SHA),
				       NULL));
	queue(script, 200, good_pr());
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT(sp_err_is(&GitHubMRError));
	SP_EXPECT_STR(sp_err_msg(),
		      "merge was accepted but the resulting PR could not be verified; do not "
		      "retry");
	sp_err_clear();
	assert_queue_empty(script);

	/* The merge payload did not confirm: merged is false. */

	queue(script, 200, good_pr());
	queue(script, 200, green_status());
	queue(script, 200, green_runs());
	queue(script, 200, good_pr());
	queue(script, 200, spv_dict_of("merged", spv_bool(false), "sha", spv_str(MERGED_SHA),
				       NULL));
	SP_EXPECT(!client->merge(spv_int(42), SHA, &opts));
	SP_EXPECT_STR(sp_err_msg(),
		      "merge API did not confirm success; inspect the PR before retrying");
	sp_err_clear();
	assert_queue_empty(script);

	/* 403: the configured credentials were rejected; the message carries no body. */

	queue(script, 403, NULL);
	SP_EXPECT(!client->status(spv_int(42), false));
	SP_EXPECT(sp_err_is(&GitHubMRAuthError));
	SP_EXPECT_STR(sp_err_msg(), "the GitHub API rejected the configured credentials (HTTP 403)");
	sp_err_clear();

	/* 404: not found in this repository. */

	queue(script, 404, NULL);
	SP_EXPECT(!client->status(spv_int(42), false));
	SP_EXPECT(sp_err_is(&GitHubMRBlocked));
	SP_EXPECT_STR(sp_err_msg(),
		      "the configured repository or pull request was not found (HTTP 404)");
	sp_err_clear();
	assert_queue_empty(script);

	/* A malformed body is a fixed error, never the body itself. */

	script->replies->push(GithubTransportReply::create(200, (const uint8_t*)"<token>" TOKEN
							   "<", strlen("<token>" TOKEN "<")));
	SP_EXPECT(!client->status(spv_int(42), false));
	SP_EXPECT(sp_err_is(&GitHubMRError));
	SP_EXPECT_STR(sp_err_msg(),
		      "the GitHub API returned a response that is not valid JSON");
	SP_EXPECT(!strstr(sp_err_msg(), TOKEN));
	sp_err_clear();
	assert_queue_empty(script);

	/* Input checks: the number and the SHA. */

	SP_EXPECT(!client->status(spv_bool(true), false));
	SP_EXPECT(sp_err_is(&ValueError));
	sp_err_clear();
	SP_EXPECT(!client->merge(spv_int(0), SHA, &opts));
	SP_EXPECT_STR(sp_err_msg(), "the pull request number must be a positive integer");
	sp_err_clear();
	SP_EXPECT(!client->merge(spv_int(42), "abc", &opts));
	SP_EXPECT_STR(sp_err_msg(),
		      "the expected pull request SHA must be a full 40-character hex string");
	sp_err_clear();
}

/**
 * @brief The sanitized status and checks views.
 */

static void test_views(void)
{
	Scripted *script = new Scripted();
	struct github_mr_client_merge_opts opts = { 0 };
	GithubMrClient *client;
	sp_val *view;

	client = auto_client(script, &opts);
	SP_EXPECT(client != NULL);

	queue(script, 200, good_pr());
	view = client->status(spv_int(42), false);
	SP_EXPECT_STR(sp_json_dumps(view),
		      "{\"number\": 42, \"state\": \"open\", \"head_ref\": \"feature/x\", "
		      "\"base_ref\": \"main\", \"head_sha\": \"" SHA "\", "
		      "\"mergeable_state\": \"clean\", \"web_url\": null, \"merged\": false}");
	SP_EXPECT_STR(script->calls->items[0],
		      "GET https://api.github.com/repos/acme/widget/pulls/42 -");
	assert_queue_empty(script);

	queue(script, 200, good_pr());
	queue(script, 200, green_status());
	queue(script, 200, green_runs());
	view = client->checks(spv_int(42), false);
	SP_EXPECT_STR(sp_json_dumps(view),
		      "{\"combined_status\": \"success\", \"check_runs_ok\": true, "
		      "\"all_checks_pass\": true, \"mergeable\": true, \"mergeable_state\": "
		      "\"clean\", \"head_sha\": \"" SHA "\"}");

	/* After the status() GET PR, checks() makes GET PR, GET status and
	 * GET check-runs; assert the counts before indexing. */

	SP_EXPECT_INT(script->calls->len, 4);

	if (script->calls->len == 4) {
		SP_EXPECT_STR(script->calls->items[1],
			      "GET https://api.github.com/repos/acme/widget/pulls/42 -");
		SP_EXPECT_STR(script->calls->items[2],
			      "GET https://api.github.com/repos/acme/widget/commits/" SHA
			      "/status?per_page=100&page=1 -");
		SP_EXPECT_STR(script->calls->items[3],
			      "GET https://api.github.com/repos/acme/widget/commits/" SHA
			      "/check-runs?filter=latest&per_page=100&page=1 -");
	}
	assert_queue_empty(script);
}

/**
 * @brief The operator configuration and the credential boundary.
 */

static void test_config(void)
{
	sp_val *env = spv_dict_of("SPEAR_GITHUB_OWNER", spv_str("acme"), "SPEAR_GITHUB_REPO",
				  spv_str("widget"), "SPEAR_GITHUB_TOKEN", spv_str(TOKEN), NULL);
	GithubMrClient *client = github_mr_configure_from_env(env);

	SP_EXPECT(client != NULL);

	if (client) {
		SP_EXPECT_STR(client->owner, "acme");
		SP_EXPECT_STR(client->repo, "widget");
		SP_EXPECT_STR(client->token, TOKEN);
	}

	spv_set_str(env, "SPEAR_GITHUB_BASE_URL", "http://api.github.com");
	SP_EXPECT(!github_mr_configure_from_env(env));
	SP_EXPECT_STR(sp_err_msg(), "SPEAR_GITHUB_BASE_URL must use the https scheme");
	sp_err_clear();

	spv_set_str(env, "SPEAR_GITHUB_BASE_URL", "https://user:pw@github.com/api");
	SP_EXPECT(!github_mr_configure_from_env(env));
	SP_EXPECT_STR(sp_err_msg(), "SPEAR_GITHUB_BASE_URL must be a bare HTTPS host");
	sp_err_clear();

	spv_del(env, "SPEAR_GITHUB_BASE_URL");
	spv_del(env, "SPEAR_GITHUB_TOKEN");
	SP_EXPECT(!github_mr_configure_from_env(env));
	SP_EXPECT(sp_err_is(&GitHubMRConfigError));
	SP_EXPECT_STR(sp_err_msg(),
		      "no GitHub token configured; set SPEAR_GITHUB_TOKEN or "
		      "SPEAR_GITHUB_TOKEN_FILE");
	sp_err_clear();

	spv_del(env, "SPEAR_GITHUB_OWNER");
	spv_set_str(env, "SPEAR_GITHUB_TOKEN", TOKEN);
	SP_EXPECT(!github_mr_configure_from_env(env));
	SP_EXPECT_STR(sp_err_msg(), "SPEAR_GITHUB_OWNER is not configured");
	sp_err_clear();

	/* A malformed owner never reaches a URL or a message beyond the fixed text. */

	spv_set_str(env, "SPEAR_GITHUB_OWNER", "bad/owner");
	SP_EXPECT(!github_mr_configure_from_env(env));
	SP_EXPECT_STR(sp_err_msg(),
		      "SPEAR_GITHUB_OWNER must be a GitHub owner name (letters, digits, dashes)");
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
	SP_RUN(test_merge_success);
	SP_RUN(test_gates);
	SP_RUN(test_preconditions);
	SP_RUN(test_ci_gates);
	SP_RUN(test_post_and_http);
	SP_RUN(test_views);
	SP_RUN(test_config);

	return sp_test_report();
}