/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of /knowledge on a scratch knowledge store: option parsing, an
 * unknown option, an unknown kind, a record added then listed, shown,
 * revoked, and the usage.
 */

#include <client/cli/knowledge_commands.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief Runs one /knowledge command and fails the check on an error.
 *
 * @param line  What follows "/knowledge".
 * @return The answer; "!! <error>" when the command failed.
 */

static const char *run(const char *line)
{
	char *out = knowledge_commands_knowledge_command(line, NULL, NULL);

	if (!out) {
		out = sp_fmt("!! %s", sp_err_format());
		sp_err_clear();
	}

	return out;
}

/**
 * @brief Refusals answered as text, and a record's life.
 */

static void test_commands(void)
{
	const char *out, *id;

	SP_EXPECT(sp_startswith(run("add --colour red the build uses make"),
				"unknown option --colour\nusage: /knowledge"));

	/* An unknown kind is a refused record, not a failure of the command. */

	SP_EXPECT_STR(run("add --kind gossip the build uses make"),
		      "not recorded: 'gossip' is not a valid Kind");

	SP_EXPECT(sp_endswith(run("list"), ": no records"));

	out = run("add --kind build --tags a,b --subject \"the build\" it uses GNU make");
	SP_EXPECT(sp_contains(out, " recorded for "));
	SP_EXPECT(sp_endswith(out, "[ACTIVE, USER_CONFIRMED]"));
	id = sp_split(out, " ")->items[0];

	out = run("list");
	SP_EXPECT(sp_contains(out, id));
	SP_EXPECT(sp_contains(out, "[ACTIVE, USER_CONFIRMED]"));

	SP_EXPECT(sp_contains(run(sp_fmt("show %s", id)), "it uses GNU make"));
	SP_EXPECT_STR(run("show nosuch"), "nosuch: no such record in this workspace");
	SP_EXPECT_STR(run(sp_fmt("revoke %s wrong", id)),
		      sp_fmt("%s revoked (kept in the history; /knowledge purge deletes)", id));
	SP_EXPECT(sp_contains(run("list --revoked"), id));
	SP_EXPECT_STR(run("frobnicate"), KNOWLEDGE_COMMANDS_KNOWLEDGE_USAGE);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	const char *dir;

	sp_init();
	dir = sp_fs_mkdtemp(NULL, NULL, NULL);
	sp_env_set("SPEARKA_STATE_DIR", dir);
	sp_env_set("SPEARKA_KNOWLEDGE_DB", sp_path_join(dir, "knowledge.sqlite3", NULL));
	SP_RUN(test_commands);
	sp_fs_rmtree(dir, true);

	return sp_test_report();
}
