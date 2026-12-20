/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the network watch: the backoff, its settings, and the checks that
 * are not configured. The expected values are the reference output for the
 * same settings.
 */

#include <client/spearka-network-watch/network_watch.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief The wait doubles from the start and stops at the cap.
 */

static void test_backoff(void)
{
	sp_env_unset("SPEARKA_NET_BACKOFF_START");
	sp_env_unset("SPEARKA_NET_BACKOFF_MAX");
	SP_EXPECT(network_watch_backoff_after(0) == 5.0);
	SP_EXPECT(network_watch_backoff_after(1) == 5.0);
	SP_EXPECT(network_watch_backoff_after(2) == 10.0);
	SP_EXPECT(network_watch_backoff_after(4) == 40.0);
	SP_EXPECT(network_watch_backoff_after(5) == 60.0);
	SP_EXPECT(network_watch_backoff_after(200) == 60.0);

	sp_env_set("SPEARKA_NET_BACKOFF_START", "1.5");
	sp_env_set("SPEARKA_NET_BACKOFF_MAX", "4");
	SP_EXPECT(network_watch_backoff_after(2) == 3.0);
	SP_EXPECT(network_watch_backoff_after(3) == 4.0);
	sp_env_unset("SPEARKA_NET_BACKOFF_START");
	sp_env_unset("SPEARKA_NET_BACKOFF_MAX");
}

/**
 * @brief Nothing configured passes; a closed port fails with the URL named.
 */

static void test_run_checks(void)
{
	const char *why = NULL;

	sp_env_unset("SPEARKA_NET_CHECK_INFERENCE");
	sp_env_unset("SPEARKA_NET_CHECK_MCP");
	SP_EXPECT(network_watch_run_checks(&why));
	SP_EXPECT_STR(why, "");

	sp_env_set("SPEARKA_NET_CHECK_INFERENCE", "http://127.0.0.1:1/v1/");
	SP_EXPECT(!network_watch_run_checks(&why));
	SP_EXPECT(sp_startswith(why, "inference http://127.0.0.1:1/v1/models: "));
	sp_env_unset("SPEARKA_NET_CHECK_INFERENCE");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_backoff);
	SP_RUN(test_run_checks);

	return sp_test_report();
}
