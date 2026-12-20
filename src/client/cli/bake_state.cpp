/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What a user's state adds to an image, written into the image itself: the
 * registered corpora, their index, the accepted knowledge, the saved skills
 * and the learned rules. Run as root in a container of the image, with the
 * state mounted.
 */

#include <client/cli/bake_state.h>

#include <client/cli/chat_settings.h>
#include <client/cli/corpus_registry.h>
#include <client/cli/knowledge_layers.h>
#include <client/cli/corpus_search.h>
#include <client/retrieval/vector_store.h>
#include <common/sp_fs.h>
#include <common/sp_sql.h>
#include <client/state/state_paths.h>
#include <client/state/workspace_knowledge.h>

/**
 * @brief Names the kind of a value, as an error message spells it.
 *
 * @param v  The value.
 * @return The type name.
 */

static const char *type_name(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	case SPV_PTR:
		return "object";
	default:
		return "NoneType";
	}
}

/**
 * @brief Merges the user's corpora into the shipped registry.
 *
 * Each added entry is given its collection by name: derived from the path, it
 * would not survive the path being rewritten relative to the user's home.
 * Entries the shipped registry already names, and entries without "path", are
 * left out.
 *
 * @param user                 The user's registry, {name: spec}.
 * @param shipped              The shipped registry, {name: spec}.
 * @param home                 The user's home directory; NULL or "" to keep paths.
 * @param collection_name_for  Names an entry's collection.
 * @param ctx                  Context of `collection_name_for`.
 * @param added                Receives the names added, sorted. May be NULL.
 * @return The merged registry; NULL with a pending error on failure.
 */

sp_val *bake_state_bake_registry(const sp_val *user, const sp_val *shipped, const char *home,
				 bake_state_collection_name_fn collection_name_for, void *ctx,
				 Strv **added)
{
	sp_val *merged = spv_is_dict(shipped) ? spv_copy(shipped) : spv_dict();
	Strv *names = spv_keys(user)->sorted();
	Strv *found = Strv::create();
	const char *prefix = NULL;
	size_t i;

	if (!sp_empty(home))
		prefix = sp_cat(sp_rstrip_chars(home, "/"), "/", NULL);

	for (i = 0; i < names->len; i++) {
		const char *name = names->items[i];
		const sp_val *spec = spv_get(user, name);
		const sp_val *path;
		const char *collection;
		sp_val *entry;

		if (spv_has(shipped, name) || !spv_is_dict(spec) || !spv_has(spec, "path"))
			continue;

		entry = spv_copy(spec);
		collection = collection_name_for(ctx, spec);

		if (!collection && sp_err())
			return NULL;

		spv_set_str(entry, "collection", collection);
		path = spv_get(spec, "path");

		if (prefix) {
			if (!spv_is_str(path))
				return static_cast<sp_val*>(sp_raise(&AttributeError,
						"'%s' object has no attribute 'startswith'",
						type_name(path)));

			if (sp_startswith(spv_as_str(path), prefix))
				spv_set_str(entry, "path",
					    sp_slice(spv_as_str(path), (int64_t)strlen(prefix),
						     SP_END));
		}

		spv_set(merged, name, entry);
		found->push(name);
	}

	if (added)
		*added = found;

	return merged;
}

/**
 * @brief Copies named collections from one store into another, vectors included.
 *
 * A collection of that name in the target is replaced. A collection the
 * source does not have is left out.
 *
 * @param own      The user's store, read.
 * @param shipped  The image's store, written.
 * @param wanted   Names of the collections to copy.
 * @return A dict {collection name: number of chunks}, sorted by name; NULL
 *         with a pending error on failure.
 * @exception Exception when the target store fails.
 */

sp_val *bake_state_bake_index(VectorStore *own, VectorStore *shipped,
			      const Set *wanted)
{
	sp_val *copied = spv_dict();
	Strv *names = wanted->sorted();
	size_t i;

	for (i = 0; i < names->len; i++) {
		const char *name = names->items[i];
		VectorCollection *source, *target;
		sp_val *metadata;
		int64_t total, offset;

		source = VectorStore::get_collection(own, name);

		if (!source) {
			if (!sp_err_is(&Exception))
				return NULL;

			sp_err_clear();
			continue;
		}

		if (VectorStore::delete_collection(shipped, name) < 0) {
			if (!sp_err_is(&Exception))
				return NULL;

			sp_err_clear();
		}

		metadata = source->get_metadata();
		target = shipped->create_collection(name,
							spv_truthy(metadata) ? metadata : NULL);

		if (!target)
			return NULL;

		total = VectorCollection::count(source);

		if (total < 0)
			return NULL;

		for (offset = 0; offset < total; offset += BAKE_STATE_BATCH) {
			struct vector_store_get_opts opts = {
				.limit = BAKE_STATE_BATCH,
				.offset = offset,
				.include = VECTOR_STORE_INCLUDE_DOCUMENTS |
					   VECTOR_STORE_INCLUDE_METADATAS |
					   VECTOR_STORE_INCLUDE_EMBEDDINGS,
			};
			const VectorStoreVectors *vectors;
			sp_val *rows = VectorCollection::get(source, &opts);

			if (!rows)
				return NULL;

			if (!spv_truthy(spv_get(rows, "ids")))
				continue;

			vectors = VectorStore::result_embeddings(rows);

			if (target->add(VectorStore::result_strings(spv_get(rows, "ids")),
				    VectorStore::result_strings(spv_get(rows, "documents")),
				    spv_get(rows, "metadatas"), vectors ? vectors->data : NULL,
				    vectors ? vectors->dim : 0) < 0)
				return NULL;
		}

		spv_set_int(copied, name, total);
	}

	return copied;
}

/**
 * @brief Adds the user's active knowledge records to the common store.
 *
 * Records of ad hoc workspaces stay behind: they are named after a path of
 * one machine.
 *
 * @param source  The user's knowledge database.
 * @param target  The common knowledge database, created when missing.
 * @param schema  SQL that creates the store's tables.
 * @param active  Lifecycle value of an active record.
 * @return The number of records added, 0 when `source` does not exist; -1
 *         with a pending error on failure.
 * @exception Exception when a database cannot be opened or written.
 * @exception JSONDecodeError when a record's body is not JSON.
 */

int64_t bake_state_bake_knowledge(const char *source, const char *target, const char *schema,
				  const char *active)
{
	struct sp_sql_opts read_only = SP_SQL_OPTS_INIT;
	Sql *reader, *writer;
	sp_val *rows, *row;

	if (!sp_fs_is_file(source))
		return 0;

	read_only.uri = true;
	reader = Sql::connect(sp_fmt("file:%s?mode=ro", source), &read_only);

	if (!reader)
		return -1;

	if (sp_fs_makedirs(sp_path_dirname(target), 0777, true) < 0)
		return -1;

	writer = Sql::connect(target, NULL);

	if (!writer)
		return -1;

	if (!writer->executescript(schema))
		return -1;

	rows = reader->query_all(
				"SELECT record_id, workspace_id, lifecycle, body FROM records "
				"WHERE lifecycle = ? AND workspace_id NOT LIKE 'adhoc:%'",
				spv_list_of(1, spv_str(active)));

	if (!rows) {
		if (!sp_err_is(&SqliteError))
			return -1;

		sp_err_clear();
		rows = spv_list();
	}

	SPV_LIST_FOREACH(rows, row) {
		sp_val *record_id = Sql::row_at(row, 0), *body = Sql::row_at(row, 3);
		sp_val *record;

		if (!spv_is_str(body)) {
			sp_raise(&TypeError,
				 "the JSON object must be str, bytes or bytearray, not %s",
				 type_name(body));
			return -1;
		}

		record = sp_json_loads(spv_as_str(body));

		if (sp_err())
			return -1;

		if (!writer->execute("INSERT OR REPLACE INTO records VALUES (?, ?, ?, ?)",
				    spv_list_of(4, record_id, Sql::row_at(row, 1),
						Sql::row_at(row, 2), body)))
			return -1;

		if (!spv_is_dict(record)) {
			sp_raise(&TypeError, "'%s' object is not subscriptable",
				 type_name(record));
			return -1;
		}

		if (!spv_has(record, "version"))
			return SP_RAISE_INT(&KeyError, "'version'");

		if (!spv_has(record, "updated_at"))
			return SP_RAISE_INT(&KeyError, "'updated_at'");

		if (!writer->execute("INSERT OR REPLACE INTO versions VALUES (?, ?, ?, ?)",
				    spv_list_of(4, record_id, spv_get(record, "version"),
						spv_get(record, "updated_at"), body)))
			return -1;
	}

	if (writer->commit() < 0)
		return -1;

	if (Sql::close(writer) < 0)
		return -1;

	if (Sql::close(reader) < 0)
		return -1;

	return (int64_t)spv_len(rows);
}

/**
 * @brief Copies the user's skills over the image's.
 *
 * @param source  The user's skill directory.
 * @param target  The image's skill directory, created when missing.
 * @return The names of the skills copied, sorted, without ".md"; none when
 *         `source` is not a directory. NULL with a pending error on failure.
 * @exception OSError when a file cannot be copied.
 */

Strv *bake_state_bake_skills(const char *source, const char *target)
{
	Strv *entries, *names = Strv::create(), *out = Strv::create();
	size_t i;

	if (!sp_fs_is_dir(source))
		return out;

	if (sp_fs_makedirs(target, 0777, true) < 0)
		return NULL;

	entries = sp_fs_listdir(source);

	if (!entries)
		return NULL;

	for (i = 0; i < entries->len; i++) {
		if (sp_endswith(entries->items[i], ".md"))
			names->push(entries->items[i]);
	}

	names->sort();

	for (i = 0; i < names->len; i++) {
		if (sp_fs_copyfile(sp_path_join(source, names->items[i], NULL),
				   sp_path_join(target, names->items[i], NULL)) < 0)
			return NULL;
	}

	for (i = 0; i < names->len; i++)
		out->push(sp_slice(names->items[i], 0, -3));

	return out;
}

/**
 * @brief Keeps the lines that hold something, without their trailing whitespace.
 *
 * @param lines  Lines of a file.
 * @return The kept lines, in order.
 */

static Strv *filled_lines(const Strv *lines)
{
	Strv *out = Strv::create();
	size_t i;

	for (i = 0; i < lines->len; i++) {
		if (!sp_empty(sp_strip(lines->items[i])))
			out->push(sp_rstrip(lines->items[i]));
	}

	return out;
}

/**
 * @brief Adds the rules the user taught to the image's rule of learned ones.
 *
 * @param source     The user's file of learned rules, one per line.
 * @param rules_dir  The image's rule directory.
 * @return The number of rules that were new, 0 when `source` cannot be read;
 *         -1 with a pending error on failure.
 * @exception OSError when the image's rule cannot be read or written.
 */

int64_t bake_state_bake_learned_rules(const char *source, const char *rules_dir)
{
	Strv *lines, *taught, *kept = Strv::create(), *fresh = Strv::create(), *all;
	const char *path;
	size_t i;

	lines = sp_fs_read_lines(source, true);

	if (!lines) {
		if (!sp_err_is(&OSError))
			return -1;

		sp_err_clear();

		return 0;
	}

	taught = filled_lines(lines);
	path = sp_path_join(rules_dir, BAKE_STATE_LEARNED_RULE, NULL);

	if (sp_fs_is_file(path)) {
		const char *text = sp_fs_read_text(path);

		if (!text)
			return -1;

		kept = filled_lines(sp_splitlines(Strv::at(sp_split(text, "---\n"), -1), false));
	}

	for (i = 0; i < taught->len; i++) {
		if (!kept->contains(taught->items[i]))
			fresh->push(taught->items[i]);
	}

	if (fresh->len) {
		if (sp_fs_makedirs(rules_dir, 0777, true) < 0)
			return -1;

		all = kept->copy();
		all->extend(fresh);

		if (sp_fs_write_text(path, sp_cat(BAKE_STATE_LEARNED_HEADER, sp_join("\n", all),
						  "\n", NULL)) < 0)
			return -1;
	}

	return (int64_t)fresh->len;
}

/**
 * @brief Gives everyone some permissions on a path that lacks some of them.
 *
 * A path that already has them is left alone: changing a file's mode copies
 * it into the new layer of the image.
 *
 * @param path  File or directory.
 * @param mode  Permission bits everyone must hold.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the path cannot be examined or changed.
 */

static int open_to_all(const char *path, int mode)
{
	struct sp_stat st;
	int held;

	if (sp_fs_stat(path, &st) < 0)
		return -1;

	held = (int)(st.mode & 0777);

	if ((held & mode) != mode)
		return sp_fs_chmod(path, held | mode);

	return 0;
}

/**
 * @brief Reads a registry file.
 *
 * @param path  JSON file.
 * @return Its object; an empty dict when the file cannot be read, is not
 *         JSON or holds something else. NULL with a pending error otherwise.
 */

static sp_val *read_registry(const char *path)
{
	const char *text = sp_fs_read_text(path);
	sp_val *data;

	if (!text) {
		if (!sp_err_is(&OSError) && !sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return spv_dict();
	}

	data = sp_json_loads(text);

	if (sp_err()) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return spv_dict();
	}

	return spv_is_dict(data) ? data : spv_dict();
}

/**
 * @brief Names an entry's collection as the corpus search does.
 *
 * @param ctx   Unused.
 * @param spec  The registry entry.
 * @return The collection name; NULL with a pending error on failure.
 */

static const char *search_collection_name(void *ctx, const sp_val *spec)
{
	return corpus_search_collection_name_for(spec);
}

/**
 * @brief Copies the collections the registry names from the user's index into the image's.
 *
 * The user's index is read from a copy, removed afterwards: the state is
 * mounted read-only and a store is opened for writing.
 *
 * @param state         The state directory.
 * @param target_index  Directory of the image's index.
 * @param merged        The merged registry.
 * @return A dict {collection name: number of chunks}; NULL with a pending
 *         error on failure.
 */

static sp_val *bake_user_index(const char *state, const char *target_index, const sp_val *merged)
{
	Set *wanted = Set::create();
	VectorStore *own, *shipped;
	struct sp_err_state *pending;
	Strv *names;
	sp_val *copied = NULL;
	const char *scratch;
	size_t i;

	names = spv_keys(merged);

	for (i = 0; i < names->len; i++) {
		const sp_val *spec = spv_get(merged, names->items[i]);
		const sp_val *collection = spv_get(spec, "collection");

		if (spv_is_dict(spec) && spv_truthy(collection))
			Set::add(wanted, spv_is_str(collection) ? spv_as_str(collection)
								  : spv_to_str(collection));
	}

	scratch = sp_fs_mkdtemp(NULL, NULL, NULL);

	if (!scratch)
		return NULL;

	if (sp_fs_copytree(VectorStore::dir_in(state),
			   sp_path_join(scratch, VECTOR_STORE_DIR, NULL), NULL)) {
		own = VectorStore::open(sp_path_join(scratch, VECTOR_STORE_DIR, NULL));
		shipped = own ? VectorStore::open(target_index) : NULL;

		if (shipped)
			copied = bake_state_bake_index(own, shipped, wanted);
	}

	if (!copied) {
		pending = sp_err_fetch();
		sp_fs_rmtree(scratch, true);
		sp_err_clear();
		sp_err_restore(pending);

		return NULL;
	}

	if (sp_fs_rmtree(scratch, false) < 0)
		return NULL;

	return copied;
}

/**
 * @brief Bakes a state directory into the image; the body of the program.
 *
 * @param state  The state directory.
 * @param home   Home directory of the user.
 * @return 0, or -1 with a pending error.
 */

static int bake(const char *state, const char *home)
{
	const char *registry_file = corpus_registry_projects_file();
	const char *target_index, *common, *name, *roots[2];
	sp_val *shipped_registry, *user_registry, *merged, *copied = spv_dict(), *chunks;
	Strv *added, *skills;
	Vec *walk;
	int64_t records = 0, learned;
	size_t r, i, j;

	shipped_registry = read_registry(registry_file);

	if (!shipped_registry)
		return -1;

	/* The machine's registry when the launcher binds it, else the state's own. */

	user_registry = read_registry(sp_or(corpus_registry_machine_file(),
					    sp_fmt("%s/projects.json", state)));

	if (!user_registry)
		return -1;

	merged = bake_state_bake_registry(user_registry, shipped_registry, home,
					  search_collection_name, NULL, &added);

	if (!merged)
		return -1;

	if (sp_fs_write_text(registry_file, sp_json_dumps_ex(merged, 0, 2)) < 0)
		return -1;

	sp_print("   registry  %zu added%s", added->len,
		 added->len ? sp_cat(": ", sp_join(", ", added), NULL) : "");

	/*
	 * Every collection a registered corpus names, the shipped ones included: a
	 * corpus of the image that the user indexed again is baked as they left it.
	 */

	target_index = sp_or(chat_settings_project_db_path(), chat_settings_shipped_db_path());

	if (!sp_empty(target_index) && sp_fs_is_dir(VectorStore::dir_in(state))) {
		copied = bake_user_index(state, target_index, merged);

		if (!copied)
			return -1;
	}

	SPV_DICT_FOREACH(copied, name, chunks)
		sp_print("   index     %s  (%lld chunks)", name, (long long)spv_as_int(chunks, 0));

	if (!spv_len(copied))
		sp_print("   index     nothing of the user's to add");

	common = state_paths_common_dir();

	if (!sp_empty(common)) {
		records = bake_state_bake_knowledge(sp_fmt("%s/knowledge.sqlite3", state),
						    sp_path_join(common, "knowledge.sqlite3", NULL),
						    WORKSPACE_KNOWLEDGE_SCHEMA,
						    lifecycle_str(LIFECYCLE_ACTIVE));

		if (records < 0)
			return -1;
	}

	sp_print("   knowledge %lld active records", (long long)records);

	skills = bake_state_bake_skills(sp_fmt("%s/skills", state),
					sp_path_join(knowledge_layers_harness(),
						     KNOWLEDGE_LAYERS_SKILLS, NULL));

	if (!skills)
		return -1;

	sp_print("   skills    %zu added%s", skills->len,
		 skills->len ? sp_cat(": ", sp_join(", ", skills), NULL) : "");

	learned = bake_state_bake_learned_rules(sp_fmt("%s/rules-learned.md", state),
						sp_path_join(knowledge_layers_harness(),
							     KNOWLEDGE_LAYERS_RULES, NULL));

	if (learned < 0)
		return -1;

	sp_print("   rules     %lld learned", (long long)learned);

	/*
	 * The image is run as whoever launches it. Only what is not open yet is
	 * touched: the index of an image is most of its size.
	 */

	roots[0] = target_index;
	roots[1] = common;

	for (r = 0; r < SP_ARRAY_LEN(roots); r++) {
		if (sp_empty(roots[r]))
			continue;

		walk = sp_fs_walk(roots[r], false);

		if (!walk)
			return -1;

		for (i = 0; i < walk->len; i++) {
			struct sp_walk_entry *entry = SP_VEC_AT(struct sp_walk_entry, walk, i);

			if (open_to_all(entry->dirpath, 0777) < 0)
				return -1;

			for (j = 0; j < entry->filenames->len; j++) {
				if (open_to_all(sp_path_join(entry->dirpath,
							     entry->filenames->items[j], NULL),
						0666) < 0)
					return -1;
			}
		}
	}

	return 0;
}

/**
 * @brief Entry point of spearka-chat setup bake-state.
 *
 * Takes two arguments: the state directory and the home directory of the
 * user. Prints one line per kind of content baked, then opens the image's
 * index and common knowledge to every user.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit status: 0, or 2 on a usage error.
 */

int bake_state_main(int argc, char **argv)
{
	if (sp_app_help(argc, argv,
			"STATE_DIR HOME_OF_THE_USER\n"
			"\n"
			"Bakes a user's state into the image, then opens the image's index and\n"
			"common knowledge to every user."))
		return 0;

	if (argc != 3) {
		sp_eprint("usage: spearka-chat setup bake-state STATE_DIR HOME_OF_THE_USER");

		return 2;
	}

	if (bake(argv[1], argv[2]) < 0) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}
