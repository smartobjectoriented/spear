/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Stages the knowledge an image carries, judged by the declared scope of
 * its rules and skills against the baked corpora and their families.
 */

#include <tools/docker/stage_content.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

#define FAMILY STAGE_CONTENT_FAMILY

/**
 * @brief The fields of a front-matter header: "key: value" lines between
 *        two "---" lines at the very start of the text.
 *
 * @param text  The file's text.
 * @return A dict of strings, a later key replacing an earlier one; NULL
 *         when the text has no header.
 */

sp_val *stage_content_header(const char *text)
{
	Match *match = Re::match_p("\\A---\\s*\n(.*?)\n---\\s*(?:\n|\\Z)", SP_RE_S, text);
	Vec *fields;
	sp_val *result;
	size_t i;

	if (!match)
		return NULL;

	fields = Re::finditer_p("^(\\w+):\\s*(.*?)\\s*$", SP_RE_M, Match::group(match, 1));
	result = spv_dict();

	for (i = 0; fields && i < fields->len; i++)
		spv_set_str(result, Match::group(static_cast<const Match*>(fields->items[i]), 1),
			    Match::group(static_cast<const Match*>(fields->items[i]), 2));

	return result;
}

/**
 * @brief The names of a scope value: split on commas, white space and brackets.
 *
 * @param text  The value; NULL reads as "".
 * @return The non-empty names, in order.
 */

Strv *stage_content_values(const char *text)
{
	Strv *parts = Re::split_p("[,\\s\\[\\]]+", 0, text ? text : "", 0);
	Strv *names = Strv::create();
	size_t i;

	for (i = 0; parts && i < parts->len; i++) {
		if (!sp_empty(parts->items[i]))
			names->push(parts->items[i]);
	}

	return names;
}

/**
 * @brief Joins names with ", ".
 *
 * @param names  The names.
 * @return The joined text.
 */

static char *comma_list(const Strv *names)
{
	return sp_join(", ", names);
}

/**
 * @brief Whether a rules.d file travels, on its scope header alone.
 *
 * @param ctx       Unused.
 * @param text      The rule's text.
 * @param corpora   The baked corpora.
 * @param families  The families they declare, casefolded.
 * @param why       Receives the reason.
 * @return Whether the rule is kept.
 */

bool stage_content_rule_verdict(void *ctx, const char *text, const Set *corpora,
				const Set *families, char **why)
{
	sp_val *fields = stage_content_header(text);
	const char *scope = fields ? spv_get_str(fields, "scope") : NULL;
	Strv *names, *hit;
	char *kind, *rest;

	if (!fields || sp_empty(scope)) {
		*why = (char*)"declares no scope";

		return false;
	}

	if (!sp_partition(sp_strip(scope), " ", &kind, &rest))
		rest = (char*)"";

	names = stage_content_values(rest);

	if (sp_streq(kind, "global") && !names->len) {
		*why = (char*)"global";

		return true;
	}

	if (sp_streq(kind, "corpus")) {
		hit = ((Set::from_strv(names))->intersection(corpora))->sorted();
		*why = sp_cat("corpus ", comma_list(hit->len ? hit : names), NULL);

		return hit->len > 0;
	}

	if (sp_streq(kind, "family")) {
		Set *folded = Set::create();
		size_t i;

		for (i = 0; i < names->len; i++)
			Set::add(folded, sp_casefold(names->items[i]));

		hit = folded->intersection(families)->sorted();
		*why = sp_cat("family ", comma_list(hit->len ? hit : names), NULL);

		return hit->len > 0;
	}

	if (sp_streq(kind, "path")) {
		*why = (char*)"scoped to a host path";

		return false;
	}

	*why = (char*)"its scope header cannot be read";

	return false;
}

/**
 * @brief Whether a skill file travels, on its declared scope alone.
 *
 * @param ctx       Unused.
 * @param text      The skill's text.
 * @param corpora   The baked corpora.
 * @param families  The families they declare, casefolded.
 * @param why       Receives the reason.
 * @return Whether the skill is kept.
 */

bool stage_content_skill_verdict(void *ctx, const char *text, const Set *corpora,
				 const Set *families, char **why)
{
	sp_val *fields = stage_content_header(text);
	Strv *scope, *hit, *fam_hit;
	Set *fams = Set::create(), *names = Set::create();
	size_t i;

	scope = stage_content_values(fields ? spv_get_str(fields, "scope") : "");

	if (!scope->len) {
		*why = (char*)"declares no scope";

		return false;
	}

	if (scope->contains("any")) {
		*why = (char*)"any";

		return true;
	}

	for (i = 0; i < scope->len; i++) {
		if (sp_startswith(scope->items[i], FAMILY))
			Set::add(fams, sp_casefold(scope->items[i] + strlen(FAMILY)));
		else
			Set::add(names, scope->items[i]);
	}

	hit = names->intersection(corpora)->sorted();
	fam_hit = fams->intersection(families)->sorted();

	for (i = 0; i < fam_hit->len; i++)
		fam_hit->items[i] = sp_cat(FAMILY, fam_hit->items[i], NULL);

	fam_hit->sort();
	hit->extend(fam_hit);
	*why = comma_list(hit->len ? hit : scope);

	return hit->len > 0;
}

/**
 * @brief Tells whether a file is a README.
 *
 * @param path  The file.
 * @return Whether its stem is README, in any case.
 */

static bool is_readme(const char *path)
{
	return sp_streq(sp_upper(sp_path_stem(path)), "README");
}

/**
 * @brief Copies a kept file into the staged tree and logs it.
 *
 * @param path   The source file.
 * @param dst    The staging directory.
 * @param label  Column label of the log line.
 * @param why    Why it is kept.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError when the copy fails.
 */

int stage_content_place(const char *path, const char *dst, const char *label, const char *why)
{
	char *name = sp_path_name(path);
	char *target = sp_path_div(dst, name, NULL);
	const char *note = sp_fs_exists(target) ? "  replaces the earlier one" : "";

	if (!sp_fs_copy2(path, target))
		return -1;

	printf("   %-8s %s  (%s)%s\n", label, name, why, note);

	return 0;
}

/**
 * @brief Stages the files of one content directory.
 *
 * Markdown files are judged by the verdict; a README is left to
 * stage_content_stage_layers(), and every other file travels as it is.
 * Subdirectories are skipped.
 *
 * @param src          The content directory; nothing happens when it is
 *                     not a directory.
 * @param dst          The staging directory, created.
 * @param label        Column label of the log lines.
 * @param verdict      The judge of a rule or a skill.
 * @param verdict_ctx  Its context.
 * @param corpora      The baked corpora.
 * @param families     The families they declare, casefolded.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError when a file cannot be read or copied.
 */

int stage_content_stage_dir(const char *src, const char *dst, const char *label,
			    stage_content_verdict_fn verdict, void *verdict_ctx,
			    const Set *corpora, const Set *families)
{
	Strv *paths;
	size_t i;

	if (sp_fs_mkdir(dst, 0777, true, true))
		return -1;

	if (!sp_fs_is_dir(src))
		return 0;

	paths = sp_fs_iterdir(src);
	if (!paths)
		return -1;

	sp_path_sort(paths);

	for (i = 0; i < paths->len; i++) {
		const char *path = paths->items[i];
		char *name = sp_path_name(path), *text, *why;

		if (sp_fs_is_dir(path) || is_readme(path))
			continue;

		if (!sp_streq(sp_path_suffix(path), ".md")) {
			if (!sp_fs_copy2(path, sp_path_div(dst, name, NULL)))
				return -1;

			continue;
		}

		text = sp_fs_read_text_ex(path, SP_DECODE_REPLACE, false);
		if (!text)
			return -1;

		if (verdict(verdict_ctx, text, corpora, families, &why)) {
			if (stage_content_place(path, dst, label, why))
				return -1;
		} else {
			printf("   %-8s %s  LEFT OUT \xe2\x80\x94 %s\n", label, name, why);
		}
	}

	return 0;
}

/**
 * @brief Adds the families a registry entry declares, casefolded.
 *
 * @param families  The set completed.
 * @param spec      The registry entry of a baked corpus.
 * @return 0, or -1 with a pending TypeError when "families" is not a string,
 *         a list or a dict.
 * @exception TypeError for a value that cannot be iterated.
 */

static int add_families(Set *families, const sp_val *spec)
{
	sp_val *raw = spv_get(spec, "families"), *item;
	const char *key;

	if (!spv_truthy(raw))
		return 0;

	if (spv_is_str(raw)) {
		Set::add(families, sp_casefold(spv_as_str(raw)));
	} else if (spv_is_list(raw)) {
		SPV_LIST_FOREACH(raw, item)
			Set::add(families, sp_casefold(spv_to_str(item)));
	} else if (spv_is_dict(raw)) {
		SPV_DICT_FOREACH(raw, key, item)
			Set::add(families, sp_casefold(key));
	} else {
		return SP_RAISE_INT(&TypeError, "'%s' object is not iterable",
				    spv_is_bool(raw) ? "bool" : spv_is_int(raw) ? "int" : "float");
	}

	return 0;
}

/**
 * @brief Stages the rules of one knowledge layer, its corpus maps included.
 *
 * @param rules     The layer's rules.d.
 * @param out       The staged knowledge directory.
 * @param corpora   The baked corpora.
 * @param families  The families they declare, casefolded.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError when a file cannot be read or copied.
 */

static int stage_rules(const char *rules, const char *out, const Set *corpora,
		       const Set *families)
{
	char *maps = sp_path_div(rules, "corpora", NULL);
	char *staged_maps = sp_path_div(out, "rules.d", "corpora", NULL);
	Strv *found;
	size_t j;

	if (stage_content_stage_dir(rules, sp_path_div(out, "rules.d", NULL), "rules",
				    stage_content_rule_verdict, NULL, corpora, families))
		return -1;

	if (!sp_fs_is_dir(maps))
		return 0;

	if (sp_fs_mkdir(staged_maps, 0777, true, true))
		return -1;

	found = sp_fs_iterdir(maps);
	if (!found)
		return -1;

	sp_path_sort(found);

	for (j = 0; j < found->len; j++) {
		const char *path = found->items[j];
		char *stem = sp_path_stem(path);

		if (sp_fs_is_dir(path) || is_readme(path))
			continue;

		if (!sp_streq(sp_path_suffix(path), ".md")) {
			if (!sp_fs_copy2(path, sp_path_div(staged_maps, sp_path_name(path), NULL)))
				return -1;
		} else if (Set::has(corpora, stem)) {
			if (stage_content_place(path, staged_maps, "rules",
						sp_cat("corpora/ map of ", stem, NULL)))
				return -1;
		} else {
			printf("   rules    corpora/%s  LEFT OUT \xe2\x80\x94 not a baked "
			       "corpus\n", sp_path_name(path));
		}
	}

	return 0;
}

/**
 * @brief Stages the benches of one knowledge layer.
 *
 * @param benches  The layer's benches.
 * @param out      The staged knowledge directory.
 * @param named    Bench file name -> the baked corpus that names it.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError when a file cannot be read or copied.
 */

static int stage_benches(const char *benches, const char *out, const Map *named)
{
	char *staged = sp_path_div(out, "benches", NULL);
	Strv *paths;
	size_t j;

	if (!sp_fs_is_dir(benches))
		return 0;

	paths = sp_fs_iterdir(benches);
	if (!paths)
		return -1;

	sp_path_sort(paths);

	for (j = 0; j < paths->len; j++) {
		const char *path = paths->items[j];
		char *fname = sp_path_name(path), *suffix = sp_path_suffix(path);

		if (sp_fs_is_dir(path) || is_readme(path))
			continue;

		if (named->has(fname)) {
			if (stage_content_place(path, staged, "benches",
						sp_cat("bench of ",
						       (const char *)named->get(fname), NULL)))
				return -1;
		} else if (sp_streq(suffix, ".md") || sp_streq(suffix, ".txt") ||
			   sp_streq(suffix, "")) {
			if (!sp_fs_copy2(path, sp_path_div(staged, fname, NULL)))
				return -1;
		} else {
			printf("   benches  %s  LEFT OUT \xe2\x80\x94 no baked corpus names it\n",
			       fname);
		}
	}

	return 0;
}

/**
 * @brief Copies the README files of a layer's directory, nothing else.
 *
 * @param src  The layer's directory.
 * @param dst  The staged directory, created.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError when a file cannot be copied.
 */

static int stage_readmes(const char *src, const char *dst)
{
	Strv *paths;
	size_t j;

	if (sp_fs_mkdir(dst, 0777, true, true))
		return -1;

	if (!sp_fs_is_dir(src))
		return 0;

	paths = sp_fs_iterdir(src);
	if (!paths)
		return -1;

	for (j = 0; j < paths->len; j++) {
		const char *path = paths->items[j];

		if (sp_fs_is_file(path) && is_readme(path) &&
		    !sp_fs_copy2(path, sp_path_div(dst, sp_path_name(path), NULL)))
			return -1;
	}

	return 0;
}

/**
 * @brief Tells whether a knowledge layer belongs to a spearka-private tree.
 *
 * @param root  The layer, a client/knowledge directory.
 * @return Whether the directory holding its client/ is spearka-private, or
 *         spear-private as named before 0.7.
 */

static bool is_private_layer(const char *root)
{
	const char *name = sp_path_name(sp_path_parent(sp_path_parent(root)));

	return sp_streq(name, "spearka-private") || sp_streq(name, "spear-private");
}

/**
 * @brief Stages knowledge layers into one knowledge directory.
 *
 * The layers are laid in the order given; a file a later layer names again
 * replaces the earlier one, and the log says so. The READMEs are the
 * harness layer's. rag/ and index/ carry nothing else: an image's registry
 * is generated, its common knowledge merged by the build and its index
 * staged on its own.
 *
 * @param layers    The knowledge layers, lowest first.
 * @param out       The staged knowledge directory.
 * @param corpora   The baked corpora.
 * @param families  The families they declare, casefolded.
 * @param named     Bench file name -> the baked corpus that names it.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError when a file cannot be read or copied.
 */

int stage_content_stage_layers(const Strv *layers, const char *out, const Set *corpora,
			       const Set *families, const Map *named)
{
	const char *subs[] = { "", "rules.d", "rules.d/corpora", "skills", "benches", "rag",
			       "index" };
	size_t i, j;

	for (i = 0; i < SP_ARRAY_LEN(subs); i++) {
		if (sp_fs_mkdir(sp_path_div(out, subs[i], NULL), 0777, true, true))
			return -1;
	}

	for (i = 0; layers && i < layers->len; i++) {
		const char *root = sp_path_pure(layers->items[i]);

		printf("   layer    %s\n", root);

		/*
		 * The READMEs explain the image's knowledge directory, and the
		 * harness's are the ones written for that: a spearka-private tree's
		 * describe the tree.
		 */

		for (j = 0; j < SP_ARRAY_LEN(subs) && !is_private_layer(root); j++) {
			if (stage_readmes(sp_path_div(root, subs[j], NULL),
					  sp_path_div(out, subs[j], NULL)))
				return -1;
		}

		if (stage_rules(sp_path_div(root, "rules.d", NULL), out, corpora, families) ||
		    stage_content_stage_dir(sp_path_div(root, "skills", NULL),
					    sp_path_div(out, "skills", NULL), "skills",
					    stage_content_skill_verdict, NULL, corpora, families) ||
		    stage_benches(sp_path_div(root, "benches", NULL), out, named))
			return -1;
	}

	return 0;
}

/**
 * @brief Program entry: stages the knowledge of an image into OUT.
 *
 * @param argc  Argument count.
 * @param argv  Arguments, as the file comment shows.
 * @return 0; 1 on an error; 2 on a command-line mistake.
 */

int stage_content_main(int argc, char **argv)
{
	Args *ap = Args::create(NULL);
	Strv *bake;
	Set *corpora = Set::create(), *families = Set::create();
	Map *named = Map::create();
	sp_val *args, *registry, *specs = spv_dict(), *spec;
	const char *out, *name, *text;
	size_t i;

	ap->add("--bake", SP_TEMP(struct sp_args_opt, { .dflt = spv_str(""),
		    .help = "comma-separated corpus names" }));
	ap->add("--registry", SP_TEMP(struct sp_args_opt, {
		    .dflt = spv_str(sp_path_div(sp_app_root(), "docker", "projects.docker.json",
						NULL)) }));
	ap->add("--knowledge", SP_TEMP(struct sp_args_opt, { .action = SP_ARGS_APPEND,
		    .dflt = spv_list(),
		    .help = "a knowledge layer (a client/knowledge directory), lowest first; "
			    "repeatable" }));
	ap->add("out", NULL);
	args = ap->parse_argv(argc, argv);
	if (!args)
		return Args::exit_code();

	out = sp_path_pure(Args::get_str(args, "out"));

	if (sp_fs_exists(out) && sp_fs_rmtree(out, false))
		goto fail;

	text = sp_fs_read_text(Args::get_str(args, "registry"));
	if (!text)
		goto fail;

	registry = sp_json_loads(text);
	if (!registry)
		goto fail;

	bake = sp_split(Args::get_str(args, "bake"), ",");

	for (i = 0; i < bake->len; i++) {
		sp_val *entry;

		if (sp_empty(sp_strip(bake->items[i])) || Set::has(corpora, bake->items[i]))
			continue;

		Set::add(corpora, bake->items[i]);
		entry = spv_get(registry, bake->items[i]);
		spv_set(specs, bake->items[i], spv_truthy(entry) ? entry : spv_dict());
	}

	SPV_DICT_FOREACH(specs, name, spec) {
		sp_val *bench = spv_get(spec, "bench");

		if (add_families(families, spec))
			goto fail;

		if (spv_truthy(bench) && spv_is_str(bench))
			named->set(spv_as_str(bench), (void *)name);
	}

	if (stage_content_stage_layers(Args::get_strv(args, "knowledge"), out, corpora, families,
				       named))
		goto fail;

	return 0;

fail:
	fflush(stdout);
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
