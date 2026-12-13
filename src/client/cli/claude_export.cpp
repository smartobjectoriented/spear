/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The rules and skills of this install, laid out for Claude Code: rules under
 * .claude/rules/, skills under .claude/skills/, as a tar on the standard
 * output or written into a directory.
 */

#include <client/cli/claude_export.h>

#include <errno.h>

#include <client/cli/chat_settings.h>
#include <client/cli/corpus_registry.h>
#include <client/context/context_selection.h>
#include <client/context/context_sources.h>
#include <client/context/skill_library.h>
#include <client/context/workspace_context.h>
#include <client/evidence/project_build.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_time.h>

/**
 * @brief Lists what a scope is matched against for a corpus.
 *
 * The corpus, the ones it federates and the families its registry entry
 * declares, each family as "family:<name>".
 *
 * @param projects  The projects, {name: spec}.
 * @param corpus    The corpus name.
 * @param families  The families of the corpus; NULL for none.
 * @return The names.
 */

struct sp_set *claude_export_corpus_names(const sp_val *projects, const char *corpus,
					  const struct sp_strv *families)
{
	struct sp_set *names = sp_set_new();
	sp_val *item;
	size_t i;

	sp_set_add(names, corpus);

	SPV_LIST_FOREACH(spv_get(spv_get(projects, corpus), "corpora"), item)
		sp_set_add(names, spv_to_str(item));

	for (i = 0; families && i < families->len; i++)
		sp_set_add(names, sp_cat("family:", families->items[i], NULL));

	return names;
}

/**
 * @brief Tells whether a set holds one of the values of a scope.
 *
 * @param names  The set.
 * @param scope  The scope: kind first, then its values.
 * @return Whether a value after the kind is in the set.
 */

static bool scope_meets(const struct sp_set *names, const struct sp_strv *scope)
{
	size_t i;

	for (i = 1; i < scope->len; i++)
		if (sp_set_has(names, scope->items[i]))
			return true;

	return false;
}

/**
 * @brief Lays out the rule files for Claude Code.
 *
 * Kept: the generic rules, and the project rules whose scope names one of
 * `names`. A rule's path scope becomes a `paths` header, so the rule is read
 * only when a file under one of them is.
 *
 * @param rules  File name -> text (const char *) of the rule directory.
 * @param names  What a scope is matched against.
 * @return The files, in the order of the sorted rule names.
 */

struct sp_map *claude_export_export_rules(const struct sp_map *rules, const struct sp_set *names)
{
	struct sp_strv *fnames = sp_strv_sorted(sp_map_keys(rules));
	struct sp_map *files = sp_map_new();
	size_t i, j;

	for (i = 0; i < fnames->len; i++) {
		const char *fname = fnames->items[i];
		struct context_sources_parse_rule_result *rule;
		const char *kind, *title, *header = "";
		char *root, *ext;

		if (!sp_endswith(fname, ".md"))
			continue;

		rule = context_sources_parse_rule(sp_strip(static_cast<const char*>(sp_map_get(rules, fname))));

		if (sp_empty(rule->body))
			continue;

		kind = sp_strv_at(rule->scope, 0);

		if (!sp_streq(kind, CONTEXT_SELECTION_GENERIC) &&
		    !(sp_streq(kind, CONTEXT_SELECTION_PROJECTS) && scope_meets(names, rule->scope)))
			continue;

		sp_path_splitext(fname, &root, &ext);
		title = sp_re_sub_p("^\\d+-", 0, "", root, 0);

		if (rule->paths && rule->paths->len) {
			struct sp_buf *listed = sp_buf_new();

			for (j = 0; j < rule->paths->len; j++)
				sp_buf_addf(listed, "  - \"%s\"\n", rule->paths->items[j]);

			header = sp_fmt("---\npaths:\n%s---\n\n", sp_buf_str(listed));
		}

		sp_map_set(files, sp_fmt(".claude/rules/%s%s.md", CLAUDE_EXPORT_RULE_PREFIX, title),
			   sp_fmt("%s# %s\n\n%s\n", header, title, rule->body));
	}

	return files;
}

/**
 * @brief Lays out the skills whose stated scope covers the corpus.
 *
 * @param skills  The skill library: struct skill *.
 * @param names   What a scope is matched against.
 * @return The files, one SKILL.md per skill kept.
 */

struct sp_map *claude_export_export_skills(const struct sp_vec *skills,
					   const struct sp_set *names)
{
	struct sp_map *files = sp_map_new();
	size_t i, j;

	for (i = 0; i < skills->len; i++) {
		const struct skill *skill = static_cast<const struct skill*>(skills->items[i]);
		const char *description, *quoted;
		bool covered = sp_strv_contains(skill->scope, "any");

		for (j = 0; !covered && skill->scope && j < skill->scope->len; j++)
			covered = sp_set_has(names, skill->scope->items[j]);

		if (!covered)
			continue;

		description = sp_join(" ", sp_split(skill_summary(skill), NULL));

		if (sp_cplen(description) > CLAUDE_EXPORT_DESCRIPTION_MAX)
			description = sp_cat(sp_rstrip(sp_cpslice(description, 0,
								  CLAUDE_EXPORT_DESCRIPTION_MAX - 1)),
					     "…", NULL);

		/* A description is YAML: quoted, so a colon in it stays text. */

		quoted = sp_replace(sp_replace(description, "\\", "\\\\"), "\"", "\\\"");
		sp_map_set(files, sp_fmt(".claude/skills/%s/SKILL.md", skill->name),
			   sp_fmt("---\nname: %s\ndescription: \"%s\"\n---\n\n%s\n", skill->name,
				  quoted, sp_strip(skill->body)));
	}

	return files;
}

/**
 * @brief Lays out what a turn gets beside the rule directory.
 *
 * @param candidates  The files to write: struct claude_export_session_file *.
 * @return The files; one whose candidates hold no text is left out.
 */

struct sp_map *claude_export_export_session(const struct sp_vec *candidates)
{
	struct sp_map *files = sp_map_new();
	size_t i, j;

	for (i = 0; i < candidates->len; i++) {
		const struct claude_export_session_file *file = static_cast<const struct claude_export_session_file*>(candidates->items[i]);
		struct sp_buf *text = sp_buf_new();
		char *stripped;

		for (j = 0; file->found && j < file->found->len; j++)
			sp_buf_add(text, ((const struct candidate *)file->found->items[j])->text);

		stripped = sp_strip(sp_buf_str(text));

		if (*stripped)
			sp_map_set(files, sp_cat(".claude/rules/", file->name, NULL),
				   sp_cat(stripped, "\n", NULL));
	}

	return files;
}

/**
 * @brief Finds the corpus's map as a turn finds it.
 *
 * The file the tree carries, at the working directory then at the corpus
 * root, else the one shipped under the corpus's name.
 *
 * @param tree     The working directory; NULL or "" for none.
 * @param root     The corpus root; NULL or "" for none.
 * @param corpus   The corpus name; NULL or "" for none.
 * @param shipped  Directory of the shipped maps.
 * @param label    Receives whose map it is; "" when there is none.
 * @param text     Receives the map; "" when there is none.
 * @return 0, or -1 with a pending error.
 * @exception OSError when a map exists and cannot be read.
 */

int claude_export_corpus_map(const char *tree, const char *root, const char *corpus,
			     const char *shipped, const char **label, const char **text)
{
	const char *wheres[2] = { tree, root };
	struct sp_set *seen = sp_set_new();
	const char *path, *content;
	size_t i;

	for (i = 0; i < 2; i++) {
		const char *where = wheres[i];

		path = !sp_empty(where) ?
			       sp_path_realpath(sp_path_join(where, CLAUDE_EXPORT_CORPUS_RULES_FILE,
							     NULL)) :
			       "";

		if (!*path || sp_set_has(seen, path) || !sp_fs_is_file(path))
			continue;

		sp_set_add(seen, path);

		content = sp_fs_read_text(path);
		if (!content)
			return -1;

		content = sp_strip(content);

		if (*content) {
			*label = sp_path_basename(sp_path_realpath(where));
			*text = content;

			return 0;
		}
	}

	path = !sp_empty(corpus) ? sp_path_join(shipped, sp_cat(corpus, ".md", NULL), NULL) : "";

	if (*path && sp_fs_is_file(path)) {
		content = sp_fs_read_text(path);
		if (!content)
			return -1;

		content = sp_strip(content);

		if (*content) {
			*label = sp_cat(corpus, ", shipped", NULL);
			*text = content;

			return 0;
		}
	}

	*label = "";
	*text = "";

	return 0;
}

/**
 * @brief Writes the rule that says what this session shares with SPEAR and how it arrives.
 *
 * @param corpus  The corpus name; NULL or "" for an unregistered tree.
 * @return The rule's text.
 */

char *claude_export_knowledge_base(const char *corpus)
{
	const char *tree = !sp_empty(corpus) ? sp_fmt("the corpus `%s`", corpus) : "this tree";

	return sp_fmt(
		"# Shared knowledge base\n\n"
		"This session works on %s with the knowledge base SPEAR uses for it: "
		"the rules beside this one, the skills, the corpus index and the knowledge "
		"recorded for the workspace.\n\n"
		"- A request arrives with a `Retrieved Context` section when the corpus is "
		"indexed: the passages that match it, each headed by its path relative to "
		"the corpus root. Start from them; open the files they name rather than "
		"searching the tree again.\n"
		"- `search_corpus` (MCP server `spear-corpus`) searches the same index. Use "
		"it for what the retrieved context does not cover, before grep or a walk "
		"through the tree; `list_corpora` names what is indexed.\n"
		"- A `Workspace knowledge` section carries what has been recorded about "
		"this workspace. `spear-knowledge list` and `spear-knowledge show <id>` "
		"print the records; `spear-knowledge propose '<json>'` suggests one, with "
		"`kind`, `subject` and `statement`, which is used only once the operator "
		"accepts it.\n",
		tree);
}

/**
 * @brief Writes an octal number into a field of a tar header.
 *
 * @param field  The field.
 * @param size   Its size; the value takes size - 1 digits and a NUL.
 * @param value  The number.
 */

static void tar_octal(char *field, size_t size, uint64_t value)
{
	char digits[32];

	/* Callers pass values that fit the field; a wider one keeps its low digits. */

	snprintf(digits, sizeof(digits), "%0*llo", (int)(size - 1), (unsigned long long)value);
	memcpy(field, digits + strlen(digits) - (size - 1), size);
}

/**
 * @brief Writes one 512-byte header block.
 *
 * @param out    The stream.
 * @param name   Entry name, at most 100 bytes.
 * @param size   Size of the data that follows.
 * @param mtime  Modification time, in seconds.
 * @param type   Entry type: '0' for a file, 'x' for extended attributes.
 * @return 0, or -1 with a pending error.
 */

static int tar_header(FILE *out, const char *name, size_t size, uint64_t mtime, char type)
{
	unsigned char block[512] = { 0 };
	unsigned sum = 0;
	size_t i;

	memcpy(block, name, strnlen(name, 100));
	tar_octal((char *)block + 100, 8, 0644);
	tar_octal((char *)block + 108, 8, 0);
	tar_octal((char *)block + 116, 8, 0);
	tar_octal((char *)block + 124, 12, size);
	tar_octal((char *)block + 136, 12, mtime);
	memset(block + 148, ' ', 8);
	block[156] = (unsigned char)type;
	memcpy(block + 257, "ustar\0" "00", 8);
	tar_octal((char *)block + 329, 8, 0);
	tar_octal((char *)block + 337, 8, 0);

	for (i = 0; i < sizeof(block); i++)
		sum += block[i];

	snprintf((char *)block + 148, 8, "%06o", sum);
	block[155] = ' ';

	if (fwrite(block, 1, sizeof(block), out) != sizeof(block)) {
		sp_raise_errno(errno ? errno : EIO, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Writes the data of an entry, padded to whole blocks.
 *
 * @param out   The stream.
 * @param data  The bytes.
 * @param len   Their number.
 * @return 0, or -1 with a pending error.
 */

static int tar_data(FILE *out, const char *data, size_t len)
{
	static const char zeros[512] = {};
	size_t pad = (512 - len % 512) % 512;

	if (fwrite(data, 1, len, out) != len || fwrite(zeros, 1, pad, out) != pad) {
		sp_raise_errno(errno ? errno : EIO, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Writes the files as a tar archive.
 *
 * Entries are regular files in path order, mode 0644, dated now.
 *
 * @param files  The files to archive.
 * @param out    Stream the archive is written to.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the archive cannot be written.
 */

int claude_export_write_tar(const struct sp_map *files, FILE *out)
{
	struct sp_strv *paths = sp_strv_sorted(sp_map_keys(files));
	uint64_t now = (uint64_t)sp_time_now();
	static const char zeros[512] = {};
	size_t written = 0, trailer, i;

	for (i = 0; i < paths->len; i++) {
		const char *path = paths->items[i];
		const char *data = static_cast<const char*>(sp_map_get(files, path));
		size_t len = strlen(data);

		/* A name longer than the header holds goes in an extended header. */

		if (strlen(path) > 100) {
			const char *record = sp_fmt(" path=%s\n", path);
			size_t n = strlen(record), total = n + 1;

			while (strlen(sp_fmt("%zu", total)) + n != total)
				total = strlen(sp_fmt("%zu", total)) + n;

			record = sp_fmt("%zu%s", total, record);

			if (tar_header(out, "././@PaxHeader", strlen(record), now, 'x') < 0 ||
			    tar_data(out, record, strlen(record)) < 0)
				return -1;

			written += 1 + (strlen(record) + 511) / 512;
		}

		if (tar_header(out, path, len, now, '0') < 0 || tar_data(out, data, len) < 0)
			return -1;

		written += 1 + (len + 511) / 512;
	}

	/* Two zero blocks end the archive, padded to a 20-block record. */

	trailer = 2 + (20 - (written + 2) % 20) % 20;

	for (i = 0; i < trailer; i++)
		if (fwrite(zeros, 1, sizeof(zeros), out) != sizeof(zeros))
			break;

	if (i < trailer || fflush(out) != 0) {
		sp_raise_errno(errno ? errno : EIO, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Writes the files under a directory, creating the directories they need.
 *
 * @param files      The files to write.
 * @param directory  The project tree.
 * @return 0, or -1 with a pending error.
 * @exception OSError when a file cannot be written.
 */

int claude_export_write_tree(const struct sp_map *files, const char *directory)
{
	struct sp_strv *paths = sp_strv_sorted(sp_map_keys(files));
	size_t i;

	for (i = 0; i < paths->len; i++) {
		const char *target = sp_path_join(directory, paths->items[i], NULL);

		if (sp_fs_makedirs(sp_path_dirname(target), 0777, true) < 0)
			return -1;

		if (sp_fs_write_text(target, static_cast<const char*>(sp_map_get(files, paths->items[i]))) < 0)
			return -1;
	}

	return 0;
}

/**
 * @brief Gives the value of an option.
 *
 * @param argv   The arguments.
 * @param flag   The option.
 * @param value  Receives its value, or NULL when the option is absent.
 * @return 0; -1 with a pending SystemExit when the option is last.
 * @exception SystemExit "spear-claude export: <flag> needs a value".
 */

static int option(const struct sp_strv *argv, const char *flag, const char **value)
{
	ssize_t at = sp_strv_index(argv, flag);

	*value = NULL;

	if (at < 0)
		return 0;

	if ((size_t)at + 1 >= argv->len) {
		sp_raise_with(&SystemExit, spv_int(1), "spear-claude export: %s needs a value",
			      flag);

		return -1;
	}

	*value = argv->items[at + 1];

	return 0;
}

/**
 * @brief Builds the export and writes it.
 *
 * @param argv  The arguments, without the program name.
 * @return The exit status; -1 with a pending error.
 */

static int run(const struct sp_strv *argv)
{
	const char *corpus, *directory, *tree, *rules_dir, *state_dir, *label, *text, *root = "";
	struct sp_map *rules = sp_map_new(), *files;
	struct sp_set *names = sp_set_new();
	struct project_commands *commands = NULL;
	struct workspace_context *here;
	struct sp_vec *skills, *session, *parts = sp_vec_new();
	struct claude_export_session_file *file;
	struct sp_strv *listing;
	sp_val *projects, *spec;
	char *shipped;
	size_t i;

	if (option(argv, "--corpus", &corpus) < 0 || option(argv, "--out", &directory) < 0 ||
	    option(argv, "--tree", &tree) < 0)
		return -1;

	if (sp_empty(tree)) {
		tree = sp_fs_getcwd();
		if (!tree)
			return -1;
	}

	if (sp_strv_contains(argv, "-h") || sp_strv_contains(argv, "--help")) {
		sp_eprint("usage: spear-claude export [--corpus NAME] [--tree DIR] [--out DIR]");

		return 2;
	}

	projects = corpus_registry_load_projects();
	if (!projects)
		return -1;

	if (!sp_empty(corpus) && !spv_has(projects, corpus)) {
		listing = sp_strv_sorted(spv_keys(projects));
		sp_eprint("spear-claude export: no corpus named '%s' (known: %s)", corpus,
			  listing->len ? sp_join(", ", listing) : "none");

		return 2;
	}

	/*
	 * No corpus named: a tree this install does not know, which gets what
	 * applies everywhere and nothing else.
	 */

	if (!sp_empty(corpus))
		names = claude_export_corpus_names(
			projects, corpus,
			workspace_context_project_families(spv_get(projects, corpus), NULL));

	rules_dir = chat_settings_rules_dir();

	if (sp_fs_is_dir(rules_dir)) {
		listing = sp_fs_listdir(rules_dir);
		if (!listing)
			return -1;

		for (i = 0; i < listing->len; i++) {
			const char *path = sp_path_join(rules_dir, listing->items[i], NULL);
			const char *content;

			if (!sp_endswith(listing->items[i], ".md") || !sp_fs_is_file(path))
				continue;

			content = sp_fs_read_text(path);
			if (!content)
				return -1;

			sp_map_set(rules, listing->items[i], (void *)content);
		}
	}

	state_dir = chat_settings_state_dir();
	shipped = chat_settings_resource_dir("SPEAR_SKILLS_DIR", "skills");
	skills = skill_library_load_layered(shipped, skill_library_own_directory(shipped,
										 state_dir));
	if (!skills)
		return -1;

	files = claude_export_export_rules(rules, names);
	sp_map_update(files, claude_export_export_skills(skills, names));

	/* The rest of what a turn starts from, read as a turn reads it. */

	spec = spv_get(projects, corpus ? corpus : "");
	if (!spv_truthy(spec))
		spec = spv_dict();

	if (!sp_empty(corpus)) {
		struct project_build_commands_opts opts = {
			.spec = spec,
			.cache_dir = sp_fmt("%s/projects/%s", state_dir, sp_replace(corpus, "/", "_")),
		};

		if (!spv_has(spec, "path")) {
			sp_raise(&KeyError, "'path'");

			return -1;
		}

		root = sp_path_realpath(spv_str_or(spv_get(spec, "path"), ""));
		commands = project_build_commands(tree, &opts);
	}

	here = workspace_context_from_session(sp_or(corpus, ""), spec, !sp_empty(corpus), tree,
					      *root ? root : tree, commands, NULL);
	if (!here)
		return -1;

	if (claude_export_corpus_map(tree, root, corpus, sp_path_join(rules_dir, "corpora", NULL),
				     &label, &text) < 0)
		return -1;

	if (*text) {
		struct context_sources_corpus_part *part = SP_NEW(struct context_sources_corpus_part);

		part->label = label;
		part->text = text;
		part->scope = sp_strv_new();
		sp_vec_push(parts, part);
	}

	session = sp_vec_new();

	file = SP_NEW(struct claude_export_session_file);
	file->name = "spear.learned.md";
	file->found = context_sources_learned_candidate(chat_settings_learned_rules_file());
	if (!file->found)
		return -1;
	sp_vec_push(session, file);

	file = SP_NEW(struct claude_export_session_file);
	file->name = "spear.corpus-map.md";
	file->found = context_sources_corpus_rule_candidates(parts);
	sp_vec_push(session, file);

	file = SP_NEW(struct claude_export_session_file);
	file->name = "spear.project.md";
	file->found = context_sources_metadata_candidates(here);
	sp_vec_push(session, file);

	sp_map_update(files, claude_export_export_session(session));
	sp_map_set(files, ".claude/rules/spear.knowledge-base.md",
		   claude_export_knowledge_base(corpus));

	if (!sp_empty(directory)) {
		if (claude_export_write_tree(files, directory) < 0)
			return -1;
	} else if (claude_export_write_tar(files, stdout) < 0) {
		return -1;
	}

	sp_eprint("spear-claude export: %zu files for %s", sp_map_len(files),
		  !sp_empty(corpus) ? sp_fmt("'%s'", corpus) : "any tree");

	return 0;
}

/**
 * @brief Entry point of the spear-claude export program.
 *
 * `--corpus NAME` selects what is exported, `--tree DIR` the working
 * directory whose map is read (the current one by default), `--out DIR` a
 * directory to write into instead of a tar on the standard output.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit status: 0; 2 for the help or an unknown corpus; 1 when an
 *         option lacks its value.
 */

int claude_export_main(int argc, char **argv)
{
	int code = run(sp_strv_slice(sp_app_argv(), 1, INT64_MAX));

	if (code < 0) {
		if (sp_err_is(&SystemExit)) {
			sp_eprint("%s", sp_err_msg());

			return (int)spv_as_int(sp_err_payload(), 1);
		}

		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return code;
}
