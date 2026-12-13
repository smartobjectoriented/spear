/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the working state: a log written by the reference harness is
 * restored, reduced to the same derived state and written back byte for byte.
 */

#include <common/sp_test.h>
#include <client/task/working_state.h>

/* An event log covering plans, files, actions, failures, verifications and reviews. */

#define LOG \
	"{\"events\": [{\"data\": {\"max_model_rounds\": 5, \"max_tool_actions\": 9, \"ob" \
	"jective\": \"Fix the bug \xC3\xA9\"}, \"event_id\": \"stateevt_b53628e8abb74da3a" \
	"af3e29860c4c786\", \"event_type\": \"task_started\", \"monotonic_ns\": 313015135" \
	"049237, \"source\": \"user\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-13T1" \
	"0:11:23.864+00:00\"}, {\"data\": {\"constraint\": \"no deps\"}, \"event_id\": \"" \
	"stateevt_0c2004fa0dbc42fe9cbb4787757784a2\", \"event_type\": \"constraint_record" \
	"ed\", \"monotonic_ns\": 313015135108951, \"source\": \"user\", \"task_id\": \"t1" \
	"\", \"timestamp\": \"2026-12-13T10:11:23.864+00:00\"}, {\"data\": {\"criterion\"" \
	": \"tests pass\"}, \"event_id\": \"stateevt_c78bfb8ac54e40288fe7c6bef88aeb33\", " \
	"\"event_type\": \"acceptance_criterion_recorded\", \"monotonic_ns\": 31301513513" \
	"2360, \"source\": \"user\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-13T10:" \
	"11:23.864+00:00\"}, {\"data\": {\"description\": \"read\", \"step_id\": \"s1\"}," \
	" \"event_id\": \"stateevt_3a022cb74d32419bbe2b63ba5949dc2a\", \"event_type\": \"" \
	"plan_step_added\", \"monotonic_ns\": 313015135148016, \"source\": \"harness\", \"" \
	"task_id\": \"t1\", \"timestamp\": \"2026-12-13T10:11:23.864+00:00\"}, {\"data\":" \
	" {\"dependencies\": [\"s1\"], \"description\": \"edit\", \"requires_evidence\": " \
	"true, \"step_id\": \"s2\"}, \"event_id\": \"stateevt_f95094bf0c374c3d956ef9bd7b4" \
	"f671a\", \"event_type\": \"plan_step_added\", \"monotonic_ns\": 313015135169669," \
	" \"source\": \"harness\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-13T10:11" \
	":23.864+00:00\"}, {\"data\": {\"round_number\": 1}, \"event_id\": \"stateevt_9c3" \
	"716162a264c6980fecb6a5b0517d6\", \"event_type\": \"round_started\", \"monotonic_" \
	"ns\": 313015135191452, \"source\": \"harness\", \"task_id\": \"t1\", \"timestamp" \
	"\": \"2026-12-13T10:11:23.864+00:00\"}, {\"data\": {\"action_id\": \"m1\", \"kin" \
	"d\": \"model\", \"name\": \"turn\", \"observed_status\": \"ok\", \"output_chars\"" \
	": 5, \"round_number\": 1}, \"event_id\": \"stateevt_020ee88401a6407dae1ed98d4178" \
	"f36b\", \"event_type\": \"action_succeeded\", \"monotonic_ns\": 313015135206567," \
	" \"source\": \"harness\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-13T10:11" \
	":23.864+00:00\"}, {\"data\": {\"action_id\": \"a1\", \"kind\": \"tool\", \"name\"" \
	": \"read\", \"observed_status\": \"ok\", \"output_chars\": 10, \"round_number\":" \
	" 1}, \"event_id\": \"stateevt_a48e2d53cab4436684c33a203ce332d7\", \"event_type\"" \
	": \"action_succeeded\", \"monotonic_ns\": 313015135228335, \"source\": \"tool_ru" \
	"ntime\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-13T10:11:23.864+00:00\"}," \
	" {\"data\": {\"action_id\": \"a1\", \"path\": \"src/a.c\"}, \"event_id\": \"stat" \
	"eevt_5e0cda51f12a4ea78ee6d76d3951a018\", \"event_type\": \"file_read\", \"monoto" \
	"nic_ns\": 313015135250818, \"source\": \"tool_runtime\", \"task_id\": \"t1\", \"" \
	"timestamp\": \"2026-12-13T10:11:23.864+00:00\"}, {\"data\": {\"status\": \"activ" \
	"e\", \"step_id\": \"s1\"}, \"event_id\": \"stateevt_fa23ac26d19b4b7d85201009c623" \
	"26a9\", \"event_type\": \"plan_step_updated\", \"monotonic_ns\": 313015135267766" \
	", \"source\": \"harness\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-13T10:1" \
	"1:23.864+00:00\"}, {\"data\": {\"evidence_action_ids\": [\"a1\"], \"status\": \"" \
	"completed\", \"step_id\": \"s1\"}, \"event_id\": \"stateevt_561d98afa1b34e0f8cad" \
	"c04a16f87afc\", \"event_type\": \"plan_step_updated\", \"monotonic_ns\": 3130151" \
	"35297947, \"source\": \"tool_runtime\", \"task_id\": \"t1\", \"timestamp\": \"20" \
	"26-12-13T10:11:23.864+00:00\"}, {\"data\": {\"action_id\": \"c1\", \"exit_code\"" \
	": 2, \"kind\": \"command\", \"name\": \"make\", \"observed_status\": \"failed\"," \
	" \"summary\": \"build broke\"}, \"event_id\": \"stateevt_ffa2e76bc8a64711841cc9c" \
	"0eb163e10\", \"event_type\": \"action_failed\", \"monotonic_ns\": 31301513532745" \
	"0, \"source\": \"tool_runtime\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-1" \
	"3T10:11:23.864+00:00\"}, {\"data\": {\"action_id\": \"a2\", \"kind\": \"tool\", " \
	"\"name\": \"write\", \"observed_status\": \"ok\"}, \"event_id\": \"stateevt_4bd8" \
	"31f79529496f8a1576817e9aa216\", \"event_type\": \"action_succeeded\", \"monotoni" \
	"c_ns\": 313015135358617, \"source\": \"tool_runtime\", \"task_id\": \"t1\", \"ti" \
	"mestamp\": \"2026-12-13T10:11:23.864+00:00\"}, {\"data\": {\"action_id\": \"a2\"" \
	", \"path\": \"src/a.c\"}, \"event_id\": \"stateevt_b55daa4222f3415fafe91ec65f338" \
	"9f3\", \"event_type\": \"file_modified\", \"monotonic_ns\": 313015135378254, \"s" \
	"ource\": \"tool_runtime\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-13T10:1" \
	"1:23.864+00:00\"}, {\"data\": {\"action_id\": \"a2\", \"path\": \"src/b.c\"}, \"" \
	"event_id\": \"stateevt_385b57746af34c599dbf65917252279a\", \"event_type\": \"fil" \
	"e_created\", \"monotonic_ns\": 313015135394512, \"source\": \"tool_runtime\", \"" \
	"task_id\": \"t1\", \"timestamp\": \"2026-12-13T10:11:23.864+00:00\"}, {\"data\":" \
	" {\"file_path\": \"src/a.c\", \"summary\": \"found it\"}, \"event_id\": \"statee" \
	"vt_d9271e235aa142e4bf93039fd647e770\", \"event_type\": \"discovery_recorded\", \"" \
	"monotonic_ns\": 313015135409035, \"source\": \"harness\", \"task_id\": \"t1\", \"" \
	"timestamp\": \"2026-12-13T10:11:23.864+00:00\"}, {\"data\": {\"rationale\": \"be" \
	"cause\", \"summary\": \"do X\"}, \"event_id\": \"stateevt_06dabfce6a384707a00e5c" \
	"f91f4cdcd9\", \"event_type\": \"decision_recorded\", \"monotonic_ns\": 313015135" \
	"424265, \"source\": \"model\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-13T" \
	"10:11:23.864+00:00\"}, {\"data\": {\"action_id\": \"c1\", \"executed\": true, \"" \
	"kind\": \"test\", \"outcome\": \"failed\", \"summary\": \"2 failures\", \"verifi" \
	"cation_id\": \"v1\"}, \"event_id\": \"stateevt_573897757f0e45caa53e49788bee343c\"" \
	", \"event_type\": \"verification_recorded\", \"monotonic_ns\": 313015135439388, " \
	"\"source\": \"tool_runtime\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-13T1" \
	"0:11:23.864+00:00\"}, {\"data\": {}, \"event_id\": \"stateevt_75723fbe1aa3491a81" \
	"2f4cf79db40b3a\", \"event_type\": \"retry_recorded\", \"monotonic_ns\": 31301513" \
	"5467704, \"source\": \"harness\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-" \
	"13T10:11:23.864+00:00\"}, {\"data\": {\"description\": \"edit better\", \"reason" \
	"\": \"scope\", \"step_id\": \"s2\"}, \"event_id\": \"stateevt_49d03954d2a94287bd" \
	"372e75a27f80f2\", \"event_type\": \"plan_step_revised\", \"monotonic_ns\": 31301" \
	"5135480050, \"source\": \"harness\", \"task_id\": \"t1\", \"timestamp\": \"2026-" \
	"12-13T10:11:23.864+00:00\"}, {\"data\": {\"round_number\": 2}, \"event_id\": \"s" \
	"tateevt_33b94e5f3e4b4beea108d28cc2c35cd2\", \"event_type\": \"round_started\", \"" \
	"monotonic_ns\": 313015135504692, \"source\": \"harness\", \"task_id\": \"t1\", \"" \
	"timestamp\": \"2026-12-13T10:11:23.864+00:00\"}, {\"data\": {\"executed\": true," \
	" \"kind\": \"test\", \"outcome\": \"passed\", \"verification_id\": \"v2\"}, \"ev" \
	"ent_id\": \"stateevt_7db081c010344b0290eb74815a760f1a\", \"event_type\": \"verif" \
	"ication_recorded\", \"monotonic_ns\": 313015135519049, \"source\": \"tool_runtim" \
	"e\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-13T10:11:23.864+00:00\"}, {\"" \
	"data\": {\"blocking_count\": 0, \"mutation_generation\": 1, \"review_id\": \"r1\"" \
	", \"verdict\": \"accept\"}, \"event_id\": \"stateevt_0e09bf65fa254c60964427568cd" \
	"c9113\", \"event_type\": \"review_recorded\", \"monotonic_ns\": 313015135541697," \
	" \"source\": \"harness\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-13T10:11" \
	":23.864+00:00\"}, {\"data\": {\"checkpoint_id\": \"ck\", \"status\": \"open\"}, " \
	"\"event_id\": \"stateevt_84c4bdd05a5041838cdb7eb43fe61388\", \"event_type\": \"c" \
	"heckpoint_recorded\", \"monotonic_ns\": 313015135561048, \"source\": \"harness\"" \
	", \"task_id\": \"t1\", \"timestamp\": \"2026-12-13T10:11:23.864+00:00\"}, {\"dat" \
	"a\": {\"checkpoint_id\": \"ck\", \"status\": \"final\"}, \"event_id\": \"stateev" \
	"t_e95b1545d4f144f8804d8b83472d3c4f\", \"event_type\": \"checkpoint_status_update" \
	"d\", \"monotonic_ns\": 313015135573620, \"source\": \"harness\", \"task_id\": \"" \
	"t1\", \"timestamp\": \"2026-12-13T10:11:23.864+00:00\"}, {\"data\": {}, \"event_" \
	"id\": \"stateevt_e58954e6c2d94a0cb9198e4c62e693b8\", \"event_type\": \"budget_re" \
	"ached\", \"monotonic_ns\": 313015135585096, \"source\": \"harness\", \"task_id\"" \
	": \"t1\", \"timestamp\": \"2026-12-13T10:11:23.864+00:00\"}, {\"data\": {\"summa" \
	"ry\": \"done\"}, \"event_id\": \"stateevt_af8a344c732948dd9241e67d83c1ca3d\", \"" \
	"event_type\": \"task_completed\", \"monotonic_ns\": 313015135597178, \"source\":" \
	" \"harness\", \"task_id\": \"t1\", \"timestamp\": \"2026-12-13T10:11:23.864+00:0" \
	"0\"}], \"schema_version\": 1, \"task_id\": \"t1\"}"

/**
 * @brief Restores a log changed by a JSON patch and checks the error.
 *
 * @param log      The serialised state to restore.
 * @param message  The SerializationError message expected.
 */

static void expect_refused(const char *log, const char *message)
{
	SP_EXPECT(working_state_from_json(log) == NULL);
	SP_EXPECT(sp_err_is(&SerializationError));
	SP_EXPECT_STR(sp_err_msg(), message);
	sp_err_clear();
}

/**
 * @brief The restored log reduces to the reference state and round-trips.
 */

static void test_round_trip(void)
{
	struct working_state *state = working_state_from_json(LOG);
	struct sp_strv *failures;

	SP_EXPECT(state != NULL);
	if (!state)
		return;

	SP_EXPECT_STR(working_state_to_json(state), LOG);
	SP_EXPECT_INT(state->model_rounds, 1);
	SP_EXPECT_INT(state->tool_actions, 3);
	SP_EXPECT_INT(state->command_actions, 1);
	SP_EXPECT_INT(state->mutation_generation, 1);
	SP_EXPECT_INT(working_state_unresolved_failures(state)->len, 2);
	SP_EXPECT_STR(verification_outcome_str(working_state_verification_outcome(state)),
		      "passed");
	SP_EXPECT_STR(terminal_status_str(state->terminal_status), "completed");
	SP_EXPECT_STR(sp_join(",", sp_set_sorted(working_state_relevant_files(state))),
		      "src/a.c,src/b.c");
	SP_EXPECT(working_state_current_review_accepted(state));

	failures = sp_map_keys(state->failures);
	sp_strv_sort(failures);
	SP_EXPECT_STR(sp_join(",", failures), "failure:c1,verification:v1");
}

/**
 * @brief Logs that break an invariant are refused with the reference messages.
 */

static void test_refused(void)
{
	sp_val *raw = sp_json_loads(LOG);
	sp_val *events = spv_get(raw, "events");
	sp_val *bad;

	bad = spv_deepcopy(raw);
	spv_append(spv_get(bad, "events"), spv_deepcopy(spv_at(events, -1)));
	expect_refused(sp_json_dumps(bad),
		       sp_cat("could not restore working state: duplicate state event: ",
			      spv_get_str(spv_at(events, -1), "event_id"), NULL));

	bad = spv_deepcopy(raw);
	spv_set(spv_get(spv_at(spv_get(bad, "events"), 3), "data"), "dependencies",
		spv_list_of(1, spv_str("zz")));
	expect_refused(sp_json_dumps(bad), "could not restore working state: plan dependencies "
					   "must reference earlier steps");

	bad = spv_deepcopy(raw);
	spv_set(bad, "schema_version", spv_bool(true));
	expect_refused(sp_json_dumps(bad), "unsupported working state schema: True");

	expect_refused("{bad", "invalid working state JSON: Expecting property name enclosed in "
			       "double quotes: line 1 column 2 (char 1)");

	bad = spv_deepcopy(raw);
	spv_set_str(spv_at(spv_get(bad, "events"), 1), "source", "model");
	expect_refused(sp_json_dumps(bad),
		       "could not restore working state: constraints must originate from the user");

	bad = spv_deepcopy(raw);
	spv_del(spv_at(spv_get(bad, "events"), 2), "event_id");
	expect_refused(sp_json_dumps(bad), "malformed state event: 'event_id'");
}

/**
 * @brief Runs the working state tests.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_round_trip);
	SP_RUN(test_refused);

	return sp_test_report();
}
