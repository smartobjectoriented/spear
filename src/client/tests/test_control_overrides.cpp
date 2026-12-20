/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the control-plane overrides a command or a write may not set. */

#include <client/harness/safeguards/control_overrides.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

#define REFUSAL                                                                          \
	"IB_FORCE_ATTACH is a control-plane override: it turns off the attach guard, and " \
	"only the operator may enable it. Nothing in this session can set it; if the guard " \
	"is wrong, say so and leave it to the operator"

/**
 * @brief Checks every spelling of setting a switch from a command.
 */

static void test_command(void)
{
	SP_EXPECT_STR(control_overrides_command_refusal("IB_FORCE_ATTACH=1 make"), REFUSAL);
	SP_EXPECT_STR(control_overrides_command_refusal("export IB_FORCE_ATTACH"), REFUSAL);
	SP_EXPECT_STR(control_overrides_command_refusal("declare -x IB_FORCE_ATTACH"), REFUSAL);
	SP_EXPECT_STR(control_overrides_command_refusal("printf -v IB_FORCE_ATTACH 1"), REFUSAL);
	SP_EXPECT_STR(control_overrides_command_refusal("export \"$name=1\""),
		      "'export' sets a variable whose name is built at run time, so what it sets "
		      "cannot be read here; name the variable literally");
	SP_EXPECT_STR(control_overrides_command_refusal("printf -v \"$n\" 1"),
		      "'printf -v' sets a variable whose name is built at run time, so what it "
		      "sets cannot be read here; name the variable literally");
	SP_EXPECT_STR(control_overrides_command_refusal("echo IB_FORCE_ATTACH"), "");
	SP_EXPECT_STR(control_overrides_command_refusal("FOO=1 make"), "");
	SP_EXPECT_STR(control_overrides_command_refusal(NULL), "");
}

/**
 * @brief Checks that only an assignment a write adds is refused.
 */

static void test_content(void)
{
	SP_EXPECT_STR(control_overrides_content_refusal(
			      "IB_FORCE_ATTACH ?\?= \"0\"\n",
			      "IB_FORCE_ATTACH ?\?= \"0\"\nIB_FORCE_ATTACH = \"1\"\n"),
		      REFUSAL);
	SP_EXPECT_STR(control_overrides_content_refusal("IB_FORCE_ATTACH ?\?= \"0\"\n",
							"  IB_FORCE_ATTACH ?\?= \"0\"\n"),
		      "");
}

/**
 * @brief Checks that a switch the operator granted is no longer judged.
 */

static void test_authorized(void)
{
	sp_env_set("SPEARKA_AUTHORIZED_OVERRIDES", " IB_FORCE_ATTACH , ");
	SP_EXPECT_INT(Set::len(control_overrides_authorized()), 1);
	SP_EXPECT_STR(control_overrides_command_refusal("IB_FORCE_ATTACH=1 make"), "");
	sp_env_unset("SPEARKA_AUTHORIZED_OVERRIDES");
	SP_EXPECT_STR(control_overrides_command_refusal("IB_FORCE_ATTACH=1 make"), REFUSAL);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	sp_env_unset("SPEARKA_AUTHORIZED_OVERRIDES");
	SP_RUN(test_command);
	SP_RUN(test_content);
	SP_RUN(test_authorized);

	return sp_test_report();
}
