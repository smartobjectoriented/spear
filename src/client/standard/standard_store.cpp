/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Private filesystem store for authoritative standard corpora and the
 * indexes derived from them.
 *
 * A full check of a corpus or an index records the stamp of the files it
 * read (size, mtime, ctime and inode of each). Until one of them changes on
 * disk the check is not repeated, the way git trusts its index: any write,
 * in place or by atomic rename, moves ctime or the inode, so a changed file
 * is always checked again. A forced verification checks regardless.
 */

#include <fcntl.h>
#include <math.h>
#include <time.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>

#include <client/standard/standard_progress.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>
#include <client/standard/vector_matrix.h>

SP_EXC_DEFINE(StandardStoreError, RuntimeError);
SP_EXC_DEFINE(StandardCollisionError, StandardStoreError);

static const char *const COMPONENT = "^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$";
static const char *const SOURCE_ID = "^std-[0-9a-f]{32}$";
static const char *const CANDIDATE_ID = "^cand-[0-9a-f]{16}$";
static const char *const GENERATION_ID = "^gen-[0-9a-f]{16}$";

/*
 * How long a tree stamp is reused within one process: a search reads the
 * corpus stamp several times in a row, and restating every unit file for
 * each read would cost seconds per query on a large document.
 */

static const double TREE_STAMP_TTL = 2.0;

/** What the store read once, and the stamp of the files it read it from. */

struct memo_entry {
	sp_val *stamp;
	void *first;	/**< manifest, or the units vector for the "units" key */
	void *second;	/**< the index, for an index key; NULL otherwise */
};

/** The last stamp computed for a directory. */

struct tree_stamp {
	double at;	/**< monotonic time it was computed */
	sp_val *own;	/**< stamp of the directory itself */
	char *digest;
};

/**
 * @brief The retrieval modes a document can be searched in.
 *
 * @return "lexical", "vector", "hybrid", in that order.
 */

const struct sp_strv *standard_store_retrieval_modes(void)
{
	static struct sp_strv *modes;

	if (!modes)
		modes = sp_strv_of("lexical", "vector", "hybrid", NULL);

	return modes;
}

/**
 * @brief Names a candidate corpus by what it contains.
 *
 * Re-extracting the same corpus gives the same name, so storing it again is
 * idempotent.
 *
 * @param corpus_manifest_sha256  Fingerprint of the candidate's units.
 * @return "cand-" followed by the first 16 characters of the fingerprint.
 */

char *standard_store_candidate_id_for(const char *corpus_manifest_sha256)
{
	return sp_cat("cand-", sp_cpslice(corpus_manifest_sha256, 0, 16), NULL);
}

/**
 * @brief Names the archived generation of a corpus that was replaced.
 *
 * @param corpus_manifest_sha256  Fingerprint of the archived corpus.
 * @return "gen-" followed by the first 16 characters of the fingerprint.
 */

char *standard_store_generation_id_for(const char *corpus_manifest_sha256)
{
	return sp_cat("gen-", sp_cpslice(corpus_manifest_sha256, 0, 16), NULL);
}

/**
 * @brief Orders serialized units by their source id.
 *
 * @param a    First unit dict.
 * @param b    Second unit dict.
 * @param ctx  Unused.
 * @return Negative, zero or positive as strcmp.
 */

static int by_source_id_val(const void *a, const void *b, void *ctx)
{
	return strcmp(spv_str_or(spv_get(static_cast<const sp_val*>(a), "source_id"), ""),
		      spv_str_or(spv_get(static_cast<const sp_val*>(b), "source_id"), ""));
}

/**
 * @brief Fingerprint of a canonical corpus.
 *
 * The units are ordered by source id first, so the result depends on what
 * they are and not on the order they were extracted in.
 *
 * @param units  Elements: struct standard_document_unit *.
 * @return The lowercase SHA-256 of the canonical JSON of the ordered units.
 */

char *standard_store_corpus_fingerprint(const struct sp_vec *units)
{
	sp_val *ordered = spv_list();
	size_t i;

	for (i = 0; i < units->len; i++)
		spv_append(ordered, standard_document_unit_to_val(static_cast<const struct standard_document_unit*>(units->items[i])));

	spv_sort(ordered, by_source_id_val, NULL);

	return standard_schema_sha256_json(spv_dict_of("corpus_schema_version", spv_int(1),
						       "units", ordered, NULL));
}

/**
 * @brief Orders units by their source id.
 *
 * @param a    First unit.
 * @param b    Second unit.
 * @param ctx  Unused.
 * @return Negative, zero or positive as strcmp.
 */

static int by_source_id(const void *a, const void *b, void *ctx)
{
	const struct standard_document_unit *left = static_cast<const struct standard_document_unit*>(a), *right = static_cast<const struct standard_document_unit*>(b);

	return strcmp(left->source_id, right->source_id);
}

/**
 * @brief A copy of the units, ordered by source id.
 *
 * @param units  Elements: struct standard_document_unit *.
 * @return The ordered copy.
 */

static struct sp_vec *sorted_units(const struct sp_vec *units)
{
	struct sp_vec *copy = sp_vec_copy(units);

	sp_vec_sort(copy, by_source_id, NULL);

	return copy;
}

/**
 * @brief The type name of a value, as error messages give it.
 *
 * @param value  The value.
 * @return "list", "dict", "str", "int", "float", "bool" or "NoneType".
 */

static const char *type_name(const sp_val *value)
{
	switch (spv_kind(value)) {
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	case SPV_STR:
		return "str";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_BOOL:
		return "bool";
	default:
		return "NoneType";
	}
}

/**
 * @brief Whether a stored value is the given text; NULL text matches only null.
 *
 * @param value  The stored value.
 * @param text   The expected text, or NULL.
 * @return true when they are equal.
 */

static bool val_is(const sp_val *value, const char *text)
{
	if (!text)
		return spv_is_none(value);

	return spv_is_str(value) && sp_streq(spv_as_str(value), text);
}

/**
 * @brief The current monotonic time, in seconds.
 *
 * @return The time.
 */

static double monotonic(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief The memo key of one artefact of one revision.
 *
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param kind         Artefact: "corpus", "units" or an index kind.
 * @return The key.
 */

static char *memo_key(const char *standard_id, const char *revision, const char *kind)
{
	return sp_fmt("%s\x1f%s\x1f%s", standard_id, revision, kind);
}

/**
 * @brief The memo entry of an artefact, if it was read under this stamp.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param kind         Artefact.
 * @param stamp        Current stamp of the files the artefact is read from.
 * @return The entry, or NULL when absent or read under another stamp.
 */

static struct memo_entry *memo_get(struct standard_store *self, const char *standard_id,
				   const char *revision, const char *kind, const sp_val *stamp)
{
	struct memo_entry *entry;

	pthread_mutex_lock(&self->lock);
	entry = static_cast<struct memo_entry*>(sp_map_get(self->memo, memo_key(standard_id, revision, kind)));
	pthread_mutex_unlock(&self->lock);

	if (entry && spv_eq(entry->stamp, stamp))
		return entry;

	return NULL;
}

/**
 * @brief Remembers what was read under a stamp.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param kind         Artefact.
 * @param stamp        Stamp it was read under.
 * @param first        The manifest or the units.
 * @param second       The index, or NULL.
 */

static void memo_set(struct standard_store *self, const char *standard_id, const char *revision,
		     const char *kind, sp_val *stamp, void *first, void *second)
{
	struct memo_entry *entry = SP_NEW(struct memo_entry);

	entry->stamp = stamp;
	entry->first = first;
	entry->second = second;

	pthread_mutex_lock(&self->lock);
	sp_map_set(self->memo, memo_key(standard_id, revision, kind), entry);
	pthread_mutex_unlock(&self->lock);
}

/**
 * @brief Forgets every tree stamp, so the next read restats the directories.
 *
 * @param self  The store.
 */

static void clear_tree_stamps(struct standard_store *self)
{
	pthread_mutex_lock(&self->lock);
	sp_map_clear(self->tree_stamps);
	pthread_mutex_unlock(&self->lock);
}

/**
 * @brief Opens the store rooted at a directory, creating it when absent.
 *
 * The directory is made private to its owner when this process owns it; a
 * store owned by another user is used as it is.
 *
 * @param root  Directory of the store; a leading "~" is expanded.
 * @return The store; NULL with a pending error on failure.
 * @exception StandardStoreError when root is a symlink.
 * @exception OSError when the directory cannot be created or read.
 */

struct standard_store *standard_store_new(const char *root)
{
	struct standard_store *self = SP_NEW(struct standard_store);
	char *candidate = sp_path_expanduser(root);
	struct sp_stat st;

	if (sp_fs_mkdir(candidate, 0700, true, true) < 0)
		return NULL;

	if (sp_fs_is_link(candidate))
		return static_cast<struct standard_store*>(sp_raise(&StandardStoreError, "standard root cannot be a symlink"));

	self->root = sp_path_resolve(candidate, false);
	if (!self->root)
		return NULL;

	/*
	 * Tightened only when it is ours: a container image ships its store
	 * owned by root and runs as the host user, and chmod on a directory one
	 * does not own fails.
	 */

	if (sp_fs_stat(self->root, &st) < 0)
		return NULL;

	if ((int64_t)st.uid == sp_os_getuid() && sp_fs_chmod(self->root, 0700) < 0)
		return NULL;

	self->memo = sp_map_new();
	self->tree_stamps = sp_map_new();
	pthread_mutex_init(&self->lock, NULL);

	return self;
}

/**
 * @brief The stamp of one file, not following a symlink.
 *
 * NULL is a valid result: test sp_err() after the call.
 *
 * @param path  The file.
 * @return [size, mtime_ns, ctime_ns, inode], or NULL when the file is absent.
 * @exception OSError when the file cannot be examined for another reason.
 */

static sp_val *file_stamp(const char *path)
{
	struct sp_stat st;

	if (sp_fs_lstat(path, &st) < 0) {
		if (sp_err_is(&FileNotFoundError))
			sp_err_clear();

		return NULL;
	}

	return spv_list_of(4, spv_int(st.size), spv_int(st.mtime_ns), spv_int(st.ctime_ns),
			   spv_int((int64_t)st.ino));
}

/**
 * @brief Orders strings by code point.
 *
 * @param a    First string.
 * @param b    Second string.
 * @param ctx  Unused.
 * @return Negative, zero or positive as strcmp.
 */

static int by_text(const void *a, const void *b, void *ctx)
{
	return strcmp(static_cast<const char*>(a), static_cast<const char*>(b));
}

/**
 * @brief One digest over the stamp of every entry of a directory.
 *
 * The directory's own stat moves whenever an entry is added, removed or
 * renamed over, which is how the store writes, and when the directory itself
 * is moved away. Only an in-place edit of an entry leaves it alone, and that
 * is what the short reuse window accepts.
 *
 * @param self       The store.
 * @param directory  The directory.
 * @return The hex digest; NULL with a pending error on failure.
 * @exception OSError when the directory cannot be listed.
 */

static char *tree_stamp(struct standard_store *self, const char *directory)
{
	double now = monotonic();
	struct sp_vec *entries = sp_vec_new(), *found;
	struct sp_buf *joined = sp_buf_new();
	struct tree_stamp *cached, *fresh;
	sp_val *own;
	size_t i;

	own = file_stamp(directory);
	SP_PROPAGATE(NULL);

	pthread_mutex_lock(&self->lock);
	cached = static_cast<struct tree_stamp*>(sp_map_get(self->tree_stamps, directory));
	pthread_mutex_unlock(&self->lock);

	if (cached && now - cached->at < TREE_STAMP_TTL && spv_eq(cached->own, own))
		return cached->digest;

	found = sp_fs_scandir(directory);

	for (i = 0; found && i < found->len; i++) {
		const struct sp_dirent *entry = static_cast<const struct sp_dirent*>(found->items[i]);
		struct sp_stat st;

		if (sp_dirent_stat(entry, false, &st) < 0) {
			found = NULL;
			break;
		}

		sp_vec_push(entries, sp_fmt("%s %lld %lld %lld %llu", entry->name,
					    (long long)st.size, (long long)st.mtime_ns,
					    (long long)st.ctime_ns, (unsigned long long)st.ino));
	}

	if (!found) {
		if (!sp_err_is(&FileNotFoundError))
			return NULL;

		sp_err_clear();
		entries = sp_vec_new();
		sp_vec_push(entries, (void *)("<absent>"));
	}

	sp_vec_sort(entries, by_text, NULL);

	for (i = 0; i < entries->len; i++) {
		if (i)
			sp_buf_addc(joined, '\n');

		sp_buf_add(joined, static_cast<const char*>(entries->items[i]));
	}

	fresh = SP_NEW(struct tree_stamp);
	fresh->at = now;
	fresh->own = own;
	fresh->digest = sp_sha256_hex_bytes(joined->data, joined->len);

	pthread_mutex_lock(&self->lock);
	sp_map_set(self->tree_stamps, directory, fresh);
	pthread_mutex_unlock(&self->lock);

	return fresh->digest;
}

/**
 * @brief The stamp of everything a corpus check reads.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return [manifest stamp, corpus tree digest, retained PDF stamp]; NULL with
 *         a pending error on failure.
 * @exception StandardStoreError when the revision's path is invalid.
 */

static sp_val *corpus_stamp(struct standard_store *self, const char *standard_id,
			    const char *revision)
{
	char *directory = standard_store_revision_dir(self, standard_id, revision, false);
	sp_val *manifest, *pdf;
	char *tree;

	if (!directory)
		return NULL;

	manifest = file_stamp(sp_path_join(directory, "manifest.json", NULL));
	SP_PROPAGATE(NULL);

	tree = tree_stamp(self, sp_path_join(directory, "corpus", NULL));
	if (!tree)
		return NULL;

	pdf = file_stamp(sp_path_join(directory, "source", "original.pdf", NULL));
	SP_PROPAGATE(NULL);

	return spv_list_of(3, manifest, spv_str(tree), pdf);
}

/**
 * @brief The stamp of everything a check of one index reads.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param kind         "lexical", "vector" or "crossrefs".
 * @return [corpus stamp, manifest stamp, index stamp] and, for the vector
 *         index, the matrix stamp; NULL with a pending error on failure.
 * @exception StandardStoreError when the revision's path is invalid.
 */

static sp_val *index_stamp(struct standard_store *self, const char *standard_id,
			   const char *revision, const char *kind)
{
	char *base = standard_store_revision_dir(self, standard_id, revision, false);
	char *directory;
	sp_val *stamp, *item;

	if (!base)
		return NULL;

	directory = sp_path_join(base, "indexes", kind, NULL);

	item = corpus_stamp(self, standard_id, revision);
	if (!item)
		return NULL;

	stamp = spv_list_of(1, item);

	item = file_stamp(sp_path_join(directory, "manifest.json", NULL));
	SP_PROPAGATE(NULL);
	spv_append(stamp, item);

	item = file_stamp(sp_path_join(directory, "index.json", NULL));
	SP_PROPAGATE(NULL);
	spv_append(stamp, item);

	if (sp_streq(kind, "vector")) {
		item = file_stamp(sp_path_join(directory, STANDARD_STORE_VECTORS_FILE, NULL));
		SP_PROPAGATE(NULL);
		spv_append(stamp, item);
	}

	return stamp;
}

/**
 * @brief The stamp of a corpus or of an index, by key.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param key          "corpus" or an index kind.
 * @return The stamp; NULL with a pending error on failure.
 */

static sp_val *stamp_for(struct standard_store *self, const char *standard_id,
			 const char *revision, const char *key)
{
	if (sp_streq(key, "corpus"))
		return corpus_stamp(self, standard_id, revision);

	return index_stamp(self, standard_id, revision, key);
}

/**
 * @brief Whether a full check was recorded for exactly this stamp.
 *
 * An unreadable or malformed record counts as no record.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param key          "corpus" or an index kind.
 * @param stamp        Current stamp.
 * @return 1 when recorded, 0 when not, -1 with a pending error.
 * @exception StandardStoreError when the revision's path is invalid.
 */

static int verified(struct standard_store *self, const char *standard_id, const char *revision,
		    const char *key, const sp_val *stamp)
{
	char *directory = standard_store_revision_dir(self, standard_id, revision, false);
	char *text;
	sp_val *record = NULL;

	if (!directory)
		return -1;

	text = sp_fs_read_text(sp_path_join(directory, STANDARD_STORE_VERIFICATION_FILE, NULL));
	if (text)
		record = sp_json_loads(text);

	if (sp_err()) {
		if (sp_err_is(&OSError) || sp_err_is(&ValueError)) {
			sp_err_clear();
			return 0;
		}

		return -1;
	}

	if (!spv_is_dict(record))
		return 0;

	return spv_eq(spv_get(record, key), stamp) ? 1 : 0;
}

/**
 * @brief Remembers a full check, but only if nothing moved while it ran.
 *
 * A store that cannot be written simply checks again next time.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param key          "corpus" or an index kind.
 * @param stamp        Stamp taken before the check.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the revision's path is invalid or the
 *            record is a symlink.
 */

static int record_verified(struct standard_store *self, const char *standard_id,
			   const char *revision, const char *key, sp_val *stamp)
{
	char *directory, *path, *text;
	sp_val *now, *record = NULL;
	struct sp_bytes content;

	clear_tree_stamps(self);

	now = stamp_for(self, standard_id, revision, key);
	if (!now)
		return -1;

	if (!spv_eq(now, stamp))
		return 0;

	directory = standard_store_revision_dir(self, standard_id, revision, false);
	if (!directory)
		return -1;

	path = sp_path_join(directory, STANDARD_STORE_VERIFICATION_FILE, NULL);

	text = sp_fs_read_text(path);
	if (text)
		record = sp_json_loads(text);

	if (sp_err()) {
		if (!sp_err_is(&OSError) && !sp_err_is(&ValueError))
			return -1;

		sp_err_clear();
		record = NULL;
	}

	if (!spv_is_dict(record))
		record = spv_dict();

	spv_set(record, key, stamp);

	content = standard_schema_canonical_json(record);
	SP_PROPAGATE(-1);

	if (standard_store_atomic_write(path, content.data, content.len) < 0) {
		if (!sp_err_is(&OSError))
			return -1;

		sp_err_clear();
	}

	return 0;
}

/**
 * @brief Records as checked what the store has just written itself.
 *
 * Its fingerprint was computed from the very content written, which is as
 * checked as it gets.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param key          "corpus" or an index kind.
 * @return 0, or -1 with a pending error.
 */

static int record_written(struct standard_store *self, const char *standard_id,
			  const char *revision, const char *key)
{
	sp_val *stamp;

	clear_tree_stamps(self);

	stamp = stamp_for(self, standard_id, revision, key);
	if (!stamp)
		return -1;

	return record_verified(self, standard_id, revision, key, stamp);
}

/**
 * @brief Forgets everything this process read of one revision.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 */

static __attribute__((unused)) void forget(struct standard_store *self,
					   const char *standard_id, const char *revision)
{
	char *prefix = sp_fmt("%s\x1f%s\x1f", standard_id, revision);
	struct sp_strv *keys;
	size_t i;

	clear_tree_stamps(self);

	pthread_mutex_lock(&self->lock);
	keys = sp_map_keys(self->memo);

	for (i = 0; i < keys->len; i++) {
		if (sp_startswith(keys->items[i], prefix))
			sp_map_del(self->memo, keys->items[i]);
	}

	pthread_mutex_unlock(&self->lock);
}

/**
 * @brief Accepts a value only as a single safe path component.
 *
 * @param value  The value.
 * @param name   What it is, for the message.
 * @return value; NULL with a pending error when it is not safe.
 * @exception StandardStoreError "invalid <name>".
 */

static const char *component(const char *value, const char *name)
{
	if (!value || !sp_re_fullmatch_p(COMPONENT, 0, value))
		return static_cast<const char*>(sp_raise(&StandardStoreError, "invalid %s", name));

	if (sp_streq(value, ".") || sp_streq(value, ".."))
		return static_cast<const char*>(sp_raise(&StandardStoreError, "invalid %s", name));

	return value;
}

/**
 * @brief Directory of one revision of one standard.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier, a single safe path component.
 * @param revision     Revision label, a single safe path component.
 * @param create       Create the directory, private to its owner, when absent.
 * @return The path; NULL with a pending error on failure.
 * @exception StandardStoreError when an identifier is not a safe component,
 *            or the path crosses a symlink or leaves the store.
 * @exception OSError when the directory cannot be created.
 */

char *standard_store_revision_dir(struct standard_store *self, const char *standard_id,
				  const char *revision, bool create)
{
	const char *sid, *rev;
	char *standard_dir, *path, *resolved_parent, *resolved_standard, *resolved_root;

	sid = component(standard_id, "standard_id");
	if (!sid)
		return NULL;

	rev = component(revision, "revision");
	if (!rev)
		return NULL;

	standard_dir = sp_path_join(self->root, sid, NULL);
	path = sp_path_join(standard_dir, rev, NULL);

	if ((sp_fs_exists(standard_dir) && sp_fs_is_link(standard_dir)) ||
	    (sp_fs_exists(path) && sp_fs_is_link(path)))
		return static_cast<char*>(sp_raise(&StandardStoreError, "standard path uses a symlink"));

	if (create) {
		if (sp_fs_mkdir(standard_dir, 0700, false, true) < 0 ||
		    sp_fs_mkdir(path, 0700, false, true) < 0 ||
		    sp_fs_chmod(standard_dir, 0700) < 0 || sp_fs_chmod(path, 0700) < 0)
			return NULL;
	}

	resolved_parent = sp_path_resolve(sp_path_parent(path), false);
	if (!resolved_parent)
		return NULL;

	resolved_standard = sp_path_resolve(standard_dir, false);
	if (!resolved_standard)
		return NULL;

	resolved_root = sp_path_resolve(sp_path_parent(standard_dir), false);
	if (!resolved_root)
		return NULL;

	if (!sp_streq(resolved_parent, resolved_standard) || !sp_streq(resolved_root, self->root))
		return static_cast<char*>(sp_raise(&StandardStoreError, "standard path escapes store"));

	return path;
}

/**
 * @brief Writes a value, in canonical JSON, to a file of the store.
 *
 * @param path   File to write.
 * @param value  Value to write.
 * @return 0, or -1 with a pending error.
 */

static int write_json(const char *path, const sp_val *value)
{
	struct sp_bytes content = standard_schema_canonical_json(value);

	SP_PROPAGATE(-1);

	return standard_store_atomic_write(path, content.data, content.len);
}

/**
 * @brief Stores a freshly ingested corpus as the active one of its revision.
 *
 * The manifest is written last: it is what makes the directory a corpus. A
 * revision that already holds the same PDF and the same corpus is verified
 * and left alone; one that holds anything else is never overwritten.
 *
 * @param self          The store.
 * @param manifest      Manifest of the ingestion.
 * @param units         Elements: struct standard_document_unit *.
 * @param source_pdf    The source PDF to retain beside the corpus; NULL to keep none.
 * @param progress      Called as the units are written; may be NULL.
 * @param progress_ctx  Passed to progress.
 * @return The manifest now stored (the existing one when the revision was
 *         already there); NULL with a pending error on failure.
 * @exception StandardStoreError when the manifest does not describe the
 *            units, or a unit belongs to another standard or revision.
 * @exception StandardCollisionError when the revision exists with another
 *            PDF or another corpus.
 * @exception OSError when a file cannot be written.
 */

struct standard_ingestion_manifest *standard_store_save_ingestion(
	struct standard_store *self, struct standard_ingestion_manifest *manifest,
	const struct sp_vec *units_in, const struct sp_bytes *source_pdf,
	standard_progress_fn progress, void *progress_ctx)
{
	struct sp_vec *units = sorted_units(units_in);
	char *fingerprint, *directory, *existing_path, *corpus, *source;
	const char *paths[3];
	sp_val *source_metadata;
	size_t i;

	fingerprint = standard_store_corpus_fingerprint(units);
	if (!fingerprint)
		return NULL;

	if (!sp_streq(fingerprint, manifest->corpus_manifest_sha256))
		return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardStoreError,
				"manifest corpus hash does not match canonical units"));

	directory = standard_store_revision_dir(self, manifest->standard_id, manifest->revision,
						true);
	if (!directory)
		return NULL;

	existing_path = sp_path_join(directory, "manifest.json", NULL);

	if (sp_fs_exists(existing_path)) {
		struct standard_ingestion_manifest *existing =
			standard_store_load_manifest(self, manifest->standard_id,
						     manifest->revision);

		if (!existing)
			return NULL;

		if (!sp_streq(existing->source_pdf_sha256, manifest->source_pdf_sha256))
			return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardCollisionError,
					"revision label already exists with different source PDF"));

		if (!sp_streq(existing->corpus_manifest_sha256, manifest->corpus_manifest_sha256))
			return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardCollisionError,
					"existing canonical corpus differs; refusing silent "
					"overwrite"));

		if (!standard_store_verify_corpus(self, manifest->standard_id, manifest->revision,
						  false))
			return NULL;

		return existing;
	}

	corpus = sp_path_join(directory, "corpus", NULL);
	source = sp_path_join(directory, "source", NULL);
	paths[0] = corpus;
	paths[1] = sp_path_join(directory, "indexes", "lexical", NULL);
	paths[2] = source;

	for (i = 0; i < SP_ARRAY_LEN(paths); i++) {
		if (sp_fs_mkdir(paths[i], 0700, true, true) < 0 || sp_fs_chmod(paths[i], 0700) < 0)
			return NULL;
	}

	for (i = 0; i < units->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[i]);

		if (!sp_streq(unit->standard_id, manifest->standard_id) ||
		    !sp_streq(unit->revision, manifest->revision))
			return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardStoreError,
					"unit belongs to a different standard binding"));

		standard_progress_report(progress, progress_ctx, "writing corpus",
					 spv_int((int64_t)i + 1), spv_int((int64_t)units->len));

		if (write_json(sp_path_join(corpus, sp_cat(unit->source_id, ".json", NULL), NULL),
			       standard_document_unit_to_val(unit)) < 0)
			return NULL;
	}

	source_metadata = spv_dict_of(
		"schema_version", spv_int(1),
		"logical_source_filename", manifest->logical_source_filename ?
			spv_str(manifest->logical_source_filename) : NULL,
		"source_pdf_sha256", spv_str(manifest->source_pdf_sha256),
		"page_count", spv_int(manifest->page_count),
		"raw_pdf_retained", spv_bool(source_pdf != NULL),
		NULL);

	if (write_json(sp_path_join(source, "metadata.json", NULL), source_metadata) < 0)
		return NULL;

	if (source_pdf && standard_store_atomic_write(sp_path_join(source, "original.pdf", NULL),
						      source_pdf->data, source_pdf->len) < 0)
		return NULL;

	/* The manifest is the commit marker and is always written last. */

	if (write_json(existing_path, standard_ingestion_manifest_to_val(manifest)) < 0)
		return NULL;

	if (record_written(self, manifest->standard_id, manifest->revision, "corpus") < 0)
		return NULL;

	return manifest;
}

/**
 * @brief Changes a stored corpus's classification.
 *
 * Only the classification moves. It is part of no fingerprint and of no
 * binding, so nothing else has to be rebuilt.
 *
 * @param self           The store.
 * @param standard_id    Standard identifier.
 * @param revision       Revision label.
 * @param source_origin  The new classification.
 * @return The previous classification; NULL with a pending error on failure.
 * @exception StandardStoreError when the revision's path or manifest is invalid.
 * @exception FileNotFoundError when the revision has no manifest.
 */

const char *standard_store_reclassify_origin(struct standard_store *self,
					      const char *standard_id, const char *revision,
					      const char *source_origin)
{
	struct standard_ingestion_manifest *existing;
	char *directory, *path;
	sp_val *raw;

	existing = standard_store_load_manifest(self, standard_id, revision);
	if (!existing)
		return NULL;

	if (sp_streq(existing->source_origin, source_origin))
		return source_origin;

	directory = standard_store_revision_dir(self, standard_id, revision, false);
	if (!directory)
		return NULL;

	path = sp_path_join(directory, "manifest.json", NULL);

	raw = standard_store_read_json(path);
	if (!raw)
		return NULL;

	raw = spv_copy(raw);
	spv_set_str(raw, "source_origin", source_origin);

	if (write_json(path, raw) < 0)
		return NULL;

	return existing->source_origin;
}

/**
 * @brief Reads the manifest of the active corpus.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardStoreError when the path is invalid or the file is not a JSON object.
 * @exception FileNotFoundError when the revision has no manifest.
 * @exception StandardSchemaError when the manifest is malformed.
 */

struct standard_ingestion_manifest *standard_store_load_manifest(struct standard_store *self,
								 const char *standard_id,
								 const char *revision)
{
	char *directory = standard_store_revision_dir(self, standard_id, revision, false);
	sp_val *raw;

	if (!directory)
		return NULL;

	raw = standard_store_read_json(sp_path_join(directory, "manifest.json", NULL));
	if (!raw)
		return NULL;

	return standard_ingestion_manifest_from_val(raw);
}

/**
 * @brief Reads every unit file of a corpus directory, in path order.
 *
 * @param directory  The corpus directory.
 * @param malformed  Message of the refusal of an entry that is not a unit file.
 * @return Elements: struct standard_document_unit *; NULL with a pending error.
 * @exception StandardStoreError when an entry is a symlink, not a file, or
 *            not named after a source id.
 */

static struct sp_vec *read_corpus_dir(const char *directory, const char *malformed)
{
	struct sp_vec *units = sp_vec_new();
	struct sp_strv *paths = sp_fs_iterdir(directory);
	size_t i;

	if (!paths)
		return NULL;

	sp_path_sort(paths);

	for (i = 0; i < paths->len; i++) {
		const char *path = paths->items[i];
		struct standard_document_unit *unit;
		sp_val *raw;

		if (sp_fs_is_link(path) || !sp_fs_is_file(path) ||
		    !sp_re_fullmatch_p(SOURCE_ID, 0, sp_path_stem(path)))
			return static_cast<struct sp_vec*>(sp_raise(&StandardStoreError, "%s", malformed));

		raw = standard_store_read_json(path);
		if (!raw)
			return NULL;

		unit = standard_document_unit_from_val(raw);
		if (!unit)
			return NULL;

		sp_vec_push(units, unit);
	}

	return units;
}

/**
 * @brief Reads the canonical units from disk, without the memo.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return Elements: struct standard_document_unit *; NULL with a pending error.
 * @exception StandardStoreError when the corpus is unavailable or holds a malformed entry.
 */

static struct sp_vec *read_units(struct standard_store *self, const char *standard_id,
				 const char *revision)
{
	char *base = standard_store_revision_dir(self, standard_id, revision, false);
	char *directory;

	if (!base)
		return NULL;

	directory = sp_path_join(base, "corpus", NULL);

	if (!sp_fs_is_dir(directory) || sp_fs_is_link(directory))
		return static_cast<struct sp_vec*>(sp_raise(&StandardStoreError, "canonical corpus is unavailable"));

	return read_corpus_dir(directory, "malformed canonical corpus entry");
}

/**
 * @brief The canonical units, ordered by source id.
 *
 * Read once per process while the corpus is unchanged on disk; the vector
 * returned is shared and must not be modified.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return Elements: struct standard_document_unit *; NULL with a pending error on failure.
 * @exception StandardStoreError when the corpus is unavailable or holds a malformed entry.
 */

struct sp_vec *standard_store_load_units(struct standard_store *self, const char *standard_id,
					 const char *revision)
{
	struct memo_entry *memo;
	struct sp_vec *units;
	sp_val *stamp;

	stamp = corpus_stamp(self, standard_id, revision);
	if (!stamp)
		return NULL;

	memo = memo_get(self, standard_id, revision, "units", stamp);
	if (memo)
		return static_cast<struct sp_vec*>(memo->first);

	units = read_units(self, standard_id, revision);
	if (!units)
		return NULL;

	memo_set(self, standard_id, revision, "units", stamp, units, NULL);

	return units;
}

/**
 * @brief Reads one canonical unit by its source id.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param source_id    Identifier of the unit, "std-" and 32 hex digits.
 * @return The unit; NULL with a pending error on failure.
 * @exception StandardStoreError when the id is malformed, the path is a
 *            symlink, or the unit read does not carry that identity.
 * @exception KeyError when the corpus holds no such unit.
 */

struct standard_document_unit *standard_store_resolve_source(struct standard_store *self,
							       const char *standard_id,
							       const char *revision,
							       const char *source_id)
{
	struct standard_document_unit *unit;
	char *base, *path;
	sp_val *raw;

	if (!source_id || !sp_re_fullmatch_p(SOURCE_ID, 0, source_id))
		return static_cast<struct standard_document_unit*>(sp_raise(&StandardStoreError, "invalid source_id"));

	base = standard_store_revision_dir(self, standard_id, revision, false);
	if (!base)
		return NULL;

	path = sp_path_join(base, "corpus", sp_cat(source_id, ".json", NULL), NULL);

	if (sp_fs_is_link(path))
		return static_cast<struct standard_document_unit*>(sp_raise(&StandardStoreError, "source path uses a symlink"));

	raw = standard_store_read_json(path);
	if (!raw) {
		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();
			return static_cast<struct standard_document_unit*>(sp_raise(&KeyError, "%s", sp_repr(source_id)));
		}

		return NULL;
	}

	unit = standard_document_unit_from_val(raw);
	if (!unit)
		return NULL;

	if (!sp_streq(unit->source_id, source_id) || !sp_streq(unit->standard_id, standard_id) ||
	    !sp_streq(unit->revision, revision))
		return static_cast<struct standard_document_unit*>(sp_raise(&StandardStoreError, "source identity mismatch"));

	return unit;
}

/**
 * @brief The SHA-256 of a file, read in blocks.
 *
 * @param path  The file.
 * @return The hex digest; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 */

static char *file_sha256(const char *path)
{
	struct sp_hash *digest = sp_hash_new(SP_HASH_SHA256);
	size_t size = (size_t)1 << 24;
	char *block = static_cast<char*>(sp_alloc_atomic(size));
	struct sp_err_state *pending;
	ssize_t got;
	int fd;

	fd = sp_fd_open(path, O_RDONLY, 0);
	if (fd < 0)
		return NULL;

	while ((got = sp_fd_read(fd, block, size)) > 0)
		sp_hash_update(digest, block, (size_t)got);

	pending = sp_err_fetch();
	sp_fd_close(fd);
	sp_err_restore(pending);

	if (got < 0)
		return NULL;

	return sp_hash_hexdigest(digest);
}

/**
 * @brief Checks the canonical corpus against its manifest.
 *
 * A full check rehashes every unit and the retained PDF. It is skipped while
 * the files it last read are unchanged on disk, unless force is set.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param force        Check in full whatever was recorded.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardStoreError when the corpus does not match its manifest.
 * @exception FileNotFoundError when the revision has no manifest.
 */

struct standard_ingestion_manifest *standard_store_verify_corpus(struct standard_store *self,
								 const char *standard_id,
								 const char *revision,
								 bool force)
{
	struct standard_ingestion_manifest *manifest;
	struct memo_entry *memo;
	struct sp_vec *units;
	char *fingerprint, *base, *retained;
	sp_val *stamp;
	size_t i;
	int rc;

	stamp = corpus_stamp(self, standard_id, revision);
	if (!stamp)
		return NULL;

	if (!force) {
		memo = memo_get(self, standard_id, revision, "corpus", stamp);
		if (memo)
			return static_cast<struct standard_ingestion_manifest*>(memo->first);

		rc = verified(self, standard_id, revision, "corpus", stamp);
		if (rc < 0)
			return NULL;

		if (rc) {
			manifest = standard_store_load_manifest(self, standard_id, revision);
			if (!manifest)
				return NULL;

			memo_set(self, standard_id, revision, "corpus", stamp, manifest, NULL);

			return manifest;
		}
	}

	manifest = standard_store_load_manifest(self, standard_id, revision);
	if (!manifest)
		return NULL;

	units = read_units(self, standard_id, revision);
	if (!units)
		return NULL;

	if ((int64_t)units->len != manifest->canonical_unit_count)
		return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardStoreError, "canonical unit count mismatch"));

	fingerprint = standard_store_corpus_fingerprint(units);
	if (!fingerprint)
		return NULL;

	if (!sp_streq(fingerprint, manifest->corpus_manifest_sha256))
		return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardStoreError, "canonical corpus integrity check failed"));

	for (i = 0; i < units->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[i]);

		if (!sp_streq(unit->source_pdf_sha256, manifest->source_pdf_sha256))
			return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardStoreError, "canonical unit PDF identity mismatch"));
	}

	base = standard_store_revision_dir(self, standard_id, revision, false);
	if (!base)
		return NULL;

	retained = sp_path_join(base, "source", "original.pdf", NULL);

	if (sp_fs_exists(retained)) {
		char *digest = file_sha256(retained);

		if (!digest)
			return NULL;

		if (!sp_streq(digest, manifest->source_pdf_sha256))
			return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardStoreError,
					"retained source PDF checksum mismatch"));
	}

	if (record_verified(self, standard_id, revision, "corpus", stamp) < 0)
		return NULL;

	memo_set(self, standard_id, revision, "corpus", stamp, manifest, NULL);
	memo_set(self, standard_id, revision, "units", stamp, units, NULL);

	return manifest;
}

/**
 * @brief Whether an index manifest was built on the given corpus.
 *
 * @param pdf_sha256     The index's source PDF fingerprint.
 * @param corpus_sha256  The index's source corpus fingerprint.
 * @param source         The active corpus manifest.
 * @return true when both match.
 */

static bool built_on(const char *pdf_sha256, const char *corpus_sha256,
		     const struct standard_ingestion_manifest *source)
{
	return sp_streq(pdf_sha256, source->source_pdf_sha256) &&
	       sp_streq(corpus_sha256, source->corpus_manifest_sha256);
}

/**
 * @brief Stores the lexical index of a revision.
 *
 * @param self      The store.
 * @param manifest  Manifest of the index.
 * @param index     The index, a dict.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the index was built on another corpus
 *            or its path is a symlink.
 */

int standard_store_save_index(struct standard_store *self,
			      const struct standard_index_manifest *manifest,
			      const sp_val *index)
{
	struct standard_ingestion_manifest *source;
	char *base, *directory;

	source = standard_store_verify_corpus(self, manifest->standard_id, manifest->revision,
					      false);
	if (!source)
		return -1;

	if (!built_on(manifest->source_pdf_sha256, manifest->source_corpus_sha256, source))
		return SP_RAISE_INT(&StandardStoreError, "index source identity mismatch");

	base = standard_store_revision_dir(self, manifest->standard_id, manifest->revision, false);
	if (!base)
		return -1;

	directory = sp_path_join(base, "indexes", "lexical", NULL);

	if (sp_fs_mkdir(directory, 0700, true, true) < 0)
		return -1;

	if (sp_fs_is_link(directory))
		return SP_RAISE_INT(&StandardStoreError, "index path uses a symlink");

	if (write_json(sp_path_join(directory, "index.json", NULL), spv_copy(index)) < 0 ||
	    write_json(sp_path_join(directory, "manifest.json", NULL),
		       standard_index_manifest_to_val(manifest)) < 0)
		return -1;

	return record_written(self, manifest->standard_id, manifest->revision, "lexical");
}

/**
 * @brief Loads the lexical index of a revision, checked against the corpus.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param force        Check in full whatever was recorded.
 * @param manifest     Receives the manifest; may be NULL.
 * @param index        Receives the index, a dict shared with later loads; may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the index is stale or fails a fingerprint.
 * @exception FileNotFoundError when the revision has no lexical index.
 */

int standard_store_load_index(struct standard_store *self, const char *standard_id,
			      const char *revision, bool force,
			      struct standard_index_manifest **manifest_out, sp_val **index_out)
{
	struct standard_ingestion_manifest *source;
	struct standard_index_manifest *manifest;
	struct memo_entry *memo;
	char *base, *directory, *expected, *tokenizer;
	sp_val *stamp, *raw, *index;
	int rc;

	base = standard_store_revision_dir(self, standard_id, revision, false);
	if (!base)
		return -1;

	directory = sp_path_join(base, "indexes", "lexical", NULL);

	if (sp_fs_is_link(directory))
		return SP_RAISE_INT(&StandardStoreError, "index path uses a symlink");

	stamp = index_stamp(self, standard_id, revision, "lexical");
	if (!stamp)
		return -1;

	memo = memo_get(self, standard_id, revision, "lexical", stamp);

	if (!force && memo) {
		manifest = static_cast<struct standard_index_manifest*>(memo->first);
		index = static_cast<sp_val*>(memo->second);
		goto done;
	}

	raw = standard_store_read_json(sp_path_join(directory, "manifest.json", NULL));
	if (!raw)
		return -1;

	manifest = standard_index_manifest_from_val(raw);
	if (!manifest)
		return -1;

	index = standard_store_read_json(sp_path_join(directory, "index.json", NULL));
	if (!index)
		return -1;

	source = standard_store_verify_corpus(self, standard_id, revision, force);
	if (!source)
		return -1;

	if (!built_on(manifest->source_pdf_sha256, manifest->source_corpus_sha256, source))
		return SP_RAISE_INT(&StandardStoreError,
				    "lexical index is stale for canonical corpus");

	if (!force) {
		rc = verified(self, standard_id, revision, "lexical", stamp);
		if (rc < 0)
			return -1;

		if (rc) {
			memo_set(self, standard_id, revision, "lexical", stamp, manifest, index);
			goto done;
		}
	}

	expected = standard_schema_sha256_json(spv_dict_of(
		"indexer_version", manifest->indexer_version ?
			spv_str(manifest->indexer_version) : NULL,
		"source_corpus_sha256", spv_str(manifest->source_corpus_sha256),
		"index", index,
		NULL));
	if (!expected)
		return -1;

	if (!sp_streq(expected, manifest->index_fingerprint))
		return SP_RAISE_INT(&StandardStoreError, "lexical index fingerprint mismatch");

	tokenizer = standard_schema_sha256_json(spv_get(index, "tokenizer_config"));
	if (!tokenizer)
		return -1;

	if (!sp_streq(tokenizer, manifest->tokenizer_config_fingerprint))
		return SP_RAISE_INT(&StandardStoreError, "lexical tokenizer fingerprint mismatch");

	if (record_verified(self, standard_id, revision, "lexical", stamp) < 0)
		return -1;

	memo_set(self, standard_id, revision, "lexical", stamp, manifest, index);
done:
	if (manifest_out)
		*manifest_out = manifest;

	if (index_out)
		*index_out = index;

	return 0;
}

/**
 * @brief Stores the vector index of a revision.
 *
 * The matrix is written first and the manifest last: the manifest is what
 * makes the directory an index.
 *
 * @param self         The store.
 * @param manifest     Manifest of the index.
 * @param index        The index, a dict whose "vectors" entry names the matrix file.
 * @param vectors      The matrix file's bytes, whose SHA-256 index["vectors"] names.
 * @param vectors_len  Length of vectors.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the index was built on another corpus,
 *            its path is a symlink, or the bytes do not match the index.
 */

int standard_store_save_vector_index(struct standard_store *self,
				     const struct standard_vector_index_manifest *manifest,
				     const sp_val *index, const uint8_t *vectors,
				     size_t vectors_len)
{
	struct standard_ingestion_manifest *source;
	char *base, *directory;
	sp_val *stored;

	source = standard_store_verify_corpus(self, manifest->standard_id, manifest->revision,
					      false);
	if (!source)
		return -1;

	if (!built_on(manifest->source_pdf_sha256, manifest->source_corpus_sha256, source))
		return SP_RAISE_INT(&StandardStoreError, "vector index source identity mismatch");

	base = standard_store_revision_dir(self, manifest->standard_id, manifest->revision, false);
	if (!base)
		return -1;

	directory = sp_path_join(base, "indexes", "vector", NULL);

	if (sp_fs_exists(directory) && sp_fs_is_link(directory))
		return SP_RAISE_INT(&StandardStoreError, "vector index path uses a symlink");

	stored = spv_get(index, "vectors");

	if (spv_truthy(stored) && !spv_is_dict(stored))
		return SP_RAISE_INT(&AttributeError, "'%s' object has no attribute 'get'",
				    type_name(stored));

	if (!val_is(spv_truthy(stored) ? spv_get(stored, "sha256") : NULL,
		    sp_sha256_hex_bytes(vectors, vectors_len)))
		return SP_RAISE_INT(&StandardStoreError, "vector data does not match its index");

	/* Matrix first, manifest last: the manifest is what makes it an index. */

	if (standard_store_atomic_write(sp_path_join(directory, STANDARD_STORE_VECTORS_FILE, NULL),
					vectors, vectors_len) < 0 ||
	    write_json(sp_path_join(directory, "index.json", NULL), spv_copy(index)) < 0 ||
	    write_json(sp_path_join(directory, "manifest.json", NULL),
		       standard_vector_index_manifest_to_val(manifest)) < 0)
		return -1;

	return record_written(self, manifest->standard_id, manifest->revision, "vector");
}

/**
 * @brief Whether a stored list holds exactly the given axis lengths.
 *
 * @param shape  The stored value; anything that is not a list never matches.
 * @param rows   First axis.
 * @param dim    Second axis.
 * @return true when shape is [rows, dim].
 */

static bool shape_is(const sp_val *shape, size_t rows, size_t dim)
{
	return spv_is_list(shape) && spv_len(shape) == 2 &&
	       spv_eq(spv_at(shape, 0), spv_int((int64_t)rows)) &&
	       spv_eq(spv_at(shape, 1), spv_int((int64_t)dim));
}

/**
 * @brief Checks a vector index in full: fingerprint, checksum, metadata, rows.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param manifest     The index's manifest.
 * @param index        The index as stored, without its matrix.
 * @param matrix       The mapped matrix.
 * @param path         The matrix file.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError naming the first check that fails.
 */

static int check_vector_index(struct standard_store *self, const char *standard_id,
			      const char *revision,
			      const struct standard_vector_index_manifest *manifest,
			      const sp_val *index, const struct vector_matrix *matrix,
			      const char *path)
{
	struct sp_set *canonical_ids = sp_set_new();
	sp_val *config, *ids, *text_hashes, *item;
	struct sp_vec *units;
	char *expected, *digest, *config_fingerprint;
	const char *previous = NULL;
	size_t i, j, count;

	expected = standard_schema_sha256_json(spv_dict_of(
		"vector_index_version", spv_int(manifest->vector_index_version),
		"source_corpus_sha256", spv_str(manifest->source_corpus_sha256),
		"index", spv_copy(index),
		NULL));
	if (!expected)
		return -1;

	if (!sp_streq(expected, manifest->vector_index_fingerprint))
		return SP_RAISE_INT(&StandardStoreError, "vector index fingerprint mismatch");

	digest = file_sha256(path);
	if (!digest)
		return -1;

	/*
	 * The fingerprint covers index.json, which names the matrix's hash;
	 * this is what ties the fingerprint to the vectors themselves.
	 */

	if (!val_is(spv_get(spv_get(index, "vectors"), "sha256"), digest))
		return SP_RAISE_INT(&StandardStoreError, "vector data checksum mismatch");

	config = spv_get(index, "embedding_config");

	if (!spv_is_dict(config))
		return SP_RAISE_INT(&StandardStoreError,
				    "embedding configuration fingerprint mismatch");

	config_fingerprint = standard_schema_sha256_json(config);
	if (!config_fingerprint)
		return -1;

	if (!sp_streq(config_fingerprint, manifest->embedding_config_fingerprint))
		return SP_RAISE_INT(&StandardStoreError,
				    "embedding configuration fingerprint mismatch");

	if (!val_is(spv_get(config, "model_id"), manifest->embedding_model_id) ||
	    !val_is(spv_get(config, "model_revision"), manifest->embedding_model_revision) ||
	    !val_is(spv_get(config, "normalization"), manifest->normalization_policy) ||
	    !spv_eq(spv_get(index, "dimension"), spv_int(manifest->embedding_dimension)))
		return SP_RAISE_INT(&StandardStoreError, "vector manifest metadata mismatch");

	ids = spv_get(index, "ids");

	if (!spv_is_list(ids))
		return SP_RAISE_INT(&StandardStoreError, "vector entries are malformed");

	SPV_LIST_FOREACH(ids, item) {
		if (!spv_is_str(item) || (previous && strcmp(previous, spv_as_str(item)) >= 0))
			return SP_RAISE_INT(&StandardStoreError, "vector entries are malformed");

		previous = spv_as_str(item);
	}

	units = standard_store_load_units(self, standard_id, revision);
	if (!units)
		return -1;

	for (i = 0; i < units->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[i]);

		if (unit->retrievable)
			sp_set_add(canonical_ids, unit->source_id);
	}

	count = spv_len(ids);

	if (count != sp_set_len(canonical_ids) ||
	    (int64_t)count != manifest->indexed_source_count)
		return SP_RAISE_INT(&StandardStoreError,
				    "vector index has missing or stale source IDs");

	SPV_LIST_FOREACH(ids, item) {
		if (!sp_set_has(canonical_ids, spv_as_str(item)))
			return SP_RAISE_INT(&StandardStoreError,
					    "vector index has missing or stale source IDs");
	}

	text_hashes = spv_get(index, "retrieval_text_sha256");

	if (!spv_is_dict(text_hashes) || spv_len(text_hashes) != sp_set_len(canonical_ids))
		return SP_RAISE_INT(&StandardStoreError,
				    "vector retrieval-text hashes are incomplete");

	{
		struct sp_strv *keys = spv_keys(text_hashes);

		for (i = 0; i < keys->len; i++) {
			if (!sp_set_has(canonical_ids, keys->items[i]))
				return SP_RAISE_INT(&StandardStoreError,
						    "vector retrieval-text hashes are incomplete");
		}
	}

	/* Rows are read in storage order, so a column-first file cannot be used. */

	if (!sp_streq(matrix->descr, VECTOR_MATRIX_FLOAT32) || matrix->ndim != 2 ||
	    matrix->fortran_order || matrix->rows != count ||
	    (int64_t)matrix->dimension != manifest->embedding_dimension ||
	    !shape_is(spv_get(spv_get(index, "vectors"), "shape"), matrix->rows,
		      matrix->dimension))
		return SP_RAISE_INT(&StandardStoreError, "vector dimension mismatch");

	for (i = 0; i < matrix->rows; i++) {
		const float *row = vector_matrix_row(matrix, i);
		double norm = 0.0;

		for (j = 0; j < matrix->dimension; j++) {
			double value = (double)row[j];

			if (!isfinite(value))
				return SP_RAISE_INT(&StandardStoreError, "vector dimension mismatch");

			norm += value * value;
		}

		if (fabs(sqrt(norm) - 1.0) > 1e-5)
			return SP_RAISE_INT(&StandardStoreError, "vector normalization mismatch");
	}

	return 0;
}

/**
 * @brief Loads the vector index of a revision, checked against the corpus.
 *
 * index["matrix"] holds the vectors as a pointer value tagged
 * "vector_matrix": a struct vector_matrix * (standard/vector_matrix.h),
 * mapped from the matrix file and shared by every search of the process. Row
 * i of the matrix is the vector of index["ids"][i].
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param force        Check in full whatever was recorded.
 * @param manifest     Receives the manifest; may be NULL.
 * @param index        Receives the index, a dict shared with later loads; may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the index is in a retired format, is
 *            stale, is malformed, or fails a fingerprint or checksum.
 * @exception FileNotFoundError when the revision has no vector index.
 */

int standard_store_load_vector_index(struct standard_store *self, const char *standard_id,
				     const char *revision, bool force,
				     struct standard_vector_index_manifest **manifest_out,
				     sp_val **index_out)
{
	struct standard_vector_index_manifest *manifest;
	struct standard_ingestion_manifest *source;
	struct vector_matrix *matrix;
	struct memo_entry *memo;
	char *base, *directory, *path;
	sp_val *stamp, *raw, *index, *stored;
	int rc = 0;

	base = standard_store_revision_dir(self, standard_id, revision, false);
	if (!base)
		return -1;

	directory = sp_path_join(base, "indexes", "vector", NULL);

	if (sp_fs_is_link(directory))
		return SP_RAISE_INT(&StandardStoreError, "vector index path uses a symlink");

	stamp = index_stamp(self, standard_id, revision, "vector");
	if (!stamp)
		return -1;

	memo = memo_get(self, standard_id, revision, "vector", stamp);

	if (!force && memo) {
		manifest = static_cast<struct standard_vector_index_manifest*>(memo->first);
		index = static_cast<sp_val*>(memo->second);
		goto done;
	}

	raw = standard_store_read_json(sp_path_join(directory, "manifest.json", NULL));
	if (!raw)
		return -1;

	manifest = standard_vector_index_manifest_from_val(raw);
	if (!manifest)
		return -1;

	if (!sp_streq(manifest->vector_index_format, STANDARD_STORE_VECTOR_FORMAT))
		return SP_RAISE_INT(&StandardStoreError,
				    "vector index is in the retired %s format; rebuild it: "
				    "/standard rebuild %s %s",
				    manifest->vector_index_format ? manifest->vector_index_format
								  : "None",
				    standard_id, revision);

	raw = standard_store_read_json(sp_path_join(directory, "index.json", NULL));
	if (!raw)
		return -1;

	index = spv_copy(raw);

	source = standard_store_verify_corpus(self, standard_id, revision, force);
	if (!source)
		return -1;

	if (!built_on(manifest->source_pdf_sha256, manifest->source_corpus_sha256, source))
		return SP_RAISE_INT(&StandardStoreError,
				    "vector index is stale for canonical corpus");

	stored = spv_get(index, "vectors");

	if (!spv_is_dict(stored) || !val_is(spv_get(stored, "file"), STANDARD_STORE_VECTORS_FILE))
		return SP_RAISE_INT(&StandardStoreError, "vector entries are malformed");

	path = sp_path_join(directory, STANDARD_STORE_VECTORS_FILE, NULL);

	if (sp_fs_is_link(path))
		return SP_RAISE_INT(&StandardStoreError, "vector index path uses a symlink");

	matrix = vector_matrix_load(path);
	if (!matrix) {
		if (sp_err_is(&ValueError)) {
			char *reason = sp_strdup(sp_err_msg());

			sp_err_clear();
			return SP_RAISE_INT(&StandardStoreError, "vector data is unreadable: %s",
					    reason);
		}

		return -1;
	}

	if (!force) {
		rc = verified(self, standard_id, revision, "vector", stamp);
		if (rc < 0)
			return -1;
	}

	if (force || !rc) {
		if (check_vector_index(self, standard_id, revision, manifest, index, matrix,
				       path) < 0)
			return -1;

		if (record_verified(self, standard_id, revision, "vector", stamp) < 0)
			return -1;
	}

	spv_set(index, "matrix", spv_ptr(matrix, "vector_matrix"));
	memo_set(self, standard_id, revision, "vector", stamp, manifest, index);
done:
	if (manifest_out)
		*manifest_out = manifest;

	if (index_out)
		*index_out = index;

	return 0;
}

/**
 * @brief Stores the cross-reference index of a revision.
 *
 * @param self      The store.
 * @param manifest  Manifest of the index.
 * @param index     The index, a dict.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the index was built on another corpus
 *            or its path is a symlink.
 */

int standard_store_save_cross_reference_index(
	struct standard_store *self,
	const struct standard_cross_reference_index_manifest *manifest, const sp_val *index)
{
	struct standard_ingestion_manifest *source;
	char *base, *directory;

	source = standard_store_verify_corpus(self, manifest->standard_id, manifest->revision,
					      false);
	if (!source)
		return -1;

	if (!built_on(manifest->source_pdf_sha256, manifest->source_corpus_sha256, source))
		return SP_RAISE_INT(&StandardStoreError,
				    "cross-reference index source identity mismatch");

	base = standard_store_revision_dir(self, manifest->standard_id, manifest->revision, false);
	if (!base)
		return -1;

	directory = sp_path_join(base, "indexes", "crossrefs", NULL);

	if (sp_fs_exists(directory) && sp_fs_is_link(directory))
		return SP_RAISE_INT(&StandardStoreError,
				    "cross-reference index path uses a symlink");

	if (write_json(sp_path_join(directory, "index.json", NULL), spv_copy(index)) < 0 ||
	    write_json(sp_path_join(directory, "manifest.json", NULL),
		       standard_cross_reference_index_manifest_to_val(manifest)) < 0)
		return -1;

	return record_written(self, manifest->standard_id, manifest->revision, "crossrefs");
}

/**
 * @brief Whether every item of a stored list is a source id of the set.
 *
 * @param items  The stored list.
 * @param ids    The canonical source ids.
 * @return true when the list is a subset of ids.
 */

static bool all_in(const sp_val *items, const struct sp_set *ids)
{
	sp_val *item;

	SPV_LIST_FOREACH(items, item) {
		if (!spv_is_str(item) || !sp_set_has(ids, spv_as_str(item)))
			return false;
	}

	return true;
}

/**
 * @brief Checks the content of a cross-reference index against the corpus.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param manifest     The index's manifest.
 * @param index        The index.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError naming the first check that fails.
 */

static int check_cross_reference_index(
	struct standard_store *self, const char *standard_id, const char *revision,
	const struct standard_cross_reference_index_manifest *manifest, const sp_val *index)
{
	struct sp_set *canonical_ids = sp_set_new();
	sp_val *entries, *counts, *relations, *relation;
	struct sp_vec *units;
	const char *key;
	char *expected;
	size_t i;

	expected = standard_schema_sha256_json(spv_dict_of(
		"resolver_version", manifest->resolver_version ?
			spv_str(manifest->resolver_version) : NULL,
		"source_corpus_sha256", spv_str(manifest->source_corpus_sha256),
		"index", spv_copy(index),
		NULL));
	if (!expected)
		return -1;

	if (!sp_streq(expected, manifest->cross_reference_index_fingerprint))
		return SP_RAISE_INT(&StandardStoreError,
				    "cross-reference index fingerprint mismatch");

	entries = spv_get(index, "entries");

	if (!spv_is_dict(entries))
		return SP_RAISE_INT(&StandardStoreError, "cross-reference entries are malformed");

	counts = spv_get(index, "counts");

	if (!spv_is_dict(counts) ||
	    !spv_eq(spv_get(counts, "resolved"), spv_int(manifest->resolved_count)) ||
	    !spv_eq(spv_get(counts, "ambiguous"), spv_int(manifest->ambiguous_count)) ||
	    !spv_eq(spv_get(counts, "unresolved"), spv_int(manifest->unresolved_count)))
		return SP_RAISE_INT(&StandardStoreError,
				    "cross-reference manifest metadata mismatch");

	units = standard_store_load_units(self, standard_id, revision);
	if (!units)
		return -1;

	for (i = 0; i < units->len; i++)
		sp_set_add(canonical_ids,
			   SP_VEC_AT(struct standard_document_unit, units, i)->source_id);

	SPV_DICT_FOREACH(entries, key, relations) {
		if (!sp_set_has(canonical_ids, key))
			return SP_RAISE_INT(&StandardStoreError,
					    "cross-reference index has a stale source ID");
	}

	SPV_DICT_FOREACH(entries, key, relations) {
		if (!spv_is_list(relations))
			return SP_RAISE_INT(&StandardStoreError,
					    "cross-reference relation is malformed");

		SPV_LIST_FOREACH(relations, relation) {
			sp_val *targets = spv_list();

			if (spv_is_dict(relation) && spv_has(relation, "target_source_ids"))
				targets = spv_get(relation, "target_source_ids");

			if (!spv_is_list(targets) || !all_in(targets, canonical_ids))
				return SP_RAISE_INT(&StandardStoreError,
						    "cross-reference target is stale");
		}
	}

	return 0;
}

/**
 * @brief Loads the cross-reference index of a revision, checked against the corpus.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param force        Check in full whatever was recorded.
 * @param manifest     Receives the manifest; may be NULL.
 * @param index        Receives the index, a dict shared with later loads; may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the index is stale, malformed, or names
 *            a source the corpus does not hold.
 * @exception FileNotFoundError when the revision has no cross-reference index.
 */

int standard_store_load_cross_reference_index(
	struct standard_store *self, const char *standard_id, const char *revision, bool force,
	struct standard_cross_reference_index_manifest **manifest_out, sp_val **index_out)
{
	struct standard_cross_reference_index_manifest *manifest;
	struct standard_ingestion_manifest *source;
	struct memo_entry *memo;
	char *base, *directory;
	sp_val *stamp, *raw, *index;
	int rc;

	base = standard_store_revision_dir(self, standard_id, revision, false);
	if (!base)
		return -1;

	directory = sp_path_join(base, "indexes", "crossrefs", NULL);

	if (sp_fs_is_link(directory))
		return SP_RAISE_INT(&StandardStoreError,
				    "cross-reference index path uses a symlink");

	stamp = index_stamp(self, standard_id, revision, "crossrefs");
	if (!stamp)
		return -1;

	memo = memo_get(self, standard_id, revision, "crossrefs", stamp);

	if (!force && memo) {
		manifest = static_cast<struct standard_cross_reference_index_manifest*>(memo->first);
		index = static_cast<sp_val*>(memo->second);
		goto done;
	}

	raw = standard_store_read_json(sp_path_join(directory, "manifest.json", NULL));
	if (!raw)
		return -1;

	manifest = standard_cross_reference_index_manifest_from_val(raw);
	if (!manifest)
		return -1;

	index = standard_store_read_json(sp_path_join(directory, "index.json", NULL));
	if (!index)
		return -1;

	source = standard_store_verify_corpus(self, standard_id, revision, force);
	if (!source)
		return -1;

	if (!built_on(manifest->source_pdf_sha256, manifest->source_corpus_sha256, source))
		return SP_RAISE_INT(&StandardStoreError,
				    "cross-reference index is stale for canonical corpus");

	if (!force) {
		rc = verified(self, standard_id, revision, "crossrefs", stamp);
		if (rc < 0)
			return -1;

		if (rc) {
			memo_set(self, standard_id, revision, "crossrefs", stamp, manifest, index);
			goto done;
		}
	}

	if (check_cross_reference_index(self, standard_id, revision, manifest, index) < 0)
		return -1;

	if (record_verified(self, standard_id, revision, "crossrefs", stamp) < 0)
		return -1;

	memo_set(self, standard_id, revision, "crossrefs", stamp, manifest, index);
done:
	if (manifest_out)
		*manifest_out = manifest;

	if (index_out)
		*index_out = index;

	return 0;
}

/** The fields of an index manifest that a binding reads, whatever its kind. */

struct checked_manifest {
	const char *source_pdf_sha256;
	const char *source_corpus_sha256;
	const char *fingerprint;	/**< the index's own fingerprint */
};

/**
 * @brief An index's manifest, trusted only as far as it has been checked.
 *
 * A binding needs each index's fingerprint, not its content. Once the index
 * has been checked in full and nothing under it has moved, its manifest says
 * the same thing the whole file would; otherwise the full check runs, and
 * records itself for next time.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param kind         "lexical", "vector" or "crossrefs".
 * @param corpus       The active corpus manifest.
 * @return The manifest's fields; NULL with a pending error on failure.
 * @exception StandardStoreError when the index fails its check or is stale.
 * @exception FileNotFoundError when the index is absent.
 */

static struct checked_manifest *checked_index_manifest(
	struct standard_store *self, const char *standard_id, const char *revision,
	const char *kind, const struct standard_ingestion_manifest *corpus)
{
	struct checked_manifest *out = SP_NEW(struct checked_manifest);
	char *base, *directory;
	sp_val *stamp, *raw;
	int rc;

	stamp = index_stamp(self, standard_id, revision, kind);
	if (!stamp)
		return NULL;

	rc = verified(self, standard_id, revision, kind, stamp);
	if (rc < 0)
		return NULL;

	if (!rc) {
		if (sp_streq(kind, "lexical")) {
			struct standard_index_manifest *m;

			if (standard_store_load_index(self, standard_id, revision, false, &m,
						      NULL) < 0)
				return NULL;

			out->fingerprint = m->index_fingerprint;
		} else if (sp_streq(kind, "vector")) {
			struct standard_vector_index_manifest *m;

			if (standard_store_load_vector_index(self, standard_id, revision, false,
							     &m, NULL) < 0)
				return NULL;

			out->fingerprint = m->vector_index_fingerprint;
		} else {
			struct standard_cross_reference_index_manifest *m;

			if (standard_store_load_cross_reference_index(self, standard_id, revision,
								      false, &m, NULL) < 0)
				return NULL;

			out->fingerprint = m->cross_reference_index_fingerprint;
		}

		return out;
	}

	base = standard_store_revision_dir(self, standard_id, revision, false);
	if (!base)
		return NULL;

	directory = sp_path_join(base, "indexes", kind, NULL);

	if (sp_fs_is_link(directory))
		return static_cast<struct checked_manifest*>(sp_raise(&StandardStoreError, "%s index path uses a symlink", kind));

	raw = standard_store_read_json(sp_path_join(directory, "manifest.json", NULL));
	if (!raw)
		return NULL;

	if (sp_streq(kind, "lexical")) {
		struct standard_index_manifest *m = standard_index_manifest_from_val(raw);

		if (!m)
			return NULL;

		out->source_pdf_sha256 = m->source_pdf_sha256;
		out->source_corpus_sha256 = m->source_corpus_sha256;
		out->fingerprint = m->index_fingerprint;
	} else if (sp_streq(kind, "vector")) {
		struct standard_vector_index_manifest *m =
			standard_vector_index_manifest_from_val(raw);

		if (!m)
			return NULL;

		out->source_pdf_sha256 = m->source_pdf_sha256;
		out->source_corpus_sha256 = m->source_corpus_sha256;
		out->fingerprint = m->vector_index_fingerprint;
	} else {
		struct standard_cross_reference_index_manifest *m =
			standard_cross_reference_index_manifest_from_val(raw);

		if (!m)
			return NULL;

		out->source_pdf_sha256 = m->source_pdf_sha256;
		out->source_corpus_sha256 = m->source_corpus_sha256;
		out->fingerprint = m->cross_reference_index_fingerprint;
	}

	if (!built_on(out->source_pdf_sha256, out->source_corpus_sha256, corpus))
		return static_cast<struct checked_manifest*>(sp_raise(&StandardStoreError, "%s index is stale for canonical corpus",
				kind));

	return out;
}

/**
 * @brief The fingerprint of an optional index, NULL when it is absent or unusable.
 *
 * NULL is a valid result: test sp_err() after the call.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param kind         "vector" or "crossrefs".
 * @param corpus       The active corpus manifest.
 * @return The fingerprint, or NULL.
 */

static const char *optional_fingerprint(struct standard_store *self, const char *standard_id,
					const char *revision, const char *kind,
					const struct standard_ingestion_manifest *corpus)
{
	struct checked_manifest *checked =
		checked_index_manifest(self, standard_id, revision, kind, corpus);

	if (checked)
		return checked->fingerprint;

	if (sp_err_is(&FileNotFoundError) || sp_err_is(&StandardStoreError))
		sp_err_clear();

	return NULL;
}

/**
 * @brief The identity a session binds to: the corpus and every index over it.
 *
 * The lexical index is required. The vector and cross-reference indexes are
 * optional and leave their fingerprint empty when absent or unusable.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param bound_at     Time the session bound, recorded as given; may be NULL.
 * @return The binding; NULL with a pending error on failure.
 * @exception StandardStoreError when the corpus or the lexical index fails its check.
 * @exception FileNotFoundError when the corpus or the lexical index is absent.
 */

struct standard_binding *standard_store_binding(struct standard_store *self,
						const char *standard_id, const char *revision,
						const char *bound_at)
{
	struct standard_ingestion_manifest *manifest;
	struct checked_manifest *index_manifest;
	struct standard_binding *binding;
	const char *vector_fingerprint, *crossref_fingerprint;
	char *retrieval_fingerprint;

	manifest = standard_store_verify_corpus(self, standard_id, revision, false);
	if (!manifest)
		return NULL;

	index_manifest = checked_index_manifest(self, standard_id, revision, "lexical", manifest);
	if (!index_manifest)
		return NULL;

	vector_fingerprint = optional_fingerprint(self, standard_id, revision, "vector",
						  manifest);
	SP_PROPAGATE(NULL);

	crossref_fingerprint = optional_fingerprint(self, standard_id, revision, "crossrefs",
						    manifest);
	SP_PROPAGATE(NULL);

	/*
	 * One fingerprint over every retrieval input. A session compares this
	 * to detect that retrieval would now answer differently, which the
	 * lexical fingerprint alone would miss when only vectors were rebuilt.
	 */

	retrieval_fingerprint = standard_schema_sha256_json(spv_dict_of(
		"lexical", index_manifest->fingerprint ? spv_str(index_manifest->fingerprint)
						       : NULL,
		"vector", vector_fingerprint ? spv_str(vector_fingerprint) : NULL,
		"crossrefs", crossref_fingerprint ? spv_str(crossref_fingerprint) : NULL,
		"configuration", standard_schema_default_standard_retrieval_configuration(),
		NULL));
	if (!retrieval_fingerprint)
		return NULL;

	binding = standard_binding_new();
	binding->standard_id = standard_id;
	binding->revision = revision;
	binding->pdf_sha256 = manifest->source_pdf_sha256;
	binding->corpus_manifest_sha256 = manifest->corpus_manifest_sha256;
	binding->index_fingerprint = index_manifest->fingerprint;
	binding->extractor_version = manifest->extractor_version;
	binding->corpus_schema_version = manifest->corpus_schema_version;
	binding->bound_at = bound_at;
	binding->data_origin = manifest->source_origin;
	binding->vector_index_fingerprint = vector_fingerprint;
	binding->cross_reference_index_fingerprint = crossref_fingerprint;
	binding->retrieval_fingerprint = retrieval_fingerprint;

	if (standard_binding_post_init(binding) < 0)
		return NULL;

	return binding;
}

/**
 * @brief Checks the corpus and every index in full, whatever was recorded.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return A dict with the keys "corpus", "lexical", "vector" and "crossrefs",
 *         each "ok", "absent" or "FAILED: " and the reason; NULL with a
 *         pending error when a check fails in another way.
 */

sp_val *standard_store_verify_everything(struct standard_store *self, const char *standard_id,
					 const char *revision)
{
	static const char *const names[] = { "corpus", "lexical", "vector", "crossrefs" };
	sp_val *results = spv_dict();
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		bool ok;

		switch (i) {
		case 0:
			ok = standard_store_verify_corpus(self, standard_id, revision, true) != NULL;
			break;
		case 1:
			ok = standard_store_load_index(self, standard_id, revision, true, NULL,
						       NULL) == 0;
			break;
		case 2:
			ok = standard_store_load_vector_index(self, standard_id, revision, true,
							      NULL, NULL) == 0;
			break;
		default:
			ok = standard_store_load_cross_reference_index(self, standard_id, revision,
								       true, NULL, NULL) == 0;
			break;
		}

		if (ok) {
			spv_set_str(results, names[i], "ok");
		} else if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();
			spv_set_str(results, names[i], "absent");
		} else if (sp_err_is(&StandardStoreError)) {
			spv_set(results, names[i], spv_str(sp_fmt("FAILED: %s", sp_err_msg())));
			sp_err_clear();
		} else {
			return NULL;
		}
	}

	return results;
}

/**
 * @brief Resolves a path under one revision, refusing symlinks and escapes.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param parts        Path components below the revision, each a safe component.
 * @param create       Create the directory, private to its owner.
 * @return The path; NULL with a pending error on failure.
 * @exception StandardStoreError when a component is unsafe, the path crosses
 *            a symlink or leaves the revision.
 */

static char *confined(struct standard_store *self, const char *standard_id,
		      const char *revision, const struct sp_strv *parts, bool create)
{
	char *base, *path, *base_parent, *resolved, *base_resolved;
	struct sp_strv *probes;
	size_t i;

	base = standard_store_revision_dir(self, standard_id, revision, create);
	if (!base)
		return NULL;

	path = base;

	for (i = 0; i < parts->len; i++) {
		const char *part = component(parts->items[i], "path component");

		if (!part)
			return NULL;

		path = sp_path_join(path, part, NULL);
	}

	base_parent = sp_path_parent(base);
	probes = sp_path_parents(path);
	sp_strv_insert(probes, 0, base);

	for (i = 0; i < probes->len; i++) {
		const char *probe = probes->items[i];

		if (sp_streq(probe, base_parent))
			break;

		if (sp_fs_exists(probe) && sp_fs_is_link(probe))
			return static_cast<char*>(sp_raise(&StandardStoreError, "standard path uses a symlink"));
	}

	if (sp_fs_exists(path) && sp_fs_is_link(path))
		return static_cast<char*>(sp_raise(&StandardStoreError, "standard path uses a symlink"));

	if (create) {
		if (sp_fs_mkdir(path, 0700, true, true) < 0 || sp_fs_chmod(path, 0700) < 0)
			return NULL;
	}

	base_resolved = sp_path_resolve(base, false);
	if (!base_resolved)
		return NULL;

	if (sp_fs_exists(path)) {
		resolved = sp_path_resolve(path, false);
		if (!resolved)
			return NULL;
	} else {
		resolved = sp_path_join(base_resolved, sp_path_joinv(parts), NULL);
	}

	if (!sp_startswith(resolved, base_resolved))
		return static_cast<char*>(sp_raise(&StandardStoreError, "standard path escapes its revision"));

	return path;
}

/**
 * @brief Stores a re-extraction beside the active corpus without activating it.
 *
 * @param self         The store.
 * @param manifest     Manifest of the candidate.
 * @param units        Elements: struct standard_document_unit *.
 * @param diagnostics  What the re-extraction measured, a dict.
 * @param layout       The layout artifact's bytes; NULL when there is none.
 * @return The candidate's id; NULL with a pending error on failure.
 * @exception StandardStoreError when the manifest does not describe the
 *            units, or a unit belongs to another standard or revision.
 * @exception StandardCollisionError when the candidate comes from another PDF.
 * @exception FileNotFoundError when the revision has no active corpus.
 */

char *standard_store_save_candidate(struct standard_store *self,
				    const struct standard_ingestion_manifest *manifest,
				    const struct sp_vec *units_in, const sp_val *diagnostics,
				    const struct sp_bytes *layout)
{
	struct standard_ingestion_manifest *active;
	struct sp_vec *units;
	struct sp_strv *stale;
	char *fingerprint, *candidate_id, *directory, *corpus;
	size_t i;

	/*
	 * Sorted before hashing, so the fingerprint depends on the units and
	 * not on the order they happened to be extracted in.
	 */

	units = sorted_units(units_in);

	fingerprint = standard_store_corpus_fingerprint(units);
	if (!fingerprint)
		return NULL;

	if (!sp_streq(fingerprint, manifest->corpus_manifest_sha256))
		return static_cast<char*>(sp_raise(&StandardStoreError, "candidate corpus hash does not match its units"));

	active = standard_store_load_manifest(self, manifest->standard_id, manifest->revision);
	if (!active)
		return NULL;

	if (!sp_streq(active->source_pdf_sha256, manifest->source_pdf_sha256))
		return static_cast<char*>(sp_raise(&StandardCollisionError,
				"candidate was extracted from a different source PDF"));

	candidate_id = standard_store_candidate_id_for(manifest->corpus_manifest_sha256);
	directory = confined(self, manifest->standard_id, manifest->revision,
			     sp_strv_of("candidates", candidate_id, NULL), true);
	if (!directory)
		return NULL;

	corpus = sp_path_join(directory, "corpus", NULL);

	if (sp_fs_mkdir(corpus, 0700, true, true) < 0)
		return NULL;

	stale = sp_fs_iterdir(corpus);
	if (!stale)
		return NULL;

	for (i = 0; i < stale->len; i++) {
		if (sp_fs_unlink(stale->items[i], false) < 0)
			return NULL;
	}

	for (i = 0; i < units->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[i]);

		if (!sp_streq(unit->standard_id, manifest->standard_id) ||
		    !sp_streq(unit->revision, manifest->revision))
			return static_cast<char*>(sp_raise(&StandardStoreError,
					"unit belongs to a different standard binding"));

		if (write_json(sp_path_join(corpus, sp_cat(unit->source_id, ".json", NULL), NULL),
			       standard_document_unit_to_val(unit)) < 0)
			return NULL;
	}

	if (write_json(sp_path_join(directory, "diagnostics.json", NULL),
		       spv_copy(diagnostics)) < 0)
		return NULL;

	if (layout && standard_store_atomic_write(sp_path_join(directory, "layout.json", NULL),
						  layout->data, layout->len) < 0)
		return NULL;

	/* The manifest is the commit marker and is always written last. */

	if (write_json(sp_path_join(directory, "manifest.json", NULL),
		       standard_ingestion_manifest_to_val(manifest)) < 0)
		return NULL;

	return candidate_id;
}

/**
 * @brief The candidates stored for a revision.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return The candidate ids, sorted; NULL with a pending error on failure.
 * @exception StandardStoreError when the revision's path is invalid.
 */

struct sp_strv *standard_store_list_candidates(struct standard_store *self,
					       const char *standard_id, const char *revision)
{
	struct sp_strv *names = sp_strv_new(), *entries;
	char *base, *directory;
	size_t i;

	base = standard_store_revision_dir(self, standard_id, revision, false);
	if (!base)
		return NULL;

	directory = sp_path_join(base, "candidates", NULL);

	if (!sp_fs_is_dir(directory) || sp_fs_is_link(directory))
		return names;

	entries = sp_fs_iterdir(directory);
	if (!entries)
		return NULL;

	for (i = 0; i < entries->len; i++) {
		const char *entry = entries->items[i];
		char *name = sp_path_name(entry);

		if (sp_fs_is_dir(entry) && !sp_fs_is_link(entry) &&
		    sp_re_fullmatch_p(CANDIDATE_ID, 0, name) &&
		    sp_fs_is_file(sp_path_join(entry, "manifest.json", NULL)))
			sp_strv_push(names, name);
	}

	sp_strv_sort(names);

	return names;
}

/**
 * @brief The directory of one candidate.
 *
 * @param self          The store.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Candidate id.
 * @return The path; NULL with a pending error on failure.
 * @exception StandardStoreError when the id is malformed or the path unsafe.
 */

static char *candidate_dir(struct standard_store *self, const char *standard_id,
			   const char *revision, const char *candidate_id)
{
	if (!candidate_id || !sp_re_fullmatch_p(CANDIDATE_ID, 0, candidate_id))
		return static_cast<char*>(sp_raise(&StandardStoreError, "invalid candidate id"));

	return confined(self, standard_id, revision,
			sp_strv_of("candidates", candidate_id, NULL), false);
}

/**
 * @brief Loads a candidate corpus and checks it against its own manifest.
 *
 * @param self          The store.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Candidate id, "cand-" and 16 hex digits.
 * @param manifest      Receives the candidate's manifest; may be NULL.
 * @param units         Receives its units (struct standard_document_unit *),
 *                      ordered by source id; may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the id is malformed or unknown, or the
 *            candidate fails its integrity check.
 */

int standard_store_load_candidate(struct standard_store *self, const char *standard_id,
				  const char *revision, const char *candidate_id,
				  struct standard_ingestion_manifest **manifest_out,
				  struct sp_vec **units_out)
{
	struct standard_ingestion_manifest *manifest;
	struct sp_vec *units;
	char *directory, *corpus, *fingerprint;
	sp_val *raw;
	size_t i;

	directory = candidate_dir(self, standard_id, revision, candidate_id);
	if (!directory)
		return -1;

	raw = standard_store_read_json(sp_path_join(directory, "manifest.json", NULL));
	if (!raw) {
		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();
			return SP_RAISE_INT(&StandardStoreError, "unknown candidate %s",
					    candidate_id);
		}

		return -1;
	}

	manifest = standard_ingestion_manifest_from_val(raw);
	if (!manifest)
		return -1;

	corpus = sp_path_join(directory, "corpus", NULL);

	if (!sp_fs_is_dir(corpus) || sp_fs_is_link(corpus))
		return SP_RAISE_INT(&StandardStoreError, "candidate corpus is unavailable");

	units = read_corpus_dir(corpus, "malformed candidate corpus entry");
	if (!units)
		return -1;

	if ((int64_t)units->len != manifest->canonical_unit_count)
		return SP_RAISE_INT(&StandardStoreError, "candidate corpus integrity check failed");

	fingerprint = standard_store_corpus_fingerprint(units);
	if (!fingerprint)
		return -1;

	if (!sp_streq(fingerprint, manifest->corpus_manifest_sha256))
		return SP_RAISE_INT(&StandardStoreError, "candidate corpus integrity check failed");

	if (!sp_streq(standard_store_candidate_id_for(manifest->corpus_manifest_sha256),
		      candidate_id))
		return SP_RAISE_INT(&StandardStoreError, "candidate id does not match its corpus");

	for (i = 0; i < units->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[i]);

		if (!sp_streq(unit->source_pdf_sha256, manifest->source_pdf_sha256))
			return SP_RAISE_INT(&StandardStoreError,
					    "candidate unit PDF identity mismatch");
	}

	if (manifest_out)
		*manifest_out = manifest;

	if (units_out)
		*units_out = units;

	return 0;
}

/**
 * @brief What a candidate's re-extraction measured.
 *
 * @param self          The store.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Candidate id.
 * @return The diagnostics, a dict; NULL with a pending error on failure.
 * @exception StandardStoreError when the id is malformed or the file is not a JSON object.
 * @exception FileNotFoundError when the candidate has no diagnostics.
 */

sp_val *standard_store_load_candidate_diagnostics(struct standard_store *self,
						  const char *standard_id,
						  const char *revision,
						  const char *candidate_id)
{
	char *directory = candidate_dir(self, standard_id, revision, candidate_id);

	if (!directory)
		return NULL;

	return standard_store_read_json(sp_path_join(directory, "diagnostics.json", NULL));
}

/**
 * @brief The archived generations of a revision.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return The generation ids, sorted; NULL with a pending error on failure.
 * @exception StandardStoreError when the revision's path is invalid.
 */

struct sp_strv *standard_store_list_generations(struct standard_store *self,
						const char *standard_id, const char *revision)
{
	struct sp_strv *names = sp_strv_new(), *entries;
	char *base, *directory;
	size_t i;

	base = standard_store_revision_dir(self, standard_id, revision, false);
	if (!base)
		return NULL;

	directory = sp_path_join(base, "generations", NULL);

	if (!sp_fs_is_dir(directory) || sp_fs_is_link(directory))
		return names;

	entries = sp_fs_iterdir(directory);
	if (!entries)
		return NULL;

	for (i = 0; i < entries->len; i++) {
		const char *entry = entries->items[i];
		char *name = sp_path_name(entry);

		if (sp_fs_is_dir(entry) && !sp_fs_is_link(entry) &&
		    sp_re_fullmatch_p(GENERATION_ID, 0, name))
			sp_strv_push(names, name);
	}

	sp_strv_sort(names);

	return names;
}

/**
 * @brief Whether the indexes were built on the active corpus.
 *
 * Derived from what each index manifest claims to be built on: a stored flag
 * would go stale the moment an index was rebuilt.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return STANDARD_STORE_INDEX_STATE_READY or
 *         STANDARD_STORE_INDEX_STATE_REBUILD_REQUIRED; NULL with a pending
 *         error on failure.
 * @exception StandardStoreError when an index manifest is a symlink or not a JSON object.
 */

const char *standard_store_index_state(struct standard_store *self, const char *standard_id,
				       const char *revision)
{
	static const char *const names[] = { "lexical", "vector", "crossrefs" };
	struct standard_ingestion_manifest *manifest;
	const char *corpus;
	char *base, *indexes;
	size_t i;

	manifest = standard_store_load_manifest(self, standard_id, revision);
	if (!manifest) {
		if (sp_err_is(&FileNotFoundError) || sp_err_is(&StandardStoreError)) {
			sp_err_clear();
			return STANDARD_STORE_INDEX_STATE_REBUILD_REQUIRED;
		}

		return NULL;
	}

	corpus = manifest->corpus_manifest_sha256;

	base = standard_store_revision_dir(self, standard_id, revision, false);
	if (!base)
		return NULL;

	indexes = sp_path_join(base, "indexes", NULL);

	if (!sp_fs_is_file(sp_path_join(indexes, "lexical", "manifest.json", NULL)))
		return STANDARD_STORE_INDEX_STATE_REBUILD_REQUIRED;

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		char *path = sp_path_join(indexes, names[i], "manifest.json", NULL);
		sp_val *raw;

		if (!sp_fs_is_file(path) || sp_fs_is_link(path))
			continue;

		raw = standard_store_read_json(path);
		if (!raw)
			return NULL;

		if (!val_is(spv_get(raw, "source_corpus_sha256"), corpus))
			return STANDARD_STORE_INDEX_STATE_REBUILD_REQUIRED;
	}

	return STANDARD_STORE_INDEX_STATE_READY;
}

/**
 * @brief Removes every derived index: none survives a corpus replacement.
 *
 * The embedding cache is keyed by model and retrieval text, so it stays: it
 * lets an unchanged unit be indexed again without being embedded again.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param reason       Why, recorded in the audit file.
 * @param corpus_sha   Fingerprint of the corpus the indexes were dropped for.
 * @return 0, or -1 with a pending error.
 */

static int invalidate_indexes(struct standard_store *self, const char *standard_id,
			      const char *revision, const char *reason, const char *corpus_sha)
{
	static const char *const names[] = { "lexical", "vector", "crossrefs" };
	char *base, *indexes;
	size_t i, j;

	base = standard_store_revision_dir(self, standard_id, revision, false);
	if (!base)
		return -1;

	indexes = sp_path_join(base, "indexes", NULL);

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		char *directory = sp_path_join(indexes, names[i], NULL);
		struct sp_strv *entries;

		if (!sp_fs_is_dir(directory) || sp_fs_is_link(directory))
			continue;

		entries = sp_fs_iterdir(directory);
		if (!entries)
			return -1;

		for (j = 0; j < entries->len; j++) {
			const char *entry = entries->items[j];

			if (sp_fs_is_file(entry) && !sp_fs_is_link(entry) &&
			    sp_fs_unlink(entry, false) < 0)
				return -1;
		}
	}

	if (sp_fs_mkdir(indexes, 0700, true, true) < 0)
		return -1;

	/*
	 * An audit record of why the indexes went away; freshness itself is
	 * derived from the index manifests by standard_store_index_state().
	 */

	return write_json(sp_path_join(indexes, "status.json", NULL),
			  spv_dict_of("schema_version", spv_int(1),
				      "last_invalidation_reason", spv_str(reason),
				      "invalidated_for_corpus_sha256", spv_str(corpus_sha),
				      NULL));
}

/**
 * @brief Orders paths in reverse path order.
 *
 * @param a    First path.
 * @param b    Second path.
 * @param ctx  Unused.
 * @return Negative when a sorts after b.
 */

static int path_reverse(const void *a, const void *b, void *ctx)
{
	return sp_path_cmp(static_cast<const char*>(b), static_cast<const char*>(a));
}

/**
 * @brief Replaces the active corpus with a candidate.
 *
 * The previous corpus is archived as a generation first, so it stays
 * recoverable. Every derived index is removed; the promoted corpus keeps the
 * active one's classification.
 *
 * @param self          The store.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Candidate to promote.
 * @return The manifest of the corpus now active; NULL with a pending error on failure.
 * @exception StandardStoreError when the candidate belongs to another
 *            binding, is identical to the active corpus, or its generation
 *            directory is already populated.
 * @exception StandardCollisionError when the candidate comes from another PDF.
 * @exception OSError when a directory cannot be moved.
 */

struct standard_ingestion_manifest *standard_store_promote_candidate(
	struct standard_store *self, const char *standard_id, const char *revision,
	const char *candidate_id)
{
	struct standard_ingestion_manifest *candidate, *active, *promoted;
	struct sp_strv *entries;
	struct sp_vec *ordered;
	char *base, *generation, *cand_dir, *review;
	static const char *const carried[] = { "diagnostics.json", "layout.json" };
	size_t i;

	/*
	 * The checks below establish that this candidate is a re-extraction OF
	 * THIS corpus and actually differs from it; anything else would either
	 * cross standards or replace a corpus with itself.
	 */

	if (standard_store_load_candidate(self, standard_id, revision, candidate_id, &candidate,
					  NULL) < 0)
		return NULL;

	active = standard_store_verify_corpus(self, standard_id, revision, false);
	if (!active)
		return NULL;

	if (!sp_streq(candidate->standard_id, standard_id) ||
	    !sp_streq(candidate->revision, revision))
		return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardStoreError,
				"candidate belongs to a different standard binding"));

	if (!sp_streq(candidate->source_pdf_sha256, active->source_pdf_sha256))
		return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardCollisionError,
				"candidate was extracted from a different source PDF"));

	if (sp_streq(candidate->corpus_manifest_sha256, active->corpus_manifest_sha256))
		return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardStoreError,
				"candidate corpus is identical to the active corpus"));

	base = standard_store_revision_dir(self, standard_id, revision, false);
	if (!base)
		return NULL;

	generation = confined(self, standard_id, revision,
			      sp_strv_of("generations",
					 standard_store_generation_id_for(
						 active->corpus_manifest_sha256), NULL),
			      true);
	if (!generation)
		return NULL;

	if (sp_fs_exists(sp_path_join(generation, "corpus", NULL)))
		return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardStoreError, "generation directory is already populated"));

	if (write_json(sp_path_join(generation, "manifest.json", NULL),
		       standard_ingestion_manifest_to_val(active)) < 0)
		return NULL;

	cand_dir = candidate_dir(self, standard_id, revision, candidate_id);
	if (!cand_dir)
		return NULL;

	/*
	 * Archive first: if anything below fails the corpus is missing and the
	 * store fails closed, with the previous generation still recoverable.
	 */

	if (sp_fs_rename(sp_path_join(base, "corpus", NULL),
			 sp_path_join(generation, "corpus", NULL)) < 0 ||
	    sp_fs_rename(sp_path_join(cand_dir, "corpus", NULL),
			 sp_path_join(base, "corpus", NULL)) < 0)
		return NULL;

	for (i = 0; i < SP_ARRAY_LEN(carried); i++) {
		char *source = sp_path_join(cand_dir, carried[i], NULL);

		if (sp_fs_is_file(source) && !sp_fs_is_link(source) &&
		    sp_fs_replace(source, sp_path_join(base, carried[i], NULL)) < 0)
			return NULL;
	}

	/*
	 * A review belongs to the corpus it was written against; keep it with
	 * that generation rather than leaving it to be overwritten.
	 */

	review = sp_path_join(base, "evaluation", "std1e-operator-review.json", NULL);

	if (sp_fs_is_file(review) && !sp_fs_is_link(review) &&
	    sp_fs_replace(review, sp_path_join(generation, "operator-review.json", NULL)) < 0)
		return NULL;

	/*
	 * What the document IS does not change with how it was extracted: the
	 * promoted corpus keeps the active one's classification, which is part
	 * of no fingerprint, so nothing else moves with it.
	 */

	promoted = SP_NEW(struct standard_ingestion_manifest);
	*promoted = *candidate;
	promoted->source_origin = active->source_origin;

	if (write_json(sp_path_join(base, "manifest.json", NULL),
		       standard_ingestion_manifest_to_val(promoted)) < 0)
		return NULL;

	if (invalidate_indexes(self, standard_id, revision, "canonical corpus promoted",
			       promoted->corpus_manifest_sha256) < 0)
		return NULL;

	entries = sp_fs_iterdir(cand_dir);
	if (!entries)
		return NULL;

	ordered = sp_vec_new();

	for (i = 0; i < entries->len; i++)
		sp_vec_push(ordered, (void *)entries->items[i]);

	sp_vec_sort(ordered, path_reverse, NULL);

	for (i = 0; i < ordered->len; i++) {
		const char *entry = static_cast<const char*>(ordered->items[i]);

		if (sp_fs_is_file(entry) && !sp_fs_is_link(entry) &&
		    sp_fs_unlink(entry, false) < 0)
			return NULL;
	}

	if (sp_fs_rmdir(cand_dir) < 0)
		return NULL;

	return standard_store_verify_corpus(self, standard_id, revision, false);
}

/**
 * @brief Records an operator's verdict on the corpus, leaving its identity alone.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param status       The verdict.
 * @param reviewer     Who reviewed.
 * @param reviewed_at  When, as an ISO 8601 time.
 * @param evidence     What the verdict rests on, a dict.
 * @return The updated manifest; NULL with a pending error on failure.
 * @exception StandardStoreError when the corpus fails its check.
 */

struct standard_ingestion_manifest *standard_store_record_human_validation(
	struct standard_store *self, const char *standard_id, const char *revision,
	enum human_validation_status status, const char *reviewer, const char *reviewed_at,
	const sp_val *evidence)
{
	struct standard_ingestion_manifest *manifest, *updated;
	char *directory;

	/*
	 * Only the validation status changes: the corpus hash and extractor
	 * version identify the bytes, and approving them must not restate them.
	 */

	manifest = standard_store_verify_corpus(self, standard_id, revision, false);
	if (!manifest)
		return NULL;

	updated = SP_NEW(struct standard_ingestion_manifest);
	*updated = *manifest;
	updated->human_validation_status = status;

	directory = standard_store_revision_dir(self, standard_id, revision, false);
	if (!directory)
		return NULL;

	if (write_json(sp_path_join(directory, "manifest.json", NULL),
		       standard_ingestion_manifest_to_val(updated)) < 0)
		return NULL;

	if (write_json(sp_path_join(directory, "evaluation", "approval.json", NULL),
		       spv_dict_of(
			       "schema_version", spv_int(1),
			       "standard_id", spv_str(standard_id),
			       "revision", spv_str(revision),
			       "human_validation_status",
			       spv_str(human_validation_status_str(status)),
			       "corpus_manifest_sha256", spv_str(manifest->corpus_manifest_sha256),
			       "source_pdf_sha256", spv_str(manifest->source_pdf_sha256),
			       "extractor_version", spv_str(manifest->extractor_version),
			       "reviewer", spv_str(reviewer),
			       "reviewed_at", spv_str(reviewed_at),
			       "evidence", spv_copy(evidence),
			       NULL)) < 0)
		return NULL;

	return updated;
}

/**
 * @brief Every ingested standard and revision, skipping anything malformed.
 *
 * @param self  The store.
 * @return Elements: struct standard_store_revision *, sorted by standard then
 *         revision; NULL with a pending error on failure.
 * @exception OSError when the store's directory cannot be read.
 */

struct sp_vec *standard_store_list_standards(struct standard_store *self)
{
	struct sp_vec *result = sp_vec_new();
	struct sp_strv *standards;
	size_t i, j;

	standards = sp_fs_iterdir(self->root);
	if (!standards)
		return NULL;

	sp_path_sort(standards);

	for (i = 0; i < standards->len; i++) {
		const char *standard = standards->items[i];
		char *name = sp_path_name(standard);
		struct sp_strv *revisions;

		if (sp_startswith(name, ".") || !sp_fs_is_dir(standard) || sp_fs_is_link(standard))
			continue;

		if (!sp_re_fullmatch_p(COMPONENT, 0, name))
			continue;

		revisions = sp_fs_iterdir(standard);
		if (!revisions)
			return NULL;

		sp_path_sort(revisions);

		for (j = 0; j < revisions->len; j++) {
			const char *revision = revisions->items[j];

			if (sp_fs_is_dir(revision) && !sp_fs_is_link(revision) &&
			    sp_fs_is_file(sp_path_join(revision, "manifest.json", NULL))) {
				struct standard_store_revision *entry =
					SP_NEW(struct standard_store_revision);

				entry->standard_id = name;
				entry->revision = sp_path_name(revision);
				sp_vec_push(result, entry);
			}
		}
	}

	return result;
}

/**
 * @brief Records how a document is searched, with the document.
 *
 * Kept out of every fingerprint on purpose: the indexes are the same
 * whichever way they are searched.
 *
 * @param self                 The store.
 * @param standard_id          Standard identifier.
 * @param revision             Revision label.
 * @param mode                 One of standard_store_retrieval_modes().
 * @param evidence_completion  How many units complete a piece of evidence, 0 or more.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when mode or evidence_completion is invalid.
 * @exception FileNotFoundError when the revision has no manifest.
 */

int standard_store_save_retrieval_settings(struct standard_store *self, const char *standard_id,
					   const char *revision, const char *mode,
					   int64_t evidence_completion)
{
	const struct sp_strv *modes = standard_store_retrieval_modes();
	char *directory;

	if (!mode || !sp_strv_contains(modes, mode))
		return SP_RAISE_INT(&StandardStoreError, "retrieval mode must be one of %s",
				    sp_join(", ", modes));

	if (evidence_completion < 0)
		return SP_RAISE_INT(&StandardStoreError,
				    "evidence completion must be a whole number >= 0");

	if (!standard_store_load_manifest(self, standard_id, revision))
		return -1;

	directory = standard_store_revision_dir(self, standard_id, revision, false);
	if (!directory)
		return -1;

	return write_json(sp_path_join(directory, STANDARD_STORE_RETRIEVAL_SETTINGS_FILE, NULL),
			  spv_dict_of("mode", spv_str(mode),
				      "evidence_completion", spv_int(evidence_completion), NULL));
}

/**
 * @brief What standard_store_save_retrieval_settings() recorded.
 *
 * A malformed file is an error, not an empty answer: silently searching a
 * validated document some other way is what the file exists to stop.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return A dict with "mode" and "evidence_completion", empty when nothing
 *         was recorded; NULL with a pending error on failure.
 * @exception StandardStoreError when the file is malformed.
 */

sp_val *standard_store_load_retrieval_settings(struct standard_store *self,
					       const char *standard_id, const char *revision)
{
	char *directory, *path;
	sp_val *raw, *mode, *completion;

	directory = standard_store_revision_dir(self, standard_id, revision, false);
	if (!directory)
		return NULL;

	path = sp_path_join(directory, STANDARD_STORE_RETRIEVAL_SETTINGS_FILE, NULL);

	if (!sp_fs_exists(path) && !sp_fs_is_link(path))
		return spv_dict();

	raw = standard_store_read_json(path);
	if (!raw)
		return NULL;

	mode = spv_get(raw, "mode");
	completion = spv_get(raw, "evidence_completion");

	if (!spv_is_str(mode) ||
	    !sp_strv_contains(standard_store_retrieval_modes(), spv_as_str(mode)) ||
	    !spv_is_int(completion) || spv_as_int(completion, -1) < 0)
		return static_cast<sp_val*>(sp_raise(&StandardStoreError, "malformed %s",
				STANDARD_STORE_RETRIEVAL_SETTINGS_FILE));

	return spv_dict_of("mode", mode, "evidence_completion", completion, NULL);
}

/**
 * @brief Reads a JSON object from a file of the store.
 *
 * @param path  File to read.
 * @return The object, a dict; NULL with a pending error on failure.
 * @exception StandardStoreError when the file is a symlink or does not hold a JSON object.
 * @exception FileNotFoundError when the file does not exist.
 * @exception JSONDecodeError when the file is not JSON.
 */

sp_val *standard_store_read_json(const char *path)
{
	char *text;
	sp_val *raw;

	if (sp_fs_is_link(path))
		return static_cast<sp_val*>(sp_raise(&StandardStoreError, "standard store entry uses a symlink"));

	text = sp_fs_read_text(path);
	if (!text)
		return NULL;

	raw = sp_json_loads(text);
	SP_PROPAGATE(NULL);

	if (!spv_is_dict(raw))
		return static_cast<sp_val*>(sp_raise(&StandardStoreError, "standard store JSON must be an object"));

	return raw;
}

/**
 * @brief Writes a file of the store atomically, private to its owner.
 *
 * The content goes to a temporary file in the same directory, is synced,
 * and is renamed over the target; the directory is synced after. Missing
 * parent directories are created.
 *
 * @param path     File to write.
 * @param content  Bytes to write.
 * @param len      Length of content.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the target is a symlink.
 * @exception OSError when the file cannot be written.
 */

int standard_store_atomic_write(const char *path, const uint8_t *content, size_t len)
{
	char *parent = sp_path_parent(path);
	char *temporary = NULL;
	struct sp_err_state *pending;
	int fd, directory_fd, rc = -1;

	if (sp_fs_mkdir(parent, 0700, true, true) < 0)
		return -1;

	if (sp_fs_exists(path) && sp_fs_is_link(path))
		return SP_RAISE_INT(&StandardStoreError, "refusing to replace a symlink");

	fd = sp_fs_mkstemp(".standard-", NULL, parent, &temporary);
	if (fd < 0)
		return -1;

	if (sp_fd_write_all(fd, content, len) < 0 || sp_fd_fsync(fd) < 0) {
		pending = sp_err_fetch();
		sp_fd_close(fd);
		sp_err_restore(pending);
		goto out;
	}

	if (sp_fd_close(fd) < 0)
		goto out;

	if (sp_fs_chmod(temporary, 0600) < 0 || sp_fs_replace(temporary, path) < 0)
		goto out;

	directory_fd = sp_fd_open(parent, O_RDONLY, 0);
	if (directory_fd < 0)
		goto out;

	if (sp_fd_fsync(directory_fd) < 0) {
		pending = sp_err_fetch();
		sp_fd_close(directory_fd);
		sp_err_restore(pending);
		goto out;
	}

	if (sp_fd_close(directory_fd) < 0)
		goto out;

	rc = 0;
out:
	pending = sp_err_fetch();

	/* A failure to clean up replaces the error the write raised. */

	if (sp_fs_unlink(temporary, true) < 0)
		return -1;

	sp_err_restore(pending);

	return rc;
}
