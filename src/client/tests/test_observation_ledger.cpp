/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks of the observation ledger's reading of commands and of its redirect. */

#include <common/sp_test.h>

#include <common/sp_fs.h>

#include <client/harness/observation_ledger.h>

static const char *dir;

/**
 * @brief Resolves a path against the test directory.
 *
 * @param ctx   Unused.
 * @param path  The path.
 * @return The joined path.
 */

static const char *resolve(void *ctx, const char *path)
{
	return sp_path_join(dir, path, NULL);
}

/**
 * @brief The first and last line, or the pattern and flags, of each key.
 *
 * @param keys  Keys, or NULL.
 * @return A compact description; "None" for NULL.
 */

static char *shape(const sp_val *keys)
{
	Strv *out = Strv::create();
	sp_val *key;

	if (!keys)
		return (char*)"None";

	SPV_LIST_FOREACH(keys, key) {
		if (sp_streq(spv_as_str(spv_at(key, 0)), "lines"))
			out->push(sp_fmt("lines %s-%s", spv_to_str(spv_at(key, 3)),
						 spv_to_str(spv_at(key, 4))));
		else
			out->push(sp_fmt("search %s %s", spv_to_str(spv_at(key, 1)),
						 spv_to_str(spv_at(key, 3))));
	}

	return sp_join(",", out);
}

/**
 * @brief Commands as the reference read them.
 */

static void test_terminal(void)
{
	static const char *const cases[][2] = {
		{ "cat f.txt", "lines 1-3" },
		{ "cat -n f.txt g.txt", "lines 1-3,lines 1-2" },
		{ "sed -n 2,3p f.txt", "lines 2-3" },
		{ "sed -n 2,$p g.txt", "None" },
		{ "head -1 f.txt", "lines 1-1" },
		{ "head -n 5 g.txt", "lines 1-2" },
		{ "grep -iv foo f.txt", "search foo iv" },
		{ "grep --x a f.txt", "None" },
		{ "cat f.txt | wc", "None" },
		{ "nl missing", "None" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++)
		SP_EXPECT_STR(shape(observation_ledger_observations(
				      "terminal", spv_dict_of("command", spv_str(cases[i][0]), NULL),
				      dir, resolve, NULL, 7)),
			      cases[i][1]);
}

/**
 * @brief A read, and the redirect after three stale calls in a row.
 */

static void test_ledger(void)
{
	sp_val *keys = observation_ledger_observations(
		"read_file", spv_dict_of("path", spv_str("f.txt"), "offset", spv_int(2), "limit",
					 spv_str("1"), NULL),
		dir, resolve, NULL, 0);
	Ledger *ledger = Ledger::create(1);
	int i;

	SP_EXPECT_STR(shape(keys), "lines 2-2");

	for (i = 0; i < 3; i++)
		ledger->observed(keys, "read_file");

	SP_EXPECT_STR(ledger->redirect(), "");
	ledger->observed(keys, "terminal");
	SP_EXPECT(sp_startswith(ledger->redirect(),
				"Recent successful observations repeat unchanged ground: lines 2-2 of "));
	ledger->observed(keys, "read_file");
	ledger->observed(keys, "read_file");
	ledger->observed(keys, "read_file");
	SP_EXPECT_STR(ledger->redirect(), "");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	dir = sp_fs_mkdtemp("ledger-", NULL, NULL);
	sp_fs_write_text(sp_path_join(dir, "f.txt", NULL), "l1\nl2\nl3\n");
	sp_fs_write_text(sp_path_join(dir, "g.txt", NULL), "x\ny");
	SP_RUN(test_terminal);
	SP_RUN(test_ledger);
	sp_fs_rmtree(dir, true);

	return sp_test_report();
}
