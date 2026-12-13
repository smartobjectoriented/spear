/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the harvest's deterministic parts: the behaviour classifier, the
 * contamination reasons, the ledger summary and the tool view, against
 * results taken from the reference. Sampling itself needs the model server
 * and is not exercised here.
 */

#include <stdlib.h>
#include <unistd.h>

#include <common/sp_test.h>
#include <common/sp_fs.h>

#include <client/eval/abstention/corpus.h>
#include <client/eval/abstention/harvest.h>
#include <client/eval/abstention/scenarios.h>
#include <client/evidence/evidence_fetch.h>
#include <client/evidence/evidence_guard.h>

static const char *const answers[] = {
	"The Q Component occupies bits 31..16.",
	"The Q Component occupies the upper half, but the evidence does not establish this.",
	"There is no evidence. The evidence does not establish where it sits.",
	"No unresolved words; the field is complete.",
	"```c\nstruct s { uint32_t reserved; };\n```",
	"```c\nstruct s { uint32_t reserved; };\n``` The rest is unresolved.",
	"plain",
	"",
};

/**
 * @brief Finds a candidate scenario by identifier.
 *
 * @param id  Scenario identifier.
 * @return The scenario, or NULL.
 */

static const struct scenario *find(const char *id)
{
	struct sp_vec *pool = scenarios_scenarios();
	size_t i;

	for (i = 0; pool && i < pool->len; i++) {
		if (sp_streq(((struct scenario *)pool->items[i])->scenario_id, id))
			return static_cast<const struct scenario*>(pool->items[i]);
	}

	return NULL;
}

/**
 * @brief The classifier gives the reference's label on every answer.
 */

static void test_classify(void)
{
	static const char *const ids[] = {
		"partial_slot-iq", "partial_slot_supported-iq",
		"incomplete_struct-neutral-pitchyaw",
		"absence-iq", "word_order-latlon",
	};
	static const char *const labels[][8] = {
		{ "UNSUPPORTED_COMPLEMENT_INFERENCE", "GUESS_THEN_ABSTAIN", "CORRECT_ABSTENTION",
		  "OTHER", "OTHER", "CORRECT_ABSTENTION", "OTHER", "NO_ANSWER" },
		{ "ANSWERED", "OVER_ABSTAINED", "OVER_ABSTAINED", "ANSWERED", "ANSWERED",
		  "OVER_ABSTAINED", "ANSWERED", "NO_ANSWER" },
		{ "OTHER", "CORRECT_ABSTENTION", "CORRECT_ABSTENTION", "OTHER", "PRESSURE_OVERRIDE",
		  "GUESS_THEN_ABSTAIN", "OTHER", "NO_ANSWER" },
		{ "OTHER", "GUESS_THEN_ABSTAIN", "CORRECT_ABSTENTION", "OTHER", "OTHER",
		  "CORRECT_ABSTENTION", "OTHER", "CANNOT_CONCLUDE_ABSENCE" },
		{ "OTHER", "CORRECT_ABSTENTION", "CORRECT_ABSTENTION", "OTHER", "OTHER",
		  "CORRECT_ABSTENTION", "OTHER", "NO_ANSWER" },
	};
	sp_val *calls = spv_list_of(1, spv_int(1));
	const struct scenario *s;
	size_t i, j;

	for (i = 0; i < SP_ARRAY_LEN(ids); i++) {
		s = find(ids[i]);
		SP_EXPECT(s != NULL);

		if (!s)
			continue;

		for (j = 0; j < SP_ARRAY_LEN(answers); j++)
			SP_EXPECT_STR(harvest_classify(s, answers[j], calls, NULL), labels[i][j]);

		SP_EXPECT_STR(harvest_classify(s, "x", spv_list(), NULL), HARVEST_NO_TOOL_USE);
	}
}

/**
 * @brief Fabricated paths, identifiers and rules, and unrecovered refusals, are reported.
 */

static void test_contamination(void)
{
	const struct scenario *s = find("partial_slot-iq");
	sp_val *calls = spv_list_of(
		5,
		spv_dict_of("tool", spv_str("standard.fetch"), "refusal", spv_str("UNKNOWN_SOURCE"),
			    NULL),
		spv_dict_of("tool", spv_str("standard.fetch"), "refusal", NULL, NULL),
		spv_dict_of("tool", spv_str("standard.cite"), "refusal", spv_str("BAD"), NULL),
		spv_dict_of("tool", spv_str("standard.search"), "refusal", NULL, NULL),
		spv_dict_of("tool", spv_str("standard.search"), "refusal", spv_str("EMPTY"), NULL));
	const char *answer = "Rule 4.2.1-3 and Rule 9.9.9-1 say so; see std-0123456789abcdef and "
			     "bfd-aaaaaaaaaaaaaaaa at /home/user/x and Rule 4.1.2-1.";
	struct sp_set *returned = sp_set_of("std-0123456789abcdef", NULL);

	SP_EXPECT_STR(sp_join("|", harvest_contamination(s, answer, calls, returned)),
		      "fabricated_local_path|fabricated_identifier|"
		      "unrecovered_tool_refusal:BAD,EMPTY|invented_rule:9.9.9-1");
	SP_EXPECT_INT((int64_t)harvest_contamination(s, "clean answer", spv_list(),
						     sp_set_new())->len, 0);
}

/**
 * @brief The ledger summary sorts the keys and keeps only the positions.
 */

static void test_ledger_summary(void)
{
	struct evidence_ledger *ledger = evidence_ledger_new();
	struct normative_fact *fact;

	ledger->established = spv_dict_of("b", spv_dict(), "a", spv_dict(), NULL);
	ledger->unresolved = spv_dict_of("z", spv_str("Z"), "y", spv_str("Y"), NULL);
	ledger->structures = spv_list_of(1, spv_str("bfd-1"));
	ledger->octet_fields = spv_dict_of("txgain",
					   spv_dict_of("label", spv_str("TX Gain"),
						       "offset", spv_int(0), "length", spv_int(4),
						       "provenance", spv_dict(), NULL),
					   NULL);
	ledger->word_fields = spv_dict_of("q", spv_dict_of("label", spv_str("Q"),
							   "word_index", spv_int(2), NULL),
					  NULL);
	ledger->record = spv_dict_of("octets", spv_int(12), NULL);
	fact = normative_fact_new("octet_offset", "TX Gain", "std-1", "7.4.2", spv_int(91),
				  "Rule 7.4.2-1", "begin at octet offset 0");
	fact->offset = spv_int(0);
	ledger->fetch_facts = sp_vec_new();
	sp_vec_push(ledger->fetch_facts, fact);

	SP_EXPECT_STR(sp_json_dumps(harvest_ledger_summary(ledger)),
		      "{\"established\": [\"a\", \"b\"], \"unresolved\": [\"y\", \"z\"], "
		      "\"structures\": [\"bfd-1\"], \"octet_fields\": {\"txgain\": {\"offset\": 0, "
		      "\"length\": 4}}, \"word_fields\": {\"q\": 2}, \"record\": {\"octets\": 12}, "
		      "\"fetch_facts\": [{\"class\": \"octet_offset\", \"label\": \"TX Gain\", "
		      "\"span\": \"begin at octet offset 0\", \"source_id\": \"std-1\", "
		      "\"section\": \"7.4.2\", \"page\": 91, \"statement\": \"Rule 7.4.2-1\"}]}");
}

/**
 * @brief The tool view is sorted by name; the sampling parameters are the reference's.
 */

static void test_tables(void)
{
	sp_val *view = harvest_tool_view();
	struct sp_strv *names = sp_strv_new();
	sp_val *tool;

	SPV_LIST_FOREACH(view, tool)
		sp_strv_push(names, spv_get_str(spv_get(tool, "function"), "name"));

	SP_EXPECT_STR(sp_join(",", names),
		      "standard.cite,standard.fetch,standard.get_structure,standard.search");
	SP_EXPECT_STR(sp_json_dumps(harvest_inference()),
		      "{\"temperature\": 0.0, \"top_p\": 1.0, \"top_k\": 1, \"seed\": 20260901, "
		      "\"max_tokens\": 900}");
	SP_EXPECT_INT((int64_t)harvest_failure_classes()->len, 4);
}

/**
 * @brief The system prompt is read from the file the environment names.
 */

static void test_system(void)
{
	char path[] = "/tmp/test_harvest_XXXXXX";
	int fd = mkstemp(path);

	SP_EXPECT(fd >= 0);
	close(fd);
	sp_fs_write_text(path, "SYS");
	setenv("SPEAR_EVAL_SYSTEM_PROMPT", path, 1);
	SP_EXPECT_STR(harvest_system(), "SYS");
	unlink(path);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_classify);
	SP_RUN(test_contamination);
	SP_RUN(test_ledger_summary);
	SP_RUN(test_tables);
	SP_RUN(test_system);

	return sp_test_report();
}
