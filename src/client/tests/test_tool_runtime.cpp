/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the audit records: command summaries and the record's fields. */

#include <client/harness/sandbox/tool_runtime.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief Records one mutation and reads the record back.
 *
 * @param log      Log file.
 * @param command  Command line, or NULL.
 * @return The record as a dict.
 */

static sp_val *record(const char *log, const char *command)
{
	AuditLogger *logger = AuditLogger::create(log);
	Workspace *ws = Workspace::create("/srv/a", false, NULL);
	struct audit_logger_record_mutation_opts opts = { 0 };
	ToolResult *result = ToolResult::create("ok", "done");
	Strv *lines;

	opts.command = command;
	opts.paths = Strv::of("sub/f", "/elsewhere/g", NULL);
	opts.granted_capabilities = Set::of("network", "filesystem:read", NULL);
	SP_EXPECT_INT(logger->record_mutation("write_file", EXECUTION_MODE_AUTO, ws,
						   NULL, result, &opts),
		      0);
	lines = sp_fs_read_lines(log, false);

	return sp_json_loads(lines->items[lines->len - 1]);
}

/**
 * @brief Secrets and leading assignments never reach the summary.
 */

static void test_command_summary(void)
{
	char *dir = sp_fs_mkdtemp("audit-", NULL, NULL);
	char *log = sp_path_div(dir, "logs", "audit.jsonl", NULL);

	SP_EXPECT_STR(spv_get_str(record(log, "API_KEY=abc make -j4 all"), "command"),
		      "make (2 args)");
	SP_EXPECT(!spv_get(record(log, "FOO=1 BAR=2"), "command"));
	SP_EXPECT(!spv_get(record(log, ""), "command"));
	SP_EXPECT_STR(spv_get_str(record(log, "echo \"unterminated"), "command"),
		      "[complex command]");
	SP_EXPECT_STR(spv_get_str(record(log, "token = xyz /usr/bin/gcc a b"), "command"),
		      "gcc (2 args)");
	SP_EXPECT_STR(spv_get_str(record(log, "password=h\xC3\xA9llo ./run.sh x"), "command"),
		      "run.sh (1 args)");
	SP_EXPECT_STR(spv_get_str(record(log, "Secret=1 ls"), "command"), "ls (0 args)");
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Paths are labelled or rejected, capabilities sorted, keys sorted.
 */

static void test_record_fields(void)
{
	char *dir = sp_fs_mkdtemp("audit-", NULL, NULL);
	char *log = sp_path_div(dir, "audit.jsonl", NULL);
	sp_val *rec = record(log, NULL);
	Strv *lines = sp_fs_read_lines(log, false);

	SP_EXPECT_STR(sp_json_dumps(spv_get(rec, "paths")), "[\"sub/f\", \"[rejected path]\"]");
	SP_EXPECT_STR(sp_json_dumps(spv_get(rec, "granted_capabilities")),
		      "[\"filesystem:read\", \"network\"]");
	SP_EXPECT_STR(spv_get_str(rec, "workspace"), ".");
	SP_EXPECT(!spv_get(rec, "execution_profile"));
	SP_EXPECT(sp_startswith(lines->items[0],
				"{\"action\": \"write_file\", \"approved\": null"));
	SP_EXPECT(sp_endswith(spv_get_str(rec, "ts"), "+00:00"));
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_command_summary);
	SP_RUN(test_record_fields);

	return sp_test_report();
}
