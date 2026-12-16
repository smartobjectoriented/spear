/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Workspace knowledge: what SPEAR has been told, or has verified, about a
 * workspace, kept across sessions.
 *
 * It is descriptive and nothing more: never a rule, configuration,
 * normative evidence or conversation, and it never grants a permission.
 * Storage is SQLite under SPEAR's state root.
 */

#include <client/state/workspace_knowledge.h>

#include <time.h>

#include <client/harness/host_commands.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <common/sp_sql.h>
#include <client/state/state_paths.h>

SP_EXC_DEFINE(KnowledgeError, ValueError);
SP_EXC_DEFINE(RealStateInTest, RuntimeError);

static const char *const kind_values[] = {
	"PROJECT_FACT", /* KIND_PROJECT_FACT */
	"ARCHITECTURE_FACT", /* KIND_ARCHITECTURE_FACT */
	"BUILD_FACT", /* KIND_BUILD_FACT */
	"COMPONENT_RELATION", /* KIND_COMPONENT_RELATION */
	"DECISION", /* KIND_DECISION */
	"COMMAND_KNOWLEDGE", /* KIND_COMMAND_KNOWLEDGE */
};
static_assert(KIND_PROJECT_FACT == 0 && KIND_ARCHITECTURE_FACT == 1 &&
	      KIND_BUILD_FACT == 2 && KIND_COMPONENT_RELATION == 3 && KIND_DECISION == 4 &&
	      KIND_COMMAND_KNOWLEDGE == 5,
	      "the table follows the order of its enum");

static const char *const provenance_values[] = {
	"USER_CONFIRMED", /* PROVENANCE_USER_CONFIRMED */
	"PROJECT_SOURCE", /* PROVENANCE_PROJECT_SOURCE */
	"TOOL_OBSERVATION", /* PROVENANCE_TOOL_OBSERVATION */
	"EXTERNAL_CAPABILITY", /* PROVENANCE_EXTERNAL_CAPABILITY */
	"IMPORTED", /* PROVENANCE_IMPORTED */
	"MODEL_DERIVED", /* PROVENANCE_MODEL_DERIVED */
};
static_assert(PROVENANCE_USER_CONFIRMED == 0 && PROVENANCE_PROJECT_SOURCE == 1 &&
	      PROVENANCE_TOOL_OBSERVATION == 2 && PROVENANCE_EXTERNAL_CAPABILITY == 3 &&
	      PROVENANCE_IMPORTED == 4 && PROVENANCE_MODEL_DERIVED == 5,
	      "the table follows the order of its enum");

static const char *const verification_values[] = {
	"UNVERIFIED", /* WORKSPACE_KNOWLEDGE_VERIFICATION_UNVERIFIED */
	"OBSERVED", /* WORKSPACE_KNOWLEDGE_VERIFICATION_OBSERVED */
	"SOURCE_VERIFIED", /* WORKSPACE_KNOWLEDGE_VERIFICATION_SOURCE_VERIFIED */
	"USER_CONFIRMED", /* WORKSPACE_KNOWLEDGE_VERIFICATION_USER_CONFIRMED */
};
static_assert(WORKSPACE_KNOWLEDGE_VERIFICATION_UNVERIFIED == 0 &&
	      WORKSPACE_KNOWLEDGE_VERIFICATION_OBSERVED == 1 &&
	      WORKSPACE_KNOWLEDGE_VERIFICATION_SOURCE_VERIFIED == 2 &&
	      WORKSPACE_KNOWLEDGE_VERIFICATION_USER_CONFIRMED == 3,
	      "the table follows the order of its enum");

static const char *const lifecycle_values[] = {
	"PROPOSED", /* LIFECYCLE_PROPOSED */
	"ACTIVE", /* LIFECYCLE_ACTIVE */
	"STALE", /* LIFECYCLE_STALE */
	"REVOKED", /* LIFECYCLE_REVOKED */
};
static_assert(LIFECYCLE_PROPOSED == 0 && LIFECYCLE_ACTIVE == 1 && LIFECYCLE_STALE == 2 &&
	      LIFECYCLE_REVOKED == 3,
	      "the table follows the order of its enum");

/**
 * @brief Looks a value up in a table of enum strings.
 *
 * @param values  The table, indexed by the enum.
 * @param n       Number of entries.
 * @param value   The string to find.
 * @return The index, or -1 when absent.
 */

static int enum_index(const char *const *values, size_t n, const char *value)
{
	size_t i;

	for (i = 0; value && i < n; i++) {
		if (sp_streq(values[i], value))
			return (int)i;
	}

	return -1;
}

/**
 * @brief The string value of a kind, e.g. "PROJECT_FACT".
 *
 * @param kind  The kind.
 * @return The stored value; NULL for a value out of range.
 */

const char *kind_str(enum kind kind)
{
	return (unsigned)kind < SP_ARRAY_LEN(kind_values) ? kind_values[kind] : NULL;
}

/**
 * @brief Finds the kind that has this string value.
 *
 * @param value  A value such as "BUILD_FACT".
 * @param out    Receives the kind.
 * @return false when no kind has this value; *out is then untouched.
 */

bool kind_parse(const char *value, enum kind *out)
{
	int i = enum_index(kind_values, SP_ARRAY_LEN(kind_values), value);

	if (i < 0)
		return false;

	*out = (enum kind)i;

	return true;
}

/**
 * @brief The string value of a provenance, e.g. "USER_CONFIRMED".
 *
 * @param provenance  The provenance.
 * @return The stored value; NULL for a value out of range.
 */

const char *provenance_str(enum provenance provenance)
{
	if ((unsigned)provenance >= SP_ARRAY_LEN(provenance_values))
		return NULL;

	return provenance_values[provenance];
}

/**
 * @brief Finds the provenance that has this string value.
 *
 * @param value  A value such as "MODEL_DERIVED".
 * @param out    Receives the provenance.
 * @return false when no provenance has this value; *out is then untouched.
 */

bool provenance_parse(const char *value, enum provenance *out)
{
	int i = enum_index(provenance_values, SP_ARRAY_LEN(provenance_values), value);

	if (i < 0)
		return false;

	*out = (enum provenance)i;

	return true;
}

/**
 * @brief The string value of a verification, e.g. "SOURCE_VERIFIED".
 *
 * @param verification  The verification.
 * @return The stored value; NULL for a value out of range.
 */

const char *workspace_knowledge_verification_str(
	enum workspace_knowledge_verification verification)
{
	if ((unsigned)verification >= SP_ARRAY_LEN(verification_values))
		return NULL;

	return verification_values[verification];
}

/**
 * @brief Finds the verification that has this string value.
 *
 * @param value  A value such as "OBSERVED".
 * @param out    Receives the verification.
 * @return false when no verification has this value; *out is then untouched.
 */

bool workspace_knowledge_verification_parse(const char *value,
					    enum workspace_knowledge_verification *out)
{
	int i = enum_index(verification_values, SP_ARRAY_LEN(verification_values), value);

	if (i < 0)
		return false;

	*out = (enum workspace_knowledge_verification)i;

	return true;
}

/**
 * @brief The string value of a lifecycle, e.g. "ACTIVE".
 *
 * @param lifecycle  The lifecycle.
 * @return The stored value; NULL for a value out of range.
 */

const char *lifecycle_str(enum lifecycle lifecycle)
{
	if ((unsigned)lifecycle >= SP_ARRAY_LEN(lifecycle_values))
		return NULL;

	return lifecycle_values[lifecycle];
}

/**
 * @brief Finds the lifecycle that has this string value.
 *
 * @param value  A value such as "STALE".
 * @param out    Receives the lifecycle.
 * @return false when no lifecycle has this value; *out is then untouched.
 */

bool lifecycle_parse(const char *value, enum lifecycle *out)
{
	int i = enum_index(lifecycle_values, SP_ARRAY_LEN(lifecycle_values), value);

	if (i < 0)
		return false;

	*out = (enum lifecycle)i;

	return true;
}

/**
 * @brief Provenances that can never make a record active on their own word.
 *
 * @return The string values of those provenances.
 */

const Set *workspace_knowledge_propose_only(void)
{
	static Set *set;

	if (!set)
		set = Set::of("MODEL_DERIVED", "EXTERNAL_CAPABILITY", "TOOL_OBSERVATION",
				"IMPORTED", NULL);

	return set;
}

/**
 * @brief Creates a source reference.
 *
 * @param kind     "file", "command" or "capability".
 * @param locator  What to look at again.
 * @param digest   Content digest; NULL for "".
 * @param line     An int, or NULL.
 * @param quote    Quoted evidence; NULL for "".
 * @return The reference.
 */

SourceRef *SourceRef::create(const char *kind, const char *locator, const char *digest,
				     sp_val *line, const char *quote)
{
	SourceRef *self = SP_NEW(SourceRef);

	self->kind = kind;
	self->locator = locator;
	self->digest = digest ? digest : "";
	self->line = line;
	self->quote = quote ? quote : "";

	return self;
}

/**
 * @brief The reference as a dict, without its empty and absent fields.
 *
 * @return The dict.
 */

sp_val *SourceRef::to_val() const
{
	sp_val *result = spv_dict();

	if (!sp_empty(this->kind))
		spv_set_str(result, "kind", this->kind);

	if (!sp_empty(this->locator))
		spv_set_str(result, "locator", this->locator);

	if (!sp_empty(this->digest))
		spv_set_str(result, "digest", this->digest);

	if (this->line && !(spv_is_str(this->line) && sp_empty(spv_as_str(this->line))))
		spv_set(result, "line", spv_copy(this->line));

	if (!sp_empty(this->quote))
		spv_set_str(result, "quote", this->quote);

	return result;
}

/**
 * @brief A copy of a source reference, to change one field of it.
 *
 * @param source  The reference.
 * @return The copy.
 */

static SourceRef *source_ref_copy(const SourceRef *source)
{
	SourceRef *copy = SP_NEW(SourceRef);

	*copy = *source;

	return copy;
}

/**
 * @brief Creates a record at version 1, without tags, paths, sources or dates.
 *
 * @param record_id     Stable identifier.
 * @param workspace_id  Workspace the record describes.
 * @param kind          What it is.
 * @param subject       What it is about.
 * @param statement     What it says.
 * @param provenance    Where it came from.
 * @param verification  How it is known.
 * @param lifecycle     Where it stands.
 * @return The record.
 */

Record *Record::create(const char *record_id, const char *workspace_id, enum kind kind,
			      const char *subject, const char *statement,
			      enum provenance provenance,
			      enum workspace_knowledge_verification verification,
			      enum lifecycle lifecycle)
{
	Record *self = SP_NEW(Record);

	self->record_id = record_id;
	self->workspace_id = workspace_id;
	self->kind = kind;
	self->subject = subject;
	self->statement = statement;
	self->provenance = provenance;
	self->verification = verification;
	self->lifecycle = lifecycle;
	self->tags = Strv::create();
	self->paths = Strv::create();
	self->sources = Vec::create();
	self->version = 1;
	self->created_at = "";
	self->updated_at = "";
	self->reason = "";

	return self;
}

/**
 * @brief A copy of a record, to change some of its fields.
 *
 * @param record  The record.
 * @return The copy; its lists are shared until replaced.
 */

static Record *record_copy(const Record *record)
{
	Record *copy = SP_NEW(Record);

	*copy = *record;

	return copy;
}

/**
 * @brief The sources of a record as dicts.
 *
 * @param sources  SourceRef *.
 * @return The list of dicts.
 */

static sp_val *sources_to_val(const Vec *sources)
{
	sp_val *result = spv_list();
	size_t i;

	for (i = 0; i < sources->len; i++)
		spv_append(result, (static_cast<const SourceRef*>(sources->items[i]))->to_val());

	return result;
}

/**
 * @brief A short digest of what the record says and rests on.
 *
 * @return 16 hexadecimal digits.
 */

char *Record::fingerprint() const
{
	sp_val *value = spv_list_of(4, spv_str(kind_str(this->kind)), spv_str(this->subject),
				    spv_str(this->statement), sources_to_val(this->sources));
	char *text = sp_json_dumps_ex(value, SP_JSON_SORT_KEYS, -1);

	return sp_slice(sp_sha256_hex(text), 0, 16);
}

/**
 * @brief The record as the dict stored in the database, fingerprint included.
 *
 * @return The dict.
 */

sp_val *Record::to_val() const
{
	sp_val *data = spv_dict();

	spv_set_str(data, "record_id", this->record_id);
	spv_set_str(data, "workspace_id", this->workspace_id);
	spv_set_str(data, "kind", kind_str(this->kind));
	spv_set_str(data, "subject", this->subject);
	spv_set_str(data, "statement", this->statement);
	spv_set_str(data, "provenance", provenance_str(this->provenance));
	spv_set_str(data, "verification", workspace_knowledge_verification_str(this->verification));
	spv_set_str(data, "lifecycle", lifecycle_str(this->lifecycle));
	spv_set(data, "tags", spv_from_strv(this->tags));
	spv_set(data, "paths", spv_from_strv(this->paths));
	spv_set(data, "sources", sources_to_val(this->sources));
	spv_set_int(data, "version", this->version);
	spv_set_str(data, "created_at", this->created_at);
	spv_set_str(data, "updated_at", this->updated_at);
	spv_set_str(data, "reason", this->reason);
	spv_set_str(data, "fingerprint", this->fingerprint());

	return data;
}

/**
 * @brief Reads a source reference back from its dict.
 *
 * @param raw  The dict: kind and locator required, digest, line and quote optional.
 * @return The reference; NULL with a pending error.
 * @exception TypeError for a missing required field or an unknown one.
 */

static SourceRef *source_ref_from_val(const sp_val *raw)
{
	static const char *const known[] = { "kind", "locator", "digest", "line", "quote" };
	Strv *keys;
	size_t i, k;

	if (!spv_is_dict(raw))
		return static_cast<SourceRef*>(sp_raise(&TypeError, "argument after ** must be a mapping"));

	keys = spv_keys(raw);

	for (k = 0; k < keys->len; k++) {
		const char *key = keys->items[k];
		bool found = false;

		for (i = 0; i < SP_ARRAY_LEN(known); i++)
			found = found || sp_streq(known[i], key);

		if (!found)
			return static_cast<SourceRef*>(sp_raise(&TypeError,
					"SourceRef.__init__() got an unexpected keyword argument '%s'",
					key));
	}

	if (!spv_has(raw, "kind") || !spv_has(raw, "locator"))
		return static_cast<SourceRef*>(sp_raise(&TypeError, "SourceRef.__init__() missing a required argument"));

	return SourceRef::create(spv_as_str(spv_get(raw, "kind")),
			      spv_as_str(spv_get(raw, "locator")),
			      spv_has(raw, "digest") ? spv_as_str(spv_get(raw, "digest")) : "",
			      spv_get(raw, "line"),
			      spv_has(raw, "quote") ? spv_as_str(spv_get(raw, "quote")) : "");
}

/**
 * @brief Reads a list field of a stored record; null or missing is empty.
 *
 * @param data  The record's dict.
 * @param key   The field.
 * @return The strings.
 */

static Strv *strv_field(const sp_val *data, const char *key)
{
	Strv *result = Strv::create();
	const sp_val *item;
	const sp_val *list = spv_get(data, key);

	if (!spv_is_list(list))
		return result;

	SPV_LIST_FOREACH(list, item)
		result->push(spv_to_str(item));

	return result;
}

/**
 * @brief Reads a record back from its stored dict.
 *
 * @param data  A dict as Record::to_val() makes it; the fingerprint is ignored.
 * @return The record; NULL with a pending error.
 * @exception KeyError when kind, provenance, verification or lifecycle is missing.
 * @exception ValueError when one of them has an unknown value.
 * @exception TypeError when a required field is missing or a field is unknown.
 */

Record *Record::from_val(const sp_val *data)
{
	static const char *const known[] = {
		"record_id", "workspace_id", "kind", "subject", "statement", "provenance",
		"verification", "lifecycle", "tags", "paths", "sources", "version",
		"created_at", "updated_at", "reason", "fingerprint",
	};
	static const char *const required[] = {
		"record_id", "workspace_id", "subject", "statement",
	};
	static const char *const enums[] = { "kind", "provenance", "verification", "lifecycle" };
	enum workspace_knowledge_verification verification;
	enum provenance provenance;
	enum lifecycle lifecycle;
	enum kind kind;
	Record *record;
	const sp_val *sources, *item;
	Strv *keys;
	size_t i, k;

	if (!spv_is_dict(data))
		return static_cast<Record*>(sp_raise(&TypeError, "the stored record is not an object"));

	for (i = 0; i < SP_ARRAY_LEN(enums); i++) {
		if (!spv_has(data, enums[i]))
			return static_cast<Record*>(sp_raise(&KeyError, "'%s'", enums[i]));
	}

	if (!kind_parse(spv_as_str(spv_get(data, "kind")), &kind))
		return static_cast<Record*>(sp_raise(&ValueError, "%s is not a valid Kind",
				spv_repr(spv_get(data, "kind"))));

	if (!provenance_parse(spv_as_str(spv_get(data, "provenance")), &provenance))
		return static_cast<Record*>(sp_raise(&ValueError, "%s is not a valid Provenance",
				spv_repr(spv_get(data, "provenance"))));

	if (!workspace_knowledge_verification_parse(spv_as_str(spv_get(data, "verification")),
						    &verification))
		return static_cast<Record*>(sp_raise(&ValueError, "%s is not a valid Verification",
				spv_repr(spv_get(data, "verification"))));

	if (!lifecycle_parse(spv_as_str(spv_get(data, "lifecycle")), &lifecycle))
		return static_cast<Record*>(sp_raise(&ValueError, "%s is not a valid Lifecycle",
				spv_repr(spv_get(data, "lifecycle"))));

	keys = spv_keys(data);

	for (k = 0; k < keys->len; k++) {
		const char *key = keys->items[k];
		bool found = false;

		for (i = 0; i < SP_ARRAY_LEN(known); i++)
			found = found || sp_streq(known[i], key);

		if (!found)
			return static_cast<Record*>(sp_raise(&TypeError,
					"Record.__init__() got an unexpected keyword argument '%s'",
					key));
	}

	for (i = 0; i < SP_ARRAY_LEN(required); i++) {
		if (!spv_has(data, required[i]))
			return static_cast<Record*>(sp_raise(&TypeError,
					"Record.__init__() missing 1 required positional argument:"
					" '%s'", required[i]));
	}

	record = Record::create(spv_as_str(spv_get(data, "record_id")),
			    spv_as_str(spv_get(data, "workspace_id")), kind,
			    spv_as_str(spv_get(data, "subject")),
			    spv_as_str(spv_get(data, "statement")), provenance, verification,
			    lifecycle);
	record->tags = strv_field(data, "tags");
	record->paths = strv_field(data, "paths");
	sources = spv_get(data, "sources");

	if (spv_is_list(sources)) {
		SPV_LIST_FOREACH(sources, item) {
			SourceRef *source = source_ref_from_val(item);

			if (!source)
				return NULL;

			record->sources->push(source);
		}
	}

	if (spv_has(data, "version"))
		record->version = spv_as_int(spv_get(data, "version"), 1);

	if (spv_has(data, "created_at"))
		record->created_at = sp_or(spv_as_str(spv_get(data, "created_at")), "");

	if (spv_has(data, "updated_at"))
		record->updated_at = sp_or(spv_as_str(spv_get(data, "updated_at")), "");

	if (spv_has(data, "reason"))
		record->reason = sp_or(spv_as_str(spv_get(data, "reason")), "");

	return record;
}

/**
 * @brief Tells whether a statement reads as an instruction rather than a description.
 *
 * Read from the opening words and kept narrow: "the build uses make" is a
 * fact, "always run make" is a rule.
 *
 * @param statement  The statement; NULL reads as "".
 * @return true for an instruction.
 */

bool workspace_knowledge_instruction(const char *statement)
{
	/*
	 * An instruction says what to do, knowledge says what is. Read from
	 * the opening words and kept narrow: "the build uses make" is a fact,
	 * "always run make" is a rule.
	 */

	static Re *re;

	if (!re)
		re = Re::compile("^\\s*(?:please\\s+)?(?:always|never|do\\s+not|don'?t|must|"
				   "make\\s+sure|ensure|avoid|remember\\s+to|use|run|prefer|keep|"
				   "stop|should|you\\s+(?:must|should))\\b", SP_RE_I);

	return re->match(sp_or(statement, "")) != NULL;
}

/**
 * @brief Tells whether a statement describes a moment rather than the workspace.
 *
 * @param statement  The statement; NULL reads as "".
 * @return true for a guess, the state of this session, or a passing event.
 */

bool workspace_knowledge_transient(const char *statement)
{
	/*
	 * What holds for a moment, not for the workspace: a guess, the state
	 * of this session, how someone feels. Structural and narrow.
	 */

	static Re *re;

	if (!re)
		re = Re::compile("^\\s*(?:i\\s+(?:think|believe|guess|suspect)|maybe|perhaps|"
				   "it\\s+seems)\\b"
				   "|\\b(?:this|the\\s+current)\\s+(?:session|conversation|chat)\\b"
				   "|\\bturn\\s+\\d+\\b|\\bright\\s+now\\b"
				   "|\\bjust\\s+(?:now|failed|happened)\\b"
				   "|\\b(?:last|previous)\\s+(?:command|run|attempt)\\b"
				   "|\\bfailed\\s+once\\b"
				   "|\\bthe\\s+user\\s+(?:is|was|seems|feels)\\b", SP_RE_I);

	return re->search(sp_or(statement, "")) != NULL;
}

/**
 * @brief The words of a text, lower-cased and joined by single spaces.
 *
 * @param text  The text; NULL reads as "".
 * @return The words.
 */

static char *words_of(const char *text)
{
	Strv *found = Re::findall_p("\\w+", 0, sp_lower(sp_or(text, "")));

	return sp_join(" ", found ? found : Strv::create());
}

/**
 * @brief Lower-cases a text and keeps its words, dots, slashes and dashes.
 *
 * @param text  The text; NULL reads as "".
 * @return The kept runs joined by single spaces.
 */

char *workspace_knowledge_normalise(const char *text)
{
	char *spaced = Re::sub_p("[^\\w./-]+", 0, " ", sp_lower(sp_or(text, "")), 0);

	return sp_join(" ", sp_split(spaced, NULL));
}

/**
 * @brief The current UTC time to the second, ISO 8601 with a "Z".
 *
 * @return For example "2026-01-31T12:00:00Z".
 */

static char *now_text(void)
{
	time_t now = time(NULL);
	struct tm tm;
	char text[32];

	gmtime_r(&now, &tm);
	strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &tm);

	return sp_strdup(text);
}

/**
 * @brief The SHA-256 of a byte string.
 *
 * @param data  The bytes; may be NULL when len is 0.
 * @param len   Number of bytes.
 * @return 64 hexadecimal digits.
 */

char *workspace_knowledge_digest(const uint8_t *data, size_t len)
{
	return sp_sha256_hex_bytes(data, len);
}

/**
 * @brief The SHA-256 of a file's content.
 *
 * @param path  The file.
 * @return 64 hexadecimal digits, or NULL when the file cannot be read; no
 *         error is left pending.
 */

char *workspace_knowledge_file_digest(const char *path)
{
	struct sp_bytes *data = sp_fs_read_bytes(path);

	if (!data) {
		sp_err_clear();

		return NULL;
	}

	return workspace_knowledge_digest(data->data, data->len);
}

/**
 * @brief Checks that a workspace file holds the evidence a fact rests on.
 *
 * The evidence is the quote, or the named line when no quote is given; it
 * has to be in the file now, as written, for the fact to be source-verified.
 *
 * @param root   The workspace directory.
 * @param path   The file, relative to the workspace.
 * @param quote  The quoted text; NULL or "" to use the line.
 * @param line   The 1-based line number as an int, or NULL.
 * @param why    Receives "" on success, else why the evidence is refused.
 * @return A file reference bound to the file's digest, or NULL when the
 *         evidence is not there; no error is left pending.
 */

SourceRef *workspace_knowledge_source_evidence(const char *root, const char *path,
						       const char *quote, const sp_val *line,
						       const char **why)
{
	const char *relative = sp_path_normpath(path);
	Strv *lines;
	struct sp_bytes *data;
	const char *text, *haystack;
	int64_t number = 0;

	*why = "";

	if (sp_startswith(relative, "..") || sp_path_isabs(relative)) {
		*why = sp_fmt("%s is not inside the workspace", path);

		return NULL;
	}

	data = sp_fs_read_bytes(sp_path_join(root, relative, NULL));

	if (!data) {
		sp_err_clear();
		*why = sp_fmt("%s cannot be read", path);

		return NULL;
	}

	text = sp_utf8_replace((const char *)data->data, data->len);
	lines = sp_splitlines(text, false);

	if (line) {
		number = spv_as_int(line, 0);

		if (!(1 <= number && number <= (int64_t)lines->len)) {
			*why = sp_fmt("%s has no line %s", path, spv_to_str(line));

			return NULL;
		}
	}

	if (sp_empty(quote)) {
		if (!line) {
			*why = "a source needs the line or the quoted text it rests on";

			return NULL;
		}

		quote = sp_strip(lines->items[number - 1]);
	}

	quote = sp_cpslice(quote, 0, WORKSPACE_KNOWLEDGE_QUOTE_CHARS);
	haystack = line ? lines->items[number - 1] : text;

	if (sp_empty(quote) || !sp_contains(haystack, quote)) {
		*why = sp_fmt("%s does not contain the quoted evidence%s", path,
			      line ? sp_fmt(" on line %s", spv_to_str(line)) : "");

		return NULL;
	}

	return SourceRef::create("file", relative, workspace_knowledge_digest(data->data, data->len),
			      line ? spv_copy(line) : NULL, quote);
}

/**
 * @brief The audit hook of a store given none: does nothing.
 *
 * @param ctx       Unused.
 * @param kind      Unused.
 * @param metadata  Unused.
 */

static void no_audit(void *ctx, const char *kind, sp_val *metadata)
{
}

/**
 * @brief Opens a store, creating the file and its tables when missing.
 *
 * @param path       The database file, or ":memory:".
 * @param common     File of a common store read underneath, or NULL.
 * @param read_only  Open the file for reading only; nothing is created.
 * @param audit      Receives every change; NULL for none.
 * @param audit_ctx  Passed to audit.
 * @return The store; NULL with a pending error.
 * @exception OSError when the directory cannot be created.
 * @exception SqliteError when a database cannot be opened or initialised.
 */

KnowledgeStore *KnowledgeStore::create(const char *path, const char *common, bool read_only,
					       workspace_knowledge_audit_fn audit, void *audit_ctx)
{
	KnowledgeStore *self = SP_NEW(KnowledgeStore);
	struct sp_sql_opts opts = SP_SQL_OPTS_INIT;
	const char *dir;

	self->path = path;
	self->common = common;
	opts.isolation_level = NULL;

	if (read_only) {
		opts.uri = true;
		self->db = Sql::connect(sp_fmt("file:%s?mode=ro", path), &opts);

		if (!self->db)
			return NULL;
	} else {
		if (!sp_streq(path, ":memory:")) {
			dir = sp_path_dirname(path);

			if (sp_fs_makedirs(sp_empty(dir) ? "." : dir, 0777, true) < 0)
				return NULL;
		}

		opts.timeout = 10;
		self->db = Sql::connect(path, &opts);

		if (!self->db || !self->db->executescript(WORKSPACE_KNOWLEDGE_SCHEMA))
			return NULL;
	}

	if (!sp_empty(common)) {
		struct sp_sql_opts common_opts = SP_SQL_OPTS_INIT;

		common_opts.isolation_level = NULL;
		common_opts.uri = true;
		self->common_db = Sql::connect(sp_fmt("file:%s?mode=ro", common), &common_opts);

		if (!self->common_db)
			return NULL;
	}

	self->audit = audit ? audit : no_audit;
	self->audit_ctx = audit ? audit_ctx : NULL;

	return self;
}

/**
 * @brief Closes the local database and the common one.
 *
 */

void KnowledgeStore::close()
{
	Sql::close(this->db);

	if (this->common_db)
		Sql::close(this->common_db);
}

/**
 * @brief The first row of a query on the local store, else on the common one.
 *
 * @param self    The store.
 * @param sql     The query.
 * @param params  Its parameters.
 * @param layer   Receives "local", "common", or NULL when no row was found.
 * @return The row, or NULL when none; test sp_err() for a failure.
 * @exception SqliteError when a query fails.
 */

static sp_val *first_row(KnowledgeStore *self, const char *sql, const sp_val *params,
			 const char **layer)
{
	sp_val *row = self->db->query_one(sql, params);

	*layer = NULL;

	if (row) {
		*layer = "local";

		return row;
	}

	if (sp_err() || !self->common_db)
		return NULL;

	row = self->common_db->query_one(sql, params);

	if (row)
		*layer = "common";

	return row;
}

/**
 * @brief Every row of a query run on the local store, then on the common one.
 *
 * @param self    The store.
 * @param sql     The query.
 * @param params  Its parameters.
 * @return The rows, local ones first; NULL with a pending error.
 * @exception SqliteError when a query fails.
 */

static sp_val *all_rows(KnowledgeStore *self, const char *sql, const sp_val *params)
{
	sp_val *rows = self->db->query_all(sql, params);
	sp_val *common_rows;

	if (!rows || !self->common_db)
		return rows;

	common_rows = self->common_db->query_all(sql, params);

	if (!common_rows)
		return NULL;

	spv_extend(rows, common_rows);

	return rows;
}

/**
 * @brief Where a record is served from.
 *
 * @param workspace_id  Workspace of the record.
 * @param record_id     Identifier of the record.
 * @return "local", "common", or NULL when the record does not exist; test
 *         sp_err() to tell a failure from an absent record.
 * @exception SqliteError when a query fails.
 */

const char *KnowledgeStore::layer(const char *workspace_id, const char *record_id)
{
	const char *layer;

	first_row(this, "SELECT 1 FROM records WHERE record_id = ? AND workspace_id = ?",
		  spv_list_of(2, spv_str(record_id), spv_str(workspace_id)), &layer);

	return layer;
}

/**
 * @brief Stores a new state of a record, as its current body and as a version.
 *
 * The first change to a common record copies its history here first.
 *
 * @param self    The store.
 * @param record  The record in its new state.
 * @param reason  Why it is in that state.
 * @return The record as written, stamped and with its reason; NULL with a
 *         pending error.
 * @exception SqliteError when the database refuses the write.
 */

static Record *store_write(KnowledgeStore *self, const Record *record,
				  const char *reason)
{
	Record *written = record_copy(record);
	sp_val *inherited;
	const char *layer, *body;

	written->updated_at = now_text();
	written->reason = reason;
	body = sp_json_dumps_ex(written->to_val(), SP_JSON_SORT_KEYS, -1);
	layer = self->layer(written->workspace_id, written->record_id);

	if (sp_err())
		return NULL;

	if (sp_streq(layer, "common")) {
		inherited = self->common_db->query_all(
					     "SELECT * FROM versions WHERE record_id = ?",
					     spv_list_of(1, spv_str(written->record_id)));

		if (!inherited)
			return NULL;
	} else {
		inherited = spv_list();
	}

	if (self->db->execute("BEGIN", NULL) &&
	    self->db->executemany("INSERT OR IGNORE INTO versions VALUES (?, ?, ?, ?)",
			       inherited) &&
	    self->db->execute(
			   "INSERT INTO records (record_id, workspace_id, lifecycle, body) "
			   "VALUES (?, ?, ?, ?) ON CONFLICT(record_id) DO UPDATE SET "
			   "lifecycle = excluded.lifecycle, body = excluded.body",
			   spv_list_of(4, spv_str(written->record_id),
				       spv_str(written->workspace_id),
				       spv_str(lifecycle_str(written->lifecycle)), spv_str(body))))
		self->db->execute("INSERT OR REPLACE INTO versions VALUES (?, ?, ?, ?)",
			       spv_list_of(4, spv_str(written->record_id),
					   spv_int(written->version), spv_str(written->updated_at),
					   spv_str(body)));

	if (self->db->with_exit() < 0)
		return NULL;

	return written;
}

/**
 * @brief Tells the audit hook about a change to a record.
 *
 * @param self    The store.
 * @param kind    The audit event.
 * @param record  The record as it now is.
 * @param reason  Why it changed.
 */

static void store_event(KnowledgeStore *self, const char *kind,
			const Record *record, const char *reason)
{
	self->audit(self->audit_ctx, kind,
		    spv_dict_of("workspace", spv_str(record->workspace_id),
				"record", spv_str(record->record_id),
				"kind", spv_str(kind_str(record->kind)),
				"provenance", spv_str(provenance_str(record->provenance)),
				"verification",
				spv_str(workspace_knowledge_verification_str(record->verification)),
				"status", spv_str(lifecycle_str(record->lifecycle)),
				"version", spv_int(record->version),
				"reason", spv_str(sp_or(reason, "")), NULL));
}

/**
 * @brief Collapses every whitespace run of a text to one space and trims it.
 *
 * @param text  The text; NULL reads as "".
 * @return The collapsed text.
 */

static char *collapse(const char *text)
{
	return sp_join(" ", sp_split(sp_or(text, ""), NULL));
}

/**
 * @brief Stores one record, in the state its provenance allows.
 *
 * A record that says what an active or proposed one already says is not
 * stored again: the existing record is returned.
 *
 * @param workspace_id  Workspace the record describes.
 * @param kind          What the record is.
 * @param subject       What it is about; "" for the start of the statement.
 * @param statement     What it says.
 * @param provenance    Where it came from.
 * @param opts          The optional arguments; NULL for the defaults.
 * @return The stored record; NULL with a pending error.
 * @exception KnowledgeError for a missing workspace or statement, a text too
 *            long, an instruction, a transient statement, or a source-verified
 *            record without its file.
 * @exception SqliteError when the database refuses the write.
 */

Record *KnowledgeStore::add(const char *workspace_id, enum kind kind, const char *subject,
				   const char *statement, enum provenance provenance,
				   const struct knowledge_store_add_opts *opts)
{
	static const struct knowledge_store_add_opts defaults = {};
	enum workspace_knowledge_verification verification;
	Vec *sources;
	Strv *tags;
	Record *record, *same;
	enum lifecycle lifecycle;
	size_t i;

	if (!opts)
		opts = &defaults;

	subject = sp_strip(sp_or(subject, ""));
	statement = collapse(statement);

	if (sp_empty(workspace_id))
		return static_cast<Record*>(sp_raise(&KnowledgeError, "knowledge needs an exact workspace"));

	if (sp_empty(statement))
		return static_cast<Record*>(sp_raise(&KnowledgeError, "a record needs a statement"));

	if (sp_cplen(statement) > WORKSPACE_KNOWLEDGE_STATEMENT_CHARS ||
	    sp_cplen(subject) > WORKSPACE_KNOWLEDGE_SUBJECT_CHARS)
		return static_cast<Record*>(sp_raise(&KnowledgeError, "keep a record to one fact: at most %d characters,"
				" and a subject of at most %d", WORKSPACE_KNOWLEDGE_STATEMENT_CHARS,
				WORKSPACE_KNOWLEDGE_SUBJECT_CHARS));

	if (workspace_knowledge_instruction(statement))
		return static_cast<Record*>(sp_raise(&KnowledgeError,
				"this reads as an instruction, not a fact about the workspace: an "
				"instruction belongs in a rule (rules.d, or /recall for one that "
				"holds everywhere), where it has a rule's authority"));

	if (workspace_knowledge_transient(statement))
		return static_cast<Record*>(sp_raise(&KnowledgeError, "this describes a moment, not the workspace: "
				"knowledge keeps what stays true across sessions"));

	sources = opts->sources ? opts->sources->copy() : Vec::create();
	same = this->duplicate(workspace_id, kind,
					 sp_empty(subject) ? sp_cpslice(statement, 0, 60) : subject,
					 statement, sources);

	if (same) {
		this->audit(this->audit_ctx, "knowledge_duplicate",
			    spv_dict_of("workspace", spv_str(workspace_id),
					"record", spv_str(same->record_id),
					"kind", spv_str(kind_str(same->kind)),
					"provenance", spv_str(provenance_str(provenance)),
					"status", spv_str(lifecycle_str(same->lifecycle)),
					"reason", spv_str("the same fact is already recorded"),
					NULL));

		return same;
	}

	if (sp_err())
		return NULL;

	if (provenance == PROVENANCE_USER_CONFIRMED) {
		verification = WORKSPACE_KNOWLEDGE_VERIFICATION_USER_CONFIRMED;
		lifecycle = LIFECYCLE_ACTIVE;
	} else if (provenance == PROVENANCE_PROJECT_SOURCE) {
		bool bound = false;

		for (i = 0; i < sources->len; i++) {
			const SourceRef *source = static_cast<const SourceRef*>(sources->items[i]);

			bound = bound || (sp_streq(source->kind, "file") && !sp_empty(source->digest));
		}

		if (!bound)
			return static_cast<Record*>(sp_raise(&KnowledgeError,
					"a source-verified record needs the file it rests on"));

		verification = WORKSPACE_KNOWLEDGE_VERIFICATION_SOURCE_VERIFIED;
		lifecycle = LIFECYCLE_ACTIVE;
	} else {
		if (opts->verification)
			verification = *opts->verification;
		else if (provenance == PROVENANCE_TOOL_OBSERVATION)
			verification = WORKSPACE_KNOWLEDGE_VERIFICATION_OBSERVED;
		else
			verification = WORKSPACE_KNOWLEDGE_VERIFICATION_UNVERIFIED;

		lifecycle = LIFECYCLE_PROPOSED;
	}

	tags = Strv::create();

	for (i = 0; opts->tags && i < opts->tags->len; i++) {
		char *tag = workspace_knowledge_normalise(opts->tags->items[i]);

		if (!sp_empty(tag) && !tags->contains(tag))
			tags->push(tag);
	}

	tags->sort();
	record = Record::create(sp_cat("k-", sp_token_hex(6), NULL), workspace_id, kind,
			    sp_empty(subject) ? sp_cpslice(statement, 0, 60) : subject, statement,
			    provenance, verification, lifecycle);
	record->tags = tags;
	record->paths = opts->paths ? opts->paths->copy() : Strv::create();
	record->sources = sources;
	record->created_at = now_text();
	record = store_write(this, record, "created");

	if (!record)
		return NULL;

	store_event(this, lifecycle == LIFECYCLE_PROPOSED ? "knowledge_proposed"
		    : "knowledge_activated", record, "created");

	return record;
}

/**
 * @brief The sorted kind and locator pairs of some sources, as comparable text.
 *
 * @param sources  SourceRef *.
 * @return One "kind\x01locator" item a source, sorted.
 */

static Strv *source_keys(const Vec *sources)
{
	Strv *keys = Strv::create();
	size_t i;

	for (i = 0; sources && i < sources->len; i++) {
		const SourceRef *source = static_cast<const SourceRef*>(sources->items[i]);

		keys->push(sp_cat(sp_or(source->kind, ""), "\x01",
					  sp_or(source->locator, ""), NULL));
	}

	keys->sort();

	return keys;
}

/**
 * @brief An active or proposed record saying the same thing.
 *
 * Same kind, same subject, the same statement word for word, the same
 * sources.
 *
 * @param workspace_id  Workspace to look in.
 * @param kind          Kind of the fact.
 * @param subject       Its subject.
 * @param statement     Its statement.
 * @param sources       Its sources (SourceRef *); NULL for none.
 * @return The record, or NULL when there is none; test sp_err() to tell a
 *         failure from an absent record.
 * @exception SqliteError when a query fails.
 */

Record *KnowledgeStore::duplicate(const char *workspace_id, enum kind kind,
					 const char *subject, const char *statement,
					 const Vec *sources)
{
	static const enum lifecycle wanted_states[] = { LIFECYCLE_ACTIVE, LIFECYCLE_PROPOSED };
	const char *wanted_subject = words_of(subject);
	const char *wanted_statement = words_of(statement);
	Strv *wanted_sources = source_keys(sources);
	Vec *records = this->list(workspace_id, wanted_states, 2);
	size_t i;

	if (!records)
		return NULL;

	for (i = 0; i < records->len; i++) {
		Record *record = static_cast<Record*>(records->items[i]);

		if (record->kind == kind && sp_streq(words_of(record->subject), wanted_subject) &&
		    sp_streq(words_of(record->statement), wanted_statement) &&
		    Strv::eq(source_keys(record->sources), wanted_sources))
			return record;
	}

	return NULL;
}

/**
 * @brief The record, in any state, that rests on a source.
 *
 * @param workspace_id  Workspace to look in.
 * @param kind          Kind of the source, e.g. "file".
 * @param locator       Locator of the source.
 * @return The record, or NULL when there is none; test sp_err() to tell a
 *         failure from an absent record.
 * @exception SqliteError when a query fails.
 */

Record *KnowledgeStore::find_source(const char *workspace_id, const char *kind,
					   const char *locator)
{
	Vec *records = this->list(workspace_id, NULL, 0);
	size_t i, j;

	if (!records)
		return NULL;

	for (i = 0; i < records->len; i++) {
		Record *record = static_cast<Record*>(records->items[i]);

		for (j = 0; j < record->sources->len; j++) {
			const SourceRef *source = static_cast<const SourceRef*>(record->sources->items[j]);

			if (sp_streq(source->kind, kind) && sp_streq(source->locator, locator))
				return record;
		}
	}

	return NULL;
}

static Record *own(KnowledgeStore *self, const char *workspace_id,
			  const char *record_id);

/**
 * @brief The operator confirms a proposed record; it becomes theirs.
 *
 * @param workspace_id  Workspace of the record.
 * @param record_id     Identifier of the record.
 * @return The record, now active, at its next version; NULL with a pending error.
 * @exception KnowledgeError when the record does not exist or is not proposed.
 * @exception SqliteError when the database refuses the write.
 */

Record *KnowledgeStore::accept(const char *workspace_id, const char *record_id)
{
	Record *record = own(this, workspace_id, record_id);

	if (!record)
		return NULL;

	if (record->lifecycle != LIFECYCLE_PROPOSED)
		return static_cast<Record*>(sp_raise(&KnowledgeError, "%s is %s, not PROPOSED", record_id,
				lifecycle_str(record->lifecycle)));

	record = record_copy(record);
	record->lifecycle = LIFECYCLE_ACTIVE;
	record->verification = WORKSPACE_KNOWLEDGE_VERIFICATION_USER_CONFIRMED;
	record->version += 1;
	record = store_write(this, record, "accepted by the operator");

	if (!record)
		return NULL;

	store_event(this, "knowledge_activated", record, "accepted by the operator");

	return record;
}

/**
 * @brief Stores a corrected statement as the record's next version.
 *
 * It is the operator's word, so the record becomes user-confirmed and any
 * source binding is dropped.
 *
 * @param workspace_id  Workspace of the record.
 * @param record_id     Identifier of the record.
 * @param statement     The corrected statement.
 * @return The amended record; NULL with a pending error.
 * @exception KnowledgeError when the record does not exist, is revoked, or
 *            the statement is empty, too long or an instruction.
 * @exception SqliteError when the database refuses the write.
 */

Record *KnowledgeStore::amend(const char *workspace_id, const char *record_id,
				     const char *statement)
{
	Record *record = own(this, workspace_id, record_id);

	if (!record)
		return NULL;

	if (record->lifecycle == LIFECYCLE_REVOKED)
		return static_cast<Record*>(sp_raise(&KnowledgeError, "%s is revoked", record_id));

	statement = collapse(statement);

	if (sp_empty(statement) || workspace_knowledge_instruction(statement) ||
	    sp_cplen(statement) > WORKSPACE_KNOWLEDGE_STATEMENT_CHARS)
		return static_cast<Record*>(sp_raise(&KnowledgeError,
				"the amended statement must be one fact, not an instruction"));

	record = record_copy(record);
	record->statement = statement;
	record->lifecycle = LIFECYCLE_ACTIVE;
	record->verification = WORKSPACE_KNOWLEDGE_VERIFICATION_USER_CONFIRMED;
	record->provenance = PROVENANCE_USER_CONFIRMED;
	record->sources = Vec::create();
	record->version += 1;
	record = store_write(this, record, "amended by the operator");

	if (!record)
		return NULL;

	store_event(this, "knowledge_activated", record, "amended by the operator");

	return record;
}

/**
 * @brief Revokes a record; it is kept, with its history.
 *
 * @param workspace_id  Workspace of the record.
 * @param record_id     Identifier of the record.
 * @param reason        Why; NULL or "" for "revoked by the operator".
 * @return The revoked record; NULL with a pending error.
 * @exception KnowledgeError when the record does not exist.
 * @exception SqliteError when the database refuses the write.
 */

Record *KnowledgeStore::revoke(const char *workspace_id, const char *record_id,
				      const char *reason)
{
	Record *record = own(this, workspace_id, record_id);

	if (!record)
		return NULL;

	record = record_copy(record);
	record->lifecycle = LIFECYCLE_REVOKED;
	record->version += 1;
	record = store_write(this, record, sp_empty(reason) ? "revoked by the operator" : reason);

	if (!record)
		return NULL;

	store_event(this, "knowledge_revoked", record, record->reason);

	return record;
}

/**
 * @brief Physically deletes one workspace's local records and their history.
 *
 * Its common records stay: they are the image's, not this user's.
 *
 * @param workspace_id  Workspace to empty.
 * @return Number of records deleted; -1 with a pending error.
 * @exception SqliteError when the database refuses the deletion.
 */

int64_t KnowledgeStore::purge(const char *workspace_id)
{
	sp_val *rows = NULL, *ids = spv_list();
	const sp_val *row;

	if (this->db->execute("BEGIN", NULL)) {
		rows = this->db->query_all(
					"SELECT record_id FROM records WHERE workspace_id = ?",
					spv_list_of(1, spv_str(workspace_id)));

		if (rows) {
			SPV_LIST_FOREACH(rows, row)
				spv_append(ids, spv_list_of(1, spv_copy(Sql::row_at(row, 0))));

			if (this->db->executemany("DELETE FROM versions WHERE record_id = ?",
					       ids))
				this->db->execute("DELETE FROM records WHERE workspace_id = ?",
					       spv_list_of(1, spv_str(workspace_id)));
		}
	}

	if (this->db->with_exit() < 0)
		return -1;

	return (int64_t)spv_len(ids);
}

/**
 * @brief Reads a record from the JSON body a row holds.
 *
 * @param body  The stored body.
 * @return The record; NULL with a pending error.
 */

static Record *record_from_body(const sp_val *body)
{
	sp_val *data = sp_json_loads(spv_str_or(body, ""));

	if (sp_err())
		return NULL;

	return Record::from_val(data);
}

/**
 * @brief Reads one record, the local one before the common one.
 *
 * @param workspace_id  Workspace of the record.
 * @param record_id     Identifier of the record.
 * @return The record, or NULL when it does not exist; test sp_err() to tell
 *         a failure from an absent record.
 * @exception SqliteError when a query fails.
 */

Record *KnowledgeStore::get(const char *workspace_id, const char *record_id)
{
	const char *layer;
	sp_val *row = first_row(this, "SELECT body FROM records WHERE record_id = ? AND "
				"workspace_id = ?",
				spv_list_of(2, spv_str(record_id), spv_str(workspace_id)),
				&layer);

	if (!row)
		return NULL;

	return record_from_body(Sql::row_at(row, 0));
}

/**
 * @brief Reads a record that must exist.
 *
 * @param self          The store.
 * @param workspace_id  Workspace of the record.
 * @param record_id     Identifier of the record.
 * @return The record; NULL with a pending error.
 * @exception KnowledgeError when the record does not exist.
 */

static Record *own(KnowledgeStore *self, const char *workspace_id,
			  const char *record_id)
{
	Record *record = self->get(workspace_id, record_id);

	if (!record) {
		if (sp_err())
			return NULL;

		return static_cast<Record*>(sp_raise(&KnowledgeError, "%s: no such record in this workspace", record_id));
	}

	return record;
}

/**
 * @brief Orders records by creation time.
 *
 * @param a    First record.
 * @param b    Second record.
 * @param ctx  Unused.
 * @return The order of their created_at texts.
 */

static int compare_created(const void *a, const void *b, void *ctx)
{
	const Record *x = static_cast<const Record*>(a), *y = static_cast<const Record*>(b);

	return strcmp(x->created_at, y->created_at);
}

/**
 * @brief The records of a workspace, oldest first.
 *
 * The lifecycle is filtered after the layers are merged: a common active
 * record that this user revoked does not come back through it.
 *
 * @param workspace_id  Workspace to list.
 * @param lifecycles    Lifecycles wanted; ignored when n_lifecycles is 0.
 * @param n_lifecycles  Number of lifecycles; 0 for every lifecycle.
 * @return The records (Record *); NULL with a pending error.
 * @exception SqliteError when a query fails.
 */

Vec *KnowledgeStore::list(const char *workspace_id, const enum lifecycle *lifecycles,
				    size_t n_lifecycles)
{
	Vec *result;
	Vec *values;
	Map *bodies;
	const sp_val *row;
	sp_val *rows;
	size_t i, k;

	/*
	 * The lifecycle is filtered after the layers are merged: a common
	 * active record that this user revoked must not come back through it.
	 */

	rows = all_rows(this, "SELECT record_id, body FROM records WHERE workspace_id = ?",
			spv_list_of(1, spv_str(workspace_id)));

	if (!rows)
		return NULL;

	bodies = Map::create();

	SPV_LIST_FOREACH(rows, row) {
		const char *id = spv_to_str(Sql::row_at(row, 0));

		if (!bodies->has(id))
			bodies->set(id, Sql::row_at(row, 1));
	}

	result = Vec::create();
	values = Map::values(bodies);

	for (k = 0; k < values->len; k++) {
		Record *record = record_from_body(static_cast<const sp_val*>(values->items[k]));
		bool wanted = n_lifecycles == 0 || !lifecycles;

		if (!record)
			return NULL;

		for (i = 0; !wanted && i < n_lifecycles; i++)
			wanted = lifecycles[i] == record->lifecycle;

		if (wanted)
			result->push(record);
	}

	result->sort(compare_created, NULL);

	return result;
}

/**
 * @brief Every version of a record, oldest first.
 *
 * @param workspace_id  Workspace of the record.
 * @param record_id     Identifier of the record.
 * @return The versions (Record *); NULL with a pending error.
 * @exception KnowledgeError when the record does not exist.
 * @exception SqliteError when a query fails.
 */

Vec *KnowledgeStore::history(const char *workspace_id, const char *record_id)
{
	Vec *result;
	Sql *store;
	const sp_val *row;
	const char *layer;
	sp_val *rows;

	if (!own(this, workspace_id, record_id))
		return NULL;

	layer = this->layer(workspace_id, record_id);

	if (sp_err())
		return NULL;

	store = sp_streq(layer, "local") ? this->db : this->common_db;
	rows = store->query_all("SELECT body FROM versions WHERE record_id = ? "
				"ORDER BY version", spv_list_of(1, spv_str(record_id)));

	if (!rows)
		return NULL;

	result = Vec::create();

	SPV_LIST_FOREACH(rows, row) {
		Record *record = record_from_body(Sql::row_at(row, 0));

		if (!record)
			return NULL;

		result->push(record);
	}

	return result;
}

/**
 * @brief Everything known about a workspace, with layers and histories.
 *
 * @param workspace_id  Workspace to export.
 * @return A dict with "workspace", "exported_at" and "records"; NULL with a
 *         pending error.
 * @exception SqliteError when a query fails.
 */

sp_val *KnowledgeStore::export_(const char *workspace_id)
{
	Vec *records = this->list(workspace_id, NULL, 0);
	sp_val *result, *items;
	size_t i, j;

	if (!records)
		return NULL;

	result = spv_dict_of("workspace", spv_str(workspace_id),
			     "exported_at", spv_str(now_text()), NULL);
	items = spv_list();

	for (i = 0; i < records->len; i++) {
		Record *record = static_cast<Record*>(records->items[i]);
		sp_val *item = record->to_val();
		const char *layer = this->layer(workspace_id, record->record_id);
		Vec *history;
		sp_val *versions = spv_list();

		if (sp_err())
			return NULL;

		history = this->history(workspace_id, record->record_id);

		if (!history)
			return NULL;

		for (j = 0; j < history->len; j++)
			spv_append(versions, (static_cast<const Record*>(history->items[j]))->to_val());

		spv_set(item, "layer", spv_str(layer));
		spv_set(item, "history", versions);
		spv_append(items, item);
	}

	spv_set(result, "records", items);

	return result;
}

/**
 * @brief Marks stale every active record whose source file no longer reads as it did.
 *
 * A file's digest is computed once per call.
 *
 * @param workspace_id  Workspace to check.
 * @param root          The workspace directory.
 * @return The records that went stale (Record *); NULL with a pending error.
 * @exception SqliteError when the database refuses a read or a write.
 */

Vec *KnowledgeStore::validate(const char *workspace_id, const char *root)
{
	static const enum lifecycle active[] = { LIFECYCLE_ACTIVE };
	Vec *records = this->list(workspace_id, active, 1);
	Map *digests = Map::create();
	Vec *stale = Vec::create();
	size_t i, j;

	if (!records)
		return NULL;

	for (i = 0; i < records->len; i++) {
		Record *record = static_cast<Record*>(records->items[i]);
		Strv *changed = Strv::create();
		bool all_present = true;
		const char *why;

		for (j = 0; j < record->sources->len; j++) {
			const SourceRef *source = static_cast<const SourceRef*>(record->sources->items[j]);

			if (!sp_streq(source->kind, "file"))
				continue;

			if (!digests->has(source->locator))
				digests->set(source->locator,
					   workspace_knowledge_file_digest(
						   sp_path_join(root, source->locator, NULL)));

			if (!sp_streq(static_cast<const char*>(digests->get(source->locator)), source->digest))
				changed->push(source->locator);
		}

		if (!changed->len)
			continue;

		for (j = 0; j < changed->len; j++)
			all_present = all_present &&
				      !sp_empty(static_cast<const char*>(digests->get(changed->items[j])));

		if (all_present)
			why = sp_fmt("%s changed since the fact was verified",
				     sp_join(", ", changed));
		else
			why = sp_fmt("%s is gone", sp_join(", ", changed));

		record = record_copy(record);
		record->lifecycle = LIFECYCLE_STALE;
		record->version += 1;
		record = store_write(this, record, why);

		if (!record)
			return NULL;

		store_event(this, "knowledge_stale", record, why);
		stale->push(record);
	}

	return stale;
}

/**
 * @brief Makes active again every stale record whose evidence is found again.
 *
 * The record is bound to the file as it now is.
 *
 * @param workspace_id  Workspace to check.
 * @param root          The workspace directory.
 * @return The restored records (Record *); NULL with a pending error.
 * @exception SqliteError when the database refuses a read or a write.
 */

Vec *KnowledgeStore::revalidate(const char *workspace_id, const char *root)
{
	static const enum lifecycle stale_state[] = { LIFECYCLE_STALE };
	Vec *records = this->list(workspace_id, stale_state, 1);
	Vec *restored = Vec::create();
	size_t i, j;

	if (!records)
		return NULL;

	for (i = 0; i < records->len; i++) {
		Record *record = static_cast<Record*>(records->items[i]);
		Vec *sources = Vec::create();
		bool missing = false;

		for (j = 0; j < record->sources->len; j++) {
			const SourceRef *source = static_cast<const SourceRef*>(record->sources->items[j]);
			SourceRef *found;
			const char *why;

			if (!sp_streq(source->kind, "file")) {
				sources->push((void *)source);
				continue;
			}

			found = workspace_knowledge_source_evidence(root, source->locator,
								    source->quote, NULL, &why);

			if (!found) {
				missing = true;
				break;
			}

			found = source_ref_copy(found);
			found->line = source->line;
			sources->push(found);
		}

		if (missing || !sources->len)
			continue;

		record = record_copy(record);
		record->sources = sources;
		record->lifecycle = LIFECYCLE_ACTIVE;
		record->version += 1;
		record = store_write(this, record, "the evidence was found again");

		if (!record)
			return NULL;

		store_event(this, "knowledge_activated", record, "revalidated");
		restored->push(record);
	}

	return restored;
}

/**
 * @brief Creates an outcome.
 *
 * @param action  One of the consolidation actions.
 * @param record  The record concerned.
 * @param why     Explanation; NULL for "".
 * @return The outcome.
 */

Outcome *Outcome::create(const char *action, Record *record, const char *why)
{
	Outcome *self = SP_NEW(Outcome);

	self->action = action;
	self->record = record;
	self->why = why ? why : "";

	return self;
}

static Outcome *merge_one(KnowledgeStore *common, KnowledgeStore *local,
				 Record *record);

/**
 * @brief What merging a user's store into the common one would do, record by record.
 *
 * A user's accepted records are added, and their changes to a common record
 * replace it, history included. A proposal waits for the user to accept it,
 * and a stale record says only that the user's tree differs. Nothing that
 * disagrees is merged. Both stores are opened on their own files, without a
 * common layer.
 *
 * @param common      The team's store.
 * @param local       The user's store.
 * @param workspaces  Workspaces to merge; NULL or empty for every workspace
 *                    of the user's store that is not ad hoc.
 * @return The outcomes (Outcome *); NULL with a pending error.
 * @exception SqliteError when a query fails.
 */

Vec *workspace_knowledge_consolidate(KnowledgeStore *common,
					       KnowledgeStore *local,
					       const Strv *workspaces)
{
	Vec *outcomes = Vec::create();
	Strv *names;
	size_t i, j;

	if (workspaces && workspaces->len) {
		names = workspaces->copy();
	} else {
		Set *found = Set::create();
		const sp_val *row;
		sp_val *rows = local->db->query_all("SELECT workspace_id FROM records "
						"WHERE workspace_id NOT LIKE 'adhoc:%'", NULL);

		if (!rows)
			return NULL;

		SPV_LIST_FOREACH(rows, row)
			Set::add(found, spv_to_str(Sql::row_at(row, 0)));

		names = found->sorted();
	}

	for (i = 0; i < names->len; i++) {
		Vec *records = local->list(names->items[i], NULL, 0);

		if (!records)
			return NULL;

		for (j = 0; j < records->len; j++) {
			Outcome *outcome = merge_one(common, local, static_cast<Record*>(records->items[j]));

			if (!outcome)
				return NULL;

			outcomes->push(outcome);
		}
	}

	return outcomes;
}

/**
 * @brief What two versions of a record must share to be the same.
 *
 * @param record  The record.
 * @return Its dict without updated_at and reason.
 */

static sp_val *body_of(const Record *record)
{
	sp_val *value = record->to_val();

	spv_del(value, "updated_at");
	spv_del(value, "reason");

	return value;
}

/**
 * @brief What merging one of the user's records into the common store would do.
 *
 * @param common  The team's store.
 * @param local   The user's store.
 * @param record  The user's record.
 * @return The outcome; NULL with a pending error.
 * @exception SqliteError when a query fails.
 */

static Outcome *merge_one(KnowledgeStore *common, KnowledgeStore *local,
				 Record *record)
{
	static const enum lifecycle active[] = { LIFECYCLE_ACTIVE };
	Record *current, *same;
	Vec *history;
	size_t i, j;

	if (record->lifecycle == LIFECYCLE_PROPOSED)
		return Outcome::create(WORKSPACE_KNOWLEDGE_SKIPPED, record,
				   "a proposal; accept it first");

	if (record->lifecycle == LIFECYCLE_STALE)
		return Outcome::create(WORKSPACE_KNOWLEDGE_SKIPPED, record,
				   "stale in this user's tree");

	current = common->get(record->workspace_id, record->record_id);

	if (!current) {
		Vec *candidates, *groups;
		Strv *rivals;

		if (sp_err())
			return NULL;

		if (record->lifecycle != LIFECYCLE_ACTIVE)
			return Outcome::create(WORKSPACE_KNOWLEDGE_SKIPPED, record,
					   "revoked, and never common");

		same = common->duplicate(record->workspace_id, record->kind,
						 record->subject, record->statement,
						 record->sources);

		if (same)
			return Outcome::create(WORKSPACE_KNOWLEDGE_DUPLICATE, record,
					   sp_fmt("already common as %s", same->record_id));

		if (sp_err())
			return NULL;

		candidates = common->list(record->workspace_id, active, 1);

		if (!candidates)
			return NULL;

		candidates->push(record);
		groups = workspace_knowledge_conflicts(candidates);
		rivals = Strv::create();

		for (i = 0; i < groups->len; i++) {
			Vec *group = static_cast<Vec*>(groups->items[i]);

			if (Vec::index(group, record) < 0)
				continue;

			for (j = 0; j < group->len; j++) {
				Record *other = static_cast<Record*>(group->items[j]);

				if (other != record)
					rivals->push(other->record_id);
			}
		}

		if (rivals->len)
			return Outcome::create(WORKSPACE_KNOWLEDGE_CONFLICT, record,
					   sp_cat("contradicts ", sp_join(", ", rivals), NULL));

		return Outcome::create(WORKSPACE_KNOWLEDGE_ADDED, record, "");
	}

	if (spv_eq(body_of(current), body_of(record)))
		return Outcome::create(WORKSPACE_KNOWLEDGE_UNCHANGED, record, "");

	history = local->history(record->workspace_id, record->record_id);

	if (!history)
		return NULL;

	for (i = 0; i < history->len; i++) {
		if (spv_eq(body_of(static_cast<const Record*>(history->items[i])), body_of(current)))
			break;
	}

	if (i == history->len)
		return Outcome::create(WORKSPACE_KNOWLEDGE_CONFLICT, record,
				   sp_fmt("changed in common since this user copied it (common is "
					  "at version %lld)", (long long)current->version));

	return Outcome::create(record->lifecycle == LIFECYCLE_REVOKED
			   ? WORKSPACE_KNOWLEDGE_REVOKED_IN_COMMON : WORKSPACE_KNOWLEDGE_UPDATED,
			   record, "");
}

/**
 * @brief Writes the added, updated and revoked records into the common store.
 *
 * They are written as the user's store has them, with their history.
 *
 * @param common    The team's store.
 * @param local     The user's store.
 * @param outcomes  Outcomes of workspace_knowledge_consolidate() (Outcome *).
 * @return Number of records written; -1 with a pending error.
 * @exception SqliteError when the database refuses a read or a write.
 */

int64_t workspace_knowledge_apply_consolidation(KnowledgeStore *common,
						KnowledgeStore *local,
						const Vec *outcomes)
{
	int64_t written = 0;
	size_t i;

	for (i = 0; outcomes && i < outcomes->len; i++) {
		const Outcome *outcome = static_cast<const Outcome*>(outcomes->items[i]);
		const Record *record = outcome->record;
		sp_val *row, *versions;

		if (!sp_streq(outcome->action, WORKSPACE_KNOWLEDGE_ADDED) &&
		    !sp_streq(outcome->action, WORKSPACE_KNOWLEDGE_UPDATED) &&
		    !sp_streq(outcome->action, WORKSPACE_KNOWLEDGE_REVOKED_IN_COMMON))
			continue;

		row = local->db->query_one("SELECT body FROM records WHERE record_id = ?",
				       spv_list_of(1, spv_str(record->record_id)));

		if (sp_err())
			return -1;

		versions = local->db->query_all("SELECT * FROM versions WHERE record_id = ?",
					    spv_list_of(1, spv_str(record->record_id)));

		if (!versions)
			return -1;

		if (!row)
			return SP_RAISE_INT(&TypeError, "'NoneType' object is not subscriptable");

		if (common->db->execute("BEGIN", NULL) &&
		    common->db->execute(
				   "INSERT INTO records (record_id, workspace_id, lifecycle, body) "
				   "VALUES (?, ?, ?, ?) ON CONFLICT(record_id) DO UPDATE SET "
				   "lifecycle = excluded.lifecycle, body = excluded.body",
				   spv_list_of(4, spv_str(record->record_id),
					       spv_str(record->workspace_id),
					       spv_str(lifecycle_str(record->lifecycle)),
					       spv_copy(Sql::row_at(row, 0)))))
			common->db->executemany(
					   "INSERT OR IGNORE INTO versions VALUES (?, ?, ?, ?)",
					   versions);

		if (common->db->with_exit() < 0)
			return -1;

		store_event(common, "knowledge_consolidated", record, outcome->action);
		written += 1;
	}

	return written;
}

/**
 * @brief Groups of active records that say different things about one subject.
 *
 * @param records  Records to compare (Record *).
 * @return The groups: a vector of Vec *, each of Record *.
 */

Vec *workspace_knowledge_conflicts(const Vec *records)
{
	Map *groups = Map::create();
	Vec *result = Vec::create();
	Vec *group;
	const char *key;
	size_t i, j;

	for (i = 0; records && i < records->len; i++) {
		Record *record = static_cast<Record*>(records->items[i]);

		if (record->lifecycle != LIFECYCLE_ACTIVE)
			continue;

		key = sp_cat(kind_str(record->kind), "\x01",
			     workspace_knowledge_normalise(record->subject), NULL);
		group = static_cast<Vec*>(groups->get(key));

		if (!group) {
			group = Vec::create();
			groups->set(key, group);
		}

		group->push(record);
	}

	SP_MAP_FOREACH(groups, key, group) {
		Set *statements = Set::create();

		for (j = 0; j < group->len; j++)
			Set::add(statements,
				   words_of(((Record *)group->items[j])->statement));

		if (Set::len(statements) > 1)
			result->push(group);
	}

	return result;
}

/**
 * @brief A rough token count of a text.
 *
 * @param text  The text.
 * @return A third of its length in characters, plus one.
 */

int64_t workspace_knowledge_estimate(const char *text)
{
	return (int64_t)sp_cplen(sp_or(text, "")) / 3 + 1;
}

/**
 * @brief Where a record came from and what it rests on, for one line.
 *
 * @param record  The record.
 * @return "PROVENANCE, VERIFICATION" and the sources, if any.
 */

static char *source_text(const Record *record)
{
	Strv *parts = Strv::create();
	char *sources;
	size_t i;

	for (i = 0; i < record->sources->len; i++) {
		const SourceRef *source = static_cast<const SourceRef*>(record->sources->items[i]);

		if (spv_truthy(source->line))
			parts->push(sp_fmt("%s:%s", source->locator,
						   spv_to_str(source->line)));
		else
			parts->push(source->locator);
	}

	sources = sp_join("; ", parts);

	return sp_fmt("%s, %s%s%s", provenance_str(record->provenance),
		      workspace_knowledge_verification_str(record->verification),
		      sp_empty(sources) ? "" : ", ", sources);
}

/**
 * @brief A record in full, on one line, with where it came from.
 *
 * @param record  The record.
 * @return "- id [KIND] subject: statement (provenance, verification, sources)".
 */

char *workspace_knowledge_full(const Record *record)
{
	return sp_fmt("- %s [%s] %s: %s (%s)", record->record_id, kind_str(record->kind),
		      record->subject, record->statement, source_text(record));
}

/**
 * @brief A record as one short line.
 *
 * @param record  The record.
 * @param chars   Most characters of the statement, an ellipsis included;
 *                WORKSPACE_KNOWLEDGE_SUMMARY_CHARS by default.
 * @param kind    Show the kind after the id; true by default.
 * @return The line.
 */

char *workspace_knowledge_summary(const Record *record, int64_t chars, bool kind)
{
	const char *statement = record->statement;
	const char *kind_name = kind_str(record->kind);

	if ((int64_t)sp_cplen(statement) > chars)
		statement = sp_cat(sp_cpslice(statement, 0, chars - 1), "\xe2\x80\xa6", NULL);

	return sp_fmt("- %s%s %s: %s", record->record_id,
		      kind && kind_name ? sp_fmt(" [%s]", kind_name) : "", record->subject,
		      statement);
}

/**
 * @brief One line a record, grouped under its kind, so a kind is said once.
 *
 * @param records  Records to list (Record *).
 * @param chars    Most characters of each statement;
 *                 WORKSPACE_KNOWLEDGE_SUMMARY_CHARS by default.
 * @return The lines, without a final newline.
 */

char *workspace_knowledge_index(const Vec *records, int64_t chars)
{
	Strv *lines = Strv::create();
	size_t k, i;

	for (k = 0; k < SP_ARRAY_LEN(kind_values); k++) {
		bool header = false;

		for (i = 0; records && i < records->len; i++) {
			const Record *record = static_cast<const Record*>(records->items[i]);

			if (record->kind != (enum kind)k)
				continue;

			if (!header) {
				lines->push(sp_fmt("%s:", kind_values[k]));
				header = true;
			}

			lines->push(workspace_knowledge_summary(record, chars, false));
		}
	}

	return sp_join("\n", lines);
}

/**
 * @brief Everything about one record: state, dates, sources, earlier versions.
 *
 * @param record   The record.
 * @param history  Its versions, oldest first (Record *); NULL for none.
 * @return The lines, without a final newline.
 */

char *workspace_knowledge_detail(const Record *record, const Vec *history)
{
	Strv *lines = Strv::create();
	size_t i;

	lines->push(workspace_knowledge_full(record));
	lines->push(sp_fmt("  status %s, version %lld, recorded %s, updated %s",
				   lifecycle_str(record->lifecycle), (long long)record->version,
				   record->created_at, record->updated_at));

	for (i = 0; i < record->sources->len; i++)
		lines->push(sp_fmt("  source: %s",
					   sp_json_dumps_ex((static_cast<const SourceRef*>(record->sources->items[i]))->to_val(),
							    SP_JSON_UNICODE, -1)));

	if (history && history->len > 1) {
		Strv *earlier = Strv::create();

		for (i = 0; i + 1 < history->len; i++) {
			const Record *item = static_cast<const Record*>(history->items[i]);

			earlier->push(sp_fmt("v%lld %s: %s", (long long)item->version,
						     lifecycle_str(item->lifecycle),
						     sp_cpslice(item->statement, 0, 80)));
		}

		lines->push(sp_cat("  earlier versions: ", sp_join("; ", earlier), NULL));
	}

	return sp_join("\n", lines);
}

/**
 * @brief Tells whether a request names a record's subject, a tag or one of its paths.
 *
 * Exact words, never resemblance.
 *
 * @param record   The record.
 * @param request  The request text.
 * @return true when the request names the record.
 */

bool workspace_knowledge_matches(const Record *record, const char *request)
{
	char *words = sp_cat(" ", workspace_knowledge_normalise(request), " ", NULL);
	Strv *names = Strv::of(workspace_knowledge_normalise(record->subject), NULL);
	size_t i;

	names->extend(record->tags);

	for (i = 0; i < record->paths->len; i++)
		names->push(workspace_knowledge_normalise(record->paths->items[i]));

	for (i = 0; i < record->sources->len; i++) {
		const SourceRef *source = static_cast<const SourceRef*>(record->sources->items[i]);

		if (sp_streq(source->kind, "file"))
			names->push(workspace_knowledge_normalise(source->locator));
	}

	for (i = 0; i < names->len; i++) {
		if (!sp_empty(names->items[i]) &&
		    sp_contains(words, sp_cat(" ", names->items[i], " ", NULL)))
			return true;
	}

	return false;
}

/**
 * @brief Creates an empty selection in direct mode.
 *
 * @return The selection.
 */

Selection *Selection::create()
{
	Selection *self = SP_NEW(Selection);

	self->mode = WORKSPACE_KNOWLEDGE_DIRECT;
	self->shown = Vec::create();
	self->indexed = Vec::create();
	self->conflicts = Vec::create();
	self->text = "";

	return self;
}

/**
 * @brief Chooses what a turn is shown of a workspace's active records.
 *
 * All of them in full when they are few, else those the request names in
 * full and the rest as an index. A conflict is shown as one, both sides with
 * their sources.
 *
 * @param records  The workspace's records (Record *).
 * @param request  The request text.
 * @return The selection.
 */

Selection *workspace_knowledge_select(const Vec *records, const char *request)
{
	Selection *result = Selection::create();
	Set *clashing = Set::create(), *named = Set::create();
	Vec *active = Vec::create();
	Strv *body = Strv::create();
	Buf *whole = Buf::create();
	size_t i, j;

	for (i = 0; records && i < records->len; i++) {
		Record *record = static_cast<Record*>(records->items[i]);

		if (record->lifecycle == LIFECYCLE_ACTIVE)
			active->push(record);
	}

	result->conflicts = workspace_knowledge_conflicts(active);

	if (!active->len)
		return result;

	for (i = 0; i < result->conflicts->len; i++) {
		Vec *group = static_cast<Vec*>(result->conflicts->items[i]);

		for (j = 0; j < group->len; j++)
			Set::add(clashing, ((Record *)group->items[j])->record_id);
	}

	for (i = 0; i < active->len; i++) {
		whole->add(workspace_knowledge_full(static_cast<const Record*>(active->items[i])));
		whole->addc('\n');
	}

	if (active->len <= WORKSPACE_KNOWLEDGE_DIRECT_LIMIT &&
	    workspace_knowledge_estimate(whole->str()) <= WORKSPACE_KNOWLEDGE_DIRECT_TOKENS) {
		result->mode = WORKSPACE_KNOWLEDGE_DIRECT;
		result->shown = active;
	} else {
		result->mode = WORKSPACE_KNOWLEDGE_INDEXED;
		result->shown = Vec::create();

		for (i = 0; i < active->len && result->shown->len < 8; i++) {
			Record *record = static_cast<Record*>(active->items[i]);

			if (workspace_knowledge_matches(record, request) ||
			    Set::has(clashing, record->record_id))
				result->shown->push(record);
		}

		for (i = 0; i < result->shown->len; i++)
			Set::add(named, ((Record *)result->shown->items[i])->record_id);

		result->indexed = Vec::create();

		for (i = 0; i < active->len; i++) {
			Record *record = static_cast<Record*>(active->items[i]);

			if (!Set::has(named, record->record_id))
				result->indexed->push(record);
		}
	}

	for (i = 0; i < result->shown->len; i++) {
		Record *record = static_cast<Record*>(result->shown->items[i]);

		if (!Set::has(clashing, record->record_id))
			body->push(workspace_knowledge_full(record));
	}

	for (i = 0; i < result->conflicts->len; i++) {
		Vec *group = static_cast<Vec*>(result->conflicts->items[i]);

		body->push(sp_fmt("- KNOWLEDGE CONFLICT about %s: these records disagree "
					  "and neither is preferred --",
					  ((Record *)group->items[0])->subject));

		for (j = 0; j < group->len; j++)
			body->push(sp_cat("  ", workspace_knowledge_full(static_cast<const Record*>(group->items[j])),
						  NULL));
	}

	if (result->indexed->len) {
		body->push("\nOther records, by id (`spear-knowledge show <id>` in the "
			     "terminal prints one in full):");
		body->push(workspace_knowledge_index(result->indexed,
							     WORKSPACE_KNOWLEDGE_SUMMARY_CHARS));
	}

	result->text = sp_cat(WORKSPACE_KNOWLEDGE_HEADER, sp_join("\n", body), "\n", NULL);

	return result;
}

/**
 * @brief Creates the door of one workspace.
 *
 * @param store         The knowledge store.
 * @param workspace_id  The workspace the turn works in.
 * @return The door.
 */

WorkspaceKnowledgeDoor *WorkspaceKnowledgeDoor::create(KnowledgeStore *store,
								const char *workspace_id)
{
	WorkspaceKnowledgeDoor *self = new WorkspaceKnowledgeDoor();

	self->store = store;
	self->workspace_id = workspace_id;

	return self;
}

/**
 * @brief The tags of a proposal, each item made a string.
 *
 * A string gives its characters and an object its keys, as iterating them
 * would.
 *
 * @param value  The "tags" value of the proposal.
 * @return The tags; NULL with a pending error.
 * @exception TypeError for a number or a boolean.
 */

static Strv *proposal_tags(const sp_val *value)
{
	Strv *tags = Strv::create();
	const sp_val *item;
	const char *p;

	if (!spv_truthy(value))
		return tags;

	switch (spv_kind(value)) {
	case SPV_LIST:
		SPV_LIST_FOREACH(value, item)
			tags->push(spv_to_str(item));

		return tags;
	case SPV_DICT:
		return spv_keys(value);
	case SPV_STR:
		p = spv_as_str(value);

		while (*p) {
			const char *start = p;

			sp_utf8_next(&p);
			tags->push(sp_strndup(start, (size_t)(p - start)));
		}

		return tags;
	default:
		return static_cast<Strv*>(sp_raise(&TypeError, "'%s' object is not iterable",
				spv_is_bool(value) ? "bool" : spv_is_int(value) ? "int" : "float"));
	}
}

/**
 * @brief The name of a value's type, as an attribute error names it.
 *
 * @param value  Any value.
 * @return "NoneType", "bool", "int", "float", "str", "list" or "dict".
 */

static const char *type_name(const sp_val *value)
{
	static const char *const names[] = {
		"NoneType", /* SPV_NONE */
		"bool", /* SPV_BOOL */
		"int", /* SPV_INT */
		"float", /* SPV_FLOAT */
		"str", /* SPV_STR */
		"list", /* SPV_LIST */
		"dict", /* SPV_DICT */
		"object", /* SPV_PTR */
	};
static_assert(SPV_NONE == 0 && SPV_BOOL == 1 && SPV_INT == 2 && SPV_FLOAT == 3 &&
	      SPV_STR == 4 && SPV_LIST == 5 && SPV_DICT == 6 && SPV_PTR == 7,
	      "the table follows the order of its enum");

	return names[spv_kind(value)];
}

/**
 * @brief Stores the proposal a turn wrote as JSON.
 *
 * @param self  The door.
 * @param json  The proposal.
 * @return The stored record; NULL with a pending error.
 * @exception ValueError for malformed JSON or an unknown kind.
 * @exception AttributeError when the JSON is not an object.
 * @exception KnowledgeError when the store refuses the record.
 */

static Record *door_propose(WorkspaceKnowledgeDoor *self, const char *json)
{
	struct knowledge_store_add_opts opts = { 0 };
	const sp_val *kind_value;
	enum kind kind;
	sp_val *data = sp_json_loads(json);

	if (sp_err())
		return NULL;

	if (!spv_is_dict(data))
		return static_cast<Record*>(sp_raise(&AttributeError, "'%s' object has no attribute 'get'",
				type_name(data)));

	kind_value = spv_has(data, "kind") ? spv_get(data, "kind") : spv_str("PROJECT_FACT");

	if (!kind_parse(spv_as_str(kind_value), &kind))
		return static_cast<Record*>(sp_raise(&ValueError, "%s is not a valid Kind", spv_repr(kind_value)));

	opts.tags = proposal_tags(spv_get(data, "tags"));

	if (!opts.tags)
		return NULL;

	return self->store->add(self->workspace_id, kind,
				   spv_truthy(spv_get(data, "subject"))
				   ? spv_to_str(spv_get(data, "subject")) : "",
				   spv_truthy(spv_get(data, "statement"))
				   ? spv_to_str(spv_get(data, "statement")) : "",
				   PROVENANCE_MODEL_DERIVED, &opts);
}

/**
 * @brief Runs one `spear-knowledge` command line.
 *
 * @param command  The command line as the model wrote it.
 * @param output   Receives the text the model reads.
 * @return The exit code: 0 on success, 1 for an unknown record, 2 for a
 *         refused or malformed command; -1 with a pending error.
 * @exception SqliteError when a query fails.
 */

int64_t WorkspaceKnowledgeDoor::run(const char *command, const char **output)
{
	static const enum lifecycle active[] = { LIFECYCLE_ACTIVE };
	const char *problem, *verb;
	Strv *words, *rest;
	Record *record;

	words = host_commands_words(command, WORKSPACE_KNOWLEDGE_COMMAND, &problem);

	if (!words)
		return -1;

	if (!sp_empty(problem)) {
		*output = (char *)problem;

		return 2;
	}

	verb = words->len > 1 ? words->items[1] : "";
	rest = Strv::slice(words, 2, SP_END);

	if (sp_streq(verb, "list") && !rest->len) {
		Vec *records = this->store->list(this->workspace_id,
							      active, 1);
		Strv *lines = Strv::create();
		size_t i;

		if (!records)
			return -1;

		for (i = 0; i < records->len; i++)
			lines->push(workspace_knowledge_summary(
					     static_cast<const Record*>(records->items[i]), WORKSPACE_KNOWLEDGE_SUMMARY_CHARS,
					     true));

		*output = lines->len ? sp_join("\n", lines) : sp_strdup("(no records)");

		return 0;
	}

	if (sp_streq(verb, "show") && rest->len == 1) {
		Vec *history;

		record = this->store->get(this->workspace_id, rest->items[0]);

		if (sp_err())
			return -1;

		if (!record || (record->lifecycle != LIFECYCLE_ACTIVE &&
				record->lifecycle != LIFECYCLE_STALE)) {
			*output = sp_fmt("%s: no such record in this workspace.", rest->items[0]);

			return 1;
		}

		history = this->store->history(this->workspace_id, rest->items[0]);

		if (!history)
			return -1;

		*output = workspace_knowledge_detail(record, history);

		return 0;
	}

	if (sp_streq(verb, "propose") && rest->len == 1) {
		record = door_propose(this, rest->items[0]);

		if (!record) {
			if (!sp_err_is(&ValueError) && !sp_err_is(&AttributeError))
				return -1;

			*output = sp_fmt("%s propose: %s", WORKSPACE_KNOWLEDGE_COMMAND, sp_err_msg());
			sp_err_clear();

			return 2;
		}

		*output = sp_fmt("%s proposed. It is not used until the operator accepts it.",
				 record->record_id);

		return 0;
	}

	*output = sp_fmt("usage: %s list | %s show <id> | %s propose "
			 "'<{\"kind\", \"subject\", \"statement\"} as JSON>'",
			 WORKSPACE_KNOWLEDGE_COMMAND, WORKSPACE_KNOWLEDGE_COMMAND,
			 WORKSPACE_KNOWLEDGE_COMMAND);

	return 2;
}

/**
 * @brief Where the knowledge database is.
 *
 * SPEAR_KNOWLEDGE_DB, else knowledge.sqlite3 under the state root.
 *
 * @return The file name; NULL with a pending error.
 * @exception RealStateInTest for a test run that names neither
 *            SPEAR_KNOWLEDGE_DB nor SPEAR_STATE_DIR: the default is a
 *            person's own knowledge, and no test may open it.
 */

char *workspace_knowledge_default_path(void)
{
	const char *configured = sp_env_get("SPEAR_KNOWLEDGE_DB", NULL);

	if (!sp_empty(configured))
		return sp_strdup(configured);

	if (state_paths_under_test() && sp_empty(sp_env_get("SPEAR_STATE_DIR", NULL)))
		return static_cast<char*>(sp_raise(&RealStateInTest, "a test must give the knowledge store its own "
				"path (SPEAR_KNOWLEDGE_DB or SPEAR_STATE_DIR)"));

	return sp_path_div(state_paths_state_dir(), "knowledge.sqlite3", NULL);
}

/**
 * @brief knowledge.sqlite3 under the common state root, when there is one.
 *
 * @return The file name, or NULL when there is no common root or no such file.
 */

char *workspace_knowledge_default_common_path(void)
{
	const char *root = state_paths_common_dir();
	char *path;

	if (!root)
		return NULL;

	path = sp_path_div(root, "knowledge.sqlite3", NULL);

	return sp_fs_is_file(path) ? path : NULL;
}
