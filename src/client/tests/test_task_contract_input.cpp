/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the parser of an operator's one-shot task contract. */

#include <client/cli/task_contract_input.h>
#include <client/evidence/task_contract.h>
#include <common/sp_test.h>
#include <client/task/task_contract_runner.h>

#define CHECK_B "{\"id\": \"b\", \"required\": true, \"scope\": \"s\", \"command\": \"c\"}"

/**
 * @brief Checks that a contract is refused with a given error.
 *
 * @param text     The contract text.
 * @param type     Exception expected.
 * @param message  Its message.
 */

static void expect_refused(const char *text, const struct sp_exc_type *type, const char *message)
{
	SP_EXPECT(task_contract_input_parse_contract(text) == NULL);
	SP_EXPECT(sp_err_type() == type);
	SP_EXPECT_STR(sp_err_msg(), message);
	sp_err_clear();
}

/**
 * @brief A well-formed contract gives its checks in the order written.
 */

static void test_accepted(void)
{
	TaskContractDeclaration *declaration = task_contract_input_parse_contract(
		"{\"id\": \"c1\", \"checks\": ["
		"{\"id\": \"build\", \"required\": true, \"scope\": \"src/\", \"command\": \"make\"}, "
		"{\"id\": \"lint\", \"required\": false, \"scope\": \"all\", "
		"\"command\": \"make lint\"}]}");
	DeclaredCheck *check;

	SP_EXPECT(declaration != NULL);

	if (!declaration)
		return;

	SP_EXPECT_STR(declaration->contract_id, "c1");
	SP_EXPECT_INT(declaration->checks->len, 2);
	check = SP_VEC_AT(DeclaredCheck, declaration->checks, 0);
	SP_EXPECT_STR(check->spec->check_id, "build");
	SP_EXPECT(check->spec->required);
	SP_EXPECT_STR(check->spec->scope, "src/");
	SP_EXPECT_STR(check->command, "make");
	check = SP_VEC_AT(DeclaredCheck, declaration->checks, 1);
	SP_EXPECT_STR(check->spec->check_id, "lint");
	SP_EXPECT(!check->spec->required);
	SP_EXPECT_STR(check->command, "make lint");
}

/**
 * @brief Lengths are limits in characters: 128 two-byte letters make a valid id.
 */

static void test_limits_count_characters(void)
{
	char *text = sp_cat("{\"id\": \"", sp_repeat("\xC3\xA9", 128), "\", \"checks\": [" CHECK_B "]}",
			    NULL);
	TaskContractDeclaration *declaration = task_contract_input_parse_contract(text);

	SP_EXPECT(declaration != NULL);
	SP_EXPECT(!sp_err());
	expect_refused(sp_cat("{\"id\": \"", sp_repeat("i", 129), "\", \"checks\": []}", NULL),
		       &ValueError, "invalid contract id");
	expect_refused(sp_repeat("x", 32769), &ValueError, "contract exceeds 32768 characters");
}

/**
 * @brief The shape of the contract itself: its two fields, each given once.
 */

static void test_contract_shape(void)
{
	expect_refused("{\"id\": \"a\", \"id\": \"b\", \"checks\": []}", &ValueError,
		       "duplicate contract field: id");
	expect_refused("{\"id\": \"a\"}", &ValueError, "contract must contain id and checks");
	expect_refused("[1]", &ValueError, "contract must contain id and checks");
	expect_refused("{\"id\": \"a\", \"checks\": [], \"extra\": 1}", &ValueError,
		       "contract must contain id and checks");
	expect_refused("{\"id\": \" \", \"checks\": []}", &ValueError, "invalid contract id");
	expect_refused("{\"id\": 3, \"checks\": []}", &ValueError, "invalid contract id");
	expect_refused("{\"id\": \"a\", \"checks\": []}", &ValueError, "declare 1 to 16 checks");
	expect_refused("{\"id\": \"a\", \"checks\": {}}", &ValueError, "declare 1 to 16 checks");
	expect_refused("{\"id\": \"a\", \"checks\": [", &JSONDecodeError,
		       "Expecting value: line 1 column 24 (char 23)");
}

/**
 * @brief Seventeen checks are one too many.
 */

static void test_too_many_checks(void)
{
	Strv *checks = Strv::create();
	int i;

	for (i = 0; i < 17; i++)
		checks->push(CHECK_B);

	expect_refused(sp_cat("{\"id\": \"a\", \"checks\": [", sp_join(", ", checks), "]}", NULL),
		       &ValueError, "declare 1 to 16 checks");
}

/**
 * @brief The shape of one check, and what the declaration itself refuses.
 */

static void test_check_shape(void)
{
	expect_refused("{\"id\": \"a\", \"checks\": [{\"id\": \"b\"}]}", &ValueError,
		       "each check must contain id, required, scope, command");
	expect_refused("{\"id\": \"a\", \"checks\": [{\"id\": \"b\", \"required\": 1, "
		       "\"scope\": \"s\", \"command\": \"c\"}]}",
		       &ValueError, "required must be boolean");
	expect_refused("{\"id\": \"a\", \"checks\": [{\"id\": \"\", \"required\": true, "
		       "\"scope\": \"s\", \"command\": \"c\"}]}",
		       &ValueError, "invalid check id");
	expect_refused("{\"id\": \"a\", \"checks\": [{\"id\": \"b\", \"required\": true, "
		       "\"scope\": null, \"command\": \"c\"}]}",
		       &ValueError, "invalid scope");
	expect_refused("{\"id\": \"a\", \"checks\": [{\"id\": \"b\", \"required\": true, "
		       "\"scope\": \"s\", \"command\": \"  \"}]}",
		       &ValueError, "invalid command");
	expect_refused("{\"id\": \"a\", \"checks\": [{\"id\": \"b\", \"required\": true, "
		       "\"scope\": \"s\", \"command\": \"c\", \"command\": \"d\"}]}",
		       &ValueError, "duplicate contract field: command");
	expect_refused("{\"id\": \"a\", \"checks\": [{\"id\": \"b\", \"required\": false, "
		       "\"scope\": \"s\", \"command\": \"c\"}]}",
		       &ValueError, "a declaration must include at least one required check");
	expect_refused("{\"id\": \"a\", \"checks\": [" CHECK_B ", " CHECK_B "]}", &ValueError,
		       "duplicate check id: 'b'");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_accepted);
	SP_RUN(test_limits_count_characters);
	SP_RUN(test_contract_shape);
	SP_RUN(test_too_many_checks);
	SP_RUN(test_check_shape);

	return sp_test_report();
}
