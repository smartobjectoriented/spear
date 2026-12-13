/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the deterministic predicates on a small C file and a small script.
 * The expected decisions are the reference implementation's output on the
 * same inputs.
 */

#include <client/normative/normative_constraints.h>
#include <client/normative/normative_predicates.h>
#include <common/sp_test.h>

/**
 * @brief Builds the final files every check reads.
 *
 * @return Map from a path to its content.
 */

static struct sp_map *files(void)
{
	struct sp_map *files = sp_map_new();

	sp_map_set(files, "a.c",
		   (void*)("/* ack_mask = 7 */\nint ack_bits[3] = {1, 2, 3};\nstatic int ack_mask = 0x1F;\n"
		   "void f(void) {\n  if (x) { retry_limit = 4; }\n  mode_value = flag ? 2 : 5;\n"
		   "  use(&ptr_val);\n}\nint ptr_val = 2;\n"));
	sp_map_set(files, "b.py",
		   (void*)("# comment ack_mask\nTIMEOUT_SECONDS = 30\nNAMES = [\"a\", \"b\", \"c\", \"d\"]\n"
		   "def g():\n    if y:\n        z = 1\n    retry_count = 3\n"
		   "    label_text = 'x' if verbose else 'y'\n"));

	return files;
}

/**
 * @brief Decides one requirement and writes the decision on one line.
 *
 * @param requirement  The provision's words.
 * @param condition    The clause it is stated under, "" for none.
 * @return "None", or the predicate, expected, observed, holds and each fact
 *         joined by "|".
 */

static const char *decide(const char *requirement, const char *condition)
{
	struct constraint *constraint = SP_NEW(struct constraint);
	struct predicate_result *result;
	struct sp_strv *parts;

	constraint->provision = "Rule 1.2-3";
	constraint->modality = "SHALL";
	constraint->requirement = requirement;
	constraint->condition = condition;
	constraint->resolved = true;
	result = normative_predicates_evaluate(constraint, files());

	if (!result)
		return "None";

	parts = sp_strv_of(result->predicate, result->expected, result->observed,
			   result->holds ? "True" : "False", NULL);

	for (size_t i = 0; i < result->facts->len; i++) {
		const struct source_fact *fact = static_cast<const struct source_fact*>(result->facts->items[i]);

		sp_strv_push(parts, sp_fmt("%s:%s:%s:%s:%s:%s", fact->path, spv_to_str(fact->line),
					   fact->excerpt, fact->digest, fact->symbol,
					   fact->observed));
	}

	return sp_join("|", parts);
}

/**
 * @brief Counts, values, conditional values and the undecidable cases.
 */

static void test_evaluate(void)
{
	SP_EXPECT_STR(decide("Rule 1.2-3: The ackbits array shall contain exactly three entries.", ""),
		      "EXACT_COUNT|3|3|True|a.c:2:int ack_bits[3] = {1, 2, 3};:16b70b94947a02fe:"
		      "ack_bits:3");
	SP_EXPECT_STR(decide("Rule 1.2-3: The ackbits array shall contain exactly two entries.", ""),
		      "EXACT_COUNT|2|3|False|a.c:2:int ack_bits[3] = {1, 2, 3};:16b70b94947a02fe:"
		      "ack_bits:3");
	SP_EXPECT_STR(decide("Rule 1.2-3: The ack mask shall be 0x1F.", ""),
		      "VALUE_EQUALS|31|31|True|a.c:3:static int ack_mask = 0x1F;:983d33c946e99a4c:"
		      "ack_mask:31");
	SP_EXPECT_STR(decide("The timeout seconds shall be 31.", ""),
		      "VALUE_EQUALS|31|30|False|b.py:2:TIMEOUT_SECONDS = 30:0298137972dd7d36:"
		      "TIMEOUT_SECONDS:30");
	SP_EXPECT_STR(decide("The names list shall contain exactly 4 items.", ""),
		      "EXACT_COUNT|4|4|True|b.py:3:NAMES = [\"a\", \"b\", \"c\", \"d\"]:"
		      "0319ba726415b232:NAMES:4");
	SP_EXPECT_STR(decide("The retry limit shall be 4.", ""), "None");
	SP_EXPECT_STR(decide("The retry count shall be 3.", ""),
		      "VALUE_EQUALS|3|3|True|b.py:7:retry_count = 3:0895a53509a291cd:retry_count:3");
	SP_EXPECT_STR(decide("The modevalue shall be 2 when flag is set.", "when flag is set"),
		      "CONDITIONAL_VALUE|2|2|True|a.c:6:mode_value = flag ? 2 : 5;:1fc9bd128fc2a924:"
		      "mode_value:2");
	SP_EXPECT_STR(decide("The modevalue shall be 2 when other is set.", "when other is set"),
		      "None");
	SP_EXPECT_STR(decide("The label text shall be 'x' when verbose is set.",
			     "when verbose is set"),
		      "CONDITIONAL_VALUE|x|x|True|b.py:8:label_text = 'x' if verbose else 'y':"
		      "8ecdf8951e09044e:label_text:x");
	SP_EXPECT_STR(decide("The ptrval shall be 2.", ""), "None");
	SP_EXPECT_STR(decide("The ack mask or bits shall be 3.", ""), "None");
	SP_EXPECT(!sp_err());
}

/**
 * @brief Runs every check of this file.
 *
 * @return 0 when they all pass, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_evaluate);

	return sp_test_report();
}
