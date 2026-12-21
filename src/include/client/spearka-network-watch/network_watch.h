/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Effective-connectivity checks and bounded-backoff recovery for tunnels.
 *
 *   network-watch check    one shot: prints "ok" or the failure reason
 *   network-watch watch    keeps watching and recovers, until the parent dies
 *
 * The launcher that runs this is its parent; the watch ends when that shell
 * ends, so exactly one runs per container.
 *
 * A process that is alive is not a tunnel that works, so the check is
 * effective, in two halves:
 *
 *   inference  (when SPEARKA_NET_CHECK_INFERENCE is set) a GET on /models of
 *              that base URL;
 *   MCP        (when SPEARKA_NET_CHECK_MCP is set) an MCP initialize handshake
 *              on that loopback port.
 *
 * A check that is not configured passes. Recovery is a command the launcher
 * installed (SPEARKA_NET_RECOVER_CMD): it runs when a check fails and the
 * backoff says it is time to try again. The backoff doubles from
 * SPEARKA_NET_BACKOFF_START (5 s) to SPEARKA_NET_BACKOFF_MAX (60 s) and resets
 * after every success. An error says what failed, never what was sent.
 */

#ifndef SPEARKA_NETWORK_WATCH_NETWORK_WATCH_H
#define SPEARKA_NETWORK_WATCH_NETWORK_WATCH_H

#include <common/sp.h>

/**
 * @brief Seconds between two checks while they pass.
 *
 * @return SPEARKA_NET_INTERVAL, 5 by default.
 * @exception ValueError when the variable is not a number: test sp_err().
 */

double network_watch_check_interval(void);

/**
 * @brief Seconds waited after the first failure.
 *
 * @return SPEARKA_NET_BACKOFF_START, 5 by default.
 * @exception ValueError when the variable is not a number: test sp_err().
 */

double network_watch_backoff_start(void);

/**
 * @brief Longest wait between two recovery attempts, in seconds.
 *
 * @return SPEARKA_NET_BACKOFF_MAX, 60 by default.
 * @exception ValueError when the variable is not a number: test sp_err().
 */

double network_watch_backoff_max(void);

/**
 * @brief Seconds between two looks at whether the parent still lives.
 *
 * @return SPEARKA_NET_PARENT_POLL, 2 by default.
 * @exception ValueError when the variable is not a number: test sp_err().
 */

double network_watch_parent_alive_poll(void);

/**
 * @brief Writes one timestamped line on the standard error stream.
 *
 * @param message  What happened; it never holds what was sent.
 */

void network_watch_log(const char *message);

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

bool network_watch_check_inference(const char *base, double timeout, const char **why);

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
			     const char **why);

/**
 * @brief Runs every configured check.
 *
 * @param why  Receives "" when all pass, else the failures joined by "; ".
 *             May be NULL.
 * @return Whether every configured check passed.
 */

bool network_watch_run_checks(const char **why);

/**
 * @brief Tells whether the launcher, the parent process, has ended.
 *
 * @return True once the process has been handed over to init.
 */

bool network_watch_parent_dead(void);

/**
 * @brief Computes the wait after the nth consecutive failure.
 *
 * @param nth_failure  Rank of the failure, from 1.
 * @return The start doubled for each failure after the first, capped.
 */

double network_watch_backoff_after(int64_t nth_failure);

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

int network_watch_main(int argc, char **argv);

#endif
