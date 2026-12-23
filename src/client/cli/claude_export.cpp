/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The rules and skills of this install, laid out for Claude Code: rules under
 * .claude/rules/, skills under .claude/skills/, as a tar on the standard
 * output or written into a directory.
 */

#include <client/cli/claude_export.h>

#include <errno.h>

#include <client/cli/chat_settings.h>
#include <client/cli/corpus_registry.h>
#include <client/cli/knowledge_layers.h>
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

Set *claude_export_corpus_names(const sp_val *projects, const char *corpus,
					  const Strv *families)
{
	Set *names = Set::create();
	sp_val *item;
	size_t i;

	Set::add(names, corpus);

	SPV_LIST_FOREACH(spv_get(spv_get(projects, corpus), "corpora"), item)
		Set::add(names, spv_to_str(item));

	for (i = 0; families && i < families->len; i++)
		Set::add(names, sp_cat("family:", families->items[i], NULL));

	return names;
}

/**
 * @brief Tells whether a set holds one of the values of a scope.
 *
 * @param names  The set.
 * @param scope  The scope: kind first, then its values.
 * @return Whether a value after the kind is in the set.
 */

static bool scope_meets(const Set *names, const Strv *scope)
{
	size_t i;

	for (i = 1; i < scope->len; i++)
		if (Set::has(names, scope->items[i]))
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

Map *claude_export_export_rules(const Map *rules, const Set *names)
{
	Strv *fnames = (Map::keys(rules))->sorted();
	Map *files = Map::create();
	size_t i, j;

	for (i = 0; i < fnames->len; i++) {
		const char *fname = fnames->items[i];
		struct context_sources_parse_rule_result *rule;
		const char *kind, *title, *header = "";
		char *root, *ext;

		if (!sp_endswith(fname, ".md"))
			continue;

		rule = context_sources_parse_rule(sp_strip(static_cast<const char*>(rules->get(fname))));

		if (sp_empty(rule->body))
			continue;

		kind = Strv::at(rule->scope, 0);

		if (!sp_streq(kind, CONTEXT_SELECTION_GENERIC) &&
		    !(sp_streq(kind, CONTEXT_SELECTION_PROJECTS) && scope_meets(names, rule->scope)))
			continue;

		sp_path_splitext(fname, &root, &ext);
		title = Re::sub_p("^\\d+-", 0, "", root, 0);

		if (rule->paths && rule->paths->len) {
			Buf *listed = Buf::create();

			for (j = 0; j < rule->paths->len; j++)
				listed->addf("  - \"%s\"\n", rule->paths->items[j]);

			header = sp_fmt("---\npaths:\n%s---\n\n", listed->str());
		}

		files->set(sp_fmt(".claude/rules/%s%s.md", CLAUDE_EXPORT_RULE_PREFIX, title),
			   sp_fmt("%s# %s\n\n%s\n", header, title, rule->body));
	}

	return files;
}

/**
 * @brief Lays out the skills whose stated scope covers the corpus.
 *
 * @param skills  The skill library: Skill *.
 * @param names   What a scope is matched against.
 * @return The files, one SKILL.md per skill kept.
 */

Map *claude_export_export_skills(const Vec *skills,
					   const Set *names)
{
	Map *files = Map::create();
	size_t i, j;

	for (i = 0; i < skills->len; i++) {
		const Skill *skill = static_cast<const Skill*>(skills->items[i]);
		const char *description, *quoted;
		bool covered = skill->scope->contains("any");

		for (j = 0; !covered && skill->scope && j < skill->scope->len; j++)
			covered = Set::has(names, skill->scope->items[j]);

		if (!covered)
			continue;

		description = sp_join(" ", sp_split(skill->summary(), NULL));

		if (sp_cplen(description) > CLAUDE_EXPORT_DESCRIPTION_MAX)
			description = sp_cat(sp_rstrip(sp_cpslice(description, 0,
								  CLAUDE_EXPORT_DESCRIPTION_MAX - 1)),
					     "…", NULL);

		/* A description is YAML: quoted, so a colon in it stays text. */

		quoted = sp_replace(sp_replace(description, "\\", "\\\\"), "\"", "\\\"");
		files->set(sp_fmt(".claude/skills/%s/SKILL.md", skill->name),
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

Map *claude_export_export_session(const Vec *candidates)
{
	Map *files = Map::create();
	size_t i, j;

	for (i = 0; i < candidates->len; i++) {
		const struct claude_export_session_file *file = static_cast<const struct claude_export_session_file*>(candidates->items[i]);
		Buf *text = Buf::create();
		char *stripped;

		for (j = 0; file->found && j < file->found->len; j++)
			text->add(((const struct candidate *)file->found->items[j])->text);

		stripped = sp_strip(text->str());

		if (*stripped)
			files->set(sp_cat(".claude/rules/", file->name, NULL),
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
 * @param roots    The knowledge layers, lowest first, whose rules.d/corpora
 *                 hold the shipped maps.
 * @param label    Receives whose map it is; "" when there is none.
 * @param text     Receives the map; "" when there is none.
 * @return 0, or -1 with a pending error.
 * @exception OSError when a map exists and cannot be read.
 */

int claude_export_corpus_map(const char *tree, const char *root, const char *corpus,
			     const Strv *roots, const char **label, const char **text)
{
	const char *wheres[2] = { tree, root };
	Set *seen = Set::create();
	const char *path, *content;
	size_t i;

	for (i = 0; i < 2; i++) {
		const char *where = wheres[i];

		path = !sp_empty(where) ?
			       sp_path_realpath(sp_path_join(where, CLAUDE_EXPORT_CORPUS_RULES_FILE,
							     NULL)) :
			       "";

		if (!*path || Set::has(seen, path) || !sp_fs_is_file(path))
			continue;

		Set::add(seen, path);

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

	path = !sp_empty(corpus) ?
		       knowledge_layers_find(roots, sp_fmt("%s/%s.md", KNOWLEDGE_LAYERS_CORPUS_RULES,
							   corpus)) :
		       NULL;

	if (path) {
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
 * @brief Writes the rule that says what this session shares with SPEARKA and how it arrives.
 *
 * @param corpus  The corpus name; NULL or "" for an unregistered tree.
 * @return The rule's text.
 */

char *claude_export_knowledge_base(const char *corpus)
{
	const char *tree = !sp_empty(corpus) ? sp_fmt("the corpus `%s`", corpus) : "this tree";

	return sp_fmt(
		"# Shared knowledge base\n\n"
		"This session works on %s with the knowledge base SPEARKA uses for it: "
		"the rules beside this one, the skills, the corpus index and the knowledge "
		"recorded for the workspace.\n\n"
		"- A request arrives with a `Retrieved Context` section when the corpus is "
		"indexed: the passages that match it, each headed by its path relative to "
		"the corpus root. Start from them; open the files they name rather than "
		"searching the tree again.\n"
		"- `search_corpus` (MCP server `spearka-chat corpus`) searches the same index. Use "
		"it for what the retrieved context does not cover, before grep or a walk "
		"through the tree; `list_corpora` names what is indexed.\n"
		"- A `Workspace knowledge` section carries what has been recorded about "
		"this workspace. `spearka-knowledge list` and `spearka-knowledge show <id>` "
		"print the records; `spearka-knowledge propose '<json>'` suggests one, with "
		"`kind`, `subject` and `statement`, which is used only once the operator "
		"accepts it.\n"
		"- This knowledge base and the tree come first. Use the web only for what "
		"they do not cover, such as a datasheet or upstream documentation, and give "
		"the address of what you take from it. Where a page and the tree disagree, "
		"the tree says what this project does: report the difference.\n",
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

int claude_export_write_tar(const Map *files, FILE *out)
{
	Strv *paths = (Map::keys(files))->sorted();
	uint64_t now = (uint64_t)sp_time_now();
	static const char zeros[512] = {};
	size_t written = 0, trailer, i;

	for (i = 0; i < paths->len; i++) {
		const char *path = paths->items[i];
		const char *data = static_cast<const char*>(files->get(path));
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

int claude_export_write_tree(const Map *files, const char *directory)
{
	Strv *paths = (Map::keys(files))->sorted();
	size_t i;

	for (i = 0; i < paths->len; i++) {
		const char *target = sp_path_join(directory, paths->items[i], NULL);

		if (sp_fs_makedirs(sp_path_dirname(target), 0777, true) < 0)
			return -1;

		if (sp_fs_write_text(target, static_cast<const char*>(files->get(paths->items[i]))) < 0)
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
 * @exception SystemExit "spearka-chat claude export: <flag> needs a value".
 */

static int option(const Strv *argv, const char *flag, const char **value)
{
	ssize_t at = Strv::index(argv, flag);

	*value = NULL;

	if (at < 0)
		return 0;

	if ((size_t)at + 1 >= argv->len) {
		sp_raise_with(&SystemExit, spv_int(1), "spearka-chat claude export: %s needs a value",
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

static int run(const Strv *argv)
{
	const char *corpus, *directory, *tree, *state_dir, *label, *text, *root = "";
	Map *rules = Map::create(), *files;
	Set *names = Set::create();
	ProjectCommands *commands = NULL;
	WorkspaceContext *here;
	Vec *skills, *session, *parts = Vec::create();
	struct claude_export_session_file *file;
	Strv *listing, *roots, *starts, *layer_skills;
	sp_val *projects, *spec;
	size_t i;

	if (option(argv, "--corpus", &corpus) < 0 || option(argv, "--out", &directory) < 0 ||
	    option(argv, "--tree", &tree) < 0)
		return -1;

	if (sp_empty(tree)) {
		tree = sp_fs_getcwd();
		if (!tree)
			return -1;
	}

	if (argv->contains("-h") || argv->contains("--help")) {
		sp_eprint("usage: spearka-chat claude export [--corpus NAME] [--tree DIR] [--out DIR]");

		return 2;
	}

	projects = corpus_registry_load_projects();
	if (!projects)
		return -1;

	if (!sp_empty(corpus) && !spv_has(projects, corpus)) {
		listing = spv_keys(projects)->sorted();
		sp_eprint("spearka-chat claude export: no corpus named '%s' (known: %s)", corpus,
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
			WorkspaceContext::get_project_families(spv_get(projects, corpus), NULL));

	/*
	 * The knowledge layers seen from the tree, or from the corpus when the
	 * tree has no project layer above it.
	 */

	starts = Strv::of(tree, NULL);

	if (!sp_empty(corpus))
		starts->push(spv_str_or(spv_get(spv_get(projects, corpus), "path"), ""));

	roots = knowledge_layers_roots_from(knowledge_layers_harness(), starts);
	listing = knowledge_layers_files(roots, KNOWLEDGE_LAYERS_RULES, ".md");
	if (!listing)
		return -1;

	for (i = 0; i < listing->len; i++) {
		const char *content = sp_fs_read_text(listing->items[i]);

		if (!content)
			return -1;

		rules->set(sp_path_basename(listing->items[i]), (void *)content);
	}

	state_dir = chat_settings_state_dir();
	layer_skills = Strv::create();

	for (i = 0; i < roots->len; i++)
		layer_skills->push(sp_path_join(roots->items[i], KNOWLEDGE_LAYERS_SKILLS, NULL));

	skills = Skill::library_load_layered(layer_skills,
					    Skill::library_own_directory(
						    layer_skills->items[layer_skills->len - 1],
						    state_dir));
	if (!skills)
		return -1;

	files = claude_export_export_rules(rules, names);
	files->update(claude_export_export_skills(skills, names));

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

	here = WorkspaceContext::from_session(sp_or(corpus, ""), spec, !sp_empty(corpus), tree,
					      *root ? root : tree, commands, NULL);
	if (!here)
		return -1;

	if (claude_export_corpus_map(tree, root, corpus, roots, &label, &text) < 0)
		return -1;

	if (*text) {
		struct context_sources_corpus_part *part = SP_NEW(struct context_sources_corpus_part);

		part->label = label;
		part->text = text;
		part->scope = Strv::create();
		parts->push(part);
	}

	session = Vec::create();

	file = SP_NEW(struct claude_export_session_file);
	file->name = "spearka.learned.md";
	file->found = context_sources_learned_candidate(chat_settings_learned_rules_file());
	if (!file->found)
		return -1;
	session->push(file);

	file = SP_NEW(struct claude_export_session_file);
	file->name = "spearka.corpus-map.md";
	file->found = context_sources_corpus_rule_candidates(parts);
	session->push(file);

	file = SP_NEW(struct claude_export_session_file);
	file->name = "spearka.project.md";
	file->found = context_sources_metadata_candidates(here);
	session->push(file);

	files->update(claude_export_export_session(session));
	files->set(".claude/rules/spearka.knowledge-base.md",
		   claude_export_knowledge_base(corpus));

	if (!sp_empty(directory)) {
		if (claude_export_write_tree(files, directory) < 0)
			return -1;
	} else if (claude_export_write_tar(files, stdout) < 0) {
		return -1;
	}

	sp_eprint("spearka-chat claude export: %zu files for %s", Map::get_len(files),
		  !sp_empty(corpus) ? sp_fmt("'%s'", corpus) : "any tree");

	return 0;
}

/**
 * @brief Entry point of spearka-chat claude export.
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
	int code;

	if (sp_app_help(argc, argv,
			"[--corpus NAME] [--tree DIR] [--out DIR]\n"
			"\n"
			"The rules and skills of this install, laid out for Claude Code: a tar\n"
			"on the standard output, or the files written into DIR."))
		return 0;

	code = run(Strv::slice(sp_app_argv(), 1, INT64_MAX));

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
