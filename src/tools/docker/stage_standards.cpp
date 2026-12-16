/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

Vec *stage_standards_documents(const char *root)
{
	Strv *manifests = sp_fs_glob(root, "*/*/manifest.json");
	Vec *found;
	size_t i;

	if (!manifests)
		return NULL;

	sp_path_sort(manifests);
	found = Vec::create();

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
		found->push(doc);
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

static int stage_binding(const char *store, const char *out, const Strv *taken)
{
	char *binding = sp_path_div(store, ".active-binding.json", NULL);
	sp_val *document, *active, *companions, *item, *kept, *value;
	Buf *line;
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

	if (!taken->contains(bound)) {
		if (spv_truthy(active))
			printf("   standards binding dropped (%s is not in this image) \xe2\x80\x94 the "
			       "container opens unbound\n", bound);

		return 0;
	}

	companions = spv_list();

	SPV_LIST_FOREACH(spv_truthy(spv_get(document, "companions")) ?
			 spv_get(document, "companions") : spv_list(), item) {
		if (taken->contains(bound_name(item)))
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

	line = Buf::create();
	line->addf("   standards bound on open: %s", bound);

	SPV_LIST_FOREACH(companions, item)
		line->addf(" + %s %s", field(item, "standard_id", "None"),
			    field(item, "revision", "None"));

	printf("%s\n", line->str());

	return 0;
}

/**
 * @brief Program entry: stages the documents a profile admits into OUT.
 *
 * @param argc  Argument count.
 * A public image takes the PUBLIC documents only. A reds image takes them
 * and, without their PDF, the licensed ones whose manifest names --licensee
 * (reds by default; an entity or a project name for the tiered images).
 *
 * @param argv  Arguments: --profile public|reds|private [--licensee NAME]
 *              [--licensed-only] [--store DIR] OUT.
 * @return 0; 1 on an error; 2 on a command-line mistake.
 */

int stage_standards_main(int argc, char **argv)
{
	Args *ap = Args::create(NULL);
	struct sp_copytree_opts copy = { .symlinks = true };
	Strv *taken = Strv::create(), *taken_origin = Strv::create();
	Strv *left = Strv::create(), *left_origin = Strv::create();
	Strv *licensed = Strv::create();
	const char *store, *out, *profile, *licensee_wanted;
	bool licensed_only;
	Vec *docs;
	sp_val *args;
	size_t i;

	ap->add("--profile", SP_TEMP(struct sp_args_opt, {
		    .choices = Args::choices("public", "reds", "private", NULL),
		    .required = true }));
	ap->add("--licensee", SP_TEMP(struct sp_args_opt, {
		    .help = "reds profile: whose licensed documents it carries (default: reds)" }));
	ap->add("--licensed-only", SP_TEMP(struct sp_args_opt, {
		    .action = SP_ARGS_STORE_TRUE,
		    .help = "leave the PUBLIC documents out (a project image over its base)" }));
	ap->add("--store", SP_TEMP(struct sp_args_opt, {
		    .help = "the normative store (default: $SPEAR_STATE_DIR/standards)" }));
	ap->add("out", SP_TEMP(struct sp_args_opt, {
		    .help = "directory to stage into (emptied first)" }));
	args = ap->parse_argv(argc, argv);
	if (!args)
		return Args::exit_code();

	profile = Args::get_str(args, "profile");
	store = Args::get_str(args, "store");
	licensee_wanted = sp_or(Args::get_str(args, "licensee"), "reds");
	licensed_only = Args::get_bool(args, "licensed_only");

	if (!sp_empty(Args::get_str(args, "licensee")) && !sp_streq(profile, "reds")) {
		fprintf(stderr, "spear-tools stage-standards: --licensee applies to --profile reds\n");

		return 2;
	}

	if (sp_empty(store))
		store = sp_path_join(sp_env_get("SPEAR_STATE_DIR",
						sp_path_expanduser("~/.local/state/spear")),
				     "standards", NULL);

	store = sp_path_pure(store);
	out = sp_path_pure(Args::get_str(args, "out"));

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

	copy.ignore = Strv::of("verified.json", NULL);

	for (i = 0; i < docs->len; i++) {
		const struct stage_standards_document *doc = static_cast<const struct stage_standards_document*>(docs->items[i]);
		char *origin = field(doc->body, "source_origin", LICENSED);
		char *licensee = field(doc->body, "licensed_to", "");
		bool is_str = !spv_has(doc->body, "source_origin") ||
			      spv_is_str(spv_get(doc->body, "source_origin"));
		bool licensed_here = is_str && sp_streq(origin, LICENSED) &&
				     sp_streq(profile, "reds") && sp_streq(licensee, licensee_wanted);
		bool is_public = is_str && sp_streq(origin, PUBLIC);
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

		if (!sp_empty(licensee))
			origin = sp_fmt("%s, licensed to %s", origin, licensee);

		/*
		 * A licence held by the institute the image is for lets the document
		 * in; one held by anybody else, or no licence said, keeps it out.
		 */

		if (licensed_only && is_public)
			continue;

		if (!sp_streq(profile, "private") && !is_public && !licensed_here) {
			left->push(name);
			left_origin->push(origin);
			continue;
		}

		/*
		 * verified.json records inodes of THIS filesystem; in the image it
		 * would match nothing, so it is left behind and rebuilt there.
		 */

		rel = sp_path_relative_to(doc->path, store);
		if (!rel || !sp_fs_copytree(doc->path, sp_path_div(out, rel, NULL), &copy))
			goto fail;

		taken->push(name);
		taken_origin->push(origin);

		/* The licensee's image carries the corpus, never the document itself. */

		if (licensed_here && sp_fs_is_dir(sp_path_div(out, rel, "source", NULL)) &&
		    sp_fs_rmtree(sp_path_div(out, rel, "source", NULL), false) < 0)
			goto fail;

		if (is_str && sp_streq(field(doc->body, "source_origin", LICENSED), LICENSED)) {
			char *pdf = sp_path_div(out, rel, "source", NULL);
			Strv *kept = Strv::create();

			licensed->push(name);

			if (spv_truthy(spv_get(doc->body, "raw_pdf_retained")) && sp_fs_is_dir(pdf)) {
				Strv *found = sp_fs_glob(pdf, "*.pdf");
				size_t j;

				for (j = 0; found && j < found->len; j++)
					kept->push(sp_path_name(found->items[j]));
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
