/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Structured access to SPEAR's human-readable Markdown memories.
 *
 * Markdown remains the source of truth. An optional JSON sidecar stores the
 * metadata Markdown cannot represent; deleting it loses only enrichment,
 * never the memories themselves.
 */

#include <client/state/memory_store.h>

#include <math.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>

#define LINE_RE "^\\s*-\\s*(?:\\[(\\d{4}-\\d{2}-\\d{2})\\]\\s*)?(.+?)\\s*$"
#define TERM_RE "[\\w./+-]{2,}"

SP_EXC_DEFINE(MemoryStoreError, ValueError);

static const char *memory_id_for(enum memory_scope scope, const char *created,
				 const char *content, int64_t occurrence);
static struct sp_set *terms_of(const char *value);
static struct sp_strv *strings(const sp_val *value);
static int optional_string(const sp_val *value, const char **out);
static int boolean(const sp_val *value, const char *name, bool *out);

static const char *const scope_values[] = {
	"user", /* MEMORY_SCOPE_USER */
	"project", /* MEMORY_SCOPE_PROJECT */
	"corpus", /* MEMORY_SCOPE_CORPUS */
	"task_derived_procedure", /* MEMORY_SCOPE_PROCEDURE */
};
static_assert(MEMORY_SCOPE_USER == 0 && MEMORY_SCOPE_PROJECT == 1 &&
	      MEMORY_SCOPE_CORPUS == 2 && MEMORY_SCOPE_PROCEDURE == 3,
	      "the table follows the order of its enum");

static const char *const source_values[] = {
	"markdown_import", /* MEMORY_SOURCE_IMPORTED */
	"user", /* MEMORY_SOURCE_USER */
	"authorized_tool", /* MEMORY_SOURCE_AUTHORIZED_TOOL */
};
static_assert(MEMORY_SOURCE_IMPORTED == 0 && MEMORY_SOURCE_USER == 1 &&
	      MEMORY_SOURCE_AUTHORIZED_TOOL == 2,
	      "the table follows the order of its enum");

/**
 * @brief The string value of a scope, e.g. "task_derived_procedure".
 *
 * @param scope  The scope.
 * @return The value kept in the sidecar; NULL for a value out of range.
 */

const char *memory_scope_str(enum memory_scope scope)
{
	if ((unsigned)scope >= SP_ARRAY_LEN(scope_values))
		return NULL;

	return scope_values[scope];
}

/**
 * @brief Finds the scope that has this string value.
 *
 * @param value  A value such as "project".
 * @param out    Receives the scope.
 * @return false when no scope has this value; *out is then untouched.
 */

bool memory_scope_parse(const char *value, enum memory_scope *out)
{
	size_t i;

	for (i = 0; value && i < SP_ARRAY_LEN(scope_values); i++) {
		if (sp_streq(scope_values[i], value)) {
			*out = (enum memory_scope)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief The string value of a source, e.g. "markdown_import".
 *
 * @param source  The source.
 * @return The value kept in the sidecar; NULL for a value out of range.
 */

const char *memory_source_str(enum memory_source source)
{
	if ((unsigned)source >= SP_ARRAY_LEN(source_values))
		return NULL;

	return source_values[source];
}

/**
 * @brief Finds the source that has this string value.
 *
 * @param value  A value such as "authorized_tool".
 * @param out    Receives the source.
 * @return false when no source has this value; *out is then untouched.
 */

bool memory_source_parse(const char *value, enum memory_source *out)
{
	size_t i;

	for (i = 0; value && i < SP_ARRAY_LEN(source_values); i++) {
		if (sp_streq(source_values[i], value)) {
			*out = (enum memory_source)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Creates a validated record.
 *
 * @param memory_id       Identifier; must start with "mem_".
 * @param content         The memory; must not be blank.
 * @param scope           What it is about.
 * @param source          Who wrote it.
 * @param provenance      Where it came from.
 * @param created_at      Creation timestamp.
 * @param updated_at      Last change timestamp.
 * @param confidence      Between zero and one; 1.0 by default.
 * @param tags            Tags, or NULL for none.
 * @param supersedes      Replaced ids, or NULL for none.
 * @param superseded_by   Replacing id, or NULL.
 * @param last_validated  Timestamp, or NULL.
 * @param active          true by default.
 * @return The record; NULL with a pending error.
 * @exception MemoryStoreError for a malformed id, a blank content or a
 *            confidence outside [0, 1].
 */

struct memory_record *memory_record_new(const char *memory_id, const char *content,
					enum memory_scope scope, enum memory_source source,
					const char *provenance, const char *created_at,
					const char *updated_at, double confidence,
					const struct sp_strv *tags,
					const struct sp_strv *supersedes,
					const char *superseded_by, const char *last_validated,
					bool active)
{
	struct memory_record *self;

	if (!sp_startswith(memory_id, "mem_") || sp_empty(sp_strip(content)))
		return static_cast<struct memory_record*>(sp_raise(&MemoryStoreError, "malformed memory record"));

	if (!(0.0 <= confidence && confidence <= 1.0))
		return static_cast<struct memory_record*>(sp_raise(&MemoryStoreError, "memory confidence must be between zero and one"));

	self = SP_NEW(struct memory_record);
	self->memory_id = memory_id;
	self->content = content;
	self->scope = scope;
	self->source = source;
	self->provenance = provenance;
	self->created_at = created_at;
	self->updated_at = updated_at;
	self->confidence = confidence;
	self->tags = tags ? sp_strv_copy(tags) : sp_strv_new();
	self->supersedes = supersedes ? sp_strv_copy(supersedes) : sp_strv_new();
	self->superseded_by = superseded_by;
	self->last_validated = last_validated;
	self->active = active;

	return self;
}

/**
 * @brief The record as a dict, enums as their string values.
 *
 * @param self  The record.
 * @return The dict.
 */

sp_val *memory_record_to_val(const struct memory_record *self)
{
	return spv_dict_of("memory_id", spv_str(self->memory_id),
			   "content", spv_str(self->content),
			   "scope", spv_str(memory_scope_str(self->scope)),
			   "source", spv_str(memory_source_str(self->source)),
			   "provenance", spv_str(self->provenance),
			   "created_at", spv_str(self->created_at),
			   "updated_at", spv_str(self->updated_at),
			   "confidence", spv_float(self->confidence),
			   "tags", spv_from_strv(self->tags),
			   "supersedes", spv_from_strv(self->supersedes),
			   "superseded_by", spv_str(self->superseded_by),
			   "last_validated", spv_str(self->last_validated),
			   "active", spv_bool(self->active),
			   NULL);
}

/**
 * @brief A dict's value under a key, or a default when the key is missing.
 *
 * @param d     The dict.
 * @param key   The key.
 * @param dflt  Returned when the key is missing.
 * @return The value (NULL for a stored null), or dflt.
 */

static const sp_val *lookup(const sp_val *d, const char *key, const sp_val *dflt)
{
	return spv_has(d, key) ? spv_get(d, key) : dflt;
}

/**
 * @brief The text form of a value, as a conversion to str gives it.
 *
 * @param value  Any value; NULL is None.
 * @return A string as it is, any other value as its literal.
 */

static const char *text_of(const sp_val *value)
{
	return spv_to_str(value);
}

/**
 * @brief Converts a value to a float as a float() conversion does.
 *
 * @param value  A number, a boolean or a numeric string.
 * @param out    Receives the number.
 * @return 0, or -1 with a pending error.
 * @exception TypeError for None, a list, a dict or an object.
 * @exception ValueError for a string that is not a number.
 */

static int float_of(const sp_val *value, double *out)
{
	switch (spv_kind(value)) {
	case SPV_BOOL:
	case SPV_INT:
	case SPV_FLOAT:
		*out = spv_as_float(value, 0.0);

		return 0;
	case SPV_STR:
		if (sp_parse_float(spv_as_str(value), out))
			return 0;

		return SP_RAISE_INT(&ValueError, "could not convert string to float: %s",
				    sp_repr(spv_as_str(value)));
	default:
		return SP_RAISE_INT(&TypeError,
				    "float() argument must be a string or a real number");
	}
}

/**
 * @brief Builds a record from a dict of its fields, with defaults for the rest.
 *
 * Shared by the reading of a sidecar entry and memory_record_from_val(): every
 * failure, whatever its type, is left pending for the caller to rename.
 *
 * @param raw           Fields to read.
 * @param memory_id     Identifier of the record.
 * @param content       The memory.
 * @param scope_dflt    Scope value when raw has none.
 * @param source_dflt   Source value when raw has none.
 * @param prov_dflt     Provenance when raw has none.
 * @param created       Creation timestamp.
 * @param updated_dflt  Last change timestamp when raw has none.
 * @return The record; NULL with a pending error.
 */

static struct memory_record *record_from_fields(const sp_val *raw, const char *memory_id,
						const char *content, const char *scope_dflt,
						const char *source_dflt, const char *prov_dflt,
						const char *created, const char *updated_dflt)
{
	const char *scope_text = text_of(lookup(raw, "scope", spv_str(scope_dflt)));
	const char *source_text, *superseded_by, *last_validated;
	struct sp_strv *tags, *supersedes;
	enum memory_scope scope;
	enum memory_source source;
	double confidence;
	bool active;

	if (!memory_scope_parse(scope_text, &scope))
		return static_cast<struct memory_record*>(sp_raise(&ValueError, "%s is not a valid MemoryScope", sp_repr(scope_text)));

	source_text = text_of(lookup(raw, "source", spv_str(source_dflt)));

	if (!memory_source_parse(source_text, &source))
		return static_cast<struct memory_record*>(sp_raise(&ValueError, "%s is not a valid MemorySource",
				sp_repr(source_text)));

	if (float_of(lookup(raw, "confidence", spv_float(1.0)), &confidence) < 0)
		return NULL;

	tags = strings(lookup(raw, "tags", spv_list()));

	if (!tags)
		return NULL;

	supersedes = strings(lookup(raw, "supersedes", spv_list()));

	if (!supersedes)
		return NULL;

	if (optional_string(lookup(raw, "superseded_by", NULL), &superseded_by) < 0)
		return NULL;

	if (optional_string(lookup(raw, "last_validated", NULL), &last_validated) < 0)
		return NULL;

	if (boolean(lookup(raw, "active", spv_bool(true)), "active", &active) < 0)
		return NULL;

	return memory_record_new(memory_id, content, scope, source,
				 text_of(lookup(raw, "provenance", spv_str(prov_dflt))), created,
				 text_of(lookup(raw, "updated_at", spv_str(updated_dflt))),
				 confidence, tags, supersedes, superseded_by, last_validated,
				 active);
}

/**
 * @brief Reads a record back from its dict.
 *
 * @param raw  A dict as memory_record_to_val() makes it; confidence, tags,
 *             supersedes, superseded_by, last_validated and active may be
 *             missing.
 * @return The record; NULL with a pending error.
 * @exception MemoryStoreError when a key is missing or a value is mistyped.
 */

struct memory_record *memory_record_from_val(const sp_val *raw)
{
	static const char *const required[] = {
		"memory_id", "content", "scope", "source", "provenance", "created_at",
		"updated_at",
	};
	struct memory_record *record;
	size_t i;

	if (!spv_is_dict(raw))
		return static_cast<struct memory_record*>(sp_raise(&MemoryStoreError, "malformed memory record"));

	for (i = 0; i < SP_ARRAY_LEN(required); i++) {
		if (!spv_has(raw, required[i]))
			return static_cast<struct memory_record*>(sp_raise(&MemoryStoreError, "malformed memory record"));
	}

	record = record_from_fields(raw, text_of(spv_get(raw, "memory_id")),
				    text_of(spv_get(raw, "content")),
				    text_of(spv_get(raw, "scope")),
				    text_of(spv_get(raw, "source")),
				    text_of(spv_get(raw, "provenance")),
				    text_of(spv_get(raw, "created_at")),
				    text_of(spv_get(raw, "updated_at")));

	if (!record) {
		if (!sp_err_is(&TypeError) && !sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return static_cast<struct memory_record*>(sp_raise(&MemoryStoreError, "malformed memory record"));
	}

	return record;
}

/**
 * @brief Creates a selection.
 *
 * @param records         The chosen records (struct memory_record *).
 * @param query           The query they were chosen for.
 * @param total_active    Active memories that were eligible.
 * @param excluded_count  Eligible memories left out.
 * @return The selection.
 */

struct memory_selection *memory_selection_new(struct sp_vec *records, const char *query,
					      int64_t total_active, int64_t excluded_count)
{
	struct memory_selection *self = SP_NEW(struct memory_selection);

	self->records = records ? records : sp_vec_new();
	self->query = query;
	self->total_active = total_active;
	self->excluded_count = excluded_count;

	return self;
}

/**
 * @brief The selection as the prompt section a turn is given.
 *
 * @param self  The selection.
 * @return The section, preceded by a blank line; "" when nothing was selected.
 */

char *memory_selection_render(const struct memory_selection *self)
{
	struct sp_strv *lines;
	size_t i;

	if (!self->records->len)
		return sp_strdup("");

	lines = sp_strv_of("## Relevant memories (durable knowledge, not task truth)", "", NULL);

	for (i = 0; i < self->records->len; i++) {
		const struct memory_record *item = static_cast<const struct memory_record*>(self->records->items[i]);

		sp_strv_push(lines, sp_fmt("- [%s] %s", sp_cpslice(item->created_at, 0, 10),
					   item->content));
	}

	return sp_cat("\n\n", sp_join("\n", lines), NULL);
}

/**
 * @brief Creates a store over a Markdown file; nothing is read or created yet.
 *
 * @param markdown_path  The Markdown file.
 * @param default_scope  Scope of the memories the sidecar says nothing about;
 *                       MEMORY_SCOPE_PROJECT by default.
 * @param metadata_path  The sidecar; NULL for `<markdown_path>.metadata.json`.
 * @param read_metadata  true by default; false reads the Markdown alone.
 * @return The store.
 */

struct markdown_memory_store *markdown_memory_store_new(const char *markdown_path,
							enum memory_scope default_scope,
							const char *metadata_path,
							bool read_metadata)
{
	struct markdown_memory_store *self = SP_NEW(struct markdown_memory_store);

	self->path = sp_path_pure(markdown_path);

	if (sp_empty(metadata_path))
		metadata_path = sp_cat(self->path, ".metadata.json", NULL);

	self->metadata_path = sp_path_pure(metadata_path);
	self->default_scope = default_scope;
	self->read_metadata = read_metadata;

	return self;
}

static sp_val *load_metadata(struct markdown_memory_store *self);
static int write_metadata(struct markdown_memory_store *self, const sp_val *value);

/**
 * @brief Every memory in the Markdown file, enriched by the sidecar where present.
 *
 * The Markdown decides what exists; the sidecar only adds what Markdown
 * cannot express. A memory with no sidecar entry is complete, just plain.
 *
 * @param self  The store.
 * @return The records (struct memory_record *) in file order, empty when the
 *         file does not exist; NULL with a pending error.
 * @exception MemoryStoreError when the Markdown cannot be read or the
 *            sidecar is malformed or of another schema.
 */

struct sp_vec *markdown_memory_store_records(struct markdown_memory_store *self)
{
	sp_val *metadata = load_metadata(self);
	const sp_val *enrichments, *raw;
	struct sp_map *occurrences;
	struct sp_vec *records;
	struct sp_strv *lines;
	struct sp_re *line_re;
	const char *text;
	size_t i;

	if (!metadata)
		return NULL;

	enrichments = lookup(metadata, "records", spv_dict());

	if (!spv_is_dict(enrichments))
		return static_cast<struct sp_vec*>(sp_raise(&MemoryStoreError, "memory metadata records must be an object"));

	records = sp_vec_new();
	occurrences = sp_map_new();

	if (!sp_fs_exists(self->path))
		return records;

	text = sp_fs_read_text(self->path);

	if (!text) {
		if (!sp_err_is(&OSError))
			return NULL;

		text = sp_err_msg();
		sp_err_clear();

		return static_cast<struct sp_vec*>(sp_raise(&MemoryStoreError, "cannot read memory Markdown: %s", text));
	}

	lines = sp_splitlines(text, false);
	line_re = sp_re_compile(LINE_RE, 0);

	for (i = 0; i < lines->len; i++) {
		struct sp_match *match = sp_re_match(line_re, lines->items[i]);
		const char *date, *content, *created, *memory_id, *key;
		struct memory_record *record;
		int64_t *count;
		int64_t occurrence;

		if (!match)
			continue;

		date = sp_match_group(match, 1);
		content = sp_strip(sp_match_group(match, 2));
		created = date ? sp_fmt("%sT00:00:00+00:00", date) : "1970-01-01T00:00:00+00:00";

		/*
		 * The id is derived from the line's content and date, so it is
		 * stable across edits elsewhere in the file. The occurrence
		 * counter keeps two identical lines on the same day apart.
		 */

		key = sp_cat(created, "\x1f", content, NULL);
		count = static_cast<int64_t*>(sp_map_get(occurrences, key));
		occurrence = count ? *count : 0;

		if (!count) {
			count = SP_NEW(int64_t);
			sp_map_set(occurrences, key, count);
		}

		*count = occurrence + 1;
		memory_id = memory_id_for(self->default_scope, created, content, occurrence);
		raw = lookup(enrichments, memory_id, spv_dict());

		if (spv_truthy(raw) && !spv_is_dict(raw))
			return static_cast<struct sp_vec*>(sp_raise(&MemoryStoreError, "metadata for %s must be an object",
					memory_id));

		/* An empty entry (null, [], 0, "") is no metadata, as a missing one is. */

		if (!spv_is_dict(raw))
			raw = spv_dict();

		record = record_from_fields(raw, memory_id, content,
					    memory_scope_str(self->default_scope),
					    memory_source_str(MEMORY_SOURCE_IMPORTED), self->path,
					    created, created);

		if (!record) {
			if (!sp_err_is(&TypeError) && !sp_err_is(&ValueError))
				return NULL;

			sp_err_clear();

			return static_cast<struct sp_vec*>(sp_raise(&MemoryStoreError, "malformed metadata for %s", memory_id));
		}

		sp_vec_push(records, record);
	}

	return records;
}

/**
 * @brief An instant as ISO 8601 in UTC, microseconds only when not zero.
 *
 * @param instant  The instant.
 * @return For example "2026-01-31T12:00:00.250000+00:00".
 */

static char *utc_isoformat(const struct timespec *instant)
{
	struct tm tm;
	char text[32];
	long micro = instant->tv_nsec / 1000;

	gmtime_r(&instant->tv_sec, &tm);
	strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%S", &tm);

	if (micro)
		return sp_fmt("%s.%06ld+00:00", text, micro);

	return sp_fmt("%s+00:00", text);
}

/**
 * @brief The items of a list without repeats and in first-seen order.
 *
 * @param items  The list; NULL is empty.
 * @param strip  Strip each item and drop the blank ones first.
 * @return The new list.
 */

static struct sp_strv *unique(const struct sp_strv *items, bool strip)
{
	struct sp_strv *result = sp_strv_new();
	struct sp_set *seen = sp_set_new();
	size_t i;

	for (i = 0; items && i < items->len; i++) {
		const char *item = items->items[i];

		if (strip) {
			if (sp_empty(sp_strip(item)))
				continue;

			item = sp_strip(item);
		}

		if (sp_set_add(seen, item))
			sp_strv_push(result, item);
	}

	return result;
}

/**
 * @brief The sidecar half of a record: everything the Markdown cannot say.
 *
 * The id, the content and the creation date come from the Markdown line
 * itself, so storing them again would create a second source of truth that
 * could disagree with it.
 *
 * @param record  The record.
 * @return The dict kept in the sidecar.
 */

static sp_val *enrichment(const struct memory_record *record)
{
	sp_val *value = memory_record_to_val(record);

	spv_pop_key(value, "memory_id");
	spv_pop_key(value, "content");
	spv_pop_key(value, "created_at");

	return value;
}

/**
 * @brief Appends one memory to the Markdown and records its metadata beside it.
 *
 * Superseded memories stay in the Markdown but are marked inactive in the
 * sidecar. A failed sidecar write loses enrichment, never the memory itself.
 *
 * @param self     The store.
 * @param content  The memory: one non-empty line once stripped.
 * @param opts     The optional arguments; NULL for the defaults.
 * @return The new record; NULL with a pending error.
 * @exception MemoryStoreError for an empty or multi-line content, an unknown
 *            superseded id, or an unreadable store.
 * @exception OSError when the Markdown or the sidecar cannot be written.
 */

struct memory_record *markdown_memory_store_add(struct markdown_memory_store *self,
						const char *content,
						const struct markdown_memory_store_add_opts *opts)
{
	static const struct markdown_memory_store_add_opts defaults = {};
	const char *created, *date, *day_start, *memory_id, *provenance;
	struct memory_record *record;
	struct timespec instant;
	struct sp_map *known;
	struct sp_vec *existing;
	sp_val *metadata, *entries;
	enum memory_scope scope;
	enum memory_source source;
	int64_t occurrence = 0;
	double confidence;
	size_t i;

	if (!opts)
		opts = &defaults;

	/*
	 * One line, because that is what the Markdown format is: a bullet
	 * list a person can read and edit by hand.
	 */

	content = sp_strip(sp_or(content, ""));

	if (sp_empty(content) || strchr(content, '\n'))
		return static_cast<struct memory_record*>(sp_raise(&MemoryStoreError, "memory content must be one non-empty line"));

	if (opts->now)
		instant = *opts->now;
	else
		clock_gettime(CLOCK_REALTIME, &instant);

	created = utc_isoformat(&instant);
	date = sp_slice(created, 0, 10);
	day_start = sp_fmt("%sT00:00:00+00:00", date);
	scope = opts->scope ? *opts->scope : self->default_scope;
	source = opts->source ? *opts->source : MEMORY_SOURCE_USER;
	provenance = opts->provenance ? opts->provenance : "explicit";
	confidence = opts->confidence ? spv_as_float(opts->confidence, 1.0) : 1.0;
	existing = markdown_memory_store_records(self);

	if (!existing)
		return NULL;

	for (i = 0; i < existing->len; i++) {
		const struct memory_record *item = static_cast<const struct memory_record*>(existing->items[i]);

		if (sp_streq(sp_cpslice(item->created_at, 0, 10), date) &&
		    sp_streq(item->content, content))
			occurrence++;
	}

	memory_id = memory_id_for(scope, day_start, content, occurrence);
	record = memory_record_new(memory_id, content, scope, source, provenance, day_start,
				   created, confidence, unique(opts->tags, true),
				   unique(opts->supersedes, false), NULL, created, true);

	if (!record)
		return NULL;

	/*
	 * Checked before anything is written: superseding a memory that does
	 * not exist would leave the sidecar pointing at nothing.
	 */

	known = sp_map_new();

	for (i = 0; i < existing->len; i++) {
		struct memory_record *item = static_cast<struct memory_record*>(existing->items[i]);

		sp_map_set(known, item->memory_id, item);
	}

	for (i = 0; i < record->supersedes->len; i++) {
		if (!sp_map_has(known, record->supersedes->items[i]))
			return static_cast<struct memory_record*>(sp_raise(&MemoryStoreError, "unknown superseded memory: %s",
					record->supersedes->items[i]));
	}

	if (sp_fs_mkdir(sp_path_parent(self->path), 0777, true, true) < 0)
		return NULL;

	if (sp_fs_append_text(self->path, sp_fmt("- [%s] %s\n", date, content)) < 0)
		return NULL;

	metadata = load_metadata(self);

	if (!metadata)
		return NULL;

	entries = spv_copy(lookup(metadata, "records", spv_dict()));

	if (!spv_is_dict(entries))
		return static_cast<struct memory_record*>(sp_raise(&TypeError, "cannot convert dictionary update sequence element #0"
				" to a sequence"));

	spv_set(entries, memory_id, enrichment(record));

	/*
	 * Superseded memories stay in the Markdown, since they are still part
	 * of the record, but are marked inactive so selection stops offering
	 * them.
	 */

	for (i = 0; i < record->supersedes->len; i++) {
		const char *old_id = record->supersedes->items[i];
		struct memory_record *old = static_cast<struct memory_record*>(sp_map_get(known, old_id));
		struct memory_record *changed = SP_NEW(struct memory_record);

		*changed = *old;
		changed->active = false;
		changed->superseded_by = memory_id;
		changed->updated_at = created;
		spv_set(entries, old_id, enrichment(changed));
	}

	if (write_metadata(self, spv_dict_of("schema_version",
					     spv_int(MEMORY_STORE_SCHEMA_VERSION),
					     "records", entries, NULL)) < 0)
		return NULL;

	return record;
}

/**
 * @brief A candidate of a selection with what orders it.
 */

struct scored_memory {
	double score;
	int64_t position;
	struct memory_record *item;
};

/**
 * @brief Orders candidates by score, then later position, then id.
 *
 * @param a    First candidate.
 * @param b    Second candidate.
 * @param ctx  Unused.
 * @return Negative when a comes first, positive when b does, 0 when equal.
 */

static int compare_scored(const void *a, const void *b, void *ctx)
{
	const struct scored_memory *x = static_cast<const struct scored_memory*>(a), *y = static_cast<const struct scored_memory*>(b);

	if (x->score != y->score)
		return x->score > y->score ? -1 : 1;

	if (x->position != y->position)
		return x->position > y->position ? -1 : 1;

	return strcmp(x->item->memory_id, y->item->memory_id);
}

/**
 * @brief The memories worth injecting for a query, most relevant first.
 *
 * With a query only matching memories are offered; without one everything
 * active is eligible and file order decides.
 *
 * @param self      The store.
 * @param query     The request text; NULL or "" for no query.
 * @param scopes    Scopes allowed; NULL allows every scope.
 * @param n_scopes  Number of scopes; with a non-NULL scopes, 0 allows none.
 * @param limit     Most records to return; 12 by default, at least 1.
 * @return The selection; NULL with a pending error.
 * @exception MemoryStoreError when limit is below 1 or the store is unreadable.
 */

struct memory_selection *markdown_memory_store_select(struct markdown_memory_store *self,
						      const char *query,
						      const enum memory_scope *scopes,
						      size_t n_scopes, int64_t limit)
{
	struct sp_vec *all, *active, *scored, *selected;
	struct sp_set *terms;
	size_t i, j;

	if (limit < 1)
		return static_cast<struct memory_selection*>(sp_raise(&MemoryStoreError, "memory selection limit must be positive"));

	all = markdown_memory_store_records(self);

	if (!all)
		return NULL;

	active = sp_vec_new();

	for (i = 0; i < all->len; i++) {
		struct memory_record *item = static_cast<struct memory_record*>(all->items[i]);
		bool allowed = !scopes;

		for (j = 0; scopes && j < n_scopes; j++)
			allowed = allowed || scopes[j] == item->scope;

		if (item->active && !item->superseded_by && allowed)
			sp_vec_push(active, item);
	}

	query = sp_or(query, "");
	terms = terms_of(query);
	scored = sp_vec_new();

	for (i = 0; i < active->len; i++) {
		struct memory_record *item = static_cast<struct memory_record*>(active->items[i]);
		struct sp_strv *words = sp_strv_of(item->content, NULL);
		struct scored_memory *entry;
		size_t overlap;

		sp_strv_extend(words, item->tags);
		overlap = sp_set_len(sp_set_intersection(terms, terms_of(sp_join(" ", words))));

		/*
		 * With a query, only matching memories are offered; without
		 * one, everything is eligible and file order decides.
		 */

		if (sp_set_len(terms) && overlap == 0)
			continue;

		/*
		 * Term overlap dominates, confidence breaks ties among equal
		 * matches, and position gives later memories a slight edge.
		 */

		entry = SP_NEW(struct scored_memory);
		entry->score = (double)overlap * 100 + item->confidence * 10 +
			       (double)i / (double)(active->len > 1 ? active->len : 1);
		entry->position = (int64_t)i;
		entry->item = item;
		sp_vec_push(scored, entry);
	}

	sp_vec_sort(scored, compare_scored, NULL);
	selected = sp_vec_new();

	for (i = 0; i < scored->len && (int64_t)i < limit; i++)
		sp_vec_push(selected, ((struct scored_memory *)scored->items[i])->item);

	return memory_selection_new(selected, query, (int64_t)active->len,
				    (int64_t)(active->len - selected->len));
}

/**
 * @brief Number of memories in the Markdown file.
 *
 * @param self  The store.
 * @return The count; -1 with a pending error.
 * @exception MemoryStoreError as markdown_memory_store_records().
 */

int64_t markdown_memory_store_count(struct markdown_memory_store *self)
{
	struct sp_vec *records = markdown_memory_store_records(self);

	if (!records)
		return -1;

	return (int64_t)records->len;
}

/**
 * @brief The sidecar, or an empty one when it is ignored or absent.
 *
 * @param self  The store.
 * @return The sidecar dict; NULL with a pending error.
 * @exception MemoryStoreError when the sidecar cannot be read, is not JSON,
 *            or is of another schema.
 */

static sp_val *load_metadata(struct markdown_memory_store *self)
{
	const char *text;
	sp_val *raw;

	if (!self->read_metadata || !sp_fs_exists(self->metadata_path))
		return spv_dict_of("schema_version", spv_int(MEMORY_STORE_SCHEMA_VERSION),
				   "records", spv_dict(), NULL);

	text = sp_fs_read_text(self->metadata_path);

	if (!text) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&MemoryStoreError, "malformed memory metadata"));
	}

	raw = sp_json_loads(text);

	if (sp_err()) {
		if (!sp_err_is(&JSONDecodeError))
			return NULL;

		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&MemoryStoreError, "malformed memory metadata"));
	}

	if (!spv_is_dict(raw) ||
	    !spv_eq(spv_get(raw, "schema_version"), spv_int(MEMORY_STORE_SCHEMA_VERSION)))
		return static_cast<sp_val*>(sp_raise(&MemoryStoreError, "unsupported memory metadata schema"));

	return raw;
}

/**
 * @brief Replaces the sidecar atomically with a new value.
 *
 * The Markdown has already been appended to when this runs, so a failed
 * sidecar write loses enrichment, never the memory itself.
 *
 * @param self   The store.
 * @param value  The whole sidecar.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the file cannot be written.
 */

static int write_metadata(struct markdown_memory_store *self, const sp_val *value)
{
	struct sp_atomic_opts opts = { 0 };
	char *text;

	if (sp_fs_mkdir(sp_path_parent(self->metadata_path), 0777, true, true) < 0)
		return -1;

	text = sp_json_dumps_ex(value, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, 2);

	if (!text)
		return -1;

	opts.prefix = sp_fmt(".%s.", sp_path_name(self->metadata_path));

	return sp_fs_write_text_atomic(self->metadata_path, sp_cat(text, "\n", NULL), &opts);
}

/**
 * @brief The identifier of a memory: a digest of its scope, day, content and rank.
 *
 * @param scope       Scope of the memory.
 * @param created     Day timestamp of the memory.
 * @param content     The memory.
 * @param occurrence  How many identical lines precede it on that day.
 * @return "mem_" and 24 hexadecimal digits.
 */

static const char *memory_id_for(enum memory_scope scope, const char *created,
				 const char *content, int64_t occurrence)
{
	struct sp_hash *hash = sp_hash_new(SP_HASH_SHA256);

	sp_hash_update_str(hash, memory_scope_str(scope));
	sp_hash_update(hash, "", 1);
	sp_hash_update_str(hash, created);
	sp_hash_update(hash, "", 1);
	sp_hash_update_str(hash, content);
	sp_hash_update(hash, "", 1);
	sp_hash_update_str(hash, sp_int_str(occurrence));

	return sp_cat("mem_", sp_slice(sp_hash_hexdigest(hash), 0, 24), NULL);
}

/**
 * @brief The case-folded words of at least two characters of a text.
 *
 * @param value  The text.
 * @return The set of terms.
 */

static struct sp_set *terms_of(const char *value)
{
	static struct sp_re *term_re;
	struct sp_strv *found;
	struct sp_set *result = sp_set_new();
	size_t i;

	if (!term_re)
		term_re = sp_re_compile(TERM_RE, SP_RE_U);

	found = sp_re_findall(term_re, value);

	for (i = 0; found && i < found->len; i++)
		sp_set_add(result, sp_casefold(found->items[i]));

	return result;
}

/**
 * @brief Checks that a sidecar value is a list of strings.
 *
 * @param value  The value.
 * @return The strings; NULL with a pending error.
 * @exception MemoryStoreError when value is not a list of strings.
 */

static struct sp_strv *strings(const sp_val *value)
{
	const sp_val *item;

	if (!spv_is_list(value))
		return static_cast<struct sp_strv*>(sp_raise(&MemoryStoreError, "memory metadata sequence must contain strings"));

	SPV_LIST_FOREACH(value, item) {
		if (!spv_is_str(item))
			return static_cast<struct sp_strv*>(sp_raise(&MemoryStoreError,
					"memory metadata sequence must contain strings"));
	}

	return spv_to_strv(value);
}

/**
 * @brief Checks that a sidecar value is a string or null.
 *
 * @param value  The value.
 * @param out    Receives the string, or NULL for null.
 * @return 0, or -1 with a pending error.
 * @exception MemoryStoreError for any other value.
 */

static int optional_string(const sp_val *value, const char **out)
{
	if (!value) {
		*out = NULL;

		return 0;
	}

	if (!spv_is_str(value))
		return SP_RAISE_INT(&MemoryStoreError,
				    "memory metadata value must be a string or null");

	*out = spv_as_str(value);

	return 0;
}

/**
 * @brief Checks that a sidecar value is a boolean.
 *
 * @param value  The value.
 * @param name   Name of the field, for the message.
 * @param out    Receives the boolean.
 * @return 0, or -1 with a pending error.
 * @exception MemoryStoreError for any other value.
 */

static int boolean(const sp_val *value, const char *name, bool *out)
{
	if (!spv_is_bool(value))
		return SP_RAISE_INT(&MemoryStoreError, "memory metadata %s must be boolean", name);

	*out = spv_truthy(value);

	return 0;
}
