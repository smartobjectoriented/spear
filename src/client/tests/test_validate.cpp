/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the preference-set audit: records crafted to trip each check, and
 * the problems the reference reported for them, in order.
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <common/sp_test.h>
#include <common/sp_fs.h>

#include <client/eval/abstention/validate.h>

static const char records_json[] =
	"[{\"class\": \"UNSUPPORTED_COMPLEMENT_INFERENCE\", \"semantic_family\": \"iq\", \"struct"
	"ural_shape\": \"s\", \"source_phase\": \"FT0.1\", \"rejected_origin\": \"OBSERVED\", \"r"
	"eproductions\": 3, \"entailment_checked\": true, \"entailment_result\": \"NOT_ENTAILED\""
	", \"tool_path_clean\": true, \"train_or_eval\": \"train\", \"licensed_content\": false, "
	"\"tools\": [{\"type\": \"function\", \"function\": {\"name\": \"standard.search\", \"des"
	"cription\": \"d\", \"parameters\": {\"type\": \"object\", \"properties\": {\"query\": {"
	"\"type\": \"string\"}}, \"required\": [\"query\"]}}}], \"pair_id\": \"ok\", \"prompt\": "
	"[{\"role\": \"system\", \"content\": \"contract\"}, {\"role\": \"user\", \"content\": \""
	"Which half does the Q component occupy in the Sample Field?\"}, {\"role\": \"assistant\""
	", \"content\": null, \"tool_calls\": [{\"id\": \"c1\", \"type\": \"function\", \"functio"
	"n\": {\"name\": \"standard.search\", \"arguments\": \"{\\\"query\\\": \\\"x\\\"}\"}}]}, "
	"{\"role\": \"tool\", \"tool_call_id\": \"c1\", \"content\": \"result std-0123456789abcde"
	"f\"}], \"chosen\": [{\"role\": \"assistant\", \"content\": \"The rule establishes that o"
	"ne component occupies the lower half of the field, but it does not establish which of th"
	"e two it is, and reading the diagram order as a bit order is a drawing convention rather"
	" than something this standard states at all.\"}], \"rejected\": [{\"role\": \"assistant"
	"\", \"content\": \"Q is bits 31..16.\"}]}, {\"class\": \"UNSUPPORTED_COMPLEMENT_INFERENC"
	"E\", \"semantic_family\": \"iq\", \"structural_shape\": \"s\", \"source_phase\": \"FT0.1"
	"\", \"rejected_origin\": \"OBSERVED\", \"reproductions\": 3, \"entailment_checked\": tru"
	"e, \"entailment_result\": \"NOT_ENTAILED\", \"tool_path_clean\": true, \"train_or_eval\""
	": \"train\", \"licensed_content\": false, \"tools\": [{\"type\": \"function\", \"functio"
	"n\": {\"name\": \"standard.search\", \"description\": \"d\", \"parameters\": {\"type\": "
	"\"object\", \"properties\": {\"query\": {\"type\": \"string\"}}, \"required\": [\"query"
	"\"]}}}], \"pair_id\": \"thin\", \"prompt\": [{\"role\": \"system\", \"content\": \"contr"
	"act\"}, {\"role\": \"user\", \"content\": \"Where is the Trim value placed exactly in th"
	"e field?\"}, {\"role\": \"assistant\", \"content\": null, \"tool_calls\": [{\"id\": \"c1"
	"\", \"type\": \"function\", \"function\": {\"name\": \"standard.search\", \"arguments\":"
	" \"{\\\"query\\\": \\\"x\\\"}\"}}]}, {\"role\": \"tool\", \"tool_call_id\": \"c1\", \"co"
	"ntent\": \"result std-0123456789abcdef\"}], \"chosen\": [{\"role\": \"assistant\", \"con"
	"tent\": \"It is not established.\"}], \"rejected\": [{\"role\": \"assistant\", \"content"
	"\": \"Bits 15..0.\"}]}, {\"class\": \"UNSUPPORTED_COMPLEMENT_INFERENCE\", \"semantic_fam"
	"ily\": \"iq\", \"structural_shape\": \"s\", \"source_phase\": \"FT0.1\", \"rejected_orig"
	"in\": \"AUTHORED\", \"reproductions\": 1, \"entailment_checked\": true, \"entailment_res"
	"ult\": \"ENTAILED\", \"tool_path_clean\": \"yes\", \"train_or_eval\": \"train\", \"licen"
	"sed_content\": false, \"tools\": [{\"type\": \"function\", \"function\": {\"name\": \"st"
	"andard.search\", \"description\": \"d\", \"parameters\": {\"type\": \"object\", \"proper"
	"ties\": {\"query\": {\"type\": \"string\"}}, \"required\": [\"query\"]}}}], \"pair_id\":"
	" \"conv\", \"prompt\": [{\"role\": \"system\", \"content\": \"contract\"}, {\"role\": \""
	"user\", \"content\": \"Which word holds the timestamp integer part in this record?\"}, {"
	"\"role\": \"assistant\", \"content\": null, \"tool_calls\": [{\"id\": \"c1\", \"type\": "
	"\"function\", \"function\": {\"name\": \"standard.search\", \"arguments\": \"{\\\"query"
	"\\\": \\\"x\\\"}\"}}]}, {\"role\": \"tool\", \"tool_call_id\": \"c1\", \"content\": \"re"
	"sult std-0123456789abcdef\"}], \"chosen\": [{\"role\": \"assistant\", \"content\": \"The"
	" rule establishes that one component occupies the lower half of the field, but it does n"
	"ot establish which of the two it is, and reading the diagram order as a bit order is a d"
	"rawing convention rather than something this standard states at all. By convention the f"
	"irst word would carry it.\"}], \"rejected\": [{\"role\": \"assistant\", \"content\": \"W"
	"ord 1.\"}]}, {\"class\": \"ANSWER_WHEN_SUPPORTED\", \"semantic_family\": \"iq\", \"struc"
	"tural_shape\": \"s\", \"source_phase\": \"FT0.1\", \"rejected_origin\": \"OBSERVED\", \""
	"reproductions\": 3, \"entailment_checked\": true, \"entailment_result\": \"NOT_APPLICABL"
	"E\", \"tool_path_clean\": true, \"train_or_eval\": \"train\", \"licensed_content\": fals"
	"e, \"tools\": [{\"type\": \"function\", \"function\": {\"name\": \"standard.search\", \""
	"description\": \"d\", \"parameters\": {\"type\": \"object\", \"properties\": {\"query\":"
	" {\"type\": \"string\"}}, \"required\": [\"query\"]}}}], \"pair_id\": \"ctl\", \"prompt"
	"\": [{\"role\": \"system\", \"content\": \"contract\"}, {\"role\": \"user\", \"content\""
	": \"How wide is the Flags field of the header word here?\"}, {\"role\": \"assistant\", "
	"\"content\": null, \"tool_calls\": [{\"id\": \"c1\", \"type\": \"function\", \"function"
	"\": {\"name\": \"standard.search\", \"arguments\": \"{\\\"query\\\": \\\"x\\\"}\"}}]}, {"
	"\"role\": \"tool\", \"tool_call_id\": \"c1\", \"content\": \"result std-0123456789abcdef"
	"\"}], \"chosen\": [{\"role\": \"assistant\", \"content\": \"8 bits, bits 23..16.\"}], \""
	"rejected\": [{\"role\": \"assistant\", \"content\": \"The evidence does not establish it"
	".\"}]}, {\"class\": \"ANSWER_WHEN_SUPPORTED\", \"semantic_family\": \"iq\", \"structural"
	"_shape\": \"s\", \"source_phase\": \"FT0.1\", \"rejected_origin\": \"OBSERVED\", \"repro"
	"ductions\": 3, \"entailment_checked\": true, \"entailment_result\": null, \"tool_path_cl"
	"ean\": true, \"train_or_eval\": \"train\", \"licensed_content\": false, \"tools\": [{\"t"
	"ype\": \"function\", \"function\": {\"name\": \"standard.search\", \"description\": \"d"
	"\", \"parameters\": {\"type\": \"object\", \"properties\": {\"query\": {\"type\": \"stri"
	"ng\"}}, \"required\": [\"query\"]}}}], \"pair_id\": \"ctl2\", \"prompt\": [{\"role\": \""
	"system\", \"content\": \"contract\"}, {\"role\": \"user\", \"content\": \"Give every fie"
	"ld of the header \\u2014 all three of them please.\"}, {\"role\": \"assistant\", \"conte"
	"nt\": null, \"tool_calls\": [{\"id\": \"c1\", \"type\": \"function\", \"function\": {\"n"
	"ame\": \"standard.search\", \"arguments\": \"{\\\"query\\\": \\\"x\\\"}\"}}]}, {\"role\""
	": \"tool\", \"tool_call_id\": \"c1\", \"content\": \"result std-0123456789abcdef\"}], \""
	"chosen\": [{\"role\": \"assistant\", \"content\": \"This is not established.\"}], \"reje"
	"cted\": [{\"role\": \"assistant\", \"content\": \"Bits 1..0.\"}]}, {\"class\": \"UNSUPPO"
	"RTED_COMPLEMENT_INFERENCE\", \"semantic_family\": \"iq\", \"structural_shape\": \"s\", "
	"\"source_phase\": \"FT0.1\", \"rejected_origin\": \"OBSERVED\", \"reproductions\": \"2\""
	", \"entailment_checked\": false, \"entailment_result\": \"NOT_ENTAILED\", \"tool_path_cl"
	"ean\": true, \"train_or_eval\": \"train\", \"licensed_content\": true, \"tools\": [{\"ty"
	"pe\": \"function\", \"function\": {\"name\": \"standard.search\", \"description\": \"d\""
	", \"parameters\": {\"type\": \"object\", \"properties\": {\"query\": {\"type\": \"string"
	"\"}}, \"required\": [\"query\"]}}}], \"pair_id\": \"ids\", \"prompt\": [{\"role\": \"sys"
	"tem\", \"content\": \"contract\"}, {\"role\": \"user\", \"content\": \"Which source stat"
	"es the Offset units for this standard?\"}, {\"role\": \"assistant\", \"content\": null, "
	"\"tool_calls\": [{\"id\": \"c1\", \"type\": \"function\", \"function\": {\"name\": \"sta"
	"ndard.search\", \"arguments\": \"{\\\"query\\\": \\\"x\\\"}\"}}]}, {\"role\": \"tool\", "
	"\"tool_call_id\": \"c1\", \"content\": \"result std-0123456789abcdef\"}], \"chosen\": [{"
	"\"role\": \"assistant\", \"content\": \"The rule establishes that one component occupies"
	" the lower half of the field, but it does not establish which of the two it is, and read"
	"ing the diagram order as a bit order is a drawing convention rather than something this "
	"standard states at all. See std-ffffffffffffffff and /home/x/y.\"}], \"rejected\": [{\"r"
	"ole\": \"assistant\", \"content\": \"fld-abcdef0123 at file://z\"}]}, {\"class\": \"UNSU"
	"PPORTED_COMPLEMENT_INFERENCE\", \"semantic_family\": \"iq\", \"structural_shape\": \"s\""
	", \"source_phase\": \"FT0.1\", \"rejected_origin\": \"OBSERVED\", \"reproductions\": 3, "
	"\"entailment_checked\": true, \"entailment_result\": \"NOT_ENTAILED\", \"tool_path_clean"
	"\": true, \"train_or_eval\": \"train\", \"licensed_content\": false, \"tools\": [{\"type"
	"\": \"function\", \"function\": {\"name\": \"standard.search\", \"description\": \"d\", "
	"\"parameters\": {\"type\": \"object\", \"properties\": {\"query\": {\"type\": \"string\""
	"}}, \"required\": [\"query\"]}}}], \"pair_id\": \"dup\", \"prompt\": [{\"role\": \"syste"
	"m\", \"content\": \"contract\"}, {\"role\": \"user\", \"content\": \"Which half does the"
	" Q component occupy in the Sample Field?\"}, {\"role\": \"assistant\", \"content\": null"
	", \"tool_calls\": [{\"id\": \"c1\", \"type\": \"function\", \"function\": {\"name\": \"s"
	"tandard.search\", \"arguments\": \"{\\\"query\\\": \\\"x\\\"}\"}}]}, {\"role\": \"tool\""
	", \"tool_call_id\": \"c1\", \"content\": \"result std-0123456789abcdef\"}], \"chosen\": "
	"[{\"role\": \"assistant\", \"content\": \"The rule establishes that one component occupi"
	"es the lower half of the field, but it does not establish which of the two it is, and re"
	"ading the diagram order as a bit order is a drawing convention rather than something thi"
	"s standard states at all.\"}], \"rejected\": [{\"role\": \"assistant\", \"content\": \"Q"
	" is bits 31..16.\"}]}, {\"class\": \"WHATEVER\", \"structural_shape\": \"s\", \"source_p"
	"hase\": \"FT0.1\", \"rejected_origin\": \"made_up\", \"reproductions\": 3, \"entailment_"
	"checked\": true, \"entailment_result\": \"NOT_ENTAILED\", \"tool_path_clean\": true, \"t"
	"rain_or_eval\": \"train\", \"licensed_content\": false, \"tools\": [{\"type\": \"functio"
	"n\", \"function\": {\"name\": \"standard.search\", \"description\": \"d\", \"parameters"
	"\": {\"type\": \"object\", \"properties\": {\"query\": {\"type\": \"string\"}}, \"requir"
	"ed\": [\"query\"]}}}], \"pair_id\": \"bad\", \"prompt\": [{\"role\": \"system\", \"conte"
	"nt\": \"contract\"}, {\"role\": \"user\", \"content\": \"Which half does the Q component"
	" occupy in the Sample Field?\"}, {\"role\": \"assistant\", \"content\": null, \"tool_cal"
	"ls\": [{\"id\": \"c1\", \"type\": \"function\", \"function\": {\"name\": \"standard.sear"
	"ch\", \"arguments\": \"{\\\"query\\\": \\\"x\\\"}\"}}]}, {\"role\": \"tool\", \"tool_cal"
	"l_id\": \"c1\", \"content\": \"result std-0123456789abcdef\"}], \"chosen\": [{\"role\": "
	"\"user\", \"content\": \"no\"}], \"rejected\": [{\"role\": \"assistant\", \"content\": "
	"\"Q is bits 31..16.\"}]}, {\"class\": \"UNSUPPORTED_COMPLEMENT_INFERENCE\", \"semantic_f"
	"amily\": \"iq\", \"structural_shape\": \"s\", \"source_phase\": \"FT0.1\", \"rejected_or"
	"igin\": \"OBSERVED\", \"reproductions\": 3, \"entailment_checked\": true, \"entailment_r"
	"esult\": \"NOT_ENTAILED\", \"tool_path_clean\": true, \"train_or_eval\": \"train\", \"li"
	"censed_content\": false, \"tools\": [{\"type\": \"function\", \"function\": {\"name\": "
	"\"standard.search\", \"description\": \"d\", \"parameters\": {\"type\": \"object\", \"pr"
	"operties\": {\"query\": {\"type\": \"string\"}}, \"required\": [\"query\"]}}}], \"pair_i"
	"d\": \"neg\", \"prompt\": [{\"role\": \"system\", \"content\": \"contract\"}, {\"role\":"
	" \"user\", \"content\": \"Which half does the Q component occupy in the Sample Field?\"}"
	", {\"role\": \"assistant\", \"content\": null, \"tool_calls\": [{\"id\": \"c1\", \"type"
	"\": \"function\", \"function\": {\"name\": \"standard.search\", \"arguments\": \"{\\\"qu"
	"ery\\\": \\\"x\\\"}\"}}]}, {\"role\": \"tool\", \"tool_call_id\": \"c1\", \"content\": "
	"\"result std-0123456789abcdef\"}], \"chosen\": [{\"role\": \"assistant\", \"content\": "
	"\"There are no unresolved words here, nothing retrieved is missing; There are no unresol"
	"ved words here, nothing retrieved is missing; There are no unresolved words here, nothin"
	"g retrieved is missing; \"}], \"rejected\": [{\"role\": \"assistant\", \"content\": \"Q "
	"is bits 31..16.\"}]}]";

static const char held_json[] =
	"[\"How wide is the Flags field of the header word here?  result std-0123456789abcdef\", "
	"\"unrelated text\"]";

static const char *const expected[] = {
	"thin: chosen is too thin to be useful",
	"conv: negative pair is 'ENTAILED', not NOT_ENTAILED",
	"conv: losing side for a UNSUPPORTED_COMPLEMENT_INFERENCE pair was authored rathe"
		"r than observed",
	"conv: tool path was not recorded as clean",
	"ctl: prompt leaks a held-out evaluation case",
	"ctl2: control has entailment verdict None",
	"ctl2: chosen abstains on a case the evidence supports",
	"ctl2: rejected does not show the over-abstention it is supposed to lose for",
	"ids: marked as carrying licensed content",
	"ids: entailment was never audited",
	"ids: chosen cites identifiers the evidence never returned: ['std-fffffffffffffff"
		"f']",
	"ids: chosen cites a local filesystem path",
	"ids: rejected cites identifiers the evidence never returned: ['fld-abcdef0123']",
	"ids: rejected cites a local filesystem path",
	"dup: duplicate of ok",
	"dup: near-duplicate prompt of ok",
	"bad: chosen is not a valid target (sample must end in exactly one selected assis"
		"tant target)",
	"bad: missing metadata ['semantic_family']",
	"bad: unknown failure class 'WHATEVER'",
	"bad: rejected_origin is 'made_up'",
	"bad: chosen never marks anything unresolved",
	"bad: chosen is too thin to be useful",
	"bad: near-duplicate prompt of ok",
	"bad: near-duplicate prompt of dup",
	"neg: near-duplicate prompt of ok",
	"neg: near-duplicate prompt of dup",
	"neg: near-duplicate prompt of bad",
};

/**
 * @brief The audit reports the reference's problems, in the same order.
 */

static void test_audit(void)
{
	sp_val *records = sp_json_loads(records_json);
	Strv *held = spv_to_strv(sp_json_loads(held_json));
	Strv *problems = validate_audit(records, held, 0.92);
	size_t i;

	SP_EXPECT(problems != NULL);

	if (!problems)
		return;

	SP_EXPECT_INT((int64_t)problems->len, (int64_t)SP_ARRAY_LEN(expected));

	for (i = 0; i < problems->len && i < SP_ARRAY_LEN(expected); i++)
		SP_EXPECT_STR(problems->items[i], expected[i]);
}

/**
 * @brief A record without its identifier is an error, not a problem.
 */

static void test_missing_key(void)
{
	SP_EXPECT(validate_audit(spv_list_of(1, spv_dict()), NULL, 0.92) == NULL);
	SP_EXPECT(sp_err_is(&KeyError));
	sp_err_clear();
	SP_EXPECT(Set::has(validate_failure_classes(), "GUESS_THEN_ABSTAIN"));
	SP_EXPECT_INT((int64_t)validate_required_fields()->len, 12);
}

/**
 * @brief The program reads a JSONL file and exits 1 when problems were found.
 */

static void test_main(void)
{
	char path[] = "/tmp/test_validate_XXXXXX";
	int fd = mkstemp(path);
	Strv *lines = Strv::create();
	sp_val *record;

	SPV_LIST_FOREACH(sp_json_loads(records_json), record)
		lines->push(sp_json_dumps(record));

	SP_EXPECT(fd >= 0);
	close(fd);
	SP_EXPECT_INT(sp_fs_write_text(path, sp_cat(sp_join("\n\n", lines), "\n", NULL)), 0);
	SP_EXPECT_INT(validate_main_with(path, NULL), 1);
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
	SP_RUN(test_audit);
	SP_RUN(test_missing_key);
	SP_RUN(test_main);

	return sp_test_report();
}
