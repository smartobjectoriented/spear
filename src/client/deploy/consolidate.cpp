/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Merges users' workspace knowledge into the team's common store.
 */

#include <client/deploy/consolidate.h>

#include <sqlite3.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_sql.h>
#include <client/state/workspace_knowledge.h>

/**
 * @brief Declares the command line.
 *
 * @return The parser.
 */

static struct sp_args *make_parser(void)
{
	struct sp_args_parser_opt popts = {
		.description = "Merge users' workspace knowledge into the team's common store.",
	};
	struct sp_args *parser = sp_args_new(&popts);

	sp_args_add(parser, "sources", SP_TEMP(struct sp_args_opt, {
		.nargs = SP_ARGS_NARGS_ONE_OR_MORE,
		.help = "a user's knowledge.sqlite3" , .metavar = "FROM" }));
	sp_args_add(parser, "--into", SP_TEMP(struct sp_args_opt, { .help = "the common store" }));
	sp_args_add(parser, "--workspaces", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(""),
		.help = "comma-separated; default: every registered workspace a user has" }));
	sp_args_add(parser, "--apply", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE, .help = "write; without it, report only" }));

	return parser;
}

/**
 * @brief Copies an existing common store into the in-memory one of a dry run.
 *
 * A dry run merges into a copy, so that each source is reported against what
 * the ones before it would have added. The file is opened read-only.
 *
 * @param common  The in-memory store.
 * @param path    The common store's file.
 * @return 0, or -1 with a pending error.
 * @exception SqliteOperationalError when the file cannot be opened or copied.
 */

static int copy_into_memory(struct knowledge_store *common, const char *path)
{
	sqlite3 *source = NULL;
	sqlite3_backup *backup;
	int rc;

	rc = sqlite3_open_v2(sp_cat("file:", path, "?mode=ro", NULL), &source,
			     SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, NULL);
	if (rc != SQLITE_OK)
		goto fail;

	backup = sqlite3_backup_init(sp_sql_handle(common->db), "main", source, "main");
	if (!backup)
		goto fail_dest;

	sqlite3_backup_step(backup, -1);
	rc = sqlite3_backup_finish(backup);
	if (rc != SQLITE_OK)
		goto fail_dest;

	sqlite3_close(source);

	return 0;

fail_dest:
	sp_raise(&SqliteOperationalError, "%s", sqlite3_errmsg(sp_sql_handle(common->db)));
	sqlite3_close(source);

	return -1;

fail:
	sp_raise(&SqliteOperationalError, "%s", source ? sqlite3_errmsg(source) : "out of memory");
	sqlite3_close(source);

	return -1;
}

/**
 * @brief Merges one user's store and reports it, record by record.
 *
 * @param common      The team's store.
 * @param source      The user's store file.
 * @param workspaces  Workspaces to merge; empty for all.
 * @param counts      Dict of the counts per action, updated.
 * @return 0, or -1 with a pending error.
 * @exception SqliteError when a store refuses a read or a write.
 */

static int merge_one(struct knowledge_store *common, const char *source,
		     const struct sp_strv *workspaces, sp_val *counts)
{
	struct knowledge_store *local;
	struct sp_vec *outcomes;
	struct outcome *outcome;
	size_t i;

	local = knowledge_store_new(source, NULL, true, NULL, NULL);
	if (!local)
		return -1;

	outcomes = workspace_knowledge_consolidate(common, local, workspaces);
	if (!outcomes)
		return -1;

	printf("== %s\n", source);
	for (i = 0; i < outcomes->len; i++) {
		outcome = static_cast<struct outcome*>(outcomes->items[i]);
		spv_set_int(counts, outcome->action, spv_get_int(counts, outcome->action, 0) + 1);
		if (!strcmp(outcome->action, WORKSPACE_KNOWLEDGE_UNCHANGED))
			continue;

		printf("   %s %s %s  %s%s%s\n", sp_ljust(outcome->action, 9, ' '),
		       sp_ljust(outcome->record->workspace_id, 14, ' '), outcome->record->record_id,
		       sp_cpslice(outcome->record->subject, 0, 50),
		       sp_empty(outcome->why) ? "" : "  -- ", sp_empty(outcome->why) ? "" : outcome->why);
	}

	if (workspace_knowledge_apply_consolidation(common, local, outcomes) < 0)
		return -1;

	knowledge_store_close(local);

	return 0;
}

/**
 * @brief Prints the total of every action, in the actions' order.
 *
 * @param counts  Dict of the counts per action.
 */

static void print_totals(const sp_val *counts)
{
	struct sp_strv *actions = spv_keys(counts), *parts = sp_strv_new();
	size_t i;

	sp_strv_sort(actions);
	for (i = 0; i < actions->len; i++)
		sp_strv_push(parts, sp_fmt("%lld %s",
					   (long long)spv_get_int(counts, actions->items[i], 0),
					   actions->items[i]));

	printf("   %s\n", parts->len ? sp_join(", ", parts) : "nothing to consolidate");
}

/**
 * @brief Entry point of spear-setup consolidate.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0; 1 when a record conflicts or a store cannot be read or written;
 *         2 on a usage error.
 */

int consolidate_main(int argc, char **argv)
{
	struct sp_args *parser = make_parser();
	struct sp_strv *sources, *workspaces = sp_strv_new(), *names;
	const char *into, *common_dir;
	struct knowledge_store *common;
	sp_val *args, *counts = spv_dict();
	bool apply;
	size_t i;

	args = sp_args_parse_argv(parser, argc, argv);
	if (!args)
		return sp_args_exit_code();

	sources = spv_to_strv(spv_get(args, "sources"));
	apply = spv_get_bool(args, "apply");
	common_dir = sp_env_get("SPEAR_COMMON_STATE_DIR", NULL);
	into = spv_get_str(args, "into");
	if (sp_empty(into))
		into = sp_empty(common_dir) ? NULL
					    : sp_path_join(common_dir, "knowledge.sqlite3", NULL);

	if (!into) {
		sp_args_error(parser, "name the common store: --into, or SPEAR_COMMON_STATE_DIR");

		return sp_args_exit_code();
	}

	for (i = 0; i < sources->len; i++) {
		if (!sp_fs_is_file(sources->items[i])) {
			sp_args_error(parser, "%s: no such store", sources->items[i]);

			return sp_args_exit_code();
		}
	}

	common = knowledge_store_new(apply ? into : ":memory:", NULL, false, NULL, NULL);
	if (!common)
		goto fail;

	if (!apply && sp_fs_is_file(into) && copy_into_memory(common, into) < 0)
		goto fail;

	names = sp_split(spv_get_str(args, "workspaces"), ",");
	for (i = 0; i < names->len; i++)
		if (!sp_empty(names->items[i]))
			sp_strv_push(workspaces, names->items[i]);

	for (i = 0; i < sources->len; i++)
		if (merge_one(common, sources->items[i], workspaces, counts) < 0)
			goto fail;

	knowledge_store_close(common);
	print_totals(counts);
	printf("   %s %s\n", apply ? "written to" : "dry run; --apply writes to", into);

	return spv_get_int(counts, WORKSPACE_KNOWLEDGE_CONFLICT, 0) ? 1 : 0;

fail:
	fflush(stdout);
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}

