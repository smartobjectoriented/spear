/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of normative/normative_force: roles as ceilings on the modals a
 * provision imposes.
 */

#include <common/sp_test.h>
#include <client/normative/normative_force.h>

/**
 * @brief Printed labels map onto roles whatever their spelling.
 */

static void test_role_of(void)
{
	SP_EXPECT_STR(normative_force_role_of("Table-Row"), "UNLABELLED");
	SP_EXPECT_STR(normative_force_role_of("observation"), "OBSERVATION");
	SP_EXPECT_STR(normative_force_role_of(NULL), "UNLABELLED");
}

/**
 * @brief Assessments and their explanations, against the reference output.
 */

static void test_assess(void)
{
	static const struct {
		const char *text, *kind;
		int64_t effective;
		const char *explanation;
	} cases[] = {
		{ "The Controllee must generate multiple Acknowledge packets.", "Observation", 0,
		  "role OBSERVATION may establish at most informative; words: must; supports "
		  "informative; reported rather than imposed: must (role OBSERVATION cannot "
		  "establish requirement)" },
		{ "Rule 5.2-1 requires that X. The field shall be 3.", "Rule", 3,
		  "role RULE may establish at most requirement; words: requires, shall; supports "
		  "requirement; reported rather than imposed: requires (another provision is the "
		  "subject of this statement)" },
		{ "The value should be \"must be zero\" here; it may be omitted.", "Rule", 2,
		  "role RULE may establish at most requirement; words: may, must, should; supports "
		  "recommendation; reported rather than imposed: must (inside a quotation)" },
		{ "If the LSH Code indicates that leap seconds are not applicable, the field shall "
		  "be zero.", "Rule", 3,
		  "role RULE may establish at most requirement; words: shall; supports requirement" },
		{ "The document states that devices must reset.", "Recommendation", 0,
		  "role RECOMMENDATION may establish at most recommendation; words: must; supports "
		  "informative; reported rather than imposed: must (attributed to another text)" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		struct force_assessment *a =
			normative_force_assess(cases[i].text, NULL, cases[i].kind, NULL);

		SP_EXPECT_INT(force_assessment_effective(a), cases[i].effective);
		SP_EXPECT_STR(force_assessment_explanation(a), cases[i].explanation);
	}
}

/**
 * @brief A stored profile becomes a taxonomy; a boolean force is refused.
 */

static void test_taxonomy(void)
{
	sp_val *data = sp_json_loads("{\"name\": \"x\", \"ceilings\": {\"Observation\": "
				     "\"requirement\", \"rule\": 1}, \"default_ceiling\": 2}");
	struct role_taxonomy *t = role_taxonomy_from_mapping(data);

	SP_EXPECT_STR(t->name, "x");
	SP_EXPECT_INT(role_taxonomy_ceiling(t, "OBSERVATION"), 3);
	SP_EXPECT_INT(role_taxonomy_ceiling(t, "RULE"), 1);
	SP_EXPECT_INT(role_taxonomy_ceiling(t, "DEFINITION"), 2);
	SP_EXPECT(!role_taxonomy_from_mapping(sp_json_loads("{\"default_ceiling\": true}")));
	SP_EXPECT(sp_err_is(&ValueError));
	sp_err_clear();
	normative_force_register_taxonomy("STD@2", t);
	SP_EXPECT(normative_force_taxonomy_for("STD", "2") == t);
	SP_EXPECT(normative_force_taxonomy_for("STD", "3") == normative_force_conventional());
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_role_of);
	SP_RUN(test_assess);
	SP_RUN(test_taxonomy);

	return sp_test_report();
}
