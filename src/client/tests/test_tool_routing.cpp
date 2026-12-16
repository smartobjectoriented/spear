/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of cli/tool_routing: the projection of a router result into the
 * coding core's audit record. Expected values are the reference output for
 * the same inputs.
 */

#include <common/sp_test.h>

#include <client/agent/host.h>
#include <client/cli/tool_routing.h>
#include <client/harness/tool_router.h>

/**
 * @brief Builds a router result as the projection checks need it.
 *
 * @param name       Tool name.
 * @param status     How the call ended.
 * @param success    The router's verdict.
 * @param metadata   The result's metadata.
 * @param affected   Affected paths, or NULL.
 * @param exit_code  The exit code, or NULL.
 * @return The envelope.
 */

static ToolResultEnvelope *envelope(const char *name, enum tool_result_status status,
					     bool success, sp_val *metadata,
					     Strv *affected, sp_val *exit_code)
{
	ToolResultEnvelope *e = ToolResultEnvelope::create();

	e->tool_call_id = "c1";
	e->action_id = "a1";
	e->tool_name = name;
	e->success = success;
	e->status = status;
	e->text = "full";
	e->model_content = "shown";
	e->category = "command";
	e->exit_code = exit_code;
	e->metadata = metadata;
	e->affected_paths = affected ? affected : Strv::create();
	e->read_paths = Strv::of("r", NULL);

	return e;
}

/**
 * @brief The record follows the observed effect, not the router's verdict alone.
 */

static void test_envelope_to_record(void)
{
	ToolRecord *rec;

	rec = tool_routing_envelope_to_record(
		envelope("terminal", TOOL_RESULT_STATUS_OK, true, spv_dict(), NULL, spv_int(0)),
		spv_dict_of("command", spv_str("ls"), NULL));
	SP_EXPECT(rec->ok && !rec->refused && !rec->timed_out);
	SP_EXPECT_STR(rec->command, "ls");
	SP_EXPECT_STR(rec->result, "shown");
	SP_EXPECT_INT(spv_as_int(rec->exit_code, -1), 0);

	rec = tool_routing_envelope_to_record(
		envelope("write_file", TOOL_RESULT_STATUS_OK, true,
			 spv_dict_of("mutation_effect", spv_str("noop"), NULL), Strv::of("a", NULL),
			 NULL),
		spv_dict_of("path", spv_str("a"), NULL));
	SP_EXPECT(rec->ok);
	SP_EXPECT_INT(rec->changed_paths->len, 0);
	SP_EXPECT(rec->command == NULL);

	rec = tool_routing_envelope_to_record(
		envelope("write_file", TOOL_RESULT_STATUS_OK, true,
			 spv_dict_of("mutation_effect", spv_str("partial"), "mutation_path",
				     spv_str("/w/p"), NULL),
			 NULL, NULL),
		spv_dict());
	SP_EXPECT(!rec->ok);
	SP_EXPECT_STR(sp_join(",", rec->changed_paths), "/w/p");

	rec = tool_routing_envelope_to_record(
		envelope("patch", TOOL_RESULT_STATUS_OK, true,
			 spv_dict_of("mutation_observed", spv_bool(true), NULL),
			 Strv::of("x", "y", NULL), NULL),
		spv_dict());
	SP_EXPECT(rec->ok);
	SP_EXPECT_STR(sp_join(",", rec->changed_paths), "x,y");
	SP_EXPECT_STR(sp_join(",", rec->read_paths), "r");

	rec = tool_routing_envelope_to_record(
		envelope("terminal", TOOL_RESULT_STATUS_DENIED, false, spv_dict(), NULL, NULL),
		spv_dict_of("command", spv_int(5), NULL));
	SP_EXPECT(!rec->ok && rec->refused);
	SP_EXPECT(rec->command == NULL);

	rec = tool_routing_envelope_to_record(
		envelope("terminal", TOOL_RESULT_STATUS_TIMEOUT, false,
			 spv_dict_of("mutation_recovery_failed", spv_int(1), NULL), NULL,
			 spv_int(124)),
		spv_dict_of("command", spv_str("sleep 9"), NULL));
	SP_EXPECT(!rec->ok && !rec->refused && rec->timed_out);
	SP_EXPECT_STR(rec->command, "sleep 9");
	SP_EXPECT_INT(rec->changed_paths->len, 0);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_envelope_to_record);

	return sp_test_report();
}
