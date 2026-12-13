/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the work-phase ledger: one governed turn from investigation to a
 * validated change, compared line by line with the reference output.
 */

#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <client/normative/requirement_set.h>
#include <common/sp_test.h>
#include <client/task/work_phase.h>

/* The reference outputs, in the order the scenario produces them. */

#define EXP_0 \
	"True"

#define EXP_1 \
	"[\"5.2.1\", \"5.2.1-2\", \"6.1\", \"6.1-1\", \"7.3\", \"std\", \"std-0123abcd9" \
	"9\"]"

#define EXP_2 \
	"[false, \"implementation_evidence_missing\", \"Complete investigation and esta" \
	"blish an evidence-backed implementation plan before modifying files. Requireme" \
	"nts have been retrieved, but no source file has been read, so what the code do" \
	"es today is unknown and the gap cannot be stated.\"]"

#define EXP_3 \
	"plan 0"

#define EXP_4 \
	"plan 1 1"

#define EXP_5 \
	"[false, \"plan_missing\", \"Complete investigation and establish an evidence-b" \
	"acked implementation plan before modifying files. Nothing has been planned yet" \
	". Call `plan_change` for the requirement you intend to satisfy first -- not fo" \
	"r all of them: plan the one change you are about to make, with the provision, " \
	"what the code does now, the gap, the change, and how it will be proved. The re" \
	"st of the contract stays open and is asked for at the end.\"]"

#define EXP_6 \
	"\"2 plan item(s) were not accepted:\\n  1. reject bad CRC \\u2014 this provisi" \
	"on conditions its obligation \\u2014 \\\"when the CRC does not match\\\" \\u20" \
	"14 so the correction has to name the point in the code where that condition is" \
	" reached: the function or file the change lands in, not only what it will do\\" \
	"n  2. x \\u2014 missing: requirement_evidence, current_behaviour, implementati" \
	"on_evidence, gap, correction, validation\""

#define EXP_7 \
	"\"1 plan item(s) were not accepted:\\n  1. reject bad CRC \\u2014 this change " \
	"calls something from a place it is not called from today. Name BOTH files in `" \
	"implementation_evidence` -- where the thing being called is defined and where " \
	"the new call goes -- and say in `current_behaviour` what the existing callers " \
	"assume about thread, lock or lifetime. A function that is safe where it is cal" \
	"led now is not safe from anywhere.\""

#define EXP_8 \
	"\"1 plan item(s) were not accepted:\\n  1. reject bad CRC \\u2014 this provisi" \
	"on only applies \\\"when the CRC does not match\\\", so a test of the case whe" \
	"re it does apply can pass while the condition itself is ignored. Say what the " \
	"test expects in the other case too -- when the condition does not hold, or whe" \
	"n only one of the cases is asked for. If that is genuinely not distinguishable" \
	" here, say so and this will be recorded as a gap in the coverage.\""

#define EXP_9 \
	"\"\""

#define EXP_10 \
	"\"\" True"

#define EXP_11 \
	"\"1 plan item(s) were not accepted:\\n  1. other \\u2014 the cited provision '" \
	"\\u00a78.4 unknown' is not among the evidence this session holds. Retrieve it," \
	" cite one of: 5.2.1, 5.2.1-2, 6.1, 6.1-1, 7.3, 9.9, std, std-0123abcd99, or, w" \
	"hen the tree itself states the requirement, quote that statement verbatim and " \
	"name the file you read it in\""

#define EXP_12 \
	"edit"

#define EXP_13 \
	"[true, \"\", \"\"]"

#define EXP_14 \
	"[false, \"outside_the_planned_change\", \"no planned change covers tx.c. The w" \
	"ork planned so far touches: rx.c, status.c. If this file is part of the change" \
	" you planned, say so in a `plan_change` call naming it; if it is a different c" \
	"hange, plan that one.\"]"

#define EXP_15 \
	"[true, \"\", \"\"]"

#define EXP_16 \
	"False False"

#define EXP_17 \
	"True False"

#define EXP_18 \
	"{\"engaged\": true, \"evidence\": {\"authority_keys\": [\"5.2.1\", \"5.2.1-2\"" \
	", \"6.1\", \"6.1-1\", \"7.3\", \"9.9\", \"std\", \"std-0123abcd99\"], \"author" \
	"ity_units\": 0, \"implementation_files\": [\"/src/proj/lib/status.c\", \"src/r" \
	"x.c\"]}, \"first_write_phase\": \"edit\", \"phase\": \"test\", \"plan_items\":" \
	" [{\"bound_to\": \"Rule 5.2.1-2\", \"correction\": \"call crc_check() in rx_fr" \
	"ame() from rx.c\", \"current_behaviour\": \"accepts all frames\", \"dispositio" \
	"n\": \"change_planned\", \"gap\": \"no check\", \"implementation_evidence\": \"" \
	"src/rx.c and lib/status.c\", \"requirement\": \"reject bad CRC\", \"requiremen" \
	"t_evidence\": \"Rule 5.2.1-2\", \"validation\": \"When a frame with a bad CRC " \
	"is sent, expect it to be dropped\"}], \"rejected_items\": [{\"bound_to\": \"Ru" \
	"le 5.2.1-2\", \"correction\": \"add a check\", \"current_behaviour\": \"accept" \
	"s all frames\", \"disposition\": \"change_planned\", \"gap\": \"no check\", \"" \
	"implementation_evidence\": \"src/rx.c\", \"reason\": \"this provision conditio" \
	"ns its obligation \xE2\x80\x94"" \\\"when the CRC does not match\\\" \xE2\x80\x94" \
	""" so the correction has to name the point in the code where that condition is" \
	" reached: the function or file the change lands in, not only what it will do\"" \
	", \"requirement\": \"reject bad CRC\", \"requirement_evidence\": \"Rule 5.2.1-" \
	"2\", \"validation\": \"When a frame with a bad CRC is sent, expect it to be dr" \
	"opped\"}, {\"bound_to\": \"\", \"correction\": \"\", \"current_behaviour\": \"" \
	"\", \"disposition\": \"change_planned\", \"gap\": \"\", \"implementation_evide" \
	"nce\": \"\", \"reason\": \"missing: requirement_evidence, current_behaviour, i" \
	"mplementation_evidence, gap, correction, validation\", \"requirement\": \"x\"," \
	" \"requirement_evidence\": \"\", \"validation\": \"\"}, {\"bound_to\": \"Rule " \
	"5.2.1-2\", \"correction\": \"call crc_check() in rx_frame() from rx.c\", \"cur" \
	"rent_behaviour\": \"accepts all frames\", \"disposition\": \"change_planned\"," \
	" \"gap\": \"no check\", \"implementation_evidence\": \"src/rx.c\", \"reason\":" \
	" \"this change calls something from a place it is not called from today. Name " \
	"BOTH files in `implementation_evidence` -- where the thing being called is def" \
	"ined and where the new call goes -- and say in `current_behaviour` what the ex" \
	"isting callers assume about thread, lock or lifetime. A function that is safe " \
	"where it is called now is not safe from anywhere.\", \"requirement\": \"reject" \
	" bad CRC\", \"requirement_evidence\": \"Rule 5.2.1-2\", \"validation\": \"When" \
	" a frame with a bad CRC is sent, expect it to be dropped\"}, {\"bound_to\": \"" \
	"Rule 5.2.1-2\", \"correction\": \"call crc_check() in rx_frame() from rx.c\", " \
	"\"current_behaviour\": \"accepts all frames\", \"disposition\": \"change_plann" \
	"ed\", \"gap\": \"no check\", \"implementation_evidence\": \"src/rx.c and lib/s" \
	"tatus.c\", \"reason\": \"this provision only applies \\\"when the CRC does not" \
	" match\\\", so a test of the case where it does apply can pass while the condi" \
	"tion itself is ignored. Say what the test expects in the other case too -- whe" \
	"n the condition does not hold, or when only one of the cases is asked for. If " \
	"that is genuinely not distinguishable here, say so and this will be recorded a" \
	"s a gap in the coverage.\", \"requirement\": \"reject bad CRC\", \"requirement" \
	"_evidence\": \"Rule 5.2.1-2\", \"validation\": \"When a frame with a bad CRC i" \
	"s sent, expect it to be dropped\"}, {\"bound_to\": \"\", \"correction\": \"cal" \
	"l crc_check() in rx_frame() from rx.c\", \"current_behaviour\": \"accepts all " \
	"frames\", \"disposition\": \"change_planned\", \"gap\": \"no check\", \"implem" \
	"entation_evidence\": \"tx.c\", \"reason\": \"the cited provision '\xC2\xA7""8." \
	"4 unknown' is not among the evidence this session holds. Retrieve it, cite one" \
	" of: 5.2.1, 5.2.1-2, 6.1, 6.1-1, 7.3, 9.9, std, std-0123abcd99, or, when the t" \
	"ree itself states the requirement, quote that statement verbatim and name the " \
	"file you read it in\", \"requirement\": \"other\", \"requirement_evidence\": \"" \
	"\xC2\xA7""8.4 unknown\", \"validation\": \"When a frame with a bad CRC is sent" \
	", expect it to be dropped\"}], \"replans\": [], \"requirement_matrix\": [{\"di" \
	"sposition\": \"change_implemented\", \"evidence\": \"std-0123abcd99\", \"force" \
	"\": \"requirement\", \"note\": \"call crc_check() in rx_frame() from rx.c\", \"" \
	"requirement\": \"Rule 5.2.1-2\", \"revisions\": 4, \"stated\": true, \"stateme" \
	"nt\": \"The receiver shall reject frames whose crc_check() fails\"}, {\"dispos" \
	"ition\": \"undetermined\", \"evidence\": \"6.1\", \"force\": \"requirement\", " \
	"\"note\": \"\", \"requirement\": \"Rule 6.1-1\", \"revisions\": 0, \"stated\":" \
	" false, \"statement\": \"Status shall be reported via report_status()\"}], \"r" \
	"equirements\": {\"items\": [{\"disposition\": \"change_implemented\", \"force\"" \
	": \"requirement\", \"history\": [{\"by\": \"model\", \"disposition\": \"change" \
	"_planned\", \"note\": \"call crc_check() in rx_frame() from rx.c\"}, {\"by\": " \
	"\"model\", \"disposition\": \"change_planned\", \"note\": \"call crc_check() i" \
	"n rx_frame() from rx.c\"}, {\"by\": \"harness\", \"disposition\": \"code_chang" \
	"ed_awaiting_validation\", \"note\": \"call crc_check() in rx_frame() from rx.c" \
	"\"}, {\"by\": \"harness\", \"disposition\": \"change_implemented\", \"note\": " \
	"\"call crc_check() in rx_frame() from rx.c\"}], \"key\": \"Rule 5.2.1-2\", \"m" \
	"embers\": [], \"note\": \"call crc_check() in rx_frame() from rx.c\", \"origin" \
	"\": \"cited\", \"section\": \"5.2.1\", \"source_id\": \"std-0123abcd99\", \"st" \
	"ated\": true, \"statement\": \"The receiver shall reject frames whose crc_chec" \
	"k() fails\", \"trigger\": \"when the CRC does not match\"}, {\"disposition\": " \
	"\"undetermined\", \"force\": \"requirement\", \"history\": [], \"key\": \"Rule" \
	" 6.1-1\", \"members\": [], \"note\": \"\", \"origin\": \"cited\", \"section\":" \
	" \"6.1\", \"source_id\": \"\", \"stated\": false, \"statement\": \"Status shal" \
	"l be reported via report_status()\", \"trigger\": \"\"}], \"origin\": \"\", \"" \
	"schema_version\": 1}, \"requirements_open\": [\"Rule 6.1-1\"], \"schema_versio" \
	"n\": 1, \"syntheses_forced\": 0, \"unresolved_items\": [], \"validations\": [{" \
	"\"command\": \"make test\", \"covers\": [], \"generation\": 1, \"status\": \"f" \
	"ailed\"}, {\"command\": \"make test\", \"covers\": [\"reject bad CRC\"], \"gen" \
	"eration\": 1, \"status\": \"passed\"}], \"work_items\": [{\"closed\": true, \"" \
	"coupled\": [], \"depends_on\": [], \"key\": \"work-1\", \"paths\": [\"rx.c\", " \
	"\"status.c\"], \"reopened\": 0, \"requirements\": [\"Rule 5.2.1-2\"], \"symbol" \
	"s\": [\"crc_check\", \"rx_frame\"]}], \"write_refusals\": 0, \"writes\": 1}"

#define EXP_19 \
	"{\"Rule 5.2.1-2\": \"tests only the case where the condition holds (when the C" \
	"RC does not match)\"}"

#define EXP_20 \
	"[false, \"plan_missing\", \"Complete investigation and establish an evidence-b" \
	"acked implementation plan before modifying files. New evidence has made the cu" \
	"rrent plan wrong and nothing has replaced it. Record what you now intend with " \
	"`plan_change` before changing anything further. (Last plan item refused: the c" \
	"ited provision '\\u00a78.4 unknown' is not among the evidence this session hol" \
	"ds. Retrieve it, cite one of: 5.2.1, 5.2.1-2, 6.1, 6.1-1, 7.3, 9.9, std, std-0" \
	"123abcd99, or, when the tree itself states the requirement, quote that stateme" \
	"nt verbatim and name the file you read it in)\"]"

/**
 * @brief A write decision as the list [allowed, reason, message], in JSON.
 *
 * @param d  The decision.
 * @return Its JSON text.
 */

static const char *decision(const struct write_decision *d)
{
	return sp_json_dumps(spv_list_of(3, spv_bool(d->allowed), spv_str(d->reason),
					 spv_str(d->message)));
}

/**
 * @brief A plan acceptance's report, in JSON.
 *
 * @param a  The acceptance.
 * @return The report as a JSON string.
 */

static const char *report(const struct plan_acceptance *a)
{
	return sp_json_dumps(spv_str(plan_acceptance_report(a)));
}

/**
 * @brief The contract the scenario carries: one conditioned rule and one plain one.
 *
 * @return The requirement set.
 */

static struct requirement_set *contract(void)
{
	struct requirement *crc = requirement_new("Rule 5.2.1-2");
	struct requirement *status = requirement_new("Rule 6.1-1");
	struct sp_vec *items = sp_vec_new();

	crc->section = "5.2.1";
	crc->source_id = "std-0123abcd99";
	crc->statement = "The receiver shall reject frames whose crc_check() fails";
	crc->trigger = "when the CRC does not match";
	status->section = "6.1";
	status->statement = "Status shall be reported via report_status()";
	sp_vec_push(items, crc);
	sp_vec_push(items, status);

	return requirement_set_new(items, NULL);
}

/**
 * @brief The validation designs a statement can give.
 */

static void test_validation_design(void)
{
	struct sp_set *read = sp_set_of("tests/rx_test.c", NULL);

	SP_EXPECT_STR(work_phase_validation_design("When a frame with CRC error is sent, expect "
						   "it to be rejected; add test in test_rx.c",
						   NULL),
		      WORK_PHASE_FOCUSED_PLANNED);
	SP_EXPECT_STR(work_phase_validation_design("run the tests", NULL), "");
	SP_EXPECT_STR(work_phase_validation_design("This requires real hardware because timing",
						   NULL),
		      WORK_PHASE_NOT_PRACTICAL);
	SP_EXPECT_STR(work_phase_validation_design("When X is sent the existing test in rx_test.c "
						   "asserts that Y is set",
						   read),
		      WORK_PHASE_EXISTING_PROVEN);
}

/**
 * @brief Builds one plan call's argument list from a single item.
 *
 * @param item  The item's arguments.
 * @return A one-item list holding a copy of it.
 */

static sp_val *one(const sp_val *item)
{
	return spv_list_of(1, spv_copy(item));
}

/**
 * @brief One governed turn, from engagement to a validated, then invalidated, plan.
 */

static void test_ledger(void)
{
	struct work_phase_ledger *ledger = work_phase_ledger_new();
	sp_val *item, *other;

	SP_EXPECT(work_phase_ledger_engage(ledger, true, true, "/src/proj",
					   sp_strv_of("7.3", NULL), contract()));
	SP_EXPECT_STR(sp_json_dumps(spv_from_strv(sp_set_sorted(ledger->evidence->authority_keys))),
		      EXP_1);
	SP_EXPECT_STR(decision(work_phase_ledger_may_write(ledger, "rx.c")), EXP_2);

	work_phase_ledger_observe_call(ledger, NULL, 0,
				       sp_strv_of("src/rx.c", "/other/x.c",
						  "/src/proj/lib/status.c", NULL));
	SP_EXPECT_STR(phase_str(ledger->phase), "plan");
	SP_EXPECT_INT(ledger->consecutive_without_evidence, 0);
	work_phase_ledger_observe_call(ledger, NULL, 0, sp_strv_of("src/rx.c", NULL));
	SP_EXPECT_INT(ledger->consecutive_without_evidence, 1);
	SP_EXPECT_INT(ledger->calls_since_investigated, 1);
	SP_EXPECT_STR(decision(work_phase_ledger_may_write(ledger, "rx.c")), EXP_5);

	item = spv_dict_of("requirement", spv_str("reject bad CRC"),
			   "requirement_evidence", spv_str("Rule 5.2.1-2"),
			   "current_behaviour", spv_str("accepts all frames"),
			   "implementation_evidence", spv_str("src/rx.c"),
			   "gap", spv_str("no check"), "correction", spv_str("add a check"),
			   "validation",
			   spv_str("When a frame with a bad CRC is sent, expect it to be dropped"),
			   NULL);
	SP_EXPECT_STR(report(work_phase_ledger_record_plan(
			      ledger,
			      spv_list_of(2, spv_copy(item),
					  spv_dict_of("requirement", spv_str("x"), NULL)),
			      NULL, NULL, NULL)),
		      EXP_6);

	spv_set_str(item, "correction", "call crc_check() in rx_frame() from rx.c");
	SP_EXPECT_STR(report(work_phase_ledger_record_plan(ledger, one(item), NULL, NULL, NULL)),
		      EXP_7);
	spv_set_str(item, "implementation_evidence", "src/rx.c and lib/status.c");
	SP_EXPECT_STR(report(work_phase_ledger_record_plan(ledger, one(item), NULL, NULL, NULL)),
		      EXP_8);
	SP_EXPECT_STR(report(work_phase_ledger_record_plan(ledger, one(item), NULL, NULL, NULL)),
		      EXP_9);
	work_phase_ledger_observe_call(ledger, sp_strv_of("9.9", NULL), 0, NULL);
	SP_EXPECT_STR(report(work_phase_ledger_record_plan(ledger, one(item), NULL, NULL, NULL)),
		      "\"\"");

	other = spv_copy(item);
	spv_set_str(other, "requirement", "other");
	spv_set_str(other, "requirement_evidence", "\xC2\xA7" "8.4 unknown");
	spv_set_str(other, "implementation_evidence", "tx.c");
	SP_EXPECT_STR(report(work_phase_ledger_record_plan(ledger, one(other), NULL, NULL, NULL)),
		      EXP_11);
	SP_EXPECT_STR(phase_str(ledger->phase), "edit");

	SP_EXPECT_STR(decision(work_phase_ledger_may_write(ledger, "rx.c")), EXP_13);
	SP_EXPECT_STR(decision(work_phase_ledger_may_write(ledger, "tx.c")), EXP_14);
	SP_EXPECT_STR(decision(work_phase_ledger_may_write(ledger, "")), EXP_15);

	work_phase_ledger_note_write(ledger, sp_strv_of("src/rx.c", "tests/test_rx.c", NULL));
	work_phase_ledger_note_validation(ledger, "make test", "failed", NULL);
	SP_EXPECT(!work_phase_ledger_validation_exhausted(ledger, "make test"));
	SP_EXPECT(!work_phase_ledger_already_validated(ledger, "make test"));
	work_phase_ledger_note_validation(ledger, "make test", "passed",
					  sp_strv_of("reject bad CRC", NULL));
	SP_EXPECT(work_phase_ledger_already_validated(ledger, "make test"));
	SP_EXPECT(!work_phase_ledger_contract_closed(ledger));

	SP_EXPECT_STR(sp_json_dumps_ex(work_phase_ledger_to_val(ledger),
				       SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1),
		      EXP_18);
	SP_EXPECT_STR(sp_json_dumps(work_phase_ledger_branch_gaps(ledger)), EXP_19);

	work_phase_ledger_invalidate(ledger, "build broke", "reject bad CRC", "log");
	SP_EXPECT_STR(decision(work_phase_ledger_may_write(ledger, "rx.c")), EXP_20);
}

/**
 * @brief A verbatim quotation from a file read this turn backs a requirement.
 */

static void test_backs_contract(void)
{
	char dir[] = "/tmp/test_work_phase_XXXXXX";
	struct evidence_state *evidence = evidence_state_new();
	char *path;
	FILE *f;

	SP_EXPECT(mkdtemp(dir) != NULL);
	path = sp_cat(dir, "/src", NULL);
	SP_EXPECT(mkdir(path, 0700) == 0);
	f = fopen(sp_cat(path, "/gic.c", NULL), "w");
	SP_EXPECT(f != NULL);
	if (!f)
		return;

	fputs("/*\n * The handler must complete every SGI by writing\n"
	      " * the EOIR register before returning.\n */\nint x;\n", f);
	fclose(f);

	evidence->root = dir;
	evidence_state_observe_implementation(evidence, sp_strv_of("src/gic.c", NULL));
	SP_EXPECT(evidence_state_backs_contract(
		evidence, "gic.c says \xE2\x80\x9CThe handler must complete every SGI by writing "
			  "the EOIR register\xE2\x80\xA6\xE2\x80\x9D"));
	SP_EXPECT(!evidence_state_backs_contract(
		evidence, "gic.c says \"The handler must complete every SGI by reading it\""));
	SP_EXPECT(!evidence_state_backs_contract(
		evidence, "x.c says \"The handler must complete every SGI by writing the EOIR\""));
	SP_EXPECT(!evidence_state_backs_requirement(evidence, "see 5.2"));
	SP_EXPECT_STR(evidence_state_summary(evidence, true, 0), " and 1 more");

	unlink(sp_cat(path, "/gic.c", NULL));
	rmdir(path);
	rmdir(dir);
}

/**
 * @brief Runs the work-phase tests.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_validation_design);
	SP_RUN(test_ledger);
	SP_RUN(test_backs_contract);

	return sp_test_report();
}
