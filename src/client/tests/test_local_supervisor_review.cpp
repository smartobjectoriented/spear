/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the supervisor's model reviewers and repair architects. */

#include <common/sp_hash.h>
#include <common/sp_test.h>
#include <client/supervisor/local_supervisor_review.h>

/**
 * @brief Builds the evidence and the item the prompt tests share.
 *
 * @param item  Receives the plan entry.
 * @return The evidence dict.
 */

static sp_val *sample(sp_val **item)
{
	*item = sp_json_loads("{\"message\": \"Fix the bug\", \"accepts\": {\"kind\": "
			      "\"contains\", \"text\": \"ok\"}, \"max_attempts\": 3, "
			      "\"max_tool_calls\": 7}");

	return spv_dict_of(
		"console", spv_str("ran tests\nall ok \xc3\xa9"), "complete", spv_bool(true),
		"truncated", spv_bool(false),
		"tool_calls", spv_list_of(2,
			spv_dict_of("index", spv_int(0), "tool", spv_str("bash"),
				    "status", spv_str("ok"), "result", spv_str(sp_repeat("x", 7000)),
				    NULL),
			spv_dict_of("index", spv_int(1), "tool", spv_str("read_file"),
				    "status", spv_str("error"), "result", NULL, NULL)),
		"assistant_text", spv_str("Done. sk-abcdefghijkl123 token=hunter2"),
		"turn_reason", spv_str("stalled"), NULL);
}

/**
 * @brief The prompts are identical, character for character, to the reference ones.
 */

static void test_prompts(void)
{
	sp_val *item, *evidence = sample(&item), *big;
	char *prompt;

	prompt = local_supervisor_review_build_prompt(item, evidence);
	SP_EXPECT_INT(sp_cplen(prompt), 7839);
	SP_EXPECT_STR(sp_sha256_hex(prompt),
		      "f7fd81d7e119f914872ea72f1c286ae6c48779229811e35c8a859a0d899c721a");

	prompt = local_supervisor_review_build_repair_prompt(item, evidence, 2);
	SP_EXPECT_INT(sp_cplen(prompt), 8539);
	SP_EXPECT_STR(sp_sha256_hex(prompt),
		      "ee44a35800212fd02631cc0160a414ed9f93e567b9cd89f5c0dd3256499a4e70");

	big = spv_copy(evidence);
	spv_set_str(big, "console", sp_repeat("y", 30000));
	prompt = local_supervisor_review_build_prompt(spv_dict_of("message", spv_str("m"), NULL),
						      big);
	SP_EXPECT_INT(sp_cplen(prompt), 19852);
	SP_EXPECT_STR(sp_sha256_hex(prompt),
		      "ac8ba0ad790ffd73b4f39875f4e8d4cff5797d50b1aa96850b067a353b047467");

	SP_EXPECT(sp_endswith(local_supervisor_review_evidence_text(evidence),
			      "xxxx\nread_file: error\nDone. sk-abcdefghijkl123 token=hunter2"));
	SP_EXPECT_STR(local_supervisor_review_redact_secrets(
			      "key sk-abcdefghij1 and Bearer abc.def== and AKIAABCDEFGHIJKLMNOP x "
			      "API_KEY=zzz ghp_abcdefghijklmnop1234"),
		      "key [redacted] and [redacted] and [redacted] x [redacted] [redacted]");
}

/**
 * @brief Parses an answer and writes the verdict, or the error, as one line.
 *
 * @param text  The answer.
 * @return The verdict as sorted JSON, or "Type message".
 */

static char *verdict_line(const char *text)
{
	sp_val *verdict = local_supervisor_review_parse_verdict(text, Strv::of("bash", NULL));
	char *line;

	if (!verdict) {
		line = sp_fmt("%s %s", sp_err_type()->name, sp_err_msg());
		sp_err_clear();

		return line;
	}

	return sp_json_dumps_ex(verdict, SP_JSON_SORT_KEYS, -1);
}

/**
 * @brief Parses an architect's answer and writes the decision, or the error.
 *
 * @param text  The answer.
 * @return The decision as sorted JSON, or "Type message".
 */

static char *repair_line(const char *text)
{
	sp_val *decision = local_supervisor_review_parse_repair(text);
	char *line;

	if (!decision) {
		line = sp_fmt("%s %s", sp_err_type()->name, sp_err_msg());
		sp_err_clear();

		return line;
	}

	return sp_json_dumps_ex(decision, SP_JSON_SORT_KEYS, -1);
}

/**
 * @brief Verdicts and decisions are validated as the reference validates them.
 */

static void test_parsers(void)
{
	SP_EXPECT_STR(verdict_line("{\"verdict\":\"pass\",\"rationale\":\"r\",\"citations\":[\"bash\"]}"),
		      "{\"citations\": [\"bash\"], \"rationale\": \"r\", \"reviewer\": \"model\", "
		      "\"verdict\": \"pass\"}");
	SP_EXPECT_STR(verdict_line("Sure: ```json\n{\"verdict\":\"pass\",\"citations\":[\"nope\"]}\n``` bye"),
		      "{\"rationale\": \"\", \"reason\": \"cited tools were not recorded this turn\", "
		      "\"reviewer\": \"model\", \"verdict\": \"ambiguous\"}");
	SP_EXPECT_STR(verdict_line("prefix {\"verdict\":\"fail\",\"citations\":[1, true, 2.5, \" \", \"bash\"]} suffix"),
		      "{\"citations\": [\"1\", \"True\", \"2.5\", \"bash\"], \"rationale\": \"\", "
		      "\"reviewer\": \"model\", \"verdict\": \"fail\"}");
	SP_EXPECT_STR(verdict_line("{\"verdict\":\"maybe\"}"),
		      "{\"rationale\": \"\", \"reason\": \"verdict 'maybe' is not one of ('pass', "
		      "'fail', 'ambiguous')\", \"reviewer\": \"model\", \"verdict\": \"ambiguous\"}");
	SP_EXPECT_STR(verdict_line("{\"verdict\":\"pass\"}"),
		      "{\"rationale\": \"\", \"reason\": \"a pass must cite the evidence it is based "
		      "on\", \"reviewer\": \"model\", \"verdict\": \"ambiguous\"}");
	SP_EXPECT_STR(verdict_line("no json"),
		      "ReviewUnavailable the model's answer carries no JSON object");
	SP_EXPECT_STR(verdict_line("x {bad} y"),
		      "ReviewUnavailable the model's answer is not JSON: Expecting property name "
		      "enclosed in double quotes: line 1 column 2 (char 1)");
	SP_EXPECT_STR(verdict_line("[1]"), "ReviewUnavailable the model's answer is not a JSON object");

	/* Citations that are not a list are no citations, never a crash. */

	SP_EXPECT_STR(verdict_line("{\"verdict\":\"fail\",\"citations\":5}"),
		      "{\"citations\": [], \"rationale\": \"\", \"reviewer\": \"model\", "
		      "\"verdict\": \"fail\"}");

	SP_EXPECT_STR(repair_line("{\"action\":\"stop\",\"reason\":\"no\"}"),
		      "{\"action\": \"stop\", \"reason\": \"no\"}");
	SP_EXPECT_STR(repair_line("{\"action\":\"retry\",\"instruction\":\"use password=abc\"}"),
		      "{\"action\": \"retry\", \"instruction\": \"use password=abc\", \"reason\": \"\"}");
	SP_EXPECT_STR(repair_line("{\"action\":\"retry\",\"instruction\":\"  \"}"),
		      "ReviewUnavailable a retry decision carries no instruction");
	SP_EXPECT_STR(repair_line("{\"action\":\"go\"}"),
		      "ReviewUnavailable action 'go' is not one of ('retry', 'stop')");
}

/**
 * @brief Endpoints off this machine and blank models are refused at wiring.
 */

static void test_endpoints(void)
{
	SP_EXPECT(!local_supervisor_review_validate_endpoint("", NULL));
	SP_EXPECT_STR(sp_err_msg(), "no review endpoint: set SPEAR_API_BASE or --api-base to the "
		      "local OpenAI-compatible endpoint");
	sp_err_clear();
	SP_EXPECT(!local_supervisor_review_validate_endpoint("ftp://localhost", NULL));
	SP_EXPECT_STR(sp_err_msg(), "the review endpoint must be http(s), not 'ftp'");
	sp_err_clear();
	SP_EXPECT(!local_supervisor_review_validate_endpoint("http://example.com/v1", NULL));
	SP_EXPECT_STR(sp_err_msg(), "the review endpoint 'example.com' is not this machine: the "
		      "local reviewer never falls back to a remote endpoint");
	sp_err_clear();
	SP_EXPECT_STR(local_supervisor_review_validate_endpoint(" http://127.0.0.1:8080/v1/ ", NULL),
		      "http://127.0.0.1:8080/v1");
	SP_EXPECT(!local_supervisor_review_validate_endpoint("http://[::1]:8080", "  "));
	SP_EXPECT(sp_err_is(&ReviewConfigError));
	sp_err_clear();
}

/**
 * @brief What the fake transport saw.
 */

struct sent {
	const char *url;
	const char *body;
	double timeout;
};

/**
 * @brief A transport that records the request and answers one completion.
 *
 * @param ctx      The struct sent.
 * @param request  The request.
 * @param timeout  Seconds allowed.
 * @param status   Receives 200.
 * @param body     Receives the completion.
 * @return 0.
 */

static int fake_opener(void *ctx, const struct local_supervisor_review_request *request,
		       double timeout, int64_t *status, struct sp_bytes *body)
{
	static const char answer[] = "{\"choices\": [{\"message\": {\"content\": "
		"\"{\\\"verdict\\\":\\\"pass\\\",\\\"citations\\\":[\\\"bash\\\"],"
		"\\\"rationale\\\":\\\"ok\\\"}\"}}]}";
	struct sent *sent = static_cast<struct sent*>(ctx);

	sent->url = request->url;
	sent->body = request->body;
	sent->timeout = timeout;
	*status = 200;
	body->data = (const uint8_t *)answer;
	body->len = strlen(answer);

	return 0;
}

/**
 * @brief The local reviewer sends the reference request and validates the answer.
 */

static void test_model_reviewer(void)
{
	struct local_supervisor_review_model_reviewer_opts opts =
		LOCAL_SUPERVISOR_REVIEW_MODEL_REVIEWER_OPTS_DEFAULTS;
	local_supervisor_review_evaluate_fn evaluate;
	struct sent sent = { 0 };
	sp_val *evidence, *verdict, *body;
	void *ctx;

	opts.api_base = "http://localhost:9/v1/";
	opts.model = "m\xc3\xa9";
	opts.timeout = spv_int(7);
	opts.opener = fake_opener;
	opts.opener_ctx = &sent;
	SP_EXPECT_INT(local_supervisor_review_model_reviewer(&opts, &evaluate, &ctx), 0);

	evidence = sp_json_loads("{\"console\": \"c\", \"complete\": true, \"tool_calls\": "
				 "[{\"index\": 0, \"tool\": \"bash\", \"status\": \"ok\", "
				 "\"result\": \"r\"}]}");
	verdict = evaluate(ctx, spv_dict(),
			   sp_json_loads("{\"message\": \"x\", \"accepts\": {\"kind\": \"manual\"}}"),
			   evidence);
	SP_EXPECT_STR(sp_json_dumps_ex(verdict, SP_JSON_SORT_KEYS, -1),
		      "{\"citations\": [\"bash\"], \"rationale\": \"ok\", \"reviewer\": \"model\", "
		      "\"verdict\": \"pass\"}");
	SP_EXPECT_STR(sent.url, "http://localhost:9/v1/chat/completions");
	SP_EXPECT(sent.timeout == 7.0);
	SP_EXPECT(sp_startswith(sent.body, "{\"model\": \"m\\u00e9\", \"stream\": false, "
				"\"max_tokens\": 1024, \"temperature\": 0.0, \"messages\": "
				"[{\"role\": \"user\", \"content\": \""));

	body = sp_json_loads(sent.body);
	spv_set_str(spv_at(spv_get(body, "messages"), 0), "content", "P");
	SP_EXPECT_STR(sp_json_dumps(body),
		      "{\"model\": \"m\\u00e9\", \"stream\": false, \"max_tokens\": 1024, "
		      "\"temperature\": 0.0, \"messages\": [{\"role\": \"user\", \"content\": \"P\"}], "
		      "\"chat_template_kwargs\": {\"enable_thinking\": false}, \"top_k\": 20, "
		      "\"repeat_penalty\": 1.05, \"repetition_penalty\": 1.05}");

	spv_set_bool(evidence, "complete", false);
	verdict = evaluate(ctx, spv_dict(), spv_dict(), evidence);
	SP_EXPECT_STR(spv_get_str(verdict, "reason"), "the evidence is incomplete");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_prompts);
	SP_RUN(test_parsers);
	SP_RUN(test_endpoints);
	SP_RUN(test_model_reviewer);

	return sp_test_report();
}
