/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the conformance guard: clause extraction, findings and the replacement record. */

#include <client/evidence/conformance_guard.h>
#include <common/sp_re.h>
#include <common/sp_test.h>

/**
 * @brief The binding used throughout.
 *
 * @return A binding dict.
 */

static sp_val *binding(void)
{
	return spv_dict_of("standard_id", spv_str("EXAMPLE-STD-1.0"), "revision", spv_str("2024"),
			   NULL);
}

/**
 * @brief A ledger that read §8.4.1.1 and §8.2.
 *
 * @return The ledger.
 */

static struct clause_ledger *read_ledger(void)
{
	struct clause_ledger *ledger = clause_ledger_new();

	sp_set_add(ledger->sections, "8.4.1.1");
	sp_set_add(ledger->sections, "8.2");

	return ledger;
}

/**
 * @brief Sections are kept without their rule suffix, and a marker is required.
 */

static void test_clauses_in(void)
{
	struct sp_strv *found = sp_set_sorted(conformance_guard_clauses_in(
		"Rule 8.4.1.1-2 and §8.4 and Table 8.4.1-1, version 1.2, section 3.1"));

	SP_EXPECT_STR(sp_join(",", found), "3.1,8.4,8.4.1,8.4.1.1");
	SP_EXPECT_INT(sp_set_len(conformance_guard_clauses_in(NULL)), 0);
}

/**
 * @brief The standard named whole is the object; after a clause it is attributive.
 */

static void test_bare_standard(void)
{
	struct sp_re *named = conformance_guard_bare_standard(binding());

	SP_EXPECT(conformance_guard_names_standard_as_object(
		"The code conforms to EXAMPLE-STD-1.0, see Rule 8.4.1.1-2.", named));
	SP_EXPECT(!conformance_guard_names_standard_as_object(
		"Rule 8.4.1.1-2 of EXAMPLE-STD-1.0 is satisfied.", named));
	SP_EXPECT(!conformance_guard_names_standard_as_object(
		"The code conforms to EXAMPLE-STD-1.0.", conformance_guard_bare_standard(NULL)));
	SP_EXPECT_STR(conformance_guard_standard_names(NULL), "");
	SP_EXPECT(sp_startswith(conformance_guard_standard_names(binding()),
				"example[\\s\\-/.]*std[\\s\\-/.]*1[\\s\\-/.]*0|"));
	SP_EXPECT(sp_endswith(conformance_guard_standard_names(binding()), "|2024"));
}

/**
 * @brief A section covers itself and what lies below it, never its children.
 */

static void test_covers(void)
{
	struct clause_ledger *ledger = read_ledger();

	SP_EXPECT(clause_ledger_covers(ledger, "8.4.1"));
	SP_EXPECT(clause_ledger_covers(ledger, "8.4.1.1"));
	SP_EXPECT(!clause_ledger_covers(ledger, "8.4.1.1.2"));
	SP_EXPECT(clause_ledger_covers(ledger, "8"));
	SP_EXPECT(clause_ledger_knows_anything(ledger));
}

/**
 * @brief Unscoped and unread verdicts are found, replaced once, then cut.
 */

static void test_guard(void)
{
	const char *answer = "The implementation is correct and compliant with EXAMPLE-STD-1.0. "
			     "Rule 8.4.1.1-2 is satisfied: the encoder sets one bit. Rule 9.1-1 is "
			     "satisfied. It is not compliant overall. Everything handles correctly.";
	struct conformance_guard_guard_result *result;
	sp_val *found = conformance_guard_findings(answer, read_ledger(), binding());
	struct sp_strv *replaced;

	SP_EXPECT_INT(spv_len(found), 3);
	SP_EXPECT_STR(spv_get_str(spv_at(found, 0), "kind"), "UNSCOPED_VERDICT");
	SP_EXPECT_STR(spv_get_str(spv_at(found, 1), "kind"), "UNREAD_CLAUSE");
	SP_EXPECT_STR(sp_json_dumps(spv_get(spv_at(found, 1), "clauses")), "[\"9.1\"]");
	SP_EXPECT_STR(spv_get_str(spv_at(found, 2), "sentence"), "Everything handles correctly.");

	result = conformance_guard_guard(answer, read_ledger(), "EXAMPLE-STD-1.0", "2024",
					 binding());
	SP_EXPECT(result->fired);
	SP_EXPECT_INT(result->replaced->len, 3);
	SP_EXPECT_STR(result->answer,
		      "No compliance verdict is issued. Clauses read this turn: §8.2, §8.4.1.1. "
		      "Conformance with EXAMPLE-STD-1.0 2024 as a whole was not established by "
		      "them. Rule 8.4.1.1-2 is satisfied: the encoder sets one bit.  It is not "
		      "compliant overall.");

	SP_EXPECT_STR(conformance_guard_sanitize("Fully compliant.\n\n\n\nok", clause_ledger_new(),
						 NULL, NULL, NULL, &replaced),
		      "No compliance verdict is issued: no clause of the bound standard was read "
		      "this turn.\n\nok");
	SP_EXPECT_STR(replaced->items[0], "Fully compliant.");

	result = conformance_guard_guard("Rule 8.2-1 is satisfied.", read_ledger(), NULL, NULL,
					 NULL);
	SP_EXPECT(!result->fired);
	SP_EXPECT_STR(result->answer, "Rule 8.2-1 is satisfied.");
}

/**
 * @brief Sections come from the payload's metadata, at any depth, and from the text.
 */

static void test_observe(void)
{
	struct clause_ledger *ledger = clause_ledger_new();
	sp_val *payload = sp_json_loads("{\"results\": [{\"section\": \" 7.2 \", \"text\": "
					"\"see Rule 7.3.1-1\", \"heading_path\": [\"§5.5\", "
					"\"x\"]}], \"section\": \"bad\"}");

	SP_EXPECT(clause_ledger_observe(ledger, payload, "Section 6.1") == ledger);
	SP_EXPECT_STR(sp_join(",", sp_set_sorted(ledger->sections)), "5.5,6.1,7.2,7.3.1");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_clauses_in);
	SP_RUN(test_bare_standard);
	SP_RUN(test_covers);
	SP_RUN(test_guard);
	SP_RUN(test_observe);

	return sp_test_report();
}
