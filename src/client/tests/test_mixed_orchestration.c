/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the parts of a mixed turn that do not need a model: the answer it
 * renders, how the normative pass ended, and the final files of a change.
 * The expected values are the reference implementation's output.
 */

#include <client/agent/integration/agent_context.h>
#include <client/completion/agent_finalization.h>
#include <client/normative/mixed/mixed_orchestration.h>
#include <client/normative/normative_constraints.h>
#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_test.h>
#include <client/standard/standard_answer_policy.h>
#include <client/standard/standard_schema.h>

/**
 * @brief Builds a constraint with the fields the answer shows.
 *
 * @param id           Constraint id.
 * @param provision    Printed key.
 * @param modality     SHALL, SHOULD or MAY.
 * @param requirement  The provision's words.
 * @return The constraint.
 */

static struct constraint *constraint_of(const char *id, const char *provision,
					const char *modality, const char *requirement)
{
	struct constraint *item = constraint_new();

	item->constraint_id = id;
	item->provision = provision;
	item->instance_id = id;
	item->source_id = "s";
	item->page = spv_int(1);
	item->modality = modality;
	item->requirement = requirement;

	return item;
}

/**
 * @brief The verdict, coverage and per-constraint lines of the final answer.
 */

static void test_render(void)
{
	struct normative_constraint_set *packet = normative_constraint_set_new();
	struct mixed_record *record = mixed_record_new();
	struct standard_binding binding = { 0 };
	struct constraint_status *status = constraint_status_new();
	struct constraint *first = constraint_of("C1", "Rule 1.2-3", "SHALL", "It shall be 3.");
	struct constraint *second = constraint_of("C2", "Rule 1.2-4", "MAY", "It may be.");

	first->condition = "when x is set";
	second->origin = "CLOSURE";
	second->source_relation = "SAME_TABLE";
	second->applicability = "APPLICABLE";
	packet->set_id = "set1";
	packet->standard_id = "EX";
	packet->revision = "1.0";
	packet->objective = "obj";
	packet->coverage_reason = "partial";
	sp_vec_push(packet->constraints, first);
	sp_vec_push(packet->constraints, second);
	status->constraint_id = "C1";
	status->status = "VIOLATED";
	status->reason = "it is 4";
	status->authority = "predicate:VALUE_EQUALS";
	status->evidence = spv_list_of(3,
		spv_list_of(3, spv_str("a.c"), spv_int(3), spv_str("x")),
		spv_list_of(3, spv_str("b.c"), spv_int(4), spv_str("y")),
		spv_list_of(3, spv_str("c.c"), spv_int(5), spv_str("z")));
	record->packet = packet;
	sp_vec_push(record->statuses, status);
	record->implementation = "VERIFIED";
	record->normative = normative_constraints_normative_status(packet, record->statuses);
	record->verdict = "V";
	record->repaired = true;
	binding.standard_id = "EX";
	binding.revision = "1.0";

	SP_EXPECT_STR(record->normative, "NOT_DEMONSTRATED");
	SP_EXPECT_STR(mixed_orchestrator_render(record, &binding, "Done."),
		      "**MIXED VERDICT: V** — EX 1.0, constraint set set1 (2 constraint(s); "
		      "compliance is judged against these only).\nCoverage: INCOMPLETE — 1 cited, 1 "
		      "added by the document's structure, 0 excluded as not applicable (partial).\n"
		      "Required: 1 — applicable 0 (satisfied 0, violated 0, not demonstrated 0), "
		      "applicability unresolved 1, evidence conflicts 0.\n- C1 Rule 1.2-3 (SHALL, "
		      "when x is set; applicability UNRESOLVED): VIOLATED — it is 4 [a.c:3, b.c:4]\n"
		      "- C2 Rule 1.2-4 (MAY; applicability APPLICABLE; added: SAME_TABLE): "
		      "NOT_DEMONSTRATED\nImplementation evidence: VERIFIED. Normative: "
		      "NOT_DEMONSTRATED. One repair cycle ran.\n\nDone.");
}

/**
 * @brief The three ways the normative pass can end.
 */

static void test_prepass_outcome(void)
{
	struct agent_context *context = SP_NEW(struct agent_context);
	struct agent_result *result = SP_NEW(struct agent_result);
	struct normative_constraint_set *packet = normative_constraint_set_new();
	struct standard_answer_policy *policy = SP_NEW(struct standard_answer_policy);
	const char *why;

	result->final_response = "Rule 1-1 says so.";
	result->terminal_reason = RUNTIME_TERMINAL_REASON_COMPLETED;
	SP_EXPECT_STR(mixed_orchestration_prepass_outcome(context, result, packet, &why),
		      "ANSWERED");
	SP_EXPECT_STR(why, "");

	policy->claims_fired = true;
	context->standard_policy = policy;
	SP_EXPECT_STR(mixed_orchestration_prepass_outcome(context, result, packet, &why),
		      "WITHHELD");
	SP_EXPECT_STR(why, "the normative pass's answer was withheld: the retrieved evidence "
		      "does not support it");

	result->terminal_reason = RUNTIME_TERMINAL_REASON_MODEL_FAILURE;
	SP_EXPECT_STR(mixed_orchestration_prepass_outcome(context, result, packet, &why),
		      "FAILED");
	SP_EXPECT_STR(why, "the normative pass did not complete: it ended model_failure");

	context->finalization = finalization_new();
	context->finalization->state = AGENT_FINALIZATION_FAILED;
	context->finalization->reason = "no answer";
	SP_EXPECT_STR(mixed_orchestration_prepass_outcome(context, result, packet, &why),
		      "FAILED");
	SP_EXPECT_STR(why, "the normative pass did not complete: no answer");
}

/**
 * @brief Runs a command in a directory, for the repository fixture.
 *
 * @param dir    Working directory.
 * @param shell  Shell command.
 */

static void run_in(const char *dir, const char *shell)
{
	struct sp_proc_opts opts = { 0 };

	opts.cwd = dir;
	opts.shell = true;
	opts.capture_output = true;
	sp_proc_run(sp_strv_of(shell, NULL), &opts);
}

/**
 * @brief Tracked changes and new files, generated paths left out.
 */

static void test_final_files(void)
{
	const char *root = sp_fs_mkdtemp("mixed", "", NULL);
	struct sp_map *files;

	run_in(root, "git init -q . && git config user.email t@t && git config user.name t && "
		     "printf 'int a = 1;\\n' > a.c && printf 'x\\n' > same.c && git add . && "
		     "git commit -qm init && printf 'int a = 2;\\n' > a.c && printf 'Y = 3\\n' > b.txt"
		     " && mkdir node_modules && printf 'zz' > node_modules/x.js");
	files = mixed_orchestration_final_files(root);
	SP_EXPECT_STR(sp_join("|", sp_map_keys(files)), "a.c|b.txt");
	SP_EXPECT_STR(sp_map_get(files, "a.c"), "int a = 2;\n");
	run_in(root, "rm -rf .git a.c b.txt same.c node_modules");
	SP_EXPECT_INT(sp_map_len(mixed_orchestration_final_files(root)), 0);
}

/**
 * @brief Runs every check of this file.
 *
 * @return 0 when they all pass, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_render);
	SP_RUN(test_prepass_outcome);
	SP_RUN(test_final_files);

	return sp_test_report();
}
