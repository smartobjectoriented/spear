/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Merges users' workspace knowledge into the team's common store.
 */

#include <client/cli/consolidate.h>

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

static Args *make_parser(void)
{
	struct sp_args_parser_opt popts = {
		.description = "Merge users' workspace knowledge into the team's common store.",
	};
	Args *parser = Args::create(&popts);

	parser->add("sources", SP_TEMP(struct sp_args_opt, {
		.nargs = SP_ARGS_NARGS_ONE_OR_MORE,
		.help = "a user's knowledge.sqlite3" , .metavar = "FROM" }));
	parser->add("--into", SP_TEMP(struct sp_args_opt, { .help = "the common store" }));
	parser->add("--workspaces", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(""),
		.help = "comma-separated; default: every registered workspace a user has" }));
	parser->add("--apply", SP_TEMP(struct sp_args_opt, {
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

static int copy_into_memory(KnowledgeStore *common, const char *path)
{
	sqlite3 *source = NULL;
	sqlite3_backup *backup;
	int rc;

	rc = sqlite3_open_v2(sp_cat("file:", path, "?mode=ro", NULL), &source,
			     SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, NULL);
	if (rc != SQLITE_OK)
		goto fail;

	backup = sqlite3_backup_init(common->db->handle(), "main", source, "main");
	if (!backup)
		goto fail_dest;

	sqlite3_backup_step(backup, -1);
	rc = sqlite3_backup_finish(backup);
	if (rc != SQLITE_OK)
		goto fail_dest;

	sqlite3_close(source);

	return 0;

fail_dest:
	sp_raise(&SqliteOperationalError, "%s", sqlite3_errmsg(common->db->handle()));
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

static int merge_one(KnowledgeStore *common, const char *source,
		     const Strv *workspaces, sp_val *counts)
{
	KnowledgeStore *local;
	Vec *outcomes;
	Outcome *outcome;
	size_t i;

	local = KnowledgeStore::create(source, NULL, true, NULL, NULL);
	if (!local)
		return -1;

	outcomes = workspace_knowledge_consolidate(common, local, workspaces);
	if (!outcomes)
		return -1;

	printf("== %s\n", source);
	for (i = 0; i < outcomes->len; i++) {
		outcome = static_cast<Outcome*>(outcomes->items[i]);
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

	local->close();

	return 0;
}

/**
 * @brief Prints the total of every action, in the actions' order.
 *
 * @param counts  Dict of the counts per action.
 */

static void print_totals(const sp_val *counts)
{
	Strv *actions = spv_keys(counts), *parts = Strv::create();
	size_t i;

	actions->sort();
	for (i = 0; i < actions->len; i++)
		parts->push(sp_fmt("%lld %s",
					   (long long)spv_get_int(counts, actions->items[i], 0),
					   actions->items[i]));

	printf("   %s\n", parts->len ? sp_join(", ", parts) : "nothing to consolidate");
}

/**
 * @brief Entry point of spearka-chat setup consolidate.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0; 1 when a record conflicts or a store cannot be read or written;
 *         2 on a usage error.
 */

int Consolidate::main(int argc, char **argv)
{
	Args *parser = make_parser();
	Strv *sources, *workspaces = Strv::create(), *names;
	const char *into, *common_dir;
	KnowledgeStore *common;
	sp_val *args, *counts = spv_dict();
	bool apply;
	size_t i;

	args = parser->parse_argv(argc, argv);
	if (!args)
		return Args::exit_code();

	sources = spv_to_strv(spv_get(args, "sources"));
	apply = spv_get_bool(args, "apply");
	common_dir = sp_env_get("SPEARKA_COMMON_STATE_DIR", NULL);
	into = spv_get_str(args, "into");
	if (sp_empty(into))
		into = sp_empty(common_dir) ? NULL
					    : sp_path_join(common_dir, "knowledge.sqlite3", NULL);

	if (!into) {
		parser->error("name the common store: --into, or SPEARKA_COMMON_STATE_DIR");

		return Args::exit_code();
	}

	for (i = 0; i < sources->len; i++) {
		if (!sp_fs_is_file(sources->items[i])) {
			parser->error("%s: no such store", sources->items[i]);

			return Args::exit_code();
		}
	}

	common = KnowledgeStore::create(apply ? into : ":memory:", NULL, false, NULL, NULL);
	if (!common)
		goto fail;

	if (!apply && sp_fs_is_file(into) && copy_into_memory(common, into) < 0)
		goto fail;

	names = sp_split(spv_get_str(args, "workspaces"), ",");
	for (i = 0; i < names->len; i++)
		if (!sp_empty(names->items[i]))
			workspaces->push(names->items[i]);

	for (i = 0; i < sources->len; i++)
		if (merge_one(common, sources->items[i], workspaces, counts) < 0)
			goto fail;

	common->close();
	print_totals(counts);
	printf("   %s %s\n", apply ? "written to" : "dry run; --apply writes to", into);

	return spv_get_int(counts, WORKSPACE_KNOWLEDGE_CONFLICT, 0) ? 1 : 0;

fail:
	fflush(stdout);
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}

