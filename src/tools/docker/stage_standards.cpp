/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Copies the normative documents a profile admits, by their declared origin,
 * with the active binding when its document came along.
 */

#include <tools/docker/stage_standards.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>

#define PUBLIC STAGE_STANDARDS_PUBLIC
#define LICENSED STAGE_STANDARDS_LICENSED

/**
 * @brief Every ingested document, in path order.
 *
 * A manifest that cannot be read or parsed is reported on stderr and skipped.
 *
 * @param root  The normative store.
 * @return Vector of struct stage_standards_document *; NULL with a pending
 *         error when the store cannot be listed.
 * @exception OSError when the store cannot be listed.
 */

struct sp_vec *stage_standards_documents(const char *root)
{
	struct sp_strv *manifests = sp_fs_glob(root, "*/*/manifest.json");
	struct sp_vec *found;
	size_t i;

	if (!manifests)
		return NULL;

	sp_path_sort(manifests);
	found = sp_vec_new();

	for (i = 0; i < manifests->len; i++) {
		struct stage_standards_document *doc;
		char *text = sp_fs_read_text(manifests->items[i]);
		sp_val *body = text ? sp_json_loads(text) : NULL;

		if (!body) {
			fprintf(stderr, "   !! unreadable manifest %s: %s\n", manifests->items[i],
				sp_err_msg());
			sp_err_clear();
			continue;
		}

		doc = SP_NEW(struct stage_standards_document);
		doc->path = sp_path_parent(manifests->items[i]);
		doc->body = body;
		sp_vec_push(found, doc);
	}

	return found;
}

/**
 * @brief A manifest field as text, with a default when it is absent.
 *
 * @param d     The dict.
 * @param key   The field.
 * @param dflt  Text of an absent field.
 * @return The text; "None" for a null field.
 */

static char *field(const sp_val *d, const char *key, const char *dflt)
{
	sp_val *value;

	if (!spv_is_dict(d) || !spv_has(d, key))
		return sp_strdup(dflt);

	value = spv_get(d, key);

	return value ? spv_to_str(value) : sp_strdup("None");
}

/**
 * @brief "<standard_id> <revision>" of a binding entry.
 *
 * @param item  The entry.
 * @return The name, "None" standing for an absent field.
 */

static char *bound_name(const sp_val *item)
{
	return sp_fmt("%s %s", field(item, "standard_id", "None"), field(item, "revision", "None"));
}

/**
 * @brief Carries the active binding along when its document travelled.
 *
 * Companions follow the same rule as the binding: one whose document stayed
 * behind is dropped, not carried as a dangling reference.
 *
 * @param store  The normative store.
 * @param out    The staging directory.
 * @param taken  Names of the documents staged.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError when the staged binding cannot be written.
 */

static int stage_binding(const char *store, const char *out, const struct sp_strv *taken)
{
	char *binding = sp_path_div(store, ".active-binding.json", NULL);
	sp_val *document, *active, *companions, *item, *kept, *value;
	struct sp_buf *line;
	const char *key;
	char *text, *bound;

	if (!sp_fs_is_file(binding))
		return 0;

	text = sp_fs_read_text(binding);
	document = text ? sp_json_loads(text) : NULL;

	if (!document) {
		sp_err_clear();
		document = spv_dict();
	}

	active = spv_get(document, "active");
	if (!spv_truthy(active))
		active = spv_dict();

	bound = bound_name(active);

	if (!sp_strv_contains(taken, bound)) {
		if (spv_truthy(active))
			printf("   standards binding dropped (%s is not in this image) \xe2\x80\x94 the "
			       "container opens unbound\n", bound);

		return 0;
	}

	companions = spv_list();

	SPV_LIST_FOREACH(spv_truthy(spv_get(document, "companions")) ?
			 spv_get(document, "companions") : spv_list(), item) {
		if (sp_strv_contains(taken, bound_name(item)))
			spv_append(companions, item);
	}

	SPV_LIST_FOREACH(spv_truthy(spv_get(document, "companions")) ?
			 spv_get(document, "companions") : spv_list(), item) {
		if (!spv_contains(companions, item))
			printf("   standards companion dropped (%s %s is not in this image)\n",
			       field(item, "standard_id", "None"), field(item, "revision", "None"));
	}

	kept = spv_dict();

	SPV_DICT_FOREACH(document, key, value) {
		if (!sp_streq(key, "companions"))
			spv_set(kept, key, value);
	}

	if (spv_len(companions))
		spv_set(kept, "companions", companions);

	text = sp_json_dumps_ex(kept, SP_JSON_SORT_KEYS | SP_JSON_COMPACT, -1);
	if (!text || sp_fs_write_text(sp_path_div(out, ".active-binding.json", NULL), text))
		return -1;

	line = sp_buf_new();
	sp_buf_addf(line, "   standards bound on open: %s", bound);

	SPV_LIST_FOREACH(companions, item)
		sp_buf_addf(line, " + %s %s", field(item, "standard_id", "None"),
			    field(item, "revision", "None"));

	printf("%s\n", sp_buf_str(line));

	return 0;
}

/**
 * @brief Program entry: stages the documents a profile admits into OUT.
 *
 * @param argc  Argument count.
 * @param argv  Arguments: --profile public|reds|private [--store DIR] OUT.
 * @return 0; 1 on an error; 2 on a command-line mistake.
 */

int stage_standards_main(int argc, char **argv)
{
	struct sp_args *ap = sp_args_new(NULL);
	struct sp_copytree_opts copy = { .symlinks = true };
	struct sp_strv *taken = sp_strv_new(), *taken_origin = sp_strv_new();
	struct sp_strv *left = sp_strv_new(), *left_origin = sp_strv_new();
	struct sp_strv *licensed = sp_strv_new();
	const char *store, *out, *profile;
	struct sp_vec *docs;
	sp_val *args;
	size_t i;

	sp_args_add(ap, "--profile", SP_TEMP(struct sp_args_opt, {
		    .choices = sp_args_choices("public", "reds", "private", NULL),
		    .required = true }));
	sp_args_add(ap, "--store", SP_TEMP(struct sp_args_opt, {
		    .help = "the normative store (default: $SPEAR_STATE_DIR/standards)" }));
	sp_args_add(ap, "out", SP_TEMP(struct sp_args_opt, {
		    .help = "directory to stage into (emptied first)" }));
	args = sp_args_parse_argv(ap, argc, argv);
	if (!args)
		return sp_args_exit_code();

	profile = sp_args_get_str(args, "profile");
	store = sp_args_get_str(args, "store");

	if (sp_empty(store))
		store = sp_path_join(sp_env_get("SPEAR_STATE_DIR",
						sp_path_expanduser("~/.local/state/spear")),
				     "standards", NULL);

	store = sp_path_pure(store);
	out = sp_path_pure(sp_args_get_str(args, "out"));

	if (sp_fs_exists(out) && sp_fs_rmtree(out, false))
		goto fail;

	if (sp_fs_mkdir(out, 0777, true, false))
		goto fail;

	if (!sp_fs_is_dir(store)) {
		printf("   standards (no store at %s \xe2\x80\x94 image carries none)\n", store);

		return 0;
	}

	docs = stage_standards_documents(store);
	if (!docs)
		goto fail;

	copy.ignore = sp_strv_of("verified.json", NULL);

	for (i = 0; i < docs->len; i++) {
		const struct stage_standards_document *doc = static_cast<const struct stage_standards_document*>(docs->items[i]);
		char *origin = field(doc->body, "source_origin", LICENSED);
		bool is_str = !spv_has(doc->body, "source_origin") ||
			      spv_is_str(spv_get(doc->body, "source_origin"));
		char *name = sp_fmt("%s %s",
				    field(doc->body, "standard_id",
					  sp_path_name(sp_path_parent(doc->path))),
				    field(doc->body, "revision", sp_path_name(doc->path)));
		char *rel;

		/*
		 * Unknown provenance is treated as licensed. A document that does not
		 * say what it is has not earned the benefit of the doubt in an image
		 * somebody is about to hand to someone else.
		 */

		if (!sp_streq(profile, "private") && !(is_str && sp_streq(origin, PUBLIC))) {
			sp_strv_push(left, name);
			sp_strv_push(left_origin, origin);
			continue;
		}

		/*
		 * verified.json records inodes of THIS filesystem; in the image it
		 * would match nothing, so it is left behind and rebuilt there.
		 */

		rel = sp_path_relative_to(doc->path, store);
		if (!rel || !sp_fs_copytree(doc->path, sp_path_div(out, rel, NULL), &copy))
			goto fail;

		sp_strv_push(taken, name);
		sp_strv_push(taken_origin, origin);

		if (is_str && sp_streq(origin, LICENSED)) {
			char *pdf = sp_path_div(out, rel, "source", NULL);
			struct sp_strv *kept = sp_strv_new();

			sp_strv_push(licensed, name);

			if (spv_truthy(spv_get(doc->body, "raw_pdf_retained")) && sp_fs_is_dir(pdf)) {
				struct sp_strv *found = sp_fs_glob(pdf, "*.pdf");
				size_t j;

				for (j = 0; found && j < found->len; j++)
					sp_strv_push(kept, sp_path_name(found->items[j]));
			}

			if (kept->len)
				licensed->items[licensed->len - 1] =
					sp_fmt("%s  [+ the document itself: %s]", name,
					       sp_join(", ", kept));
		}
	}

	for (i = 0; i < taken->len; i++)
		printf("   standards %s  (%s)\n", taken->items[i], taken_origin->items[i]);

	for (i = 0; i < left->len; i++)
		printf("   standards %s  (%s) \xe2\x80\x94 LEFT OUT of a %s image\n", left->items[i],
		       left_origin->items[i], profile);

	/* The binding, only if its document came along. */

	if (stage_binding(store, out, taken))
		goto fail;

	if (licensed->len) {
		printf("   \n");
		printf("   !! this image carries licensed normative material:\n");

		for (i = 0; i < licensed->len; i++)
			printf("   !!   %s\n", licensed->items[i]);

		printf("   !! it is not redistributable. See docker/README.md.\n");
	}

	return 0;

fail:
	fflush(stdout);
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
