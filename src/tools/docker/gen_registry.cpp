/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Derives docker/projects.docker.json from the host registry: container
 * paths, explicit collections, and the corpora a public image may name.
 */

#include <tools/docker/gen_registry.h>

#include <client/cli/knowledge_layers.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>

/**
 * @brief Where a corpus is mounted under /corpora.
 *
 * A relative path is inside the repository; an absolute one must lie under
 * the home directory or /opt/llm, whose prefix is dropped.
 *
 * @param raw  The corpus path of the host registry.
 * @return The path under /corpora; NULL when it is unreachable.
 */

char *gen_registry_container_path(const char *raw)
{
	const char *prefixes[2];
	size_t i;

	/* Inside the repository. */

	if (!sp_path_isabs(raw))
		return sp_cat("spearka/", raw, NULL);

	prefixes[0] = sp_cat(sp_path_expanduser("~"), "/", NULL);
	prefixes[1] = "/opt/llm/";

	for (i = 0; i < SP_ARRAY_LEN(prefixes); i++) {
		if (sp_startswith(raw, prefixes[i]))
			return sp_strdup(raw + strlen(prefixes[i]));
	}

	return NULL;
}

/**
 * @brief The collection of a corpus: the one it names, or one derived from its tree.
 *
 * The same rule the platform uses. The kind decides nothing, so this
 * generator and the chat cannot disagree about a corpus's collection.
 *
 * @param spec      The corpus entry of the host registry.
 * @param resolved  The corpus's absolute host path.
 * @return spec["collection"] when it is set and not empty, else
 *         "adhoc_" and the first 8 hex digits of the md5 of the real path.
 */

sp_val *gen_registry_collection_of(const sp_val *spec, const char *resolved)
{
	sp_val *named = spv_get(spec, "collection");

	if (spv_truthy(named))
		return named;

	return spv_str(sp_cat("adhoc_", sp_slice(sp_md5_hex(sp_path_realpath(resolved)), 0, 8),
			      NULL));
}

/**
 * @brief What this machine has registered, or nothing.
 *
 * projects.json is per-machine configuration, so a clean machine does not
 * have one -- and the example in client/ is a template full of `/path/to/...`
 * placeholders, which would bake fictional corpora into the image. An empty
 * registry is the honest answer: the image carries the harness and whatever
 * index the host had, and the operator registers their own trees. The
 * corpora the image's knowledge layers declare (rag/projects.json) and the
 * machine does not name are added.
 *
 * @param layers  The knowledge layers the image is built from, lowest first.
 * @return The parsed projects.json of the configuration directory, or an
 *         empty dict when there is none, with the layers' declarations;
 *         NULL with a pending error when it cannot be read or parsed.
 * @exception OSError, JSONDecodeError for an unreadable registry.
 */

sp_val *gen_registry_host_registry(const Strv *layers)
{
	char *live = sp_app_config_file("projects.json");
	sp_val *registry = spv_dict();
	Strv *added;
	char *text;

	if (sp_fs_is_file(live)) {
		text = sp_fs_read_text(live);
		if (!text)
			return NULL;

		registry = sp_json_loads(text);
		if (!registry)
			return NULL;
	} else {
		fprintf(stderr, "   registry: no %s\n", live);
	}

	if (!spv_is_dict(registry))
		return registry;

	added = knowledge_layers_add_declared(registry, layers);

	if (added->len)
		fprintf(stderr, "   registry: declared by the knowledge layers: %s\n",
			sp_join(", ", added));

	if (!spv_len(registry))
		fprintf(stderr, "   registry: empty \xe2\x80\x94 image ships no corpora\n");

	return registry;
}

/**
 * @brief Program entry: writes docker/projects.docker.json.
 *
 * @param argc  Argument count.
 * @param argv  Arguments: [--profile public|reds|private].
 * @return 0; 1 when a corpus lies under no known root or on an error.
 */

int gen_registry_main(int argc, char **argv)
{
	const char *profile = "private", *name;
	const char *usage = "[--profile public|reds|private] [--knowledge DIR]...";
	Strv *withheld = Strv::create(), *skipped = Strv::create(), *layers = Strv::create();
	sp_val *src, *out, *spec;
	char *target, *text;
	int i;

	if (sp_app_help(argc, argv,
			sp_cat(usage, "\n"
			       "\n"
			       "Derives docker/projects.docker.json from the host registry and the\n"
			       "corpus declarations of the knowledge layers (--knowledge, lowest first).",
			       NULL)))
		return 0;

	for (i = 0; i < argc; i++) {
		if (!sp_streq(argv[i], "--profile") && !sp_streq(argv[i], "--knowledge"))
			continue;

		if (i + 1 >= argc) {
			fprintf(stderr, "usage: %s %s\n", sp_app_prog(), usage);

			return 2;
		}

		if (sp_streq(argv[i], "--profile"))
			profile = argv[i + 1];
		else
			layers->push(argv[i + 1]);

		i++;
	}

	src = gen_registry_host_registry(layers);
	if (!src)
		goto fail;

	if (sp_streq(profile, "public")) {
		sp_val *kept = spv_dict();

		SPV_DICT_FOREACH(src, name, spec) {
			if (spv_is_dict(spec) && !(spv_is_bool(spv_get(spec, "public")) &&
						   spv_truthy(spv_get(spec, "public"))))
				withheld->push(name);
		}

		withheld->sort();

		SPV_DICT_FOREACH(src, name, spec) {
			if (!withheld->contains(name))
				spv_set(kept, name, spec);
		}

		src = kept;
	}

	out = spv_dict();

	SPV_DICT_FOREACH(src, name, spec) {
		const char *raw;
		char *rel, *resolved;
		sp_val *entry;

		/* The template's own _comment. */

		if (!spv_is_dict(spec))
			continue;

		if (!spv_has(spec, "path")) {
			sp_raise(&KeyError, "'path'");
			goto fail;
		}

		raw = spv_as_str(spv_get(spec, "path"));
		if (!raw) {
			sp_raise(&TypeError, "expected str, bytes or os.PathLike object");
			goto fail;
		}

		rel = gen_registry_container_path(raw);

		if (!rel) {
			skipped->push(name);
			skipped->push(raw);
			continue;
		}

		resolved = sp_path_isabs(raw) ? sp_strdup(raw) :
						sp_path_join(sp_app_root(), raw, NULL);
		entry = spv_copy(spec);
		spv_set(entry, "path", spv_str(rel));
		spv_set(entry, "collection", gen_registry_collection_of(spec, resolved));

		/* A federation may not name what the image withholds. */

		if (spv_has(entry, "corpora")) {
			sp_val *members = spv_list(), *member;

			SPV_LIST_FOREACH(spv_get(entry, "corpora"), member) {
				if (spv_is_str(member) && spv_has(src, spv_as_str(member)))
					spv_append(members, member);
			}

			spv_set(entry, "corpora", members);
		}

		spv_set(out, name, entry);
	}

	target = sp_path_join(sp_app_root(), "docker", "projects.docker.json", NULL);
	text = sp_json_dumps_ex(out, SP_JSON_UNICODE, 2);
	if (!text || sp_fs_write_text(target, sp_cat(text, "\n", NULL)))
		goto fail;

	printf("   registry: %zu corpora -> docker/projects.docker.json\n", spv_len(out));

	if (withheld->len)
		printf("   registry: %zu corpora not marked public, WITHHELD from a public image\n",
		       withheld->len);

	fflush(stdout);

	for (i = 0; i + 1 < (int)skipped->len; i += 2)
		fprintf(stderr, "   SKIPPED %s: %s is under no known root\n", skipped->items[i],
			skipped->items[i + 1]);

	return skipped->len ? 1 : 0;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
