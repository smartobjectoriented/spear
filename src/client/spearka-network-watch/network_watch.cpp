/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Effective-connectivity checks and bounded-backoff recovery for tunnels:
 * `check` prints "ok" or the failure reason, `watch` keeps watching and
 * recovering until the parent dies. The spearka-network-watch program; its
 * main() ends the file.
 */

#include <client/spearka-network-watch/network_watch.h>

#include <math.h>
#include <unistd.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <common/sp_proc.h>
#include <common/sp_time.h>

/** @brief When the last recovery was attempted, on the monotonic clock. */

static double last_recovery;

/**
 * @brief Reads a number of seconds from the environment.
 *
 * @param name  The variable.
 * @param dflt  Its default text.
 * @return The value; 0 with a pending ValueError when it is not a number.
 */

static double env_seconds(const char *name, const char *dflt)
{
	return sp_to_float(sp_env_get(name, dflt));
}

/**
 * @brief Seconds between two checks while they pass.
 *
 * @return SPEARKA_NET_INTERVAL, 5 by default.
 * @exception ValueError when the variable is not a number: test sp_err().
 */

double network_watch_check_interval(void)
{
	return env_seconds("SPEARKA_NET_INTERVAL", "5");
}

/**
 * @brief Seconds waited after the first failure.
 *
 * @return SPEARKA_NET_BACKOFF_START, 5 by default.
 * @exception ValueError when the variable is not a number: test sp_err().
 */

double network_watch_backoff_start(void)
{
	return env_seconds("SPEARKA_NET_BACKOFF_START", "5");
}

/**
 * @brief Longest wait between two recovery attempts, in seconds.
 *
 * @return SPEARKA_NET_BACKOFF_MAX, 60 by default.
 * @exception ValueError when the variable is not a number: test sp_err().
 */

double network_watch_backoff_max(void)
{
	return env_seconds("SPEARKA_NET_BACKOFF_MAX", "60");
}

/**
 * @brief Seconds between two looks at whether the parent still lives.
 *
 * @return SPEARKA_NET_PARENT_POLL, 2 by default.
 * @exception ValueError when the variable is not a number: test sp_err().
 */

double network_watch_parent_alive_poll(void)
{
	return env_seconds("SPEARKA_NET_PARENT_POLL", "2");
}

/**
 * @brief Writes one timestamped line on the standard error stream.
 *
 * @param message  What happened; it never holds what was sent.
 */

void network_watch_log(const char *message)
{
	sp_eprint("[network-watch %s] %s", sp_time_strftime("%H:%M:%S", sp_time_now(), true),
		  message);
	fflush(stderr);
}

/**
 * @brief Sends one request and tells whether an HTTP answer came back.
 *
 * Any status counts as an answer. A transport failure is described in *why.
 *
 * @param req    The request.
 * @param where  What the failure message names first.
 * @param resp   Receives the response on success. May be NULL.
 * @param why    Receives the reason of a failure.
 * @return Whether the server answered.
 */

static bool answered(HttpReq *req, const char *where, HttpResp **resp,
		     const char **why)
{
	HttpResp *r = sp_http_request(req);

	if (!r) {
		*why = sp_fmt("%s: %s", where, sp_err_msg());
		sp_err_clear();

		return false;
	}

	if (resp)
		*resp = r;

	return true;
}

/**
 * @brief Checks that an OpenAI-compatible endpoint answers.
 *
 * A request, not a bare connection: a suspended forward keeps its listener.
 * Any HTTP answer is an answer, an error status included.
 *
 * @param base     Base URL of the endpoint, e.g. http://127.0.0.1:8082/v1.
 * @param timeout  Seconds to wait (6 by default).
 * @param why      Receives "" on success, else the URL and the reason. May
 *                 be NULL.
 * @return Whether the endpoint answered.
 */

bool network_watch_check_inference(const char *base, double timeout, const char **why)
{
	const char *url = sp_cat(sp_rstrip_chars(base, "/"), "/models", NULL);
	HttpReq *req = HttpReq::create("GET", url);
	const char *reason = "";
	bool ok;

	req->connect_timeout = timeout;
	req->read_timeout = timeout;
	req->follow_redirects = true;
	req->max_bytes = 64;
	req->truncate = true;

	/* Any HTTP answer, an error status included, proves the path works. */

	ok = answered(req, url, NULL, &reason);

	if (why)
		*why = ok ? "" : reason;

	return ok;
}

/**
 * @brief Checks that the bridge completes an MCP initialize handshake.
 *
 * SPEARKA_BRIDGE_TOKEN, when set, is sent as a bearer token. An HTTP-level
 * refusal still proves that the bridge serves the port.
 *
 * @param port     Port of the bridge.
 * @param host     Host to reach; NULL for 127.0.0.1.
 * @param timeout  Seconds to wait (6 by default).
 * @param why      Receives the reason of a failure; on success "", or a note
 *                 that the answer was empty. May be NULL.
 * @return Whether the bridge answered.
 */

bool network_watch_check_mcp(const char *port, const char *host, double timeout,
			     const char **why)
{
	sp_val *body = spv_dict_of(
		"jsonrpc", spv_str("2.0"), "id", spv_int(1), "method", spv_str("initialize"),
		"params", spv_dict_of("protocolVersion", spv_str("2026-07-28"),
				      "capabilities", spv_dict(),
				      "clientInfo", spv_dict_of("name", spv_str("network-watch"),
								"version", spv_str("1"), NULL),
				      NULL),
		NULL);
	const char *token = sp_env_get("SPEARKA_BRIDGE_TOKEN", "");
	const char *data = sp_json_dumps(body);
	const char *reason = "";
	HttpResp *resp = NULL;
	HttpReq *req;
	bool ok;

	req = HttpReq::create("POST", sp_fmt("http://%s:%s/mcp", host ? host : "127.0.0.1", port));
	req->body = data;
	req->body_len = strlen(data);
	req->header("Content-Type", "application/json");
	req->header("Accept", "application/json, text/event-stream");
	req->header("MCP-Protocol-Version", "2026-07-28");

	if (*token)
		req->header("Authorization", sp_cat("Bearer ", token, NULL));

	req->connect_timeout = timeout;
	req->read_timeout = timeout;
	req->follow_redirects = true;
	req->max_bytes = 256;
	req->truncate = true;

	ok = answered(req, sp_fmt("127.0.0.1:%s", port), &resp, &reason);

	/*
	 * An HTTP-level refusal (a 401 with no token) still proves the bridge
	 * serves this port; an empty success is noted, not failed.
	 */

	if (ok)
		reason = resp->status < 400 && !resp->body_len ?
				 sp_fmt("port %s: empty answer", port) :
				 "";

	if (why)
		*why = reason;

	return ok;
}

/**
 * @brief Runs every configured check.
 *
 * @param why  Receives "" when all pass, else the failures joined by "; ".
 *             May be NULL.
 * @return Whether every configured check passed.
 */

bool network_watch_run_checks(const char **why)
{
	const char *inference = sp_rstrip_chars(sp_env_get("SPEARKA_NET_CHECK_INFERENCE", ""), "/");
	const char *mcp = sp_env_get("SPEARKA_NET_CHECK_MCP", "");
	Strv *failures = Strv::create();
	const char *reason;

	if (*inference && !network_watch_check_inference(inference, 6.0, &reason))
		failures->push(sp_cat("inference ", reason, NULL));

	if (*mcp && !network_watch_check_mcp(mcp, NULL, 6.0, &reason))
		failures->push(sp_cat("mcp ", reason, NULL));

	if (why)
		*why = failures->len ? sp_join("; ", failures) : "";

	return !failures->len;
}

/**
 * @brief Tells whether the launcher, the parent process, has ended.
 *
 * @return True once the process has been handed over to init.
 */

bool network_watch_parent_dead(void)
{
	return getppid() == 1;
}

/**
 * @brief Computes the wait after the nth consecutive failure.
 *
 * @param nth_failure  Rank of the failure, from 1.
 * @return The start doubled for each failure after the first, capped.
 */

double network_watch_backoff_after(int64_t nth_failure)
{
	double wait = network_watch_backoff_start() *
		      pow(2.0, (double)(nth_failure - 1 > 0 ? nth_failure - 1 : 0));
	double cap = network_watch_backoff_max();

	return wait < cap ? wait : cap;
}

/**
 * @brief Tells whether a new recovery attempt is allowed at this failure count.
 *
 * @param failures  Consecutive failures so far.
 * @return Whether the backoff since the last attempt has passed; the attempt
 *         is then recorded.
 */

static bool due(int64_t failures)
{
	double now = sp_time_monotonic();

	if (now - last_recovery >= network_watch_backoff_after(failures)) {
		last_recovery = now;

		return true;
	}

	return false;
}

/**
 * @brief Runs the launcher's recovery callback, if it installed one.
 */

static void recover(void)
{
	const char *command = sp_strip(sp_env_get("SPEARKA_NET_RECOVER_CMD", ""));
	struct sp_proc_opts opts = {
		.timeout = 90, .capture_output = true };
	struct sp_proc_result *result;

	if (!*command)
		return;

	result = sp_proc_run(Strv::of("/bin/sh", "-c", command, NULL), &opts);

	if (!result) {
		if (!sp_err_is(&OSError)) {
			sp_err_clear();

			return;
		}

		network_watch_log(sp_fmt("recovery callback could not run: %s", sp_err_msg()));
		sp_err_clear();

		return;
	}

	if (result->timed_out) {
		network_watch_log("recovery callback timed out");

		return;
	}

	if (result->returncode) {
		network_watch_log(sp_fmt("recovery callback exited %d", result->returncode));

		return;
	}

	network_watch_log("recovery callback ran");
}

/**
 * @brief Watches the checks and recovers until the parent ends.
 *
 * @return 0 once the parent has ended.
 */

static int watch(void)
{
	int64_t failures = 0;

	while (!network_watch_parent_dead()) {
		const char *why;
		bool ok = network_watch_run_checks(&why);
		double waited = 0.0, limit;

		if (ok) {
			if (failures)
				network_watch_log("recovered: the checks pass again");

			failures = 0;
		} else {
			failures++;
			network_watch_log(sp_fmt("unreachable: %s", why));

			/*
			 * One recovery per backoff window, and a passing check
			 * resets the count: the next outage starts at the short
			 * first wait.
			 */

			if (due(failures))
				recover();
		}

		/* Sleep in slices, so a container stop is felt at once. */

		limit = ok ? network_watch_check_interval() : network_watch_backoff_after(failures);

		while (waited < limit && !network_watch_parent_dead()) {
			if (sp_sleep(1) < 0)
				return 130;

			waited += 1;
		}
	}

	return 0;
}

/**
 * @brief Entry point of the network watch.
 *
 * Takes one argument, "check" or "watch".
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit status: for "check", 0 when the checks pass and 1
 *         otherwise; for "watch", 0 once the parent has ended; 2 on a usage
 *         error.
 */

int network_watch_main(int argc, char **argv)
{
	Args *parser = Args::create(SP_TEMP(struct sp_args_parser_opt, {
		.description = "Effective-connectivity checks and bounded-backoff recovery for "
			       "tunnels." }));
	sp_val *args;

	parser->add("mode", SP_TEMP(struct sp_args_opt, {
		.choices = spv_list_of(2, spv_str("check"), spv_str("watch")) }));

	args = parser->parse(Strv::slice(sp_app_argv(), 1, INT64_MAX));
	if (!args)
		return Args::exit_code();

	network_watch_check_interval();
	network_watch_backoff_start();
	network_watch_backoff_max();
	network_watch_parent_alive_poll();

	if (sp_err()) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	if (sp_streq(spv_str_or(spv_get(args, "mode"), ""), "check")) {
		const char *why;
		bool ok = network_watch_run_checks(&why);

		sp_print("%s", ok ? "ok" : why);

		return ok ? 0 : 1;
	}

	return watch();
}

/**
 * @brief Starts spearka-network-watch.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

SP_PROGRAM int main(int argc, char **argv)
{
	sp_init();
	sp_app_init(argc, argv);

	return network_watch_main(argc, argv);
}
