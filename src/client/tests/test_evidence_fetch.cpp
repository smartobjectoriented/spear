/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the facts read out of a fetched requirement, and of the progress signature. */

#include <client/evidence/evidence_fetch.h>
#include <client/evidence/evidence_guard.h>
#include <client/evidence/evidence_progress.h>
#include <common/sp_test.h>

/**
 * @brief A fetch payload with four numbered statements, one of them a recommendation.
 *
 * @return The payload.
 */

static sp_val *payload(void)
{
	return sp_json_loads(
		"{\"unit\": {\"source_id\": \"std-1\", \"section\": \"5.1\", \"page\": 3, \"text\": "
		"\"Rule 5.1-1: The Status Word shall be carried in word two. The Primary Value shall "
		"begin at octet offset 8. Requirement 5.1-2: The Header Block shall consist of four "
		"32-bit words. Recommendation 5.1-3: The X shall begin at octet offset 4. Rule "
		"5.1-4: The Frame shall be a 12-octet record carrying the Alpha Field and the Beta "
		"Field, each four octets, with 4 octets reserved. The Flags shall occupy bits "
		"15..8.\"}}");
}

/**
 * @brief Counts, facts in pattern order, and the signature of the same result.
 */

static void test_facts(void)
{
	struct sp_vec *facts = evidence_fetch_unit_facts(payload());
	struct sp_strv *shown = sp_strv_new();
	size_t i;

	SP_EXPECT_INT(spv_as_int(evidence_fetch_number(" Twelve "), -1), 12);
	SP_EXPECT_INT(spv_as_int(evidence_fetch_number("12"), -1), 12);
	SP_EXPECT(!evidence_fetch_number("thirty"));

	for (i = 0; i < facts->len; i++) {
		const struct normative_fact *fact = static_cast<const struct normative_fact*>(facts->items[i]);

		sp_strv_push(shown, sp_fmt("%s/%s/%s/%s", fact->fact_class, fact->label,
					   fact->statement, normative_fact_key(fact)));
	}

	SP_EXPECT_STR(sp_join("|", shown),
		      "FIELD_OFFSET/Primary Value/5.1-1/primaryvalue|"
		      "FIELD_WORD_INDEX/Status Word/5.1-1/statusword|"
		      "RECORD_WORD_COUNT/Header Block/5.1-2/headerblock|"
		      "FIELD_RANGE/Flags/5.1-4/flags|RECORD_LENGTH/Frame/5.1-4/frame|"
		      "MEMBERSHIP/Alpha Field/5.1-4/alphafield|FIELD_LENGTH/Alpha Field/5.1-4/alphafield|"
		      "MEMBERSHIP/Beta Field/5.1-4/betafield|FIELD_LENGTH/Beta Field/5.1-4/betafield|"
		      "FIELD_LENGTH/Reserved/5.1-4/reserved");
	SP_EXPECT_STR(((struct normative_fact *)facts->items[4])->span, "a 12-octet record");

	SP_EXPECT_STR(sp_join("|", sp_set_sorted(evidence_progress_evidence_signature(
				       "standard.fetch", "see std-0123456789 and bfd-abcdef0123",
				       payload(), NULL))),
		      "fact:FIELD_LENGTH:alphafield:None:4:None:None:None:None:None|"
		      "fact:FIELD_LENGTH:betafield:None:4:None:None:None:None:None|"
		      "fact:FIELD_LENGTH:reserved:None:4:None:None:None:None:None|"
		      "fact:FIELD_OFFSET:primaryvalue:8:None:None:None:None:None:None|"
		      "fact:FIELD_RANGE:flags:None:None:None:15:8:None:None|"
		      "fact:FIELD_WORD_INDEX:statusword:None:None:2:None:None:None:None|"
		      "fact:MEMBERSHIP:alphafield:None:None:None:None:None:None:None|"
		      "fact:MEMBERSHIP:betafield:None:None:None:None:None:None:None|"
		      "fact:RECORD_LENGTH:frame:None:None:None:None:None:12:None|"
		      "fact:RECORD_WORD_COUNT:headerblock:None:None:None:None:None:None:4|"
		      "source:std-0123456789|structure:bfd-abcdef0123|unit:std-1");
}

/**
 * @brief Two rounds of the tracker, then the bounded ending for two ledgers.
 */

static void test_progress(void)
{
	struct progress_tracker *tracker = progress_tracker_new();
	struct evidence_ledger *ledger = evidence_ledger_new();
	struct evidence_ledger *empty = evidence_ledger_new();
	sp_val *round = sp_json_loads("[[\"standard.search\", \"std-0123456789ab\", {\"x\": 1}],"
				      " [\"bash\", \"\", null]]");

	SP_EXPECT(progress_tracker_observe_round(tracker, 1, round, NULL));
	SP_EXPECT(!progress_tracker_observe_round(tracker, 2, spv_slice(round, 0, 1), NULL));
	SP_EXPECT_STR(sp_json_dumps(tracker->by_round),
		      "[{\"round\": 1, \"tools\": [\"standard.search\"], \"new_evidence\": "
		      "[\"source:std-0123456789ab\"], \"new_count\": 1, \"progress\": true, "
		      "\"consecutive_no_progress\": 0}, {\"round\": 2, \"tools\": "
		      "[\"standard.search\"], \"new_evidence\": [], \"new_count\": 0, \"progress\": "
		      "false, \"consecutive_no_progress\": 1}]");

	ledger->established = sp_json_loads(
		"{\"a\": {\"label\": \"Alpha\", \"msb\": 7, \"lsb\": 0, \"word_index\": 1},"
		" \"b\": {\"label\": \"Beta\", \"msb\": 15, \"lsb\": 8, \"word_index\": 1},"
		" \"c\": {\"label\": \"Gamma\", \"msb\": 3, \"lsb\": 0, \"word_index\": null}}");
	ledger->unresolved = sp_json_loads("{\"z\": \"Zeta\", \"y\": \"Eta\"}");
	SP_EXPECT_STR(evidence_progress_bounded_absence(
			      "Which bits hold the Status Word and Primary Value fields?", ledger,
			      tracker, NULL, 0, sp_strv_of("std-1", "bfd-2", "std-3", NULL)),
		      "Requested: Status Word, Primary Value.\n\nEstablished by the normative "
		      "evidence retrieved:\n- Gamma \xE2\x80\x94 bits 3..0\n- Beta \xE2\x80\x94 bits "
		      "15..8 of word 1\n- Alpha \xE2\x80\x94 bits 7..0 of word 1\n\nPresent in the "
		      "evidence with no established position:\n- Eta\n- Zeta\n\nThe retrieved "
		      "normative evidence does not establish the requested bit positions. Navigation "
		      "stopped because the last 1 rounds of retrieval returned no evidence that had "
		      "not already been read; 1 distinct pieces of evidence were read in total.\n\n"
		      "No position, range or width is inferred here beyond what the evidence states. "
		      "Nothing above is a guess.\n\nSources read: std-1, std-3");
	SP_EXPECT_STR(evidence_progress_bounded_absence("how is ack managed", empty, tracker,
							EVIDENCE_PROGRESS_BUDGET, 7, NULL),
		      "The retrieved normative evidence does not settle the question as asked. "
		      "Navigation stopped after 7 rounds of retrieval; 1 distinct pieces of evidence "
		      "were read in total.\n\nNo position, range or width is inferred here beyond "
		      "what the evidence states. Nothing above is a guess.");
	SP_EXPECT(!evidence_progress_should_terminate(tracker, true, "",
						      sp_json_loads("[{\"tool\": \"standard.fetch\"}]")));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_facts);
	SP_RUN(test_progress);

	return sp_test_report();
}
