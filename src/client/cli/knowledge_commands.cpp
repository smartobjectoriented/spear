/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Durable knowledge: the skill library, remembered facts and /knowledge.
 */

#include <client/cli/knowledge_commands.h>

#include <client/cli/chat_settings.h>
#include <client/cli/corpus_registry.h>
#include <client/cli/session_workspace.h>
#include <client/context/skill_library.h>
#include <client/context/workspace_context.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <client/state/knowledge_migration.h>
#include <client/state/memory_store.h>
#include <client/state/tracing.h>
#include <client/state/workspace_knowledge.h>

/** @brief The store opened for this session, or NULL before the first call. */

static struct knowledge_store *opened_store;

/**
 * @brief Directory of the shipped skills.
 *
 * @return SPEAR_SKILLS_DIR when set, else the install's skills directory.
 */

const char *knowledge_commands_skills_dir(void)
{
	static const char *dir;

	if (!dir)
		dir = chat_settings_resource_dir("SPEAR_SKILLS_DIR", "skills");

	return dir;
}

/**
 * @brief Directory skills are saved in when the shipped library is not the user's to write.
 *
 * @return The directory, under the state directory; NULL when the shipped
 *         library itself can be written.
 */

const char *knowledge_commands_own_skills_dir(void)
{
	static const char *dir;
	static bool settled;

	if (!settled) {
		dir = skill_library_own_directory(knowledge_commands_skills_dir(),
						  chat_settings_state_dir());
		settled = true;
	}

	return dir;
}

/**
 * @brief Loads the library a session works from: the shipped skills and the user's.
 *
 * @return The skills: struct skill *.
 */

struct sp_vec *knowledge_commands_load_skills(void)
{
	return skill_library_load_layered(knowledge_commands_skills_dir(),
					  knowledge_commands_own_skills_dir());
}

/**
 * @brief Writes a skill file.
 *
 * @param name         The skill's name.
 * @param content      Its body.
 * @param description  One-line summary; NULL reads as "".
 * @param scope        Corpora or families it applies to; NULL for none stated.
 * @param requires     Commands it needs; NULL for none.
 * @return "OK: ..." with the library's size, or "ERROR: ..." when the skill
 *         is refused.
 */

char *knowledge_commands_skill_save(const char *name, const char *content,
				    const char *description, const struct sp_strv *scope,
				    const struct sp_strv *requires_)
{
	struct skill_library_save_opts opts = {
		.description = description ? description : "",
		.scope = scope,
		.requires_ = requires_,
	};
	struct skill *skill;
	struct sp_vec *library;
	const char *revised;

	skill = skill_library_save_layered(knowledge_commands_skills_dir(),
					   knowledge_commands_own_skills_dir(), name, content, &opts);

	if (!skill) {
		char *msg;

		if (!sp_err_is(&SkillError))
			return NULL;

		msg = sp_fmt("ERROR: %s", sp_err_msg());
		sp_err_clear();

		return msg;
	}

	revised = skill->version > 1 ? sp_fmt(", revision %lld", (long long)skill->version) : "";
	library = knowledge_commands_load_skills();
	if (!library)
		return NULL;

	return sp_fmt("OK: skill '%s' saved%s (%zu skills in library)", skill->name, revised,
		      library->len);
}

/**
 * @brief Lists every runnable skill.
 *
 * Which of them a turn is offered is the context selector's decision, on
 * scope and task class alone. A skill whose required commands are missing is
 * left out.
 *
 * @return The skills: struct knowledge_commands_library_skill *.
 */

struct sp_vec *knowledge_commands_library_skills(void)
{
	struct sp_vec *skills = knowledge_commands_load_skills();
	struct sp_vec *out;
	size_t i;

	if (!skills)
		return NULL;

	out = sp_vec_new();

	for (i = 0; i < skills->len; i++) {
		const struct skill *skill = static_cast<const struct skill*>(skills->items[i]);
		struct knowledge_commands_library_skill *entry;

		if (skill_library_missing_requirements(skill, NULL, NULL)->len)
			continue;

		entry = SP_NEW(struct knowledge_commands_library_skill);
		entry->name = skill->name;
		entry->document = skill_document(skill);
		entry->scope = skill->scope_declared && skill->scope ? skill->scope : sp_strv_new();
		sp_vec_push(out, entry);
	}

	return out;
}

/**
 * @brief Collapses the whitespace runs of a text into single spaces.
 *
 * @param text  The text; NULL reads as "".
 * @return The words joined by one space, without leading or trailing space.
 */

static char *collapse(const char *text)
{
	return sp_join(" ", sp_split(text ? text : "", NULL));
}

/**
 * @brief Records the operator's statement as workspace knowledge (/remember).
 *
 * @param note  The statement; whitespace runs are collapsed.
 * @return What was recorded, that it already was, or why it was not; NULL
 *         with a pending error on failure.
 * @exception Exception when the knowledge store cannot be opened.
 */

char *knowledge_commands_remember_fact(const char *note)
{
	struct knowledge_store *store;
	struct record *same, *record;
	const char *here;
	char *statement;
	bool configured;

	store = knowledge_commands_knowledge_store(chat_settings_trace(), "", NULL);
	if (!store)
		return NULL;

	here = knowledge_commands_current_workspace()->workspace_id;
	statement = collapse(note);
	same = knowledge_store_duplicate(store, here, KIND_PROJECT_FACT,
					 sp_cpslice(statement, 0, 60), statement, NULL);

	if (same)
		return sp_fmt("already recorded as %s [%s] for %s", same->record_id,
			      lifecycle_str(same->lifecycle), here);

	if (sp_err())
		return NULL;

	record = knowledge_store_add(store, here, KIND_PROJECT_FACT, "", statement,
				     PROVENANCE_USER_CONFIRMED, NULL);

	if (!record) {
		char *msg;

		if (!sp_err_is(&KnowledgeError))
			return NULL;

		msg = sp_fmt("not recorded: %s", sp_err_msg());
		sp_err_clear();

		return msg;
	}

	configured = sp_re_search_p("\\b(?:build|test|validation)\\s+command\\b", SP_RE_I,
				    statement) != NULL;

	return sp_fmt("%s stored as workspace knowledge for %s [%s, %s]%s", record->record_id, here,
		      lifecycle_str(record->lifecycle),
		      workspace_knowledge_verification_str(record->verification),
		      configured ? "\nA description, not configuration: projects.json's build and "
				   "test entries are what SPEAR runs." :
				   "");
}

/**
 * @brief Records the model's statement as a proposal.
 *
 * The record is inert until the operator accepts it.
 *
 * @param note  The statement; whitespace runs are collapsed.
 * @return "OK: ..." or "ERROR: not proposed: ..."; NULL with a pending error
 *         on failure.
 * @exception Exception when the knowledge store cannot be opened.
 */

char *knowledge_commands_propose_knowledge(const char *note)
{
	struct knowledge_store *store;
	struct record *record;
	const char *here;

	store = knowledge_commands_knowledge_store(chat_settings_trace(), "", NULL);
	if (!store)
		return NULL;

	here = knowledge_commands_current_workspace()->workspace_id;
	record = knowledge_store_add(store, here, KIND_PROJECT_FACT, "", collapse(note),
				     PROVENANCE_MODEL_DERIVED, NULL);

	if (!record) {
		char *msg;

		if (!sp_err_is(&KnowledgeError))
			return NULL;

		msg = sp_fmt("ERROR: not proposed: %s", sp_err_msg());
		sp_err_clear();

		return msg;
	}

	if (record->lifecycle != LIFECYCLE_PROPOSED)
		return sp_fmt("OK: already recorded as %s", record->record_id);

	return sp_fmt("OK: proposed %s as workspace knowledge. It is not used until the operator "
		      "accepts it (/knowledge accept %s).", record->record_id, record->record_id);
}

/**
 * @brief Says in one line that this corpus has legacy remembered notes not yet migrated.
 *
 * @return The line; "" when there is nothing to migrate.
 */

char *knowledge_commands_legacy_notes_notice(void)
{
	const char *path = session_workspace_memories_file();
	struct sp_vec *notes;
	int64_t count = 0;
	size_t i;

	if (!sp_fs_is_file(path) || sp_fs_is_file(knowledge_migration_marker(path)))
		return sp_strdup("");

	notes = knowledge_migration_legacy_notes(path);

	if (!notes) {
		if (sp_err_is(&OSError) || sp_err_is(&MemoryStoreError))
			sp_err_clear();

		return sp_strdup("");
	}

	for (i = 0; i < notes->len; i++)
		if (((const struct memory_record *)notes->items[i])->active)
			count++;

	if (!count)
		return sp_strdup("");

	return sp_fmt("%lld legacy remembered note%s no longer shown to turns: /knowledge "
		      "migrate-remember shows what migrating %s would do.", (long long)count,
		      count != 1 ? "s are" : " is", count != 1 ? "them" : "it");
}

/**
 * @brief Where a store's audit events go.
 */

struct audit_target {
	struct trace_emitter *trace; /**< The trace, or NULL for none. */
	const char *task_id;         /**< Task the events belong to. */
	const char *session_id;      /**< Session they belong to, or NULL. */
};

/**
 * @brief Emits one audit event of the store on the trace.
 *
 * @param ctx       The struct audit_target.
 * @param kind      Event name.
 * @param metadata  What the event describes.
 */

static void audit(void *ctx, const char *kind, sp_val *metadata)
{
	struct audit_target *target = static_cast<struct audit_target*>(ctx);
	struct trace_fields fields = { 0 };
	enum event_type type;

	if (!target->trace)
		return;

	if (!event_type_parse(kind, &type))
		return;

	fields.session_id = target->session_id;
	fields.status = EVENT_STATUS_OK;
	fields.metadata = spv_copy(metadata);
	trace_emitter_emit(target->trace, type, target->task_id, &fields);
}

/**
 * @brief Returns the workspace knowledge store, opened once per session.
 *
 * The store is reopened when its default path changed. Its audit goes to the
 * trace this call names.
 *
 * @param trace       Trace the store's audit events are emitted on, or NULL.
 * @param task_id     Task the events belong to; NULL reads as "".
 * @param session_id  Session the events belong to, or NULL.
 * @return The store; NULL with a pending error on failure.
 * @exception Exception when the store cannot be opened.
 */

struct knowledge_store *knowledge_commands_knowledge_store(struct trace_emitter *trace,
							   const char *task_id,
							   const char *session_id)
{
	char *path = workspace_knowledge_default_path();
	struct audit_target *target;

	if (!opened_store || !sp_streq(opened_store->path, path)) {
		if (opened_store)
			knowledge_store_close(opened_store);

		opened_store = knowledge_store_new(path, workspace_knowledge_default_common_path(),
						   false, NULL, NULL);
		if (!opened_store)
			return NULL;
	}

	target = SP_NEW(struct audit_target);
	target->trace = trace;
	target->task_id = task_id ? task_id : "";
	target->session_id = session_id;
	opened_store->audit = audit;
	opened_store->audit_ctx = target;

	return opened_store;
}

/**
 * @brief Identifies this session's workspace, as the context selector does.
 *
 * @return The workspace.
 */

struct workspace_context *knowledge_commands_current_workspace(void)
{
	sp_val *projects = corpus_registry_load_projects();
	bool registered;

	if (!projects) {
		sp_err_clear();
		projects = spv_dict();
	}

	registered = spv_has(projects, session_workspace_project());

	return workspace_context_from_session(session_workspace_project(), spv_dict(), registered,
					      session_workspace_project_root(),
					      session_workspace_corpus_root(), NULL, NULL);
}

/**
 * @brief Maps a short kind name of /knowledge add to the record kind's value.
 *
 * @param name  The name the operator gave.
 * @return The kind's value; the name itself when it is no short name.
 */

static const char *kind_value(const char *name)
{
	static const char *const table[][2] = {
		{ "fact", "PROJECT_FACT" },
		{ "architecture", "ARCHITECTURE_FACT" },
		{ "build", "BUILD_FACT" },
		{ "relation", "COMPONENT_RELATION" },
		{ "decision", "DECISION" },
		{ "command", "COMMAND_KNOWLEDGE" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(table); i++)
		if (sp_streq(name, table[i][0]))
			return table[i][1];

	return name;
}

/**
 * @brief Joins the ids of records.
 *
 * @param records  The records (struct record *).
 * @param sep      Separator.
 * @return The ids joined by sep.
 */

static char *ids_of(const struct sp_vec *records, const char *sep)
{
	struct sp_strv *ids = sp_strv_new();
	size_t i;

	for (i = 0; i < records->len; i++)
		sp_strv_push(ids, ((const struct record *)records->items[i])->record_id);

	return sp_join(sep, ids);
}

/**
 * @brief /knowledge list: the records of the workspace in one lifecycle.
 *
 * @param store      The store.
 * @param workspace  The workspace.
 * @param arguments  The whole command line, searched for the lifecycle flag.
 * @return The text; NULL with a pending error.
 */

static char *command_list(struct knowledge_store *store, struct workspace_context *workspace,
			  const char *arguments)
{
	static const char *const flags[] = { "all", "proposed", "stale", "revoked" };
	static const enum lifecycle wanted[] = { LIFECYCLE_PROPOSED, LIFECYCLE_STALE,
						 LIFECYCLE_REVOKED };
	enum lifecycle active = LIFECYCLE_ACTIVE;
	const enum lifecycle *lifecycles = &active;
	struct sp_strv *words = sp_split(arguments, NULL);
	struct sp_strv *lines = sp_strv_new();
	const char *here = workspace->workspace_id;
	struct sp_vec *records;
	size_t n = 1, i;

	for (i = 0; i < SP_ARRAY_LEN(flags); i++) {
		if (!sp_strv_contains(words, sp_cat("--", flags[i], NULL)))
			continue;

		lifecycles = i ? &wanted[i - 1] : NULL;
		n = i ? 1 : 0;
		break;
	}

	if (!knowledge_store_validate(store, here, workspace->root))
		return NULL;

	records = knowledge_store_list(store, here, lifecycles, n);
	if (!records)
		return NULL;

	for (i = 0; i < records->len; i++) {
		const struct record *record = static_cast<const struct record*>(records->items[i]);
		const char *layer = knowledge_store_layer(store, here, record->record_id);

		if (sp_err())
			return NULL;

		sp_strv_push(lines, sp_fmt("%s  [%s, %s%s]",
					   workspace_knowledge_summary(
						   record, WORKSPACE_KNOWLEDGE_SUMMARY_CHARS, true),
					   lifecycle_str(record->lifecycle),
					   provenance_str(record->provenance),
					   sp_streq(layer, "common") ? ", common" : ""));
	}

	if (!lines->len)
		return sp_fmt("%s: no records", here);

	return sp_fmt("%s\n%s", here, sp_join("\n", lines));
}

/**
 * @brief /knowledge add: records the operator's statement with its options.
 *
 * @param store      The store.
 * @param workspace  The workspace.
 * @param options    The options given, {name: value}.
 * @param text       The statement.
 * @return The text; NULL with a pending error, KnowledgeError included.
 */

static char *command_add(struct knowledge_store *store, struct workspace_context *workspace,
			 struct sp_map *options, const char *text)
{
	static const char *const known[] = { "kind", "subject", "tags", "path", "source", "quote" };
	struct knowledge_store_add_opts opts = { 0 };
	enum provenance provenance = PROVENANCE_USER_CONFIRMED;
	struct sp_strv *names = sp_strv_sorted(sp_map_keys(options));
	struct sp_strv *tags = sp_strv_new(), *pieces;
	const char *here = workspace->workspace_id;
	const char *kind_name, *source;
	struct sp_vec *clashes, *clash = NULL, *active_records;
	struct record *record;
	enum lifecycle active = LIFECYCLE_ACTIVE;
	enum kind kind;
	size_t i, j;

	for (i = 0; i < names->len; i++) {
		bool ok = false;

		for (j = 0; j < SP_ARRAY_LEN(known); j++)
			ok = ok || sp_streq(names->items[i], known[j]);

		if (!ok)
			return sp_fmt("unknown option --%s\n%s", names->items[i],
				      KNOWLEDGE_COMMANDS_KNOWLEDGE_USAGE);
	}

	kind_name = sp_map_has(options, "kind") ? kind_value(static_cast<const char*>(sp_map_get(options, "kind"))) :
						  kind_value("fact");

	/* An unknown kind is refused like any other invalid record. */

	if (!kind_parse(kind_name, &kind)) {
		sp_raise(&KnowledgeError, "%s is not a valid Kind", sp_repr(kind_name));

		return NULL;
	}

	source = static_cast<const char*>(sp_map_get(options, "source"));

	if (!sp_empty(source)) {
		char *path, *line;
		const char *why = "";
		struct source_ref *ref;

		sp_partition(source, ":", &path, &line);
		ref = workspace_knowledge_source_evidence(
			workspace->root, path, sp_or(static_cast<const char*>(sp_map_get(options, "quote")), ""),
			sp_isdigit(line) ? spv_int(sp_to_int(line)) : NULL, &why);

		if (sp_err())
			return NULL;

		if (!ref)
			return sp_fmt("not recorded: %s", why);

		opts.sources = sp_vec_new();
		sp_vec_push((struct sp_vec *)opts.sources, ref);
		provenance = PROVENANCE_PROJECT_SOURCE;
	}

	pieces = sp_split(sp_or(static_cast<const char*>(sp_map_get(options, "tags")), ""), ",");
	for (i = 0; i < pieces->len; i++)
		if (*pieces->items[i])
			sp_strv_push(tags, pieces->items[i]);

	opts.tags = tags;
	opts.paths = !sp_empty(static_cast<const char*>(sp_map_get(options, "path"))) ?
			     sp_strv_of(static_cast<const char*>(sp_map_get(options, "path")), NULL) :
			     sp_strv_new();

	record = knowledge_store_add(store, here, kind, sp_or(static_cast<const char*>(sp_map_get(options, "subject")), ""),
				     text, provenance, &opts);
	if (!record)
		return NULL;

	active_records = knowledge_store_list(store, here, &active, 1);
	if (!active_records)
		return NULL;

	clashes = workspace_knowledge_conflicts(active_records);

	for (i = 0; i < clashes->len && !clash; i++) {
		struct sp_vec *group = static_cast<struct sp_vec*>(clashes->items[i]);

		for (j = 0; j < group->len; j++)
			if (sp_streq(((struct record *)group->items[j])->record_id,
				     record->record_id))
				clash = group;
	}

	if (clash) {
		struct sp_vec *others = sp_vec_new();

		for (j = 0; j < clash->len; j++)
			if (!sp_streq(((struct record *)clash->items[j])->record_id,
				      record->record_id))
				sp_vec_push(others, clash->items[j]);

		return sp_fmt("%s recorded for %s [%s, %s]\nKNOWLEDGE CONFLICT with %s: both stay "
			      "active and neither is preferred; amend or revoke one",
			      record->record_id, here, lifecycle_str(record->lifecycle),
			      workspace_knowledge_verification_str(record->verification),
			      ids_of(others, ", "));
	}

	return sp_fmt("%s recorded for %s [%s, %s]", record->record_id, here,
		      lifecycle_str(record->lifecycle),
		      workspace_knowledge_verification_str(record->verification));
}

/**
 * @brief /knowledge check: stale, revalidated and conflicting records.
 *
 * @param store      The store.
 * @param workspace  The workspace.
 * @return The text; NULL with a pending error.
 */

static char *command_check(struct knowledge_store *store, struct workspace_context *workspace)
{
	enum lifecycle active = LIFECYCLE_ACTIVE;
	const char *here = workspace->workspace_id;
	struct sp_vec *stale, *restored, *records, *clashes;
	struct sp_strv *groups = sp_strv_new();
	const char *a, *b, *c;
	size_t i;

	stale = knowledge_store_validate(store, here, workspace->root);
	if (!stale)
		return NULL;

	restored = knowledge_store_revalidate(store, here, workspace->root);
	if (!restored)
		return NULL;

	records = knowledge_store_list(store, here, &active, 1);
	if (!records)
		return NULL;

	clashes = workspace_knowledge_conflicts(records);
	for (i = 0; i < clashes->len; i++)
		sp_strv_push(groups, ids_of(static_cast<const struct sp_vec*>(clashes->items[i]), " vs "));

	a = stale->len ? ids_of(stale, ", ") : "none";
	b = restored->len ? ids_of(restored, ", ") : "none";
	c = groups->len ? sp_join("; ", groups) : "none";

	return sp_fmt("stale: %s\nrevalidated: %s\nconflicts: %s", a, b, c);
}

/**
 * @brief /knowledge migrate-remember: migrates the legacy notes, or tells what it would do.
 *
 * @param store  The store.
 * @param here   The workspace id.
 * @param rest   The words after the verb.
 * @return The text; NULL with a pending error.
 */

static char *command_migrate(struct knowledge_store *store, const char *here,
			     const struct sp_strv *rest)
{
	const char *memories = session_workspace_memories_file();
	struct sp_strv *counts = sp_strv_new();
	sp_val *report, *value;
	const char *key;
	bool applied;
	size_t i;

	for (i = 0; i < rest->len; i++)
		if (!sp_streq(rest->items[i], "--apply"))
			return sp_strdup("usage: /knowledge migrate-remember [--apply]  (without "
					 "--apply: a dry run)");

	report = knowledge_migration_migrate(store, here, memories,
					     sp_strv_contains(rest, "--apply"));
	if (!report)
		return NULL;

	applied = spv_truthy(spv_get(report, "applied"));

	if (applied)
		store->audit(store->audit_ctx, "knowledge_migrated",
			     spv_dict_of("workspace", spv_str(here),
					 "counts", spv_get(report, "counts"),
					 "records", spv_get(report, "created"),
					 "reason", spv_str("legacy remembered notes"), NULL));

	SPV_DICT_FOREACH(spv_get(report, "counts"), key, value)
		sp_strv_push(counts, sp_fmt("%s %s", sp_replace(key, "_", " "), spv_to_str(value)));

	return sp_fmt("%s: %s legacy notes in %s\n%s%s",
		      applied ? "migrated" : "dry run, nothing changed",
		      spv_to_str(spv_get(report, "found")), sp_path_basename(memories),
		      sp_join(", ", counts),
		      applied || !spv_truthy(spv_get(report, "found")) ?
			      "" :
			      "\n/knowledge migrate-remember --apply to migrate");
}

/**
 * @brief /knowledge purge: deletes the workspace's records once the operator approves.
 *
 * @param store    The store.
 * @param here     The workspace id.
 * @param approve  Approval function; NULL asks on the terminal.
 * @param ctx      Context of approve.
 * @return The text; NULL with a pending error.
 */

static char *command_purge(struct knowledge_store *store, const char *here,
			   knowledge_commands_approve_fn approve, void *ctx)
{
	const char *prompt = sp_fmt("Delete every knowledge record of %s, history included?",
				    here);
	struct sp_vec *left;
	int64_t deleted;
	bool approved;

	approved = approve ? approve(ctx, prompt) : session_workspace_confirm(prompt);

	if (!approved)
		return sp_strdup("nothing deleted");

	deleted = knowledge_store_purge(store, here);
	if (deleted < 0)
		return NULL;

	left = knowledge_store_list(store, here, NULL, 0);
	if (!left)
		return NULL;

	return sp_fmt("deleted %lld records of %s%s", (long long)deleted, here,
		      left->len ? sp_fmt("; %zu common records stay, they come with the image",
					 left->len) :
				  "");
}

/**
 * @brief Runs one parsed /knowledge command.
 *
 * @param store      The store.
 * @param workspace  The workspace.
 * @param arguments  The whole command line.
 * @param verb       The verb.
 * @param options    The options, {name: value}.
 * @param text       The free text after the options.
 * @param approve    Approves a purge, or NULL.
 * @param ctx        Context of approve.
 * @return The text, or NULL for the usage; NULL with a pending error on
 *         failure.
 */

static char *dispatch(struct knowledge_store *store, struct workspace_context *workspace,
		      const char *arguments, const char *verb, struct sp_map *options,
		      const char *text, knowledge_commands_approve_fn approve, void *ctx)
{
	struct sp_strv *rest = sp_streq(verb, "add") ? sp_strv_new() : sp_split(text, NULL);
	const char *here = workspace->workspace_id;
	struct record *record;

	if (sp_streq(verb, "list"))
		return command_list(store, workspace, arguments);

	if (sp_streq(verb, "add"))
		return command_add(store, workspace, options, text);

	if (sp_streq(verb, "show") && rest->len == 1) {
		struct sp_vec *history;

		record = knowledge_store_get(store, here, rest->items[0]);

		if (!record) {
			if (sp_err())
				return NULL;

			return sp_fmt("%s: no such record in this workspace", rest->items[0]);
		}

		history = knowledge_store_history(store, here, rest->items[0]);
		if (!history)
			return NULL;

		return workspace_knowledge_detail(record, history);
	}

	if (sp_streq(verb, "accept") && rest->len == 1) {
		record = knowledge_store_accept(store, here, rest->items[0]);

		return record ? sp_fmt("%s is now active", record->record_id) : NULL;
	}

	if (sp_streq(verb, "revoke") && rest->len) {
		record = knowledge_store_revoke(store, here, rest->items[0],
						sp_join(" ", sp_strv_slice(rest, 1, INT64_MAX)));

		return record ? sp_fmt("%s revoked (kept in the history; /knowledge purge deletes)",
				       record->record_id) :
				NULL;
	}

	if (sp_streq(verb, "amend") && rest->len >= 2) {
		record = knowledge_store_amend(store, here, rest->items[0],
					       sp_split_n(text, NULL, 1)->items[1]);

		return record ? sp_fmt("%s is now version %lld", record->record_id,
				       (long long)record->version) :
				NULL;
	}

	if (sp_streq(verb, "check") && !rest->len)
		return command_check(store, workspace);

	if (sp_streq(verb, "export") && rest->len <= 1) {
		sp_val *exported = knowledge_store_export(store, here);
		char *json;

		if (!exported)
			return NULL;

		json = sp_json_dumps_ex(exported, SP_JSON_UNICODE, 1);

		if (rest->len) {
			if (sp_fs_write_text(rest->items[0], json) < 0)
				return NULL;

			return sp_fmt("exported %s to %s", here, rest->items[0]);
		}

		return json;
	}

	if (sp_streq(verb, "migrate-remember"))
		return command_migrate(store, here, rest);

	if (sp_streq(verb, "purge") && !rest->len)
		return command_purge(store, here, approve, ctx);

	return sp_strdup(KNOWLEDGE_COMMANDS_KNOWLEDGE_USAGE);
}

/**
 * @brief Runs one /knowledge command, for this session's exact workspace.
 *
 * The line is a verb, its options (each value one word, or quoted), then free
 * text taken exactly as written. A refusal by the store is answered as text
 * ("not recorded: ..."); an unknown verb with the usage.
 *
 * @param arguments  What follows "/knowledge"; empty means "list".
 * @param approve    Approves a purge; NULL to ask the operator on the terminal.
 * @param ctx        Context of `approve`.
 * @return The text to show; NULL with a pending error on failure.
 * @exception OSError when an export file cannot be written.
 * @exception Exception when the knowledge store cannot be opened.
 */

char *knowledge_commands_knowledge_command(const char *arguments,
					   knowledge_commands_approve_fn approve, void *ctx)
{
	struct sp_map *options = sp_map_new();
	struct knowledge_store *store;
	struct workspace_context *workspace;
	char *verb, *remainder, *result;

	store = knowledge_commands_knowledge_store(chat_settings_trace(), "", NULL);
	if (!store)
		return NULL;

	workspace = knowledge_commands_current_workspace();
	if (!workspace)
		return NULL;

	/*
	 * A verb, its options (each value one word, or quoted), then free text
	 * taken exactly as written: a statement is prose, not shell.
	 */

	sp_partition(sp_strip(sp_or(arguments, "")), " ", &verb, &remainder);
	if (!*verb)
		verb = (char*)"list";

	for (;;) {
		struct sp_match *m = sp_re_match_p("\\s*--(\\w+)\\s+(\"[^\"]*\"|'[^']*'|\\S+)", 0,
						   remainder);
		const char *value;

		if (!m)
			break;

		value = sp_match_group(m, 2);
		if (*value == '"' || *value == '\'')
			value = sp_slice(value, 1, -1);

		sp_map_set(options, sp_match_group(m, 1), (void *)value);
		remainder = remainder + sp_match_end(m, 0);
	}

	result = dispatch(store, workspace, sp_or(arguments, ""), verb, options,
			  sp_strip(remainder), approve, ctx);

	if (!result && sp_err_is(&KnowledgeError)) {
		result = sp_fmt("not recorded: %s", sp_err_msg());
		sp_err_clear();
	}

	return result;
}
