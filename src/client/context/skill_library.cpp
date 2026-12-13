/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The skill library: reads and writes skill files with their frontmatter,
 * decides where a skill applies, and keeps the vector index in step with the
 * files on disk.
 */

#include <client/context/skill_library.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <common/sp_time.h>

#define FRONTMATTER "\\A---[ \\t]*\\n(.*?)\\n---[ \\t]*\\n?"
#define ISO_SECONDS "%Y-%m-%dT%H:%M:%S"

SP_EXC_DEFINE(SkillError, ValueError);

/**
 * @brief Allocates a skill with the default field values.
 *
 * @return A skill of version 1 scoped to "any", with nothing declared.
 */

struct skill *skill_new(void)
{
	struct skill *self = SP_NEW(struct skill);

	self->name = "";
	self->body = "";
	self->description = "";
	self->scope = sp_strv_of(SKILL_LIBRARY_ANY_SCOPE, NULL);
	self->requires_ = sp_strv_new();
	self->tags = sp_strv_new();
	self->version = 1;
	self->created = "";
	self->updated = "";
	self->extra = sp_map_new();

	return self;
}

/**
 * @brief Gives one line for a listing.
 *
 * @param self  Skill.
 * @return The description, else the first non-empty line of the body without
 *         its heading marks, else "".
 */

const char *skill_summary(const struct skill *self)
{
	struct sp_strv *lines;
	size_t i;

	if (!sp_empty(self->description))
		return self->description;

	lines = sp_splitlines(self->body, false);

	for (i = 0; i < lines->len; i++) {
		char *stripped = sp_strip(sp_lstrip_chars(sp_strip(lines->items[i]), "#"));

		if (*stripped)
			return stripped;
	}

	return "";
}

/**
 * @brief Gives the text that is embedded and injected, never the frontmatter.
 *
 * @param self  Skill.
 * @return A heading with the name, the description when there is one, then
 *         the body.
 */

char *skill_document(const struct skill *self)
{
	if (sp_empty(self->description))
		return sp_cat("# Skill: ", self->name, "\n\n", self->body, NULL);

	return sp_cat("# Skill: ", self->name, "\n\n", self->description, "\n\n", self->body, NULL);
}

/**
 * @brief Identifies what would be indexed, to reconcile file and index.
 *
 * @param self  Skill.
 * @return The first 32 hex digits of the SHA-256 of the document.
 */

char *skill_digest(const struct skill *self)
{
	return sp_slice(sp_sha256_hex(skill_document(self)), 0, 32);
}

/**
 * @brief Reduces a name to the form used for the file and the index.
 *
 * @param name  Name as given; NULL reads as "".
 * @return Lower case, runs of other characters replaced by one dash, no dash
 *         at either end, at most 60 characters.
 */

char *skill_library_normalize_name(const char *name)
{
	char *dashed = sp_re_sub_p("[^a-z0-9-]+", 0, "-", sp_lower(name ? name : ""), 0);

	return sp_cpslice(sp_strip_chars(dashed, "-"), 0, 60);
}

/**
 * @brief Reads a scalar, or a "[a, b]" or "a, b" list, as strings.
 *
 * @param raw  Frontmatter value.
 * @return The non-empty items with their quotes removed.
 */

static struct sp_strv *split_values(const char *raw)
{
	char *inner = sp_strip(raw);
	struct sp_strv *parts, *found = sp_strv_new();
	size_t i;

	if (sp_startswith(inner, "[") && sp_endswith(inner, "]"))
		inner = sp_cpslice(inner, 1, -1);

	parts = sp_split(inner, ",");

	for (i = 0; i < parts->len; i++) {
		char *part = sp_strip_chars(sp_strip(parts->items[i]), "'\"");

		if (*part)
			sp_strv_push(found, part);
	}

	return found;
}

/**
 * @brief Reads the frontmatter mapping and the body below it.
 *
 * Deliberately not a YAML parser: it reads the flat "key: value" block this
 * harness writes, and a block it cannot read is treated as ordinary markdown,
 * so that a stray colon never loses a skill.
 *
 * @param text    Whole text of the skill file.
 * @param fields  Receives the keys, lower case, mapped to their const char * value.
 * @return The body; the whole text when there is no readable block.
 */

static const char *parse_frontmatter(const char *text, struct sp_map **fields)
{
	struct sp_match *match = sp_re_match_p(FRONTMATTER, SP_RE_S, text);
	struct sp_strv *lines;
	size_t i;

	*fields = sp_map_new();

	if (!match)
		return text;

	lines = sp_splitlines(sp_match_group(match, 1), false);

	for (i = 0; i < lines->len; i++) {
		const char *line = lines->items[i];
		char *key, *value;

		if (sp_empty(sp_strip(line)) || sp_startswith(sp_lstrip(line), "#"))
			continue;

		/* Nested blocks, continuations and keyless lines are beyond this reader. */

		if (line[0] == ' ' || line[0] == '\t' || !strchr(line, ':')) {
			*fields = sp_map_new();

			return text;
		}

		sp_partition(line, ":", &key, &value);
		sp_map_set(*fields, sp_lower(sp_strip(key)), sp_strip(value));
	}

	return text + sp_match_end(match, 0);
}

/**
 * @brief Reads a frontmatter field.
 *
 * @param fields  Frontmatter mapping.
 * @param key     Key to read.
 * @return Its value, "" when absent.
 */

static const char *field_or_empty(const struct sp_map *fields, const char *key)
{
	return sp_or(static_cast<const char*>(sp_map_get(fields, key)), "");
}

/**
 * @brief Reads one skill file; a file with no frontmatter is a valid skill.
 *
 * @param name  Name taken from the file, used when the frontmatter gives none.
 * @param text  Whole text of the file.
 * @return The skill.
 */

struct skill *skill_library_parse_skill(const char *name, const char *text)
{
	static const char *const known[] = { "name",	"description", "scope", "version",
					     "created", "updated",     "requires", "tags" };
	struct skill *skill = skill_new();
	struct sp_map *fields;
	const char *body = parse_frontmatter(text, &fields);
	const char *key;
	void *value;
	int64_t version = 1;
	struct sp_strv *scope;
	size_t i;

	if (!sp_parse_int(sp_or(static_cast<const char*>(sp_map_get(fields, "version")), "1"), &version))
		version = 1;

	scope = split_values(field_or_empty(fields, "scope"));
	skill->name = skill_library_normalize_name(
		static_cast<const char*>(sp_empty(static_cast<const char*>(sp_map_get(fields, "name"))) ? name : sp_map_get(fields, "name")));
	skill->body = sp_strip(body);
	skill->description = sp_strip_chars(sp_strip(field_or_empty(fields, "description")),
					    "'\"");
	skill->scope = scope->len ? scope : sp_strv_of(SKILL_LIBRARY_ANY_SCOPE, NULL);
	skill->requires_ = split_values(field_or_empty(fields, "requires"));
	skill->tags = split_values(field_or_empty(fields, "tags"));
	skill->version = version > 1 ? version : 1;
	skill->created = field_or_empty(fields, "created");
	skill->updated = field_or_empty(fields, "updated");

	SP_MAP_FOREACH(fields, key, value) {
		bool is_known = false;

		for (i = 0; i < SP_ARRAY_LEN(known); i++)
			is_known = is_known || sp_streq(key, known[i]);

		if (!is_known)
			sp_map_set(skill->extra, key, value);
	}

	skill->declared = fields->len > 0;
	skill->scope_declared = scope->len > 0;

	return skill;
}

/**
 * @brief Renders a skill as its file is written: frontmatter, then the procedure.
 *
 * @param skill  Skill.
 * @return The file text.
 */

char *skill_library_render_skill(const struct skill *skill)
{
	struct sp_strv *lines = sp_strv_of(sp_cat("name: ", skill->name, NULL), NULL);
	const char *key;
	void *value;

	if (!sp_empty(skill->description))
		sp_strv_push(lines, sp_cat("description: ", skill->description, NULL));

	sp_strv_push(lines, sp_cat("scope: [", sp_join(", ", skill->scope), "]", NULL));

	if (skill->requires_->len)
		sp_strv_push(lines,
			     sp_cat("requires: [", sp_join(", ", skill->requires_), "]", NULL));

	if (skill->tags->len)
		sp_strv_push(lines, sp_cat("tags: [", sp_join(", ", skill->tags), "]", NULL));

	sp_strv_push(lines, sp_fmt("version: %lld", (long long)skill->version));

	if (!sp_empty(skill->created))
		sp_strv_push(lines, sp_cat("created: ", skill->created, NULL));

	if (!sp_empty(skill->updated))
		sp_strv_push(lines, sp_cat("updated: ", skill->updated, NULL));

	SP_MAP_FOREACH(skill->extra, key, value)
		sp_strv_push(lines, sp_cat(key, ": ", (const char *)value, NULL));

	return sp_cat("---\n", sp_join("\n", lines), "\n---\n\n", sp_strip(skill->body), "\n",
		      NULL);
}

/**
 * @brief Reads every skill of a directory, by file name.
 *
 * @param directory  Skill directory; a missing one is an empty one.
 * @return struct skill *; files that cannot be opened are skipped. NULL with
 *         a pending error otherwise.
 * @exception OSError when the directory cannot be listed.
 * @exception UnicodeDecodeError when a skill file is not UTF-8.
 */

struct sp_vec *skill_library_load_library(const char *directory)
{
	struct sp_vec *skills = sp_vec_new();
	struct sp_strv *names;
	size_t i;

	if (!sp_fs_is_dir(directory))
		return skills;

	names = sp_fs_listdir(directory);

	if (!names)
		return NULL;

	sp_strv_sort(names);

	for (i = 0; i < names->len; i++) {
		const char *filename = names->items[i];
		char *text;

		if (!sp_endswith(filename, ".md"))
			continue;

		text = sp_fs_read_text(sp_path_join(directory, filename, NULL));

		if (!text) {
			if (!sp_err_is(&OSError))
				return NULL;

			sp_err_clear();
			continue;
		}

		sp_vec_push(skills, skill_library_parse_skill(
					    sp_slice(filename, 0, (int64_t)strlen(filename) - 3),
					    text));
	}

	return skills;
}

/**
 * @brief Tells where skills are saved when the library cannot be written.
 *
 * An image ships the library read-only, and what a session learns there goes
 * to the state directory instead.
 *
 * @param shipped    Shipped skill directory.
 * @param state_dir  State directory of the user.
 * @return The user's own skill directory; NULL when the library itself can
 *         be written or does not exist.
 */

char *skill_library_own_directory(const char *shipped, const char *state_dir)
{
	if (!sp_fs_is_dir(shipped) || sp_fs_access(shipped, W_OK))
		return NULL;

	return sp_path_join(state_dir, "skills", NULL);
}

/**
 * @brief Indexes a library by skill name, a later skill replacing an earlier one.
 *
 * @param by_name  Map to fill, name -> struct skill *.
 * @param skills   struct skill *.
 */

static void index_by_name(struct sp_map *by_name, const struct sp_vec *skills)
{
	size_t i;

	for (i = 0; i < skills->len; i++) {
		struct skill *skill = static_cast<struct skill*>(skills->items[i]);

		sp_map_set(by_name, skill->name, skill);
	}
}

/**
 * @brief Reads the shipped library with the user's own over it, by name.
 *
 * @param shipped  Shipped skill directory.
 * @param own      The user's own directory; NULL or "" when there is none.
 * @return struct skill *, sorted by name; a skill saved again by the user
 *         answers for the shipped one. NULL with a pending error as
 *         skill_library_load_library().
 */

struct sp_vec *skill_library_load_layered(const char *shipped, const char *own)
{
	struct sp_map *skills = sp_map_new();
	struct sp_vec *found = sp_vec_new();
	struct sp_vec *library = skill_library_load_library(shipped);
	struct sp_strv *names;
	size_t i;

	if (!library)
		return NULL;

	index_by_name(skills, library);

	if (!sp_empty(own)) {
		library = skill_library_load_library(own);

		if (!library)
			return NULL;

		index_by_name(skills, library);
	}

	names = sp_map_keys(skills);
	sp_strv_sort(names);

	for (i = 0; i < names->len; i++)
		sp_vec_push(found, sp_map_get(skills, names->items[i]));

	return found;
}

/**
 * @brief Saves into the user's layer when there is one.
 *
 * A shipped skill saved again starts from the shipped file, so its history
 * carries over.
 *
 * @param shipped  Shipped skill directory.
 * @param own      The user's own directory; NULL or "" saves into shipped.
 * @param name     Name of the skill.
 * @param content  Procedure text.
 * @param details  Options; NULL for the defaults.
 * @return The saved skill; NULL with a pending error on failure.
 * @exception SkillError when the name or the content is empty.
 * @exception OSError when a file cannot be read, copied or written.
 */

struct skill *skill_library_save_layered(const char *shipped, const char *own, const char *name,
					 const char *content,
					 const struct skill_library_save_opts *details)
{
	char *filename, *source, *target;

	if (sp_empty(own))
		return skill_library_save(shipped, name, content, details);

	filename = sp_cat(skill_library_normalize_name(name), ".md", NULL);
	source = sp_path_join(shipped, filename, NULL);
	target = sp_path_join(own, filename, NULL);

	if (sp_fs_is_file(source) && !sp_fs_exists(target)) {
		if (sp_fs_makedirs(own, 0777, true) < 0 || sp_fs_copyfile(source, target) < 0)
			return NULL;
	}

	return skill_library_save(own, name, content, details);
}

/**
 * @brief Lists the declared commands this machine does not have.
 *
 * Checked on the host: the sandbox binds the same root, so a command absent
 * here is absent there too.
 *
 * @param skill  Skill.
 * @param which  Command lookup; NULL looks on the PATH.
 * @param ctx    Context of the lookup.
 * @return The missing commands, in declaration order.
 */

struct sp_strv *skill_library_missing_requirements(const struct skill *skill,
						   skill_library_which_fn which, void *ctx)
{
	struct sp_strv *missing = sp_strv_new();
	size_t i;

	for (i = 0; i < skill->requires_->len; i++) {
		const char *command = skill->requires_->items[i];
		const char *found = which ? which(ctx, command) : sp_fs_which(command, NULL);

		if (sp_empty(found))
			sp_strv_push(missing, command);
	}

	return missing;
}

/**
 * @brief Tells whether a skill belongs in this session's prompt.
 *
 * A skill is withheld only where its own frontmatter says it does not apply,
 * or where a command it declares is not installed.
 *
 * @param skill  Skill.
 * @param opts   Project, kind, families and command lookup; NULL for none.
 * @return true when the skill applies.
 */

bool skill_library_applies_to(const struct skill *skill,
			      const struct skill_library_applies_to_opts *opts)
{
	static const struct skill_library_applies_to_opts none = {};
	struct sp_set *wanted = sp_set_new();
	size_t i;

	if (!opts)
		opts = &none;

	if (skill_library_missing_requirements(skill, opts->which, opts->which_ctx)->len)
		return false;

	if (sp_strv_contains(skill->scope, SKILL_LIBRARY_ANY_SCOPE))
		return true;

	if (!sp_empty(opts->project))
		sp_set_add(wanted, opts->project);

	if (!sp_empty(opts->kind))
		sp_set_add(wanted, opts->kind);

	for (i = 0; opts->families && i < opts->families->len; i++)
		sp_set_add(wanted, sp_cat("family:", opts->families->items[i], NULL));

	for (i = 0; i < skill->scope->len; i++) {
		if (sp_set_has(wanted, skill->scope->items[i]))
			return true;
	}

	return false;
}

/**
 * @brief Makes the index agree with the directory and reports what moved.
 *
 * Only what changed is embedded: the digest of the indexed document is kept
 * beside it. Records with no file behind them are dropped.
 *
 * @param skills      struct skill *, the library on disk.
 * @param collection  Index to reconcile.
 * @param project     Project recorded with each indexed skill; NULL reads as "".
 * @return A dict with the counts indexed, removed and added; NULL with a
 *         pending error when the collection fails.
 */

sp_val *skill_library_reconcile(const struct sp_vec *skills,
				struct skill_library_collection *collection, const char *project)
{
	struct sp_map *by_name = sp_map_new();
	struct sp_map *indexed = sp_map_new(); /* id -> sp_val * digest */
	struct sp_vec *stale = sp_vec_new();
	struct sp_strv *orphaned = sp_strv_new();
	sp_val *existing, *ids, *metadatas;
	const char *identifier;
	int64_t added = 0;
	size_t i, n;

	index_by_name(by_name, skills);
	existing = collection->get(collection->self, sp_strv_of("metadatas", NULL));

	if (!existing)
		return NULL;

	ids = spv_get(existing, "ids");
	metadatas = spv_get(existing, "metadatas");
	n = spv_len(ids) < spv_len(metadatas) ? spv_len(ids) : spv_len(metadatas);

	for (i = 0; i < n; i++) {
		sp_val *metadata = spv_at(metadatas, (int64_t)i);
		sp_val *value = spv_str("");

		if (spv_truthy(metadata) && spv_has(metadata, "digest"))
			value = spv_get(metadata, "digest");

		sp_map_set(indexed, spv_to_str(spv_at(ids, (int64_t)i)), value);
	}

	for (i = 0; i < skills->len; i++) {
		struct skill *skill = static_cast<struct skill*>(skills->items[i]);
		sp_val *known = static_cast<sp_val*>(sp_map_get(indexed, skill->name));

		if (!sp_map_has(indexed, skill->name) || !spv_is_str(known) ||
		    !sp_streq(spv_as_str(known), skill_digest(skill)))
			sp_vec_push(stale, skill);
	}

	for (i = 0; i < indexed->len; i++) {
		identifier = indexed->entries[i].key;

		if (!sp_map_has(by_name, identifier))
			sp_strv_push(orphaned, identifier);
	}

	if (stale->len) {
		struct sp_strv *stale_ids = sp_strv_new();
		struct sp_strv *documents = sp_strv_new();
		sp_val *records = spv_list();

		for (i = 0; i < stale->len; i++) {
			struct skill *skill = static_cast<struct skill*>(stale->items[i]);

			sp_strv_push(stale_ids, skill->name);
			sp_strv_push(documents, skill_document(skill));
			spv_append(records,
				   spv_dict_of("name", spv_str(skill->name), "project",
					       spv_str(project ? project : ""), "digest",
					       spv_str(skill_digest(skill)), "scope",
					       spv_str(sp_join(",", skill->scope)), "requires",
					       spv_str(sp_join(",", skill->requires_)), "ts",
					       spv_str(sp_time_strftime(ISO_SECONDS, sp_time_now(),
									true)),
					       NULL));
		}

		if (collection->upsert(collection->self, stale_ids, documents, records) < 0)
			return NULL;
	}

	if (orphaned->len && collection->delete_(collection->self, orphaned) < 0)
		return NULL;

	for (i = 0; i < stale->len; i++) {
		struct skill *skill = static_cast<struct skill*>(stale->items[i]);

		if (!sp_map_has(indexed, skill->name))
			added++;
	}

	return spv_dict_of("indexed", spv_int((int64_t)stale->len), "removed",
			   spv_int((int64_t)orphaned->len), "added", spv_int(added), NULL);
}

/**
 * @brief Writes a skill file, preserving what a previous version established.
 *
 * An overwrite keeps the original creation stamp and bumps the version. Scope
 * and requirements survive an overwrite that does not restate them.
 *
 * @param directory  Skill directory, created when missing.
 * @param name       Name of the skill.
 * @param content    Procedure text.
 * @param opts       Options; NULL for the defaults.
 * @return The saved skill; NULL with a pending error on failure.
 * @exception SkillError when the name or the content is empty.
 * @exception OSError when the file cannot be read or written.
 */

struct skill *skill_library_save(const char *directory, const char *name, const char *content,
				 const struct skill_library_save_opts *opts)
{
	static const struct skill_library_save_opts defaults = {};
	struct skill *previous = NULL, *skill;
	char *path, *stamp, *description;

	if (!opts)
		opts = &defaults;

	name = skill_library_normalize_name(name);

	if (!*name || sp_empty(sp_strip(content ? content : "")))
		return static_cast<struct skill*>(sp_raise(&SkillError, "a skill needs a name and a content"));

	path = sp_path_join(directory, sp_cat(name, ".md", NULL), NULL);

	if (sp_fs_exists(path)) {
		char *text = sp_fs_read_text(path);

		if (!text)
			return NULL;

		previous = skill_library_parse_skill(name, text);
	}

	stamp = opts->now ? sp_time_strftime_tm(ISO_SECONDS, opts->now)
			  : sp_time_strftime(ISO_SECONDS, sp_time_now(), true);
	description = sp_strip(opts->description ? opts->description : "");
	skill = skill_new();
	skill->name = name;
	skill->body = sp_strip(content);
	skill->description = *description ? description : previous ? previous->description : "";

	if (opts->scope && opts->scope->len)
		skill->scope = sp_strv_copy(opts->scope);
	else if (previous)
		skill->scope = previous->scope;

	if (opts->requires_ && opts->requires_->len)
		skill->requires_ = sp_strv_copy(opts->requires_);
	else if (previous)
		skill->requires_ = previous->requires_;

	if (previous) {
		skill->tags = previous->tags;
		skill->version = previous->version + 1;
		skill->extra = previous->extra;
	}

	skill->created = previous && !sp_empty(previous->created) ? previous->created : stamp;
	skill->updated = stamp;
	skill->declared = true;

	/* The file written below always states its scope. */

	skill->scope_declared = true;

	if (sp_fs_makedirs(directory, 0777, true) < 0)
		return NULL;

	if (sp_fs_write_text(path, skill_library_render_skill(skill)) < 0)
		return NULL;

	return skill;
}
