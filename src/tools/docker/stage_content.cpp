/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Stages the rules, skills and benches an image carries, judged by their
 * declared scope against the baked corpora and their families.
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
	struct sp_match *match = sp_re_match_p("\\A---\\s*\n(.*?)\n---\\s*(?:\n|\\Z)", SP_RE_S, text);
	struct sp_vec *fields;
	sp_val *result;
	size_t i;

	if (!match)
		return NULL;

	fields = sp_re_finditer_p("^(\\w+):\\s*(.*?)\\s*$", SP_RE_M, sp_match_group(match, 1));
	result = spv_dict();

	for (i = 0; fields && i < fields->len; i++)
		spv_set_str(result, sp_match_group(static_cast<const struct sp_match*>(fields->items[i]), 1),
			    sp_match_group(static_cast<const struct sp_match*>(fields->items[i]), 2));

	return result;
}

/**
 * @brief The names of a scope value: split on commas, white space and brackets.
 *
 * @param text  The value; NULL reads as "".
 * @return The non-empty names, in order.
 */

struct sp_strv *stage_content_values(const char *text)
{
	struct sp_strv *parts = sp_re_split_p("[,\\s\\[\\]]+", 0, text ? text : "", 0);
	struct sp_strv *names = sp_strv_new();
	size_t i;

	for (i = 0; parts && i < parts->len; i++) {
		if (!sp_empty(parts->items[i]))
			sp_strv_push(names, parts->items[i]);
	}

	return names;
}

/**
 * @brief Joins names with ", ".
 *
 * @param names  The names.
 * @return The joined text.
 */

static char *comma_list(const struct sp_strv *names)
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

bool stage_content_rule_verdict(void *ctx, const char *text, const struct sp_set *corpora,
				const struct sp_set *families, char **why)
{
	sp_val *fields = stage_content_header(text);
	const char *scope = fields ? spv_get_str(fields, "scope") : NULL;
	struct sp_strv *names, *hit;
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
		hit = sp_set_sorted(sp_set_intersection(sp_set_from_strv(names), corpora));
		*why = sp_cat("corpus ", comma_list(hit->len ? hit : names), NULL);

		return hit->len > 0;
	}

	if (sp_streq(kind, "family")) {
		struct sp_set *folded = sp_set_new();
		size_t i;

		for (i = 0; i < names->len; i++)
			sp_set_add(folded, sp_casefold(names->items[i]));

		hit = sp_set_sorted(sp_set_intersection(folded, families));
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

bool stage_content_skill_verdict(void *ctx, const char *text, const struct sp_set *corpora,
				 const struct sp_set *families, char **why)
{
	sp_val *fields = stage_content_header(text);
	struct sp_strv *scope, *hit, *fam_hit;
	struct sp_set *fams = sp_set_new(), *names = sp_set_new();
	size_t i;

	scope = stage_content_values(fields ? spv_get_str(fields, "scope") : "");

	if (!scope->len) {
		*why = (char*)"declares no scope";

		return false;
	}

	if (sp_strv_contains(scope, "any")) {
		*why = (char*)"any";

		return true;
	}

	for (i = 0; i < scope->len; i++) {
		if (sp_startswith(scope->items[i], FAMILY))
			sp_set_add(fams, sp_casefold(scope->items[i] + strlen(FAMILY)));
		else
			sp_set_add(names, scope->items[i]);
	}

	hit = sp_set_sorted(sp_set_intersection(names, corpora));
	fam_hit = sp_set_sorted(sp_set_intersection(fams, families));

	for (i = 0; i < fam_hit->len; i++)
		fam_hit->items[i] = sp_cat(FAMILY, fam_hit->items[i], NULL);

	sp_strv_sort(fam_hit);
	sp_strv_extend(hit, fam_hit);
	*why = comma_list(hit->len ? hit : scope);

	return hit->len > 0;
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
 * Markdown files other than a README are judged by the verdict; every
 * other file travels as it is. Subdirectories are skipped.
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
			    const struct sp_set *corpora, const struct sp_set *families)
{
	struct sp_strv *paths;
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

		if (sp_fs_is_dir(path))
			continue;

		if (!sp_streq(sp_path_suffix(path), ".md") ||
		    sp_streq(sp_upper(sp_path_stem(path)), "README")) {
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

static int add_families(struct sp_set *families, const sp_val *spec)
{
	sp_val *raw = spv_get(spec, "families"), *item;
	const char *key;

	if (!spv_truthy(raw))
		return 0;

	if (spv_is_str(raw)) {
		sp_set_add(families, sp_casefold(spv_as_str(raw)));
	} else if (spv_is_list(raw)) {
		SPV_LIST_FOREACH(raw, item)
			sp_set_add(families, sp_casefold(spv_to_str(item)));
	} else if (spv_is_dict(raw)) {
		SPV_DICT_FOREACH(raw, key, item)
			sp_set_add(families, sp_casefold(key));
	} else {
		return SP_RAISE_INT(&TypeError, "'%s' object is not iterable",
				    spv_is_bool(raw) ? "bool" : spv_is_int(raw) ? "int" : "float");
	}

	return 0;
}

/**
 * @brief Program entry: stages the content of an image into OUT.
 *
 * @param argc  Argument count.
 * @param argv  Arguments, as the file comment shows.
 * @return 0; 1 on an error; 2 on a command-line mistake.
 */

int stage_content_main(int argc, char **argv)
{
	struct sp_args *ap = sp_args_new(NULL);
	struct sp_strv *bake, *trees, *rules_dirs, *skills_dirs, *benches_dirs, *maps_found;
	struct sp_set *corpora = sp_set_new(), *families = sp_set_new();
	struct sp_map *named = sp_map_new();
	sp_val *args, *registry, *specs = spv_dict(), *spec;
	const char *out, *name, *text, *subs[] = { "rules.d", "skills", "benches" };
	size_t i, j;

	sp_args_add(ap, "--bake", SP_TEMP(struct sp_args_opt, { .dflt = spv_str(""),
		    .help = "comma-separated corpus names" }));
	sp_args_add(ap, "--registry", SP_TEMP(struct sp_args_opt, {
		    .dflt = spv_str(sp_path_div(sp_app_root(), "docker", "projects.docker.json",
						NULL)) }));
	sp_args_add(ap, "--rules", SP_TEMP(struct sp_args_opt, { .dflt = spv_str("") }));
	sp_args_add(ap, "--skills", SP_TEMP(struct sp_args_opt, { .dflt = spv_str("") }));
	sp_args_add(ap, "--benches", SP_TEMP(struct sp_args_opt, { .dflt = spv_str("") }));
	sp_args_add(ap, "--tree", SP_TEMP(struct sp_args_opt, { .action = SP_ARGS_APPEND,
		    .dflt = spv_list(),
		    .help = "a content tree holding rules.d/, skills/, benches/; repeatable" }));
	sp_args_add(ap, "out", NULL);
	args = sp_args_parse_argv(ap, argc, argv);
	if (!args)
		return sp_args_exit_code();

	out = sp_path_pure(sp_args_get_str(args, "out"));

	if (sp_fs_exists(out) && sp_fs_rmtree(out, false))
		goto fail;

	text = sp_fs_read_text(sp_args_get_str(args, "registry"));
	if (!text)
		goto fail;

	registry = sp_json_loads(text);
	if (!registry)
		goto fail;

	bake = sp_split(sp_args_get_str(args, "bake"), ",");

	for (i = 0; i < bake->len; i++) {
		sp_val *entry;

		if (sp_empty(sp_strip(bake->items[i])) || sp_set_has(corpora, bake->items[i]))
			continue;

		sp_set_add(corpora, bake->items[i]);
		entry = spv_get(registry, bake->items[i]);
		spv_set(specs, bake->items[i], spv_truthy(entry) ? entry : spv_dict());
	}

	SPV_DICT_FOREACH(specs, name, spec) {
		if (add_families(families, spec))
			goto fail;
	}

	for (i = 0; i < SP_ARRAY_LEN(subs); i++) {
		if (sp_fs_mkdir(sp_path_div(out, subs[i], NULL), 0777, true, true))
			goto fail;
	}

	trees = sp_args_get_strv(args, "tree");
	rules_dirs = sp_strv_new();
	skills_dirs = sp_strv_new();
	benches_dirs = sp_strv_new();

	if (!sp_empty(sp_args_get_str(args, "rules")))
		sp_strv_push(rules_dirs, sp_path_pure(sp_args_get_str(args, "rules")));
	if (!sp_empty(sp_args_get_str(args, "skills")))
		sp_strv_push(skills_dirs, sp_path_pure(sp_args_get_str(args, "skills")));
	if (!sp_empty(sp_args_get_str(args, "benches")))
		sp_strv_push(benches_dirs, sp_path_pure(sp_args_get_str(args, "benches")));

	for (i = 0; i < trees->len; i++) {
		sp_strv_push(rules_dirs, sp_path_div(trees->items[i], "rules.d", NULL));
		sp_strv_push(skills_dirs, sp_path_div(trees->items[i], "skills", NULL));
		sp_strv_push(benches_dirs, sp_path_div(trees->items[i], "benches", NULL));
	}

	for (i = 0; i < trees->len; i++)
		printf("   content  %s\n", sp_path_pure(trees->items[i]));

	for (i = 0; i < rules_dirs->len; i++) {
		const char *rules = rules_dirs->items[i];
		char *maps = sp_path_div(rules, "corpora", NULL);
		char *staged_maps = sp_path_div(out, "rules.d", "corpora", NULL);

		if (stage_content_stage_dir(rules, sp_path_div(out, "rules.d", NULL), "rules",
					    stage_content_rule_verdict, NULL, corpora, families))
			goto fail;

		if (!sp_fs_is_dir(maps))
			continue;

		if (sp_fs_mkdir(staged_maps, 0777, true, true))
			goto fail;

		maps_found = sp_fs_glob(maps, "*.md");
		if (!maps_found)
			goto fail;

		sp_path_sort(maps_found);

		for (j = 0; j < maps_found->len; j++) {
			const char *path = maps_found->items[j];
			char *stem = sp_path_stem(path);

			if (sp_set_has(corpora, stem)) {
				if (stage_content_place(path, staged_maps, "rules",
							sp_cat("corpora/ map of ", stem, NULL)))
					goto fail;
			} else {
				printf("   rules    corpora/%s  LEFT OUT \xe2\x80\x94 not a baked "
				       "corpus\n", sp_path_name(path));
			}
		}
	}

	for (i = 0; i < skills_dirs->len; i++) {
		if (stage_content_stage_dir(skills_dirs->items[i], sp_path_div(out, "skills", NULL),
					    "skills", stage_content_skill_verdict, NULL, corpora,
					    families))
			goto fail;
	}

	SPV_DICT_FOREACH(specs, name, spec) {
		sp_val *bench = spv_get(spec, "bench");

		if (spv_truthy(bench) && spv_is_str(bench))
			sp_map_set(named, spv_as_str(bench), (void *)name);
	}

	for (i = 0; i < benches_dirs->len; i++) {
		const char *benches = benches_dirs->items[i];
		char *staged = sp_path_div(out, "benches", NULL);
		struct sp_strv *paths;

		if (sp_fs_mkdir(staged, 0777, true, true))
			goto fail;

		if (!sp_fs_is_dir(benches))
			continue;

		paths = sp_fs_iterdir(benches);
		if (!paths)
			goto fail;

		sp_path_sort(paths);

		for (j = 0; j < paths->len; j++) {
			const char *path = paths->items[j];
			char *fname = sp_path_name(path), *suffix = sp_path_suffix(path);

			if (sp_fs_is_dir(path))
				continue;

			if (sp_map_has(named, fname)) {
				if (stage_content_place(path, staged, "benches",
							sp_cat("bench of ",
							       (const char *)sp_map_get(named, fname),
							       NULL)))
					goto fail;
			} else if (sp_streq(suffix, ".md") || sp_streq(suffix, ".txt") ||
				   sp_streq(suffix, "")) {
				if (!sp_fs_copy2(path, sp_path_div(staged, fname, NULL)))
					goto fail;
			} else {
				printf("   benches  %s  LEFT OUT \xe2\x80\x94 no baked corpus names it\n",
				       fname);
			}
		}
	}

	return 0;

fail:
	fflush(stdout);
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
