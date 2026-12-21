/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the /finetune parser. The expected commands and refusals are the
 * reference output for the same lines.
 */

#include <client/cli/finetune_commands.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief Renders a parsed command on one line.
 *
 * @param text  The /finetune line.
 * @return "action method force job lines remote", or "!! " and the refusal.
 */

static const char *parsed(const char *text)
{
	FinetuneCommand *command = finetune_commands_parse_finetune_command(text);
	const char *shown;

	if (!command) {
		shown = sp_fmt("!! %s", sp_err_is(&FinetuneCommandError) ? sp_err_msg() :
									   sp_err_format());
		sp_err_clear();

		return shown;
	}

	return sp_fmt("%s %s %d %s %lld %d", command->action, command->method, command->force,
		      command->job_id ? command->job_id : "None", (long long)command->lines,
		      command->remote);
}

/**
 * @brief The lines the parser accepts, with every field of the result.
 */

static void test_accepted(void)
{
	SP_EXPECT_STR(parsed("/finetune"), "help sft 0 None 100 0");
	SP_EXPECT_STR(parsed("/finetune --help extra"), "help sft 0 None 100 0");
	SP_EXPECT_STR(parsed("/finetune status"), "status sft 0 None 100 0");
	SP_EXPECT_STR(parsed("/finetune doctor --remote"), "doctor sft 0 None 100 1");
	SP_EXPECT_STR(parsed("/finetune ingest"), "ingest sft 0 None 100 0");
	SP_EXPECT_STR(parsed("/finetune ingest '/tmp/a b.jsonl'"),
		      "ingest sft 0 /tmp/a b.jsonl 100 0");
	SP_EXPECT_STR(parsed("/finetune prepare KTO"), "prepare kto 0 None 100 0");
	SP_EXPECT_STR(parsed("/finetune start dpo --force"), "start dpo 1 None 100 0");
	SP_EXPECT_STR(parsed("/finetune start --force Sft"), "start sft 1 None 100 0");
	SP_EXPECT_STR(parsed("/finetune inspect j1"), "inspect sft 0 j1 100 0");
	SP_EXPECT_STR(parsed("/finetune stop"), "stop sft 0 None 100 0");
	SP_EXPECT_STR(parsed("/finetune stop j1"), "stop sft 0 j1 100 0");
	SP_EXPECT_STR(parsed("/finetune logs"), "logs sft 0 None 100 0");
	SP_EXPECT_STR(parsed("/finetune logs 50"), "logs sft 0 None 50 0");
	SP_EXPECT_STR(parsed("/finetune logs j1"), "logs sft 0 j1 100 0");
	SP_EXPECT_STR(parsed("/finetune logs j1 20"), "logs sft 0 j1 20 0");
	SP_EXPECT_STR(parsed("/finetune logs 20 j1"), "logs sft 0 20 100 0");
}

/**
 * @brief The lines the parser refuses, with the message of each refusal.
 */

static void test_refused(void)
{
	SP_EXPECT_STR(parsed("/finetune status x"), "!! /status accepts no arguments");
	SP_EXPECT_STR(parsed("/finetune list now"), "!! /list accepts no arguments");
	SP_EXPECT_STR(parsed("/finetune doctor --local"),
		      "!! usage: /finetune doctor [--remote]");
	SP_EXPECT_STR(parsed("/finetune doctor --remote --remote"),
		      "!! usage: /finetune doctor [--remote]");
	SP_EXPECT_STR(parsed("/finetune ingest a b"), "!! usage: /finetune ingest [path]");
	SP_EXPECT_STR(parsed("/finetune prepare --force"), "!! unknown prepare argument: --force");
	SP_EXPECT_STR(parsed("/finetune start --force --force"),
		      "!! unknown start argument: --force");
	SP_EXPECT_STR(parsed("/finetune start sft kto"), "!! unknown start argument: kto");
	SP_EXPECT_STR(parsed("/finetune inspect"), "!! usage: /finetune inspect <job-id>");
	SP_EXPECT_STR(parsed("/finetune stop a b"), "!! usage: /finetune stop [job-id]");
	SP_EXPECT_STR(parsed("/finetune logs 0"), "!! log line count must be between 1 and 500");
	SP_EXPECT_STR(parsed("/finetune logs 501"),
		      "!! log line count must be between 1 and 500");
	SP_EXPECT_STR(parsed("/finetune logs 99999999999999999999999"),
		      "!! log line count must be between 1 and 500");
	SP_EXPECT_STR(parsed("/finetune logs a b c"),
		      "!! usage: /finetune logs [job-id] [lines]");
	SP_EXPECT_STR(parsed("/finetune frobnicate"), "!! unknown /finetune action: frobnicate");
	SP_EXPECT_STR(parsed("/finetune 'unterminated"),
		      "!! invalid /finetune syntax: No closing quotation");
	SP_EXPECT_STR(parsed("/finetune logs j1 \\"),
		      "!! invalid /finetune syntax: No escaped character");
	SP_EXPECT_STR(parsed("/finetun status"), "!! not a /finetune command");
	SP_EXPECT_STR(parsed(""), "!! not a /finetune command");
}

/**
 * @brief The help needs no controller, and a refusal leaves the error pending.
 */

static void test_handle(void)
{
	SP_EXPECT_STR(finetune_commands_handle_finetune_command("/finetune help", NULL),
		      FINETUNE_COMMANDS_FINETUNE_HELP);
	SP_EXPECT(finetune_commands_handle_finetune_command("/finetune nope", NULL) == NULL);
	SP_EXPECT(sp_err_is(&FinetuneCommandError));
	SP_EXPECT(sp_err_is(&ValueError));
	sp_err_clear();
}

/**
 * @brief The default trajectory file follows the recorder's two variables.
 */

static void test_default_trajectory_file(void)
{
	sp_env_unset("SPEARKA_TRAJECTORY_FILE");
	sp_env_unset("SPEARKA_STATE_DIR");
	sp_env_set("XDG_STATE_HOME", "/xdg");
	SP_EXPECT_STR(finetune_commands_default_trajectory_file(), "/xdg/spearka/trajectories.jsonl");
	sp_env_set("SPEARKA_STATE_DIR", "/s/t");
	SP_EXPECT_STR(finetune_commands_default_trajectory_file(), "/s/t/trajectories.jsonl");
	sp_env_set("SPEARKA_TRAJECTORY_FILE", "/x.jsonl");
	SP_EXPECT_STR(finetune_commands_default_trajectory_file(), "/x.jsonl");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_accepted);
	SP_RUN(test_refused);
	SP_RUN(test_handle);
	SP_RUN(test_default_trajectory_file);

	return sp_test_report();
}
