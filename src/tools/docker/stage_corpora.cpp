/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Bakes the named corpus trees into an image's staging directory at the
 * paths the image registry gives them, and optionally cuts that registry
 * down to what the image carries.
 */

#include <tools/docker/stage_corpora.h>

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <client/cli/knowledge_layers.h>
#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_proc.h>

const char *const stage_corpora_prune[] = {
	".git", "__pycache__", "node_modules", ".venv", "venv",
};

const char *const stage_corpora_build_dirs[] = { "build", "out", ".pristine" };

const char *const stage_corpora_build_suffixes[] = {
	".o", ".a", ".so", ".ko", ".elf", ".bin", ".img", ".itb",
	".dtb", ".cpio", ".cpio.gz", ".tar", ".zst", ".xz",
};

const char *const stage_corpora_from_repo[] = { "spearka/claude" };

/**
 * @brief Whether a string is one of a list.
 *
 * @param s      The string.
 * @param items  The list.
 * @param n      Its length.
 * @return true when s equals an item.
 */

static bool among(const char *s, const char *const *items, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		if (sp_streq(s, items[i]))
			return true;
	}

	return false;
}

/**
 * @brief Whether a string ends with one of a list of suffixes.
 *
 * @param s      The string.
 * @param items  The suffixes.
 * @param n      Their number.
 * @return true when s ends with one of them.
 */

static bool ends_among(const char *s, const char *const *items, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		if (sp_endswith(s, items[i]))
			return true;
	}

	return false;
}

/**
 * @brief Reads and parses a JSON file.
 *
 * @param path  The file.
 * @return The value; NULL with a pending error.
 * @exception OSError, JSONDecodeError.
 */

static sp_val *read_json(const char *path)
{
	char *text = sp_fs_read_text(path);

	return text ? sp_json_loads(text) : NULL;
}

/**
 * @brief Reads the host registry and the image registry.
 *
 * @param layers  The knowledge layers the image is built from, lowest
 *                first, whose corpus declarations join the host registry
 *                under its own entries.
 * @param host    Receives the host registry, projects.json of the
 *                configuration directory.
 * @param image   Receives docker/projects.docker.json.
 * @return 0, or -1 with a pending error.
 * @exception OSError, JSONDecodeError when either cannot be read.
 */

int stage_corpora_registries(const Strv *layers, sp_val **host, sp_val **image)
{
	*host = read_json(sp_app_config_file("projects.json"));
	if (!*host)
		return -1;

	if (spv_is_dict(*host))
		knowledge_layers_add_declared(*host, layers);

	*image = read_json(sp_path_div(sp_app_root(), "docker", "projects.docker.json", NULL));

	return *image ? 0 : -1;
}

/**
 * @brief A size for the build log, in whole megabytes.
 *
 * @param n  Bytes.
 * @return "<n> MB", rounded half to even; "0 MB" for nothing.
 */

char *stage_corpora_human(int64_t n)
{
	return n ? sp_fmt("%.0f MB", (double)n / 1024 / 1024) : sp_strdup("0 MB");
}

/**
 * @brief The files git tracks under a directory, relative to it.
 *
 * @param src  The tree.
 * @return The files; NULL for a tree git does not track: a fetched
 *         component, or a tree outside any repository. No error is left
 *         pending.
 */

Strv *stage_corpora_tracked_files(const char *src)
{
	struct sp_proc_opts opts = { .capture_output = true, .check = true };
	struct sp_proc_result *out;
	Strv *files;
	size_t start = 0, i;

	out = sp_proc_run(Strv::of("git", "-C", src, "ls-files", "-z", "--", ".", NULL), &opts);
	if (!out) {
		sp_err_clear();

		return NULL;
	}

	files = Strv::create();

	for (i = 0; i <= out->out_len; i++) {
		if (i == out->out_len || out->out[i] == '\0') {
			if (i > start)
				files->push(sp_strndup(out->out + start, i - start));

			start = i + 1;
		}
	}

	return files->len ? files : NULL;
}

/**
 * @brief Builds the excluder of a corpus.
 *
 * @param excludes  The registry's "exclude" list; NULL for none.
 * @return The excluder.
 */

StageCorporaExcluder *StageCorporaExcluder::create(const sp_val *excludes)
{
	StageCorporaExcluder *self = SP_NEW(StageCorporaExcluder);
	sp_val *e;

	self->names = Set::create();
	self->paths = Set::create();

	if (!excludes)
		return self;

	SPV_LIST_FOREACH(excludes, e) {
		const char *text = spv_as_str(e);

		if (!text)
			continue;

		if (sp_contains(text, "/"))
			Set::add(self->paths, sp_path_normpath(text));
		else
			Set::add(self->names, text);
	}

	return self;
}

/**
 * @brief Whether a path of the tree is excluded.
 *
 * @param rel   The path, relative to the tree's root.
 * @return true when one of its components is an excluded name, or one of its
 *         leading paths an excluded path.
 */

bool StageCorporaExcluder::skips(const char *rel) const
{
	Strv *parts = sp_path_parts(rel);
	size_t i;

	for (i = 0; i < parts->len; i++) {
		if (Set::has(this->names, parts->items[i]))
			return true;
	}

	for (i = 0; i < parts->len; i++) {
		Strv *lead = Strv::slice(parts, 0, (int64_t)i + 1);

		if (Set::has(this->paths, sp_path_normpath(sp_path_joinv(lead))))
			return true;
	}

	return false;
}

/**
 * @brief Copies the tracked files of a tree, links as links.
 *
 * Excluded paths and files inside a snapshot directory are left out.
 *
 * @param src       The tree.
 * @param dst       Where it lands.
 * @param files     Its tracked files, relative to it.
 * @param excluder  The corpus's exclusions.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError when a file cannot be copied.
 */

int stage_corpora_copy_tracked(const char *src, const char *dst, const Strv *files,
			       const StageCorporaExcluder *excluder)
{
	size_t i, j;

	for (i = 0; i < files->len; i++) {
		const char *rel = files->items[i];
		Strv *parts = sp_path_parts(rel);
		char *source, *target;
		bool snapshot = false;

		for (j = 0; j + 1 < parts->len; j++) {
			if (sp_endswith(parts->items[j], STAGE_CORPORA_SNAPSHOT_SUFFIX))
				snapshot = true;
		}

		if (excluder->skips(rel) || snapshot)
			continue;

		source = sp_path_div(src, rel, NULL);
		target = sp_path_div(dst, rel, NULL);

		if (sp_fs_mkdir(sp_path_parent(target), 0777, true, true))
			return -1;

		if (sp_fs_is_link(source)) {
			char *link = sp_fs_readlink(source);

			if (!link)
				return -1;

			if ((sp_fs_is_link(target) || sp_fs_exists(target)) &&
			    sp_fs_unlink(target, false))
				return -1;

			if (sp_fs_symlink(link, target))
				return -1;
		} else if (sp_fs_is_file(source)) {
			if (!sp_fs_copy2(source, target))
				return -1;
		}
	}

	return 0;
}

/**
 * @brief Gives a copy the permission bits and times of its source.
 *
 * Permission bits are not set on a link, which Linux cannot change.
 *
 * @param src     The source.
 * @param dst     The copy.
 * @param follow  Look through links.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError from stat(), utimensat() or chmod().
 */

static int copystat(const char *src, const char *dst, bool follow)
{
	struct sp_stat st;
	struct timespec times[2];

	if (follow ? sp_fs_stat(src, &st) : sp_fs_lstat(src, &st))
		return -1;

	times[0].tv_sec = st.atime_ns / 1000000000;
	times[0].tv_nsec = st.atime_ns % 1000000000;
	times[1].tv_sec = st.mtime_ns / 1000000000;
	times[1].tv_nsec = st.mtime_ns % 1000000000;

	if (utimensat(AT_FDCWD, dst, times, follow ? 0 : AT_SYMLINK_NOFOLLOW))
		return sp_raise_errno(errno, dst), -1;

	if (follow && sp_fs_chmod(dst, (int)(st.mode & 07777)))
		return -1;

	return 0;
}

/**
 * @brief Whether a fetched tree's entry stays out of the image.
 *
 * @param root      Root of the tree.
 * @param dir       Directory holding the entry.
 * @param name      The entry's name.
 * @param excluder  The corpus's exclusions.
 * @return true for a pruned or excluded entry, a build directory or
 *         snapshot, or a file with a build suffix.
 */

static bool ignored(const char *root, const char *dir, const char *name,
		    const StageCorporaExcluder *excluder)
{
	char *rel = sp_path_relpath(dir, root);
	char *path = sp_streq(rel, ".") ? sp_strdup(name) : sp_path_join(rel, name, NULL);
	char *full = sp_path_join(dir, name, NULL);

	if (among(name, stage_corpora_prune, STAGE_CORPORA_PRUNE_LEN) ||
	    excluder->skips(path))
		return true;

	if (sp_fs_is_dir(full))
		return among(name, stage_corpora_build_dirs, STAGE_CORPORA_BUILD_DIRS_LEN) ||
		       sp_endswith(name, STAGE_CORPORA_SNAPSHOT_SUFFIX);

	return ends_among(name, stage_corpora_build_suffixes, STAGE_CORPORA_BUILD_SUFFIXES_LEN);
}

/**
 * @brief Copies one directory of a fetched tree into an existing or new one,
 *        recording what fails and going on.
 *
 * @param root      Root of the tree.
 * @param src       The directory.
 * @param dst       Its copy.
 * @param excluder  The corpus's exclusions.
 * @param errors    Receives "(src, dst, reason)" for every entry that failed.
 * @return 0, or -1 with a pending OSError when src cannot be listed or dst
 *         cannot be created.
 * @exception OSError from opendir() or mkdir().
 */

static int copy_dir(const char *root, const char *src, const char *dst,
		    const StageCorporaExcluder *excluder, Strv *errors)
{
	Vec *entries = sp_fs_scandir(src);
	Set *skip = Set::create();
	size_t i;

	if (!entries)
		return -1;

	for (i = 0; i < entries->len; i++) {
		const Dirent *entry = static_cast<const Dirent*>(entries->items[i]);

		if (ignored(root, src, entry->name, excluder))
			Set::add(skip, entry->name);
	}

	if (sp_fs_makedirs(dst, 0777, true))
		return -1;

	for (i = 0; i < entries->len; i++) {
		const Dirent *entry = static_cast<const Dirent*>(entries->items[i]);
		char *srcname = sp_path_join(src, entry->name, NULL);
		char *dstname = sp_path_join(dst, entry->name, NULL);
		int rc = 0;

		if (Set::has(skip, entry->name))
			continue;

		if (entry->is_symlink) {
			char *link = sp_fs_readlink(srcname);

			rc = !link || sp_fs_symlink(link, dstname) ||
			     copystat(srcname, dstname, false) ? -1 : 0;
		} else if (entry->is_dir) {
			rc = copy_dir(root, srcname, dstname, excluder, errors);
		} else {
			rc = sp_fs_copy2(srcname, dstname) ? 0 : -1;
		}

		if (rc) {
			errors->push(sp_fmt("(%s, %s, %s)", sp_repr(srcname), sp_repr(dstname),
						    sp_repr(sp_err_msg())));
			sp_err_clear();
		}
	}

	if (copystat(src, dst, true)) {
		errors->push(sp_fmt("(%s, %s, %s)", sp_repr(src), sp_repr(dst),
					    sp_repr(sp_err_msg())));
		sp_err_clear();
	}

	return 0;
}

/**
 * @brief Copies a fetched tree whole, links as links, but for its build output.
 *
 * Left out: the pruned names, the excluded paths, build directories and
 * snapshots, files with a build suffix. Existing directories are merged.
 *
 * @param src       The tree.
 * @param dst       Where it lands.
 * @param excluder  The corpus's exclusions.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the tree cannot be listed.
 * @exception ShutilError with the entries that could not be copied.
 */

int stage_corpora_copy_fetched(const char *src, const char *dst,
			       const StageCorporaExcluder *excluder)
{
	Strv *errors = Strv::create();

	if (copy_dir(src, src, dst, excluder, errors))
		return -1;

	if (errors->len)
		return SP_RAISE_INT(&ShutilError, "[%s]", sp_join(", ", errors));

	return 0;
}

/**
 * @brief Copies one corpus tree.
 *
 * @param src      The tree.
 * @param dst      Where it lands, created.
 * @param spec     The corpus's host registry entry.
 * @param written  Receives the bytes the destination grew by.
 * @param how      Receives how it was copied.
 * @return 0, or -1 with a pending error.
 * @exception OSError, ShutilError as the copies raise them.
 */

int stage_corpora_copy(const char *src, const char *dst, const sp_val *spec, int64_t *written,
		       const char **how)
{
	StageCorporaExcluder *excluder;
	Strv *files;
	int64_t before;

	if (sp_fs_mkdir(dst, 0777, true, true))
		return -1;

	before = stage_corpora_size(dst);
	excluder = StageCorporaExcluder::create(spv_truthy(spv_get(spec, "exclude")) ?
					      spv_get(spec, "exclude") : NULL);
	files = stage_corpora_tracked_files(src);

	if (files) {
		if (stage_corpora_copy_tracked(src, dst, files, excluder))
			return -1;

		*how = "tracked files";
	} else {
		if (stage_corpora_copy_fetched(src, dst, excluder))
			return -1;

		*how = "fetched tree, build output left out";
	}

	*written = stage_corpora_size(dst) - before;

	return 0;
}

/**
 * @brief Disk usage of a path, as `du -sb` counts it.
 *
 * @param path  The path.
 * @return The bytes; 0 when du reports nothing.
 */

int64_t stage_corpora_size(const char *path)
{
	struct sp_proc_opts opts = { .capture_output = true, .text = true };
	struct sp_proc_result *out = sp_proc_run(Strv::of("du", "-sb", path, NULL), &opts);
	Strv *fields;

	if (!out)
		return -1;

	fields = sp_split(out->out, NULL);

	return fields->len ? sp_to_int(fields->items[0]) : 0;
}

/**
 * @brief A corpus to bake, with the depth of its path in the image.
 */

struct wanted {
	const char *name;
	size_t depth;
};

/**
 * @brief Orders corpora by the depth of their path in the image.
 *
 * @param a    First struct wanted.
 * @param b    Second struct wanted.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_depth(const void *a, const void *b, void *ctx)
{
	const struct wanted *x = static_cast<const struct wanted*>(a), *y = static_cast<const struct wanted*>(b);

	return (x->depth > y->depth) - (x->depth < y->depth);
}

/**
 * @brief Writes the image registry cut down to the corpora the image carries.
 *
 * Corpora carried by the repository itself stay: they are in the image
 * whatever was baked. Anything else the recipient mounts, they register.
 *
 * @param image    The image registry.
 * @param wanted   The baked corpora.
 * @param inherit  The registry carried by the base image; NULL for none.
 * @return 0, or -1 with a pending error.
 * @exception OSError, JSONDecodeError when a registry cannot be read or written.
 */

static int restrict_registry(const sp_val *image, const Strv *wanted,
			     const char *inherit)
{
	Set *keep = Set::from_strv(wanted);
	sp_val *inherited, *kept = spv_dict(), *spec;
	size_t dropped = 0;
	const char *name;
	char *text;

	SPV_DICT_FOREACH(image, name, spec) {
		sp_val *path = spv_get(spec, "path");
		const char *where = path ? spv_to_str(path) : "";
		size_t i;

		if (spv_has(spec, "path") && !path)
			where = "None";

		for (i = 0; i < STAGE_CORPORA_FROM_REPO_LEN; i++) {
			if (sp_startswith(where, stage_corpora_from_repo[i]))
				Set::add(keep, name);
		}
	}

	inherited = inherit ? read_json(inherit) : spv_dict();
	if (!inherited)
		return -1;

	spv_update(kept, inherited);

	SPV_DICT_FOREACH(image, name, spec) {
		if (Set::has(keep, name))
			spv_set(kept, name, spec);
	}

	keep = Set::from_strv(spv_keys(kept));

	SPV_DICT_FOREACH(image, name, spec) {
		if (!Set::has(keep, name))
			dropped++;
	}

	/* A federation may not name what the image does not carry. */

	SPV_DICT_FOREACH(kept, name, spec) {
		sp_val *members, *member;

		if (!spv_is_dict(spec) || !spv_has(spec, "corpora"))
			continue;

		members = spv_list();

		SPV_LIST_FOREACH(spv_get(spec, "corpora"), member) {
			if (spv_is_str(member) && Set::has(keep, spv_as_str(member)))
				spv_append(members, member);
		}

		spv_set(spec, "corpora", members);
	}

	text = sp_json_dumps_ex(kept, SP_JSON_UNICODE, 2);
	if (!text || sp_fs_write_text(sp_path_div(sp_app_root(), "docker", "projects.docker.json",
						  NULL), sp_cat(text, "\n", NULL)))
		return -1;

	printf("   corpora  registry restricted to %zu corpora (%zu dropped: not in this image)\n",
	       spv_len(kept), dropped);

	return 0;
}

/**
 * @brief Program entry: bakes the named corpora into OUT.
 *
 * @param argc  Argument count.
 * @param argv  Arguments: [--bake a,b] [--restrict-registry]
 *              [--inherit-registry FILE] OUT.
 * @return 0; 1 when a named corpus is unknown or absent, or on an error; 2
 *         on a command-line mistake.
 */

int stage_corpora_main(int argc, char **argv)
{
	Args *ap = Args::create(NULL);
	Strv *wanted = Strv::create(), *missing = Strv::create(), *bake;
	Vec *order = Vec::create();
	sp_val *args, *host, *image;
	const char *out, *inherit;
	int64_t total = 0;
	size_t i;

	ap->add("--bake", SP_TEMP(struct sp_args_opt, { .dflt = spv_str(""),
		    .help = "comma-separated corpus names" }));
	ap->add("--restrict-registry", SP_TEMP(struct sp_args_opt, {
		    .action = SP_ARGS_STORE_TRUE,
		    .help = "drop from the image registry every corpus that was neither baked "
			    "nor carried by the repository itself" }));
	ap->add("--inherit-registry", SP_TEMP(struct sp_args_opt, {
		    .type = &sp_args_type_path, .help = "registry carried by the base image" }));
	ap->add("--knowledge", SP_TEMP(struct sp_args_opt, { .action = SP_ARGS_APPEND,
		    .dflt = spv_list(),
		    .help = "a knowledge layer whose rag/projects.json declares corpora, "
			    "lowest first; repeatable" }));
	ap->add("out", NULL);
	args = ap->parse_argv(argc, argv);
	if (!args)
		return Args::exit_code();

	out = sp_path_pure(Args::get_str(args, "out"));
	inherit = Args::get_str(args, "inherit_registry");

	if (sp_fs_exists(out) && sp_fs_rmtree(out, false))
		goto fail;

	if (sp_fs_mkdir(out, 0777, true, false))
		goto fail;

	bake = sp_split(Args::get_str(args, "bake"), ",");

	for (i = 0; i < bake->len; i++) {
		if (!sp_empty(sp_strip(bake->items[i])))
			wanted->push(bake->items[i]);
	}

	if (!wanted->len && !inherit) {
		printf("   corpora  (none baked \xe2\x80\x94 the container expects them mounted)\n");

		return 0;
	}

	if (stage_corpora_registries(Args::get_strv(args, "knowledge"), &host, &image))
		goto fail;

	/*
	 * Shallow paths first: a corpus nested in another is copied after its
	 * container, so its own rule decides what of it travels.
	 */

	for (i = 0; i < wanted->len; i++) {
		struct wanted *item = SP_NEW(struct wanted);
		sp_val *placed = spv_get(image, wanted->items[i]);
		const char *path = spv_truthy(placed) ? spv_get_str(placed, "path") : NULL;

		item->name = wanted->items[i];
		item->depth = sp_path_parts(path ? path : "")->len;
		order->push(item);
	}

	order->sort(by_depth, NULL);

	for (i = 0; i < order->len; i++) {
		const char *name = ((struct wanted *)order->items[i])->name, *how;
		sp_val *spec = spv_get(host, name), *placed = spv_get(image, name);
		const char *where;
		int64_t written;
		char *src;

		if (!spv_truthy(spec) || !spv_truthy(placed)) {
			missing->push(name);
			continue;
		}

		if (!spv_has(spec, "path")) {
			sp_raise(&KeyError, "'path'");
			goto fail;
		}

		src = sp_path_pure(sp_path_expanduser(spv_get_str(spec, "path")));

		if (!sp_fs_is_dir(src)) {
			missing->push(name);
			continue;
		}

		where = spv_get_str(placed, "path");
		if (stage_corpora_copy(src, sp_path_div(out, where, NULL), spec, &written, &how))
			goto fail;

		total += written;
		printf("   corpora  %s -> /corpora/%s  (%s, %s)\n", sp_ljust(name, 16, ' '), where,
		       stage_corpora_human(written), how);
	}

	fflush(stdout);

	for (i = 0; i < missing->len; i++)
		fprintf(stderr, "   corpora  %s NOT baked \xe2\x80\x94 unknown or absent on this host\n",
			sp_ljust(missing->items[i], 16, ' '));

	printf("   corpora  %s baked into the image\n", stage_corpora_human(total));

	/*
	 * A registry describing the BUILD HOST's corpora, in an image that
	 * carries three of them, greets the recipient with twenty-two "missing"
	 * lines before the first question. What a handed-over image registers
	 * should be what it has.
	 */

	if (Args::get_bool(args, "restrict_registry") &&
	    restrict_registry(image, wanted, inherit))
		goto fail;

	return missing->len ? 1 : 0;

fail:
	fflush(stdout);
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
