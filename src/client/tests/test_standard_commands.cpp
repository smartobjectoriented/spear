/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the operator-only /standard control plane: the expected values are
 * those of the reference implementation on the same inputs.
 */

#include <sys/stat.h>

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/standard/standard_commands.h>
#include <client/standard/standard_store.h>

/**
 * @brief Writes a list of texts as JSON.
 *
 * @param list  Texts.
 * @return The JSON text.
 */

static char *js(const Strv *list)
{
	return sp_json_dumps_ex(spv_from_strv(list), SP_JSON_UNICODE, -1);
}

/**
 * @brief Gives a fresh, empty store.
 *
 * @return The store.
 */

static StandardStore *empty_store(void)
{
	char *root = sp_fs_mkdtemp("standard-commands-", NULL, NULL);

	return StandardStore::create(root);
}

/**
 * @brief Runs a command and gives its output, or "ERR " and the refusal.
 *
 * @param command  The command line.
 * @param op       The operator.
 * @return What the command said.
 */

static char *run(const char *command, StandardOperator *op)
{
	char *text = standard_commands_handle_standard_command(command, op);

	if (!text) {
		text = sp_fmt("ERR %s%s", sp_err_is(&StandardCommandError) ? "" : "(other) ",
			      sp_err_msg());
		sp_err_clear();
	}

	return text;
}

/**
 * @brief The usage and help are rendered from the one list of actions.
 */

static void test_usage(void)
{
	Strv *lines = standard_commands_standard_help_lines();

	SP_EXPECT_STR(standard_commands_standard_usage(),
		      "usage: /standard list|ingest|use|add|drop|status|rebuild|retrieval|license|unbind|"
		      "verify|candidates|promote-candidate|approve|approve-bitfield|"
		      "approval-history|migrate-approval-history|build-structure");
	SP_EXPECT_INT(lines->len, 18);
	SP_EXPECT_STR(lines->items[0], "  /standard list");
	SP_EXPECT_STR(lines->items[1], "  /standard ingest <pdf> --id <id> --revision <revision> "
		      "[--retain-pdf] [--origin LICENSED_STANDARD|PUBLIC] [--licensed-to <licensee>] "
		      "[--offload [<host>]] "
		      "[--local] [--embed-model <model>] [--embed-revision <revision>]");
	SP_EXPECT_STR(lines->items[2], "  /standard use <id> <revision>");
}

/**
 * @brief Completion offers actions, options and stored identifiers.
 */

static void test_complete(void)
{
	StandardStore *store = empty_store();

	SP_EXPECT_STR(js(standard_commands_complete_standard(Strv::create(), "a", store)),
		      "[\"add\", \"approval-history\", \"approve\", \"approve-bitfield\"]");
	SP_EXPECT_STR(js(standard_commands_complete_standard(Strv::of("ingest", NULL), "--",
							     store)), "[]");
	SP_EXPECT_STR(js(standard_commands_complete_standard(
			      Strv::of("ingest", "x.pdf", "--origin", NULL), "", store)),
		      "[\"LICENSED_STANDARD\", \"PUBLIC\"]");
	SP_EXPECT_STR(js(standard_commands_complete_standard(Strv::of("retrieval", NULL), "",
							     store)),
		      "[\"hybrid\", \"lexical\", \"vector\"]");
	SP_EXPECT_STR(js(standard_commands_complete_standard(
			      Strv::of("retrieval", "vector", NULL), "", store)),
		      "[\"--completion\"]");
	SP_EXPECT_STR(js(standard_commands_complete_standard(
			      Strv::of("retrieval", "A", "B", NULL), "", store)),
		      "[\"--completion\", \"hybrid\", \"lexical\", \"vector\"]");
	SP_EXPECT_STR(js(standard_commands_complete_standard(
			      Strv::of("rebuild", "A", "B", NULL), "", store)),
		      "[\"--embed-model\", \"--embed-revision\", \"--local\", \"--offload\"]");
	SP_EXPECT_STR(js(standard_commands_complete_standard(Strv::of("list", NULL), "",
							     store)), "[]");
}

/**
 * @brief Commands refused before any store work, and the empty-store answers.
 */

static void test_commands(void)
{
	StandardOperator *op = StandardOperator::create(empty_store());

	SP_EXPECT_STR(run("/standard", op), standard_commands_standard_help(NULL));
	SP_EXPECT_STR(run("/standard help", op), standard_commands_standard_help(NULL));
	SP_EXPECT(sp_startswith(run("/standard rebuild --help", op),
				     "/standard rebuild [<id> <revision>] [--offload [<host>]]"));
	SP_EXPECT_STR(run("/standard help rebuild", op), run("/standard rebuild -h", op));
	SP_EXPECT(sp_startswith(run("/standard help nope", op), "ERR no /standard action nope"));
	SP_EXPECT_STR(run("/standard \"x", op),
		      "ERR invalid /standard syntax: No closing quotation");
	SP_EXPECT_STR(run("/other", op), "ERR not a /standard command");
	SP_EXPECT_STR(run("/standard list", op), "No standards ingested.");
	SP_EXPECT_STR(run("/standard status", op), "Active standard: none");
	SP_EXPECT_STR(run("/standard bogus", op), "ERR unknown /standard action: bogus");
	SP_EXPECT_STR(run("/standard use a", op), "ERR usage: /standard use <id> <revision>");
	SP_EXPECT_STR(run("/standard retrieval --completion -1", op),
		      "ERR usage: /standard retrieval [<id> <revision>] [lexical|vector|hybrid] "
		      "[--completion <n>]");
	SP_EXPECT_STR(run("/standard candidates", op),
		      "ERR no active standard; name the id and revision");
	SP_EXPECT_STR(run("/standard ingest x.pdf --id a", op),
		      "ERR ingestion requires --id and --revision");
	SP_EXPECT_STR(run("/standard ingest x.pdf --id a --revision b --candidate --retain-pdf",
			  op), "ERR --retain-pdf applies to the active corpus, not a candidate");
	SP_EXPECT_STR(run("/standard ingest x.pdf --origin foo", op),
		      "ERR --origin must be LICENSED_STANDARD or PUBLIC");
	SP_EXPECT_STR(run("/standard migrate-approval-history a b --x", op),
		      "ERR unknown option --x for /standard migrate-approval-history");
	SP_EXPECT_STR(run("/standard approve-bitfield a b c d e --accept-link", op),
		      "ERR --accept-link needs a link id");
}

/**
 * @brief Unbinding writes a private canonical file; a malformed one is refused.
 */

static void test_binding_file(void)
{
	StandardOperator *op = StandardOperator::create(empty_store());
	struct stat st;

	SP_EXPECT_STR(run("/standard unbind", op), "Standard binding cleared.");
	SP_EXPECT_STR(sp_fs_read_text(op->active_path), "{\"active\":null,\"schema_version\":1}");
	SP_EXPECT(stat(op->active_path, &st) == 0 && (st.st_mode & 0777) == 0600);
	SP_EXPECT(op->active_binding() == NULL && !sp_err());
	SP_EXPECT_INT(op->bound_names()->len, 0);
	SP_EXPECT(op->session_binding() == NULL && !sp_err());

	sp_fs_write_text(op->active_path, "{\"active\": null, \"companions\": "
			 "[{\"standard_id\": \"X\", \"revision\": \"1\"}, 3]}");
	SP_EXPECT_INT(op->bound_names()->len, 1);

	sp_fs_write_text(op->active_path, "[1]");
	SP_EXPECT(op->active_binding() == NULL);
	SP_EXPECT_STR(sp_err_msg(), "active standard binding is invalid: 'list' object has no "
		      "attribute 'get'");
	sp_err_clear();
	SP_EXPECT_STR(op->stale_binding_status("why"),
		      "Active standard: unavailable\nReason: why");
}

/**
 * @brief Runs the checks.
 *
 * @param argc  Argument count.
 * @param argv  Arguments.
 * @return 0 when every check passed, 1 otherwise.
 */

int main(int argc, char **argv)
{
	sp_init();
	sp_app_init(argc, argv);
	SP_RUN(test_usage);
	SP_RUN(test_complete);
	SP_RUN(test_commands);
	SP_RUN(test_binding_file);

	return sp_test_report();
}
