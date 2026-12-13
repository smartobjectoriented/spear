/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of conformance mode: turn detection, the code ledger and the assessment record. */

#include <client/evidence/conformance_mode.h>
#include <common/sp_test.h>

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
 * @brief A conformance turn asks, and asks about code.
 */

static void test_is_conformance_turn(void)
{
	SP_EXPECT(conformance_mode_is_conformance_turn(
		"validate the ACK implementation against EXAMPLE-STD-1.0"));
	SP_EXPECT(!conformance_mode_is_conformance_turn("validate the config"));
	SP_EXPECT(conformance_mode_is_conformance_turn("Vérifier la conformité du code"));
	SP_EXPECT(!conformance_mode_is_conformance_turn(NULL));
}

/**
 * @brief Only reading stages and path arguments of code tools credit a file.
 *
 * @return The ledger built, for the record test.
 */

static struct code_read_ledger *observed(void)
{
	struct code_read_ledger *code = code_read_ledger_new();

	code_read_ledger_observe(code, "bash",
				 spv_dict_of("command",
					     spv_str("find . -name \"*.c\" | head; sed -n 1,5p "
						     "src/a.c | grep x /abs/b.h"),
					     NULL),
				 "");
	code_read_ledger_observe(code, "read_file",
				 spv_dict_of("path", spv_str("CMakeFiles/3.28.3/CompilerIdC/x.c"),
					     NULL),
				 "");
	code_read_ledger_observe(code, "ls", spv_dict_of("path", spv_str("z.c"), NULL), "");
	code_read_ledger_observe(code, "search_corpus", spv_dict_of("q", spv_str("ack"), NULL),
				 "");

	return code;
}

/**
 * @brief The files credited and the calls counted.
 */

static void test_ledger(void)
{
	struct code_read_ledger *code = observed();

	SP_EXPECT_STR(sp_join(",", sp_set_sorted(code->files)),
		      "/abs/b.h,CMakeFiles/3.28.3/CompilerIdC/x.c,src/a.c");
	SP_EXPECT_STR(sp_json_dumps(code->tools),
		      "{\"bash\": 1, \"read_file\": 1, \"search_corpus\": 1}");
	SP_EXPECT(!code_read_ledger_read_anything(code_read_ledger_new()));
}

/**
 * @brief The record lists both differences; a turn that read no code says so first.
 */

static void test_render(void)
{
	struct code_read_ledger *calls_only = code_read_ledger_new();
	const char *head = "ASSESSMENT RECORD (written by the harness from the turn's own tool "
			   "log; the model neither sees nor writes it)\n";

	SP_EXPECT_STR(conformance_mode_render("Rule 8.4.1.1-2 is handled in src/a.c. See §9.9.  \n",
					      read_ledger(), observed(), "EXAMPLE-STD-1.0", NULL),
		      sp_cat("Rule 8.4.1.1-2 is handled in src/a.c. See §9.9.\n\n---\n", head,
			     "Standard: EXAMPLE-STD-1.0\n"
			     "Clauses read this turn: §8.2, §8.4.1.1 (2)\n"
			     "Clauses cited in the answer: §8.4.1.1, §9.9 (2)\n"
			     "  cited but never read: §9.9 — nothing in this turn backs those "
			     "citations\n"
			     "  read but not assessed: §8.2\n"
			     "Source files read: /abs/b.h, CMakeFiles/3.28.3/CompilerIdC/x.c, "
			     "src/a.c (3)\n"
			     "Verdict scope: at most the clauses read, on the files read; nothing "
			     "about the implementation as a whole",
			     NULL));
	SP_EXPECT_STR(conformance_mode_render("", read_ledger(), code_read_ledger_new(), NULL, NULL),
		      sp_cat("No source file was read this turn: nothing in this answer assesses "
			     "the implementation.\n\n---\n",
			     head,
			     "Standard: the bound standard\n"
			     "Clauses read this turn: §8.2, §8.4.1.1 (2)\n"
			     "Clauses cited in the answer: none (0)\n"
			     "  read but not assessed: §8.2, §8.4.1.1\n"
			     "Source files read: none\n"
			     "Verdict: none can be issued — no source file was read, so nothing "
			     "above assesses the implementation",
			     NULL));

	code_read_ledger_observe(calls_only, "bash", spv_dict_of("command", spv_str("ls"), NULL),
				 "");
	SP_EXPECT(sp_endswith(conformance_mode_record("x", clause_ledger_new(), calls_only, "", ""),
			      "Clauses read this turn: none (0)\n"
			      "Clauses cited in the answer: none (0)\n"
			      "Source files read: none identified (1 code-reading calls named no "
			      "source file)\n"
			      "Verdict: none can be issued — no clause of the standard was read"));
}

/**
 * @brief A rule never covers its sibling; a section covers its rules.
 */

static void test_unaddressed(void)
{
	struct sp_strv *carried =
		sp_strv_of("8.4.1.1-2", "8.4.1.1-3", "8.2", "9.1", "7.3.1", NULL);
	struct sp_strv *left = conformance_mode_unaddressed_clauses(
		"Rule 8.4.1.1-2 is done in enc.c line 4. §8 is fine. Rule 7.3.1-4 in a.h.", carried);

	SP_EXPECT_STR(sp_join(",", left), "8.4.1.1-3,8.2,9.1");
	SP_EXPECT_INT(conformance_mode_unaddressed_clauses("x", NULL)->len, 0);
	SP_EXPECT(sp_startswith(conformance_mode_clause_demand(left, carried),
				"This session established 5 clauses and your answer accounts for "
				"2 of them. Not addressed: §8.4.1.1-3, §8.2, §9.1.\n\nFor each "
				"one, "));
	SP_EXPECT(sp_endswith(conformance_mode_clause_demand(left, carried),
			      "Do not retrieve them again -- read the code and change it."));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_is_conformance_turn);
	SP_RUN(test_ledger);
	SP_RUN(test_render);
	SP_RUN(test_unaddressed);

	return sp_test_report();
}
