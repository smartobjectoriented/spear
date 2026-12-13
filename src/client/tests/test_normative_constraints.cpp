/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of normative/normative_constraints: the packet built from cited
 * provisions, the check's requests and answer, and the adjudication. The
 * expected values are the reference output on the same inputs.
 */

#include <common/sp_test.h>
#include <client/normative/normative_constraints.h>
#include <client/normative/normative_evidence.h>
#include <client/normative/provision_identity.h>
#include <client/completion/verdict.h>

#define WANT_CITED \
		"[\"Rule 8.4-1\", \"Permission 8.4-2\", \"Observation 8.4-3\", \"Rule 8." \
		"4-5\", \"Rule 8.4-10\"]"

#define WANT_PACKET \
		"{\"set_id\": \"ncs-b5082347fb26f413\", \"standard_id\": \"STD\", \"revisi" \
		"on\": \"1\", \"objective\": \"  Implement acks. \", \"coverage_complete\"" \
		": false, \"coverage_reason\": \"no structural closure was run\", \"re" \
		"trieved\": 0, \"constraints\": [{\"id\": \"C1\", \"provision\": \"Rule 8.4" \
		"-1\", \"instance_id\": \"Rule 8.4-1@c130be2d97a5\", \"source_id\": \"std" \
		"-650fe01d1234aa\", \"page\": 3, \"modality\": \"SHALL\", \"requirement\":" \
		" \"When the Ack flag is set, the packet shall contain exactly fou" \
		"r AckV entries and the field shall be set to 0x1F.\", \"condition\"" \
		": \"When the Ack flag is set, the packet shall contain exactly fo" \
		"ur AckV entries and the field shall be set to 0x1F\", \"cardinalit" \
		"y\": [\"exactly four\"], \"values\": [\"shall be set to 0x1F\"], \"ident" \
		"ifiers\": [\"AckV\"], \"resolved\": true, \"unresolved_reason\": \"\", \"i" \
		"mplication\": \"Required: the implementation must do what the prov" \
		"ision states. It applies only under its condition (When the Ack " \
		"flag is set, the packet shall contain exactly four AckV entries " \
		"and the field shall be set to 0x1F); do not apply it uncondition" \
		"ally. Keep the count exactly as stated: exactly four.\", \"origin\"" \
		": \"CITED\", \"coverage_reason\": \"cited by the normative pass\", \"so" \
		"urce_relation\": \"\", \"originating\": \"\", \"applicability\": \"UNRESOL" \
		"VED\", \"applicability_basis\": \"not assessed\", \"applicability_advi" \
		"sory\": \"\"}, {\"id\": \"C2\", \"provision\": \"Permission 8.4-2\", \"insta" \
		"nce_id\": \"Permission 8.4-2@4f36f1bc362f\", \"source_id\": \"s2\", \"pa" \
		"ge\": null, \"modality\": \"MAY\", \"requirement\": \"The device may sen" \
		"d bits 3-5 of SubType.\", \"condition\": \"\", \"cardinality\": [], \"va" \
		"lues\": [\"bits 3-5\"], \"identifiers\": [\"SubType\"], \"resolved\": tru" \
		"e, \"unresolved_reason\": \"\", \"implication\": \"Permitted, not requi" \
		"red: the implementation must not make it mandatory, and must sti" \
		"ll work when it is absent or not done.\", \"origin\": \"CITED\", \"cov" \
		"erage_reason\": \"cited by the normative pass\", \"source_relation\":" \
		" \"\", \"originating\": \"\", \"applicability\": \"UNRESOLVED\", \"applicab" \
		"ility_basis\": \"not assessed\", \"applicability_advisory\": \"\"}, {\"i" \
		"d\": \"C3\", \"provision\": \"Rule 8.4-5\", \"instance_id\": \"Rule 8.4-5@" \
		"3046a6165538\", \"source_id\": \"s5\", \"page\": null, \"modality\": \"SHO" \
		"ULD\", \"requirement\": \"The LEN field should be 2.\", \"condition\": " \
		"\"\", \"cardinality\": [], \"values\": [\"should be 2\"], \"identifiers\":" \
		" [\"LEN\"], \"resolved\": false, \"unresolved_reason\": \"the store mar" \
		"ks this provision as needing review\", \"implication\": \"Unresolved" \
		" in the standard as stored: do not guess an implementation for i" \
		"t.\", \"origin\": \"CITED\", \"coverage_reason\": \"cited by the normati" \
		"ve pass\", \"source_relation\": \"\", \"originating\": \"\", \"applicabili" \
		"ty\": \"UNRESOLVED\", \"applicability_basis\": \"not assessed\", \"appli" \
		"cability_advisory\": \"\"}, {\"id\": \"C4\", \"provision\": \"Rule 8.4-10\"" \
		", \"instance_id\": \"Rule 8.4-10@1831c5f1e76f\", \"source_id\": \"s4\", " \
		"\"page\": null, \"modality\": \"SHALL\", \"requirement\": \"The CRC shall" \
		" be 16 bits.\", \"condition\": \"\", \"cardinality\": [], \"values\": [\"s" \
		"hall be 16\"], \"identifiers\": [\"CRC\"], \"resolved\": true, \"unresol" \
		"ved_reason\": \"\", \"implication\": \"Required: the implementation mu" \
		"st do what the provision states.\", \"origin\": \"CITED\", \"coverage_" \
		"reason\": \"cited by the normative pass\", \"source_relation\": \"\", \"" \
		"originating\": \"\", \"applicability\": \"UNRESOLVED\", \"applicability_" \
		"basis\": \"not assessed\", \"applicability_advisory\": \"\"}]}"

#define WANT_BRIEF \
		"Objective:\nImplement acks.\n\nNormative constraints (STD 1, constr" \
		"aint set ncs-b5082347fb26f413). They come from the bound standar" \
		"d; satisfy each one exactly as stated -- its force, its conditio" \
		"n and its counts:\nC1 [Rule 8.4-1, SHALL, When the Ack flag is se" \
		"t, the packet shall contain exactly four AckV entries and the fi" \
		"eld shall be set to 0x1F] When the Ack flag is set, the packet s" \
		"hall contain exactly four AckV entries and the field shall be se" \
		"t to 0x1F.\n   Required: the implementation must do what the prov" \
		"ision states. It applies only under its condition (When the Ack " \
		"flag is set, the packet shall contain exactly four AckV entries " \
		"and the field shall be set to 0x1F); do not apply it uncondition" \
		"ally. Keep the count exactly as stated: exactly four.\n   Values " \
		"as stated: shall be set to 0x1F.\nC2 [Permission 8.4-2, MAY] The " \
		"device may send bits 3-5 of SubType.\n   Permitted, not required:" \
		" the implementation must not make it mandatory, and must still w" \
		"ork when it is absent or not done.\n   Values as stated: bits 3-5" \
		".\nC3 [Rule 8.4-5, SHOULD] The LEN field should be 2.\n   Unresolv" \
		"ed in the standard as stored: do not guess an implementation for" \
		" it.\n   Values as stated: should be 2.\nC4 [Rule 8.4-10, SHALL] T" \
		"he CRC shall be 16 bits.\n   Required: the implementation must do" \
		" what the provision states.\n   Values as stated: shall be 16.\n\nE" \
		"vidence references: C1 = Rule 8.4-1; C2 = Permission 8.4-2; C3 =" \
		" Rule 8.4-5; C4 = Rule 8.4-10"

#define WANT_VERIFIER \
		"[{\"role\": \"system\", \"content\": \"You check source code against no" \
		"rmative constraints from a standard. You see the constraints and" \
		" the final source, nothing else. For each constraint give one st" \
		"atus:\\nSATISFIED - the final source does what the constraint req" \
		"uires, as stated.\\nVIOLATED - the final source contradicts it. I" \
		"n particular: a MAY made mandatory; a conditional requirement ap" \
		"plied without its condition; a count implemented differently fro" \
		"m how it is stated (exactly four is not at least four); a value," \
		" bit or identifier other than the stated one.\\nNOT_DEMONSTRATED " \
		"- the source shown neither shows it nor contradicts it.\\nNOT_APP" \
		"LICABLE - the change does not touch what the constraint governs." \
		"\\nAMBIGUOUS - the constraint itself cannot be read one way.\\nSAT" \
		"ISFIED and VIOLATED must cite evidence: the file, the line numbe" \
		"r and that line's exact text as shown. Answer with JSON only: {\\" \
		"\"constraints\\\": [{\\\"id\\\": \\\"C1\\\", \\\"status\\\": \\\"...\\\", \\\"reason\\" \
		"\": \\\"one sentence\\\", \\\"evidence\\\": [{\\\"file\\\": \\\"...\\\", \\\"line\\\"" \
		": 1, \\\"text\\\": \\\"...\\\"}]}]}\"}, {\"role\": \"user\", \"content\": \"Cons" \
		"traints:\\n[\\n {\\n  \\\"id\\\": \\\"C1\\\",\\n  \\\"provision\\\": \\\"Rule 8.4-" \
		"1\\\",\\n  \\\"modality\\\": \\\"SHALL\\\",\\n  \\\"requirement\\\": \\\"When the " \
		"Ack flag is set, the packet shall contain exactly four AckV entr" \
		"ies and the field shall be set to 0x1F.\\\",\\n  \\\"condition\\\": \\\"W" \
		"hen the Ack flag is set, the packet shall contain exactly four A" \
		"ckV entries and the field shall be set to 0x1F\\\",\\n  \\\"cardinali" \
		"ty\\\": [\\n   \\\"exactly four\\\"\\n  ],\\n  \\\"values\\\": [\\n   \\\"shall " \
		"be set to 0x1F\\\"\\n  ],\\n  \\\"identifiers\\\": [\\n   \\\"AckV\\\"\\n  ],\\" \
		"n  \\\"implication\\\": \\\"Required: the implementation must do what " \
		"the provision states. It applies only under its condition (When " \
		"the Ack flag is set, the packet shall contain exactly four AckV " \
		"entries and the field shall be set to 0x1F); do not apply it unc" \
		"onditionally. Keep the count exactly as stated: exactly four.\\\"," \
		"\\n  \\\"checks\\\": [\\n   \\\"Does the code apply this only When the A" \
		"ck flag is set, the packet shall contain exactly four AckV entri" \
		"es and the field shall be set to 0x1F? If it also applies it whe" \
		"n that condition does not hold, it has dropped the condition: VI" \
		"OLATED.\\\",\\n   \\\"Does every place that builds, checks or accepts" \
		" this keep 'exactly four' exactly? A different bound anywhere (m" \
		"ore, fewer, 'at least', 'at most', '>=', '<='): VIOLATED.\\\",\\n  " \
		" \\\"Is the value or position exactly as stated ('shall be set to " \
		"0x1F')? Any other value: VIOLATED.\\\"\\n  ]\\n },\\n {\\n  \\\"id\\\": \\\"" \
		"C2\\\",\\n  \\\"provision\\\": \\\"Permission 8.4-2\\\",\\n  \\\"modality\\\": \\" \
		"\"MAY\\\",\\n  \\\"requirement\\\": \\\"The device may send bits 3-5 of Su" \
		"bType.\\\",\\n  \\\"condition\\\": \\\"\\\",\\n  \\\"cardinality\\\": [],\\n  \\\"v" \
		"alues\\\": [\\n   \\\"bits 3-5\\\"\\n  ],\\n  \\\"identifiers\\\": [\\n   \\\"Su" \
		"bType\\\"\\n  ],\\n  \\\"implication\\\": \\\"Permitted, not required: the" \
		" implementation must not make it mandatory, and must still work " \
		"when it is absent or not done.\\\",\\n  \\\"checks\\\": [\\n   \\\"Is this" \
		" left optional everywhere -- is there no code path that requires" \
		" it, rejects its absence or always forces it? If something makes" \
		" it mandatory: VIOLATED.\\\",\\n   \\\"Is the value or position exact" \
		"ly as stated ('bits 3-5')? Any other value: VIOLATED.\\\"\\n  ]\\n }" \
		",\\n {\\n  \\\"id\\\": \\\"C3\\\",\\n  \\\"provision\\\": \\\"Rule 8.4-5\\\",\\n  \\\"" \
		"modality\\\": \\\"SHOULD\\\",\\n  \\\"requirement\\\": \\\"The LEN field shou" \
		"ld be 2.\\\",\\n  \\\"condition\\\": \\\"\\\",\\n  \\\"cardinality\\\": [],\\n  \\" \
		"\"values\\\": [\\n   \\\"should be 2\\\"\\n  ],\\n  \\\"identifiers\\\": [\\n  " \
		" \\\"LEN\\\"\\n  ],\\n  \\\"implication\\\": \\\"Unresolved in the standard " \
		"as stored: do not guess an implementation for it.\\\",\\n  \\\"checks" \
		"\\\": [\\n   \\\"Is the value or position exactly as stated ('should " \
		"be 2')? Any other value: VIOLATED.\\\"\\n  ]\\n },\\n {\\n  \\\"id\\\": \\\"" \
		"C4\\\",\\n  \\\"provision\\\": \\\"Rule 8.4-10\\\",\\n  \\\"modality\\\": \\\"SHAL" \
		"L\\\",\\n  \\\"requirement\\\": \\\"The CRC shall be 16 bits.\\\",\\n  \\\"con" \
		"dition\\\": \\\"\\\",\\n  \\\"cardinality\\\": [],\\n  \\\"values\\\": [\\n   \\\"s" \
		"hall be 16\\\"\\n  ],\\n  \\\"identifiers\\\": [\\n   \\\"CRC\\\"\\n  ],\\n  \\\"" \
		"implication\\\": \\\"Required: the implementation must do what the p" \
		"rovision states.\\\",\\n  \\\"checks\\\": [\\n   \\\"Is the value or posit" \
		"ion exactly as stated ('shall be 16')? Any other value: VIOLATED" \
		".\\\"\\n  ]\\n }\\n]\\n\\nFinal source:\\n=== a.c\\n    1| int x;\\n    2|" \
		" int y = 0x1F;\\n\\n=== b.c\\n    1| z\"}]"

#define WANT_CONFIRM \
		"[{\"role\": \"system\", \"content\": \"A first check claimed that sourc" \
		"e code violates a normative constraint from a standard. Decide w" \
		"hether that violation is real. The constraint is about the ident" \
		"ifiers, values, counts and condition it names: a bit, field or c" \
		"ase it does not name cannot violate it. What it names, it names " \
		"exactly -- and these ARE violations: a MAY made mandatory (the c" \
		"ode requires it, rejects its absence or always forces it); a con" \
		"ditional requirement applied when its condition does not hold; a" \
		" count different from the one stated anywhere it is built, check" \
		"ed or accepted (exactly four is not at least four); a value, bit" \
		" or identifier other than the stated one. Answer the constraint'" \
		"s checks, tracing the code paths that matter. CONFIRMED if the c" \
		"ode contradicts the constraint as stated; otherwise REFUTED. Ans" \
		"wer with JSON only: {\\\"verdict\\\": \\\"CONFIRMED\\\" or \\\"REFUTED\\\", " \
		"\\\"reason\\\": \\\"one or two sentences\\\"}.\"}, {\"role\": \"user\", \"cont" \
		"ent\": \"Constraint:\\n{\\n \\\"provision\\\": \\\"Permission 8.4-2\\\",\\n \\" \
		"\"modality\\\": \\\"MAY\\\",\\n \\\"requirement\\\": \\\"The device may send b" \
		"its 3-5 of SubType.\\\",\\n \\\"condition\\\": \\\"\\\",\\n \\\"cardinality\\\":" \
		" [],\\n \\\"values\\\": [\\n  \\\"bits 3-5\\\"\\n ],\\n \\\"identifiers\\\": [\\n" \
		"  \\\"SubType\\\"\\n ],\\n \\\"checks\\\": [\\n  \\\"Is this left optional ev" \
		"erywhere -- is there no code path that requires it, rejects its " \
		"absence or always forces it? If something makes it mandatory: VI" \
		"OLATED.\\\",\\n  \\\"Is the value or position exactly as stated ('bit" \
		"s 3-5')? Any other value: VIOLATED.\\\"\\n ]\\n}\\n\\nClaimed violatio" \
		"n:\\nit is wrong\\n\\nSource:\\n=== a.c\\n    1| int x;\\n    2| int y" \
		" = 0x1F;\"}]"

#define WANT_CANDIDATES \
		"{\"C1\": {\"candidate\": \"POSSIBLE_SATISFACTION\", \"interpretation\": " \
		"\"\", \"facts\": [], \"ungrounded\": 0, \"advisory\": \"\"}, \"C2\": {\"candi" \
		"date\": \"POSSIBLE_VIOLATION\", \"interpretation\": \"uses 0x1E\", \"fac" \
		"ts\": [{\"path\": \"a.c\", \"line\": 2, \"excerpt\": \"int y = 0x1F;\", \"di" \
		"gest\": \"a80070684a574fa5\", \"symbol\": \"\", \"observed\": \"\"}], \"ungr" \
		"ounded\": 2, \"advisory\": \"\"}, \"C3\": {\"candidate\": \"NO_FINDING\", \"" \
		"interpretation\": \"\", \"facts\": [], \"ungrounded\": 0, \"advisory\": \"" \
		"\"}, \"C4\": {\"candidate\": \"NO_FINDING\", \"interpretation\": \"\", \"fac" \
		"ts\": [], \"ungrounded\": 0, \"advisory\": \"\"}}"

#define WANT_STATUSES \
		"[[\"C1\", \"EVIDENCE_CONFLICT\", \"authoritative evidence disagrees: " \
		"project check b1 passed; pred says no\", [[\"a.c\", 2, \"int y\"]], \"" \
		"check:b1+predicate:VALUE_EQUALS\"], [\"C2\", \"NOT_DEMONSTRATED\", \"b" \
		"3 did not run; old pass -- on an earlier source state, stale; no" \
		"t independently established (the model check found a possible vi" \
		"olation: uses 0x1E)\", [[\"a.c\", 2, \"int y = 0x1F;\"]], \"none\"], [\"" \
		"C3\", \"AMBIGUOUS\", \"the store marks this provision as needing rev" \
		"iew\", [], \"packet\"], [\"C4\", \"NOT_DEMONSTRATED\", \"nothing in the " \
		"final source establishes it either way\", [], \"none\"]]"

#define WANT_STATUS \
		"EVIDENCE_CONFLICT"

#define WANT_REPORT \
		"{\"coverage\": \"INCOMPLETE\", \"coverage_reason\": \"no structural clo" \
		"sure was run\", \"cited\": 4, \"closure_added\": 0, \"not_applicable_e" \
		"xcluded\": 2, \"required\": 2, \"required_applicable\": 0, \"satisfied" \
		"\": 0, \"violated\": 0, \"not_demonstrated\": 0, \"ambiguous\": 0, \"con" \
		"flicts\": 1, \"unresolved_applicability\": 2}"

#define WANT_QUALIFY \
		"The change complies with the standard. *(compliance not establis" \
		"hed)* It is compliant. *(compliance not established)*\n# Complian" \
		"ce\nIt should conform."

#define WANT_NUMBERED \
		"    1| a\n    2| b\n    3| c"

#define ANSWER "See Rule 8.4-10, Permission 8.4-2, Observation 8.4-3, Rule 8.4-5 and source " \
	       "std-650fe01d1234aa."

/**
 * @brief Creates a provision record.
 *
 * @param kind          Printed kind.
 * @param ordinal       Ordinal in section 8.4.
 * @param source_id     Source id.
 * @param text          Text.
 * @param needs_review  Whether the store marks it for review.
 * @return The record.
 */

static struct provision_record *record(const char *kind, int64_t ordinal, const char *source_id,
				       const char *text, bool needs_review)
{
	struct provision_record *r =
		provision_record_new(&provision_key_new("8.4", kind, spv_int(ordinal))->base);

	r->source_id = source_id;
	r->text = text;
	r->needs_review = needs_review;

	return r;
}

/**
 * @brief Gives the records retrieval returned, keyed by printed label.
 *
 * @return Map from a label to its struct provision_record *.
 */

static struct sp_map *records(void)
{
	struct sp_map *map = sp_map_new();
	struct provision_record *r1 = record(
		"Rule", 1, "std-650fe01d1234aa",
		"When the Ack flag is set, the  packet shall contain exactly four AckV entries and "
		"the field shall be set to 0x1F.",
		false);

	r1->page = spv_int(3);
	sp_map_set(map, "Rule 8.4-10", record("Rule", 10, "s4", "The CRC shall be 16 bits.", false));
	sp_map_set(map, "Rule 8.4-1", r1);
	sp_map_set(map, "Permission 8.4-2",
		   record("Permission", 2, "s2", "The device may send bits 3-5 of SubType.", false));
	sp_map_set(map, "Observation 8.4-3",
		   record("Observation", 3, "s3", "The device must do it.", false));
	sp_map_set(map, "Rule 8.4-5", record("Rule", 5, "s5", "The LEN field should be 2.", true));

	return map;
}

/**
 * @brief Creates one piece of provider evidence.
 *
 * @param id        Constraint id.
 * @param provider  Provider.
 * @param kind      Predicate or binding.
 * @param status    What it establishes.
 * @param decisive  Whether it is decisive.
 * @param epoch     Source epoch.
 * @param reason    Why.
 * @return The evidence.
 */

static struct normative_evidence_evidence *evidence(const char *id, const char *provider,
						    const char *kind, const char *status,
						    bool decisive, const char *epoch,
						    const char *reason)
{
	struct normative_evidence_evidence *e = normative_evidence_evidence_new();

	e->constraint_id = id;
	e->provider = provider;
	e->kind = kind;
	e->status = status;
	e->decisive = decisive;
	e->source_epoch = epoch;
	e->reason = reason;

	return e;
}

/**
 * @brief Renders statuses as the reference prints them.
 *
 * @param statuses  Vector of struct constraint_status *.
 * @return JSON text of [id, status, reason, evidence, authority] lists.
 */

static char *statuses_json(const struct sp_vec *statuses)
{
	sp_val *list = spv_list();
	size_t i;

	for (i = 0; i < statuses->len; i++) {
		const struct constraint_status *s = static_cast<const struct constraint_status*>(statuses->items[i]);

		spv_append(list, spv_list_of(5, spv_str(s->constraint_id), spv_str(s->status),
					     spv_str(s->reason), s->evidence, spv_str(s->authority)));
	}

	return sp_json_dumps(list);
}

/**
 * @brief The packet, its brief and the requests built from it.
 */

static void test_packet(void)
{
	struct sp_map *recs = records(), *files = sp_map_new();
	struct normative_constraint_set *p;
	struct sp_vec *cited = normative_constraints_cited(recs, ANSWER);
	sp_val *labels = spv_list();
	size_t i;

	for (i = 0; i < cited->len; i++)
		spv_append(labels, spv_str(provision_identity_key_str(
					   ((struct provision_record *)cited->items[i])->key)));

	SP_EXPECT_STR(sp_json_dumps(labels), WANT_CITED);
	p = normative_constraints_build(recs, ANSWER, "STD", "1", "  Implement acks. ",
					NORMATIVE_CONSTRAINTS_CARRY_LIMIT);
	SP_EXPECT_STR(sp_json_dumps(normative_constraint_set_to_val(p)), WANT_PACKET);
	SP_EXPECT_STR(normative_constraints_brief(p), WANT_BRIEF);
	sp_map_set(files, "a.c", (void*)("int x;\nint y = 0x1F;\n"));
	sp_map_set(files, "b.c", (void*)("z"));
	SP_EXPECT_STR(sp_json_dumps(normative_constraints_verifier_messages(p, files)),
		      WANT_VERIFIER);
	sp_map_del(files, "b.c");
	SP_EXPECT_STR(sp_json_dumps(normative_constraints_confirmation_messages(
			      static_cast<const struct constraint*>(p->constraints->items[1]), "it is wrong", files)),
		      WANT_CONFIRM);
}

/**
 * @brief The check's answer as candidates, then adjudication and the verdict.
 */

static void test_adjudication(void)
{
	struct normative_constraint_set *p = normative_constraints_build(
		records(), ANSWER, "STD", "1", "  Implement acks. ", 12);
	struct sp_map *files = sp_map_new(), *cands;
	struct sp_vec *ev = sp_vec_new(), *statuses;
	sp_val *rendered = spv_dict();
	const char *answer =
		"noise {\"constraints\": [{\"id\": \"C2\", \"status\": \"violated\", \"reason\": "
		"\"uses 0x1E\", \"evidence\": [{\"file\": \"a.c\", \"line\": 2, \"text\": \"int  "
		"y = 0x1F;\"}, {\"file\": \"a.c\", \"line\": \"40\", \"text\": \"int y\"}, "
		"{\"file\": \"b.c\", \"text\": \"nothing\"}]}, {\"id\": \"C1\", \"status\": "
		"\"SATISFIED\"}]} tail";
	struct normative_evidence_evidence *pred;
	size_t i;

	sp_map_set(files, "a.c", (void*)("int x;\nint y = 0x1F;\n"));
	cands = normative_constraints_read_candidates(p, answer, files);

	for (i = 0; i < cands->len; i++)
		spv_set(rendered, cands->entries[i].key,
			candidate_finding_to_val(static_cast<const struct candidate_finding*>(cands->entries[i].value)));

	SP_EXPECT_STR(sp_json_dumps(rendered), WANT_CANDIDATES);
	pred = evidence("C1", "predicate", "VALUE_EQUALS", "VIOLATED", true, "E1", "pred says no");
	spv_append(pred->facts, spv_list_of(3, spv_str("a.c"), spv_int(2), spv_str("int y")));
	sp_vec_push(ev, evidence("C1", "check", "b1", "SATISFIED", true, "E1",
				 "project check b1 passed"));
	sp_vec_push(ev, pred);
	sp_vec_push(ev, evidence("C2", "check", "b2", "SATISFIED", true, "E0", "old pass"));
	sp_vec_push(ev, evidence("C2", "check", "b3", "NOT_DEMONSTRATED", false, "E1",
				 "b3 did not run"));
	sp_vec_push(ev, evidence("C3", "check", "b4", "SATISFIED", true, "E1", "b4 passed"));
	statuses = normative_constraints_adjudicate(p, cands, files, ev, "E1");
	SP_EXPECT_STR(statuses_json(statuses), WANT_STATUSES);
	SP_EXPECT_STR(normative_constraints_normative_status(p, statuses), WANT_STATUS);
	SP_EXPECT_STR(sp_json_dumps(normative_constraints_coverage_report(p, statuses, 2)),
		      WANT_REPORT);
}

/**
 * @brief Formatting helpers and the composite verdict.
 */

static void test_text(void)
{
	SP_EXPECT_STR(normative_constraints_qualify("The change complies with the standard. It is "
						    "✓ compliant.\n# Compliance\nIt should "
						    "conform.",
						    "NOT_DEMONSTRATED"),
		      WANT_QUALIFY);
	SP_EXPECT_STR(normative_constraints_numbered("a\nb\r\nc"), WANT_NUMBERED);
	SP_EXPECT_STR(normative_constraints_composite("VERIFIED", "SATISFIED"),
		      "VERIFIED + COMPLIANT");
	SP_EXPECT_STR(normative_constraints_composite("X", "SATISFIED"),
		      "COMPLIANT BUT IMPLEMENTATION UNVERIFIED");
	SP_EXPECT_STR(sp_json_dumps(normative_constraints_json_of("x {bad} y")), "{}");
	SP_EXPECT_STR(sp_json_dumps(normative_constraints_json_of("{\"a\": 1}")), "{\"a\": 1}");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_packet);
	SP_RUN(test_adjudication);
	SP_RUN(test_text);

	return sp_test_report();
}
