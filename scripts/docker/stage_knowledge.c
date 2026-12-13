/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Copies the active records of the named workspaces, with their current
 * version only, into a fresh knowledge store for an image.
 */

#include "scripts/docker/stage_knowledge.h"

#include "sp_args.h"
#include "sp_fs.h"
#include "sp_sql.h"

#include "state/workspace_knowledge.h"

SP_PROGRAM("spear-stage-knowledge", stage_knowledge_main)

/**
 * @brief Program entry: stages OUT/knowledge.sqlite3.
 *
 * @param argc  Argument count.
 * @param argv  Arguments: [--workspaces a,b|all] [--store FILE] OUT.
 * @return 0; 1 when a named workspace has no knowledge, or on an error; 2 on
 *         a command-line mistake.
 */

int stage_knowledge_main(int argc, char **argv)
{
	struct sp_args *ap = sp_args_new(NULL);
	struct sp_sql_opts ro = SP_SQL_OPTS_INIT;
	struct sp_strv *names = sp_strv_new(), *parts, *present, *wanted, *unknown;
	struct sp_set *seen = sp_set_new(), *present_set;
	struct sp_sql *reader, *writer;
	const char *out, *source, *store;
	sp_val *args, *rows, *row;
	size_t i;

	sp_args_add(ap, "--workspaces", &(struct sp_args_opt){ .dflt = spv_str(""),
		    .help = "comma-separated registered workspaces, or 'all'" });
	sp_args_add(ap, "--store", &(struct sp_args_opt){
		    .help = "the knowledge store (default: the common one, else the builder's own)" });
	sp_args_add(ap, "out", &(struct sp_args_opt){
		    .help = "directory to stage into (emptied first)" });
	args = sp_args_parse_argv(ap, argc, argv);
	if (!args)
		return sp_args_exit_code();

	out = sp_path_pure(sp_args_get_str(args, "out"));

	if (sp_fs_exists(out) && sp_fs_rmtree(out, false))
		goto fail;

	if (sp_fs_mkdir(out, 0777, true, false))
		goto fail;

	parts = sp_split(sp_args_get_str(args, "workspaces"), ",");

	for (i = 0; i < parts->len; i++) {
		if (!sp_empty(parts->items[i]))
			sp_strv_push(names, parts->items[i]);
	}

	if (!names->len) {
		printf("   knowledge (none named \xe2\x80\x94 image carries no common knowledge)\n");

		return 0;
	}

	store = sp_args_get_str(args, "store");

	if (sp_empty(store))
		store = workspace_knowledge_default_common_path();

	if (sp_empty(store)) {
		store = workspace_knowledge_default_path();
		if (!store)
			goto fail;
	}

	source = sp_path_pure(store);

	if (!sp_fs_is_file(source)) {
		printf("   knowledge (no store at %s \xe2\x80\x94 image carries none)\n", source);

		return 0;
	}

	ro.uri = true;
	reader = sp_sql_connect(sp_cat("file:", source, "?mode=ro", NULL), &ro);
	if (!reader)
		goto fail;

	rows = sp_sql_query_all(reader, "SELECT workspace_id FROM records "
					"WHERE workspace_id NOT LIKE 'adhoc:%'", NULL);
	if (!rows)
		goto fail;

	SPV_LIST_FOREACH(rows, row)
		sp_set_add(seen, spv_as_str(sp_sql_row_at(row, 0)));

	present = sp_set_sorted(seen);
	present_set = sp_set_from_strv(present);
	wanted = names->len == 1 && sp_streq(names->items[0], "all") ? present : names;
	unknown = sp_set_sorted(sp_set_difference(sp_set_from_strv(wanted), present_set));

	if (unknown->len) {
		fprintf(stderr, "no knowledge recorded for %s (recorded: %s)\n",
			sp_join(", ", unknown), present->len ? sp_join(", ", present) : "none");

		return 1;
	}

	writer = sp_sql_connect(sp_path_div(out, "knowledge.sqlite3", NULL), NULL);
	if (!writer || !sp_sql_executescript(writer, WORKSPACE_KNOWLEDGE_SCHEMA))
		goto fail;

	for (i = 0; i < wanted->len; i++) {
		const char *name = wanted->items[i];

		rows = sp_sql_query_all(reader, "SELECT record_id, workspace_id, lifecycle, body "
						"FROM records WHERE workspace_id = ? AND lifecycle = ?",
					spv_list_of(2, spv_str(name),
						    spv_str(lifecycle_str(LIFECYCLE_ACTIVE))));
		if (!rows)
			goto fail;

		SPV_LIST_FOREACH(rows, row) {
			sp_val *body_val = sp_sql_row_at(row, 3);
			sp_val *body = sp_json_loads(spv_as_str(body_val));

			if (!body)
				goto fail;

			if (!spv_has(body, "version") || !spv_has(body, "updated_at")) {
				sp_raise(&KeyError, "%s", spv_has(body, "version") ? "'updated_at'" :
										 "'version'");
				goto fail;
			}

			if (!sp_sql_execute(writer, "INSERT INTO records VALUES (?, ?, ?, ?)",
					    spv_list_of(4, sp_sql_row_at(row, 0), sp_sql_row_at(row, 1),
							sp_sql_row_at(row, 2), body_val)) ||
			    !sp_sql_execute(writer, "INSERT INTO versions VALUES (?, ?, ?, ?)",
					    spv_list_of(4, sp_sql_row_at(row, 0),
							spv_get(body, "version"),
							spv_get(body, "updated_at"), body_val)))
				goto fail;
		}

		printf("   knowledge %s: %zu active records\n", name, spv_len(rows));
	}

	if (sp_sql_commit(writer) || sp_sql_close(writer) || sp_sql_close(reader))
		goto fail;

	return 0;

fail:
	fflush(stdout);
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
