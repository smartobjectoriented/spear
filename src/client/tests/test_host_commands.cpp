/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the host commands and of the control plane's refusal wording. */

#include <client/harness/control_plane.h>
#include <client/harness/host_commands.h>
#include <common/sp_test.h>

/**
 * @brief A name counts only where a shell would run it, and the first one wins.
 */

static void test_recognised(void)
{
	SP_EXPECT_STR(host_commands_recognised("ls; spearka-status && spearka-knowledge x"),
		      "spearka-status");
	SP_EXPECT(host_commands_recognised("grep spearka-status f") == NULL);
	SP_EXPECT(host_commands_recognised("./spearka-status") == NULL);
}

/**
 * @brief Words are split without expansion, and anything but one plain command is refused.
 */

static void test_words(void)
{
	const char *problem;
	Strv *words;

	words = host_commands_words("spearka-capability invoke a/b '{\"x\": 1}'", "spearka-capability",
				    &problem);
	SP_EXPECT_STR(problem, "");
	SP_EXPECT_INT(words->len, 4);
	SP_EXPECT_STR(words->items[3], "{\"x\": 1}");

	words = host_commands_words("spearka-capability list | cat", "spearka-capability", &problem);
	SP_EXPECT_STR(problem, "spearka-capability must be run on its own -- not in a pipeline, a "
			       "list, a redirection or a substitution.");
	SP_EXPECT_INT(words->len, 0);

	host_commands_words("spearka-capability 'open", "spearka-capability", &problem);
	SP_EXPECT_STR(problem, "spearka-capability: No closing quotation.");
}

/**
 * @brief Refusals are classed and rewritten in the core's vocabulary.
 */

static void test_refusal_wording(void)
{
	SP_EXPECT_STR(control_plane_policy_class("x is not allowlisted"), "not_allowlisted");
	SP_EXPECT_STR(control_plane_policy_class("foo"), "");
	SP_EXPECT_STR(control_plane_core_vocabulary("'rm' is not allowlisted, so the pipeline that "
						    "contains it cannot run."),
		      "'rm' is not allowlisted, so the pipeline that contains it cannot run: "
		      "delete a file with delete_file; nothing renames one (write the new path "
		      "with write_file, then delete_file the old one).");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_recognised);
	SP_RUN(test_words);
	SP_RUN(test_refusal_wording);

	return sp_test_report();
}
