/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The lifecycle of a turn that changes code to meet an authoritative source:
 * the evidence each side of the gap holds, the plan items it backs, the work
 * items they group into, and the write gate that asks for both halves and a
 * plan before anything writes.
 */

#include <client/task/work_phase.h>

#include <stdio.h>

#include <common/sp_re.h>
#include <client/normative/requirement_set.h>

static const char *const phase_names[] = {
	"investigate", "plan", "edit", "test", "review", "done",
};

/**
 * @brief The wire value of a phase.
 *
 * @param phase  Phase to name.
 * @return Its lower-case name, e.g. "investigate".
 */

const char *phase_str(enum phase phase)
{
	return phase_names[phase];
}

/*
 * A clause identifier as documents write them, reduced to the section number
 * a retrieval is recorded under; the trailing ordinal is dropped.
 */

#define SECTION_PATTERN "\\b(\\d+(?:\\.\\d+)+)(?:-\\d+)?\\b"

/* An opaque retrieval handle, whatever the store calls them. */

#define HANDLE_PATTERN "\\b[a-z]{2,4}-[0-9a-f]{8,}\\b"

/* Under a test directory, test_foo.c, foo_test.c. */

#define TEST_PATH_PATTERN                                                             \
	"(^|/)tests?/"                                                                \
	"|(^|/)test[_\\-][\\w.\\-]+$"                                                 \
	"|(^|/)[\\w.\\-]+[_\\-]tests?\\.\\w+$"

/*
 * Language that covers the other side of a condition: the case where the
 * behaviour must not happen, or must happen differently.
 */

#define NEGATIVE_BRANCH_PATTERN                                                       \
	"\\b(?:and\\s+when\\s+not|when\\s+(?:it\\s+is\\s+)?not|if\\s+not|otherwise|"  \
	"unless|but\\s+not|neither|no\\s+\\w+\\s+is|nothing\\s+is|does\\s+not|"       \
	"is\\s+not|only\\s+(?:when|if)|exactly\\s+one|absent|omitted|cleared|"        \
	"rejected|refused|fails?|failure|negative|opposite|conversely|"               \
	"whereas|while\\s+the\\s+other)\\b"

/* A correction that names somewhere in the code: a file, or a function call. */

#define NAMES_A_PATH_PATTERN "[\\w.\\-/]*\\w\\.[A-Za-z0-9_+]{1,8}\\b|\\b\\w+\\(\\)"

/*
 * A correction that moves work: calling something that already exists from
 * somewhere it is not called from today.
 */

#define MOVES_A_CALL_PATTERN                                                          \
	"\\b(?:call|calling|invoke|invoking|move|moving|relocate|hoist|reuse|"       \
	"trigger)\\b[^.;]{0,80}\\b(?:from|into|in|at|inside|within|to)\\b"

/* A scenario: the input, condition or path that triggers the behaviour. */

#define SCENARIO_PATTERN                                                              \
	"\\b(?:when|if|after|before|given|upon|once|with|for\\s+a|in\\s+the\\s+case|" \
	"send(?:s|ing)?|request(?:s|ing)?|set(?:s|ting)?|call(?:s|ing)?|"             \
	"provid(?:e|es|ing)|constructs?|build(?:s|ing)?)\\b"

/* An outcome: what the test observes, which is what makes it a test. */

#define OUTCOME_PATTERN                                                               \
	"\\b(?:expect(?:s|ed|ing)?|assert(?:s|ion|ed|ing)?|check(?:s|ed|ing)?\\s+that|" \
	"verif(?:y|ies|ied|ying)\\s+that|should\\s+(?:be|contain|carry|return|"       \
	"produce|emit|send|set|equal|have|fail|reject)|must\\s+(?:be|contain|"        \
	"return|produce|equal)|result(?:s|ing)?\\s+in|returns?\\s+|produces?\\s+|"    \
	"emits?\\s+|yields?\\s+|is\\s+(?:set|cleared|present|absent|rejected)|"       \
	"exactly\\s+one|no\\s+\\w+\\s+is\\s+sent)\\b"

/* "Run the tests and see": the whole statement, with nothing else in it. */

#define RUN_THE_SUITE_PATTERN                                                         \
	"^\\W*(?:the\\s+|existing\\s+|project'?s?\\s+|current\\s+)*"                   \
	"(?:fix\\s+will\\s+be\\s+validated\\s+by\\s+)?"                                \
	"(?:run(?:ning)?|execut(?:e|ing)|use|using|extend(?:ing)?|add(?:ing)?)?\\s*"  \
	"(?:the\\s+)?(?:existing\\s+|project'?s?\\s+|current\\s+|full\\s+)*"           \
	"(?:unit\\s+)?(?:test\\s+suite|tests?|ctest|make\\s+test|suite|"               \
	"test\\s+cases?)\\b[^.]{0,60}$"

/* Language that says a new test is being written. */

#define PLANS_NEW_TEST_PATTERN                                                        \
	"\\b(?:add|adding|write|writing|new|extend|extending|create|creating)\\b"

/* A plan item saying plainly that no automated test can reach this. */

#define NO_TEST_POSSIBLE_PATTERN                                                      \
	"\\bno\\s+(?:automated\\s+|executable\\s+)?test\\b"                           \
	"|\\bcannot\\s+be\\s+(?:automatically\\s+)?tested\\b"                         \
	"|\\bnot\\s+testable\\b|\\buntestable\\b"                                     \
	"|\\brequires?\\s+(?:real\\s+)?hardware\\b"

/* A path, or the tail of one. */

#define PATH_PATTERN "[\\w.\\-/]*\\w\\.[A-Za-z0-9_+]{1,8}\\b"

/* A quotation long enough to be a statement and not a name. */

#define QUOTE_PATTERN "[\"\xE2\x80\x9C]([^\"\xE2\x80\x9D]{24,})[\"\xE2\x80\x9D]"

/* The leaders a comment puts in front of each line of its text. */

#define COMMENT_LEADER_PATTERN "(?m)^[ \\t]*(?:/\\*+|\\*+/?|//+|#+)?[ \\t]?"

/**
 * @brief Compiles a constant pattern once and keeps it.
 *
 * @param slot     Where the compiled pattern is kept.
 * @param pattern  The pattern.
 * @param flags    SP_RE_* flags.
 * @return The compiled pattern.
 */

static const struct sp_re *rx(const struct sp_re **slot, const char *pattern, int flags)
{
	if (!*slot)
		*slot = sp_re_compile(pattern, flags);

	return *slot;
}

/**
 * @brief The path pattern, compiled.
 *
 * @return The compiled pattern.
 */

static const struct sp_re *path_re(void)
{
	static const struct sp_re *re;

	return rx(&re, PATH_PATTERN, 0);
}

/**
 * @brief The path pattern's matches in a text.
 *
 * @param text  Text to scan; NULL reads as "".
 * @return The matches in order.
 */

static struct sp_strv *paths_found(const char *text)
{
	return sp_re_findall(path_re(), text ? text : "");
}

/**
 * @brief Whether a path the turn wrote is part of the project's tests.
 *
 * By the shapes projects actually use: a directory called test or tests
 * anywhere in the path, or a base name that says so.
 *
 * @param path  The path; may be NULL.
 * @return True when it looks like a test.
 */

static bool looks_like_a_test(const char *path)
{
	static const struct sp_re *re;
	char *text = sp_lower(sp_replace(path ? path : "", "\\", "/"));

	return sp_re_search(rx(&re, TEST_PATH_PATTERN, 0), text) != NULL;
}

/**
 * @brief Whether a pattern matches anywhere in a text.
 *
 * @param slot     Where the compiled pattern is kept.
 * @param pattern  The pattern.
 * @param flags    SP_RE_* flags.
 * @param text     Text to search.
 * @return True on a match.
 */

static bool found_in(const struct sp_re **slot, const char *pattern, int flags, const char *text)
{
	return sp_re_search(rx(slot, pattern, flags), text ? text : "") != NULL;
}

static const char *base_name(const char *path);

/**
 * @brief What kind of validation a plan item has planned, if any.
 *
 * Derived from the statement and the evidence: a design names what makes the
 * behaviour happen and what result shows it worked.
 *
 * @param statement   The item's validation text; may be NULL.
 * @param read_files  Files read this turn; NULL for none.
 * @return WORK_PHASE_FOCUSED_PLANNED, WORK_PHASE_EXISTING_PROVEN or
 *         WORK_PHASE_NOT_PRACTICAL, or "" when the statement is not a design.
 */

const char *work_phase_validation_design(const char *statement, const struct sp_set *read_files)
{
	static const struct sp_re *no_test, *scenario_re, *outcome_re, *plans_new;
	char *text = sp_strip(statement ? statement : "");
	struct sp_set *named = sp_set_new(), *opened = sp_set_new();
	struct sp_strv *found, *read;
	bool scenario, outcome;
	size_t i;

	if (!*text)
		return "";

	if (found_in(&no_test, NO_TEST_POSSIBLE_PATTERN, SP_RE_I, text)) {
		/* An admission needs a reason; "it cannot be tested" alone is a shrug. */

		return found_in(&scenario_re, SCENARIO_PATTERN, SP_RE_I, text) ||
				       sp_contains(sp_lower(text), " because ") ?
			       WORK_PHASE_NOT_PRACTICAL :
			       "";
	}

	scenario = found_in(&scenario_re, SCENARIO_PATTERN, SP_RE_I, text);
	outcome = found_in(&outcome_re, OUTCOME_PATTERN, SP_RE_I, text);

	if (!(scenario && outcome))
		return "";

	/*
	 * A test that already exists counts only where the turn has actually
	 * read it.
	 */

	found = paths_found(text);
	for (i = 0; i < found->len; i++)
		sp_set_add(named, base_name(found->items[i]));

	read = read_files ? sp_set_items(read_files) : sp_strv_new();
	for (i = 0; i < read->len; i++)
		sp_set_add(opened, base_name(read->items[i]));

	if (!sp_set_isdisjoint(named, opened) &&
	    !found_in(&plans_new, PLANS_NEW_TEST_PATTERN, SP_RE_I, text))
		return WORK_PHASE_EXISTING_PROVEN;

	return WORK_PHASE_FOCUSED_PLANNED;
}

/**
 * @brief The section numbers a text cites.
 *
 * @param text  Text to scan; may be NULL.
 * @return The set of section numbers.
 */

static struct sp_set *sections(const char *text)
{
	static const struct sp_re *re;

	return sp_set_from_strv(sp_re_findall(rx(&re, SECTION_PATTERN, 0), text ? text : ""));
}

/**
 * @brief The retrieval handles a text cites, lower-cased.
 *
 * @param text  Text to scan; may be NULL.
 * @return The set of handles.
 */

static struct sp_set *handles(const char *text)
{
	static const struct sp_re *re;
	struct sp_strv *found = sp_re_findall(rx(&re, HANDLE_PATTERN, 0), text ? text : "");
	struct sp_set *out = sp_set_new();
	size_t i;

	for (i = 0; i < found->len; i++)
		sp_set_add(out, sp_lower(found->items[i]));

	return out;
}

/**
 * @brief The last component of a path, trailing slashes ignored.
 *
 * @param path  The path; may be NULL.
 * @return The base name, "" for none.
 */

static const char *base_name(const char *path)
{
	char *tail;

	sp_rpartition(sp_rstrip_chars(path ? path : "", "/"), "/", NULL, &tail);

	return tail;
}

/**
 * @brief Text as prose: comment leaders gone, whitespace collapsed.
 *
 * @param text  Text; may be NULL.
 * @return The flattened text.
 */

static char *flat(const char *text)
{
	static const struct sp_re *re;
	char *bare = sp_re_sub(rx(&re, COMMENT_LEADER_PATTERN, 0), "", text ? text : "", 0);

	return sp_join(" ", sp_split(bare, NULL));
}

/**
 * @brief An evidence state holding nothing.
 *
 * @return The state.
 */

struct evidence_state *evidence_state_new(void)
{
	struct evidence_state *self = SP_NEW(struct evidence_state);

	self->authority_keys = sp_set_new();
	self->authority_units = 0;
	self->implementation_files = sp_set_new();
	self->root = "";

	return self;
}

/**
 * @brief Adds authoritative evidence.
 *
 * @param self   Evidence state.
 * @param keys   Sections and handles returned; lower-cased, empty ones skipped. May be NULL.
 * @param units  Units of text to add; negative counts as 0.
 * @return self.
 */

struct evidence_state *evidence_state_observe_authority(struct evidence_state *self,
							const struct sp_strv *keys,
							int64_t units)
{
	size_t i;

	for (i = 0; keys && i < keys->len; i++) {
		if (!sp_empty(keys->items[i]))
			sp_set_add(self->authority_keys, sp_lower(keys->items[i]));
	}

	self->authority_units += units > 0 ? units : 0;

	return self;
}

/**
 * @brief Whether a path belongs to the session's tree.
 *
 * A relative path is in the tree by construction; an absolute one only when
 * it lies under the root.
 *
 * @param self  Evidence state.
 * @param path  The path.
 * @return True when the path counts as this implementation.
 */

static bool inside(const struct evidence_state *self, const char *path)
{
	char *root;

	if (sp_empty(self->root) || !sp_startswith(path, "/"))
		return true;

	root = sp_rstrip_chars(self->root, "/");

	return sp_streq(path, root) || sp_startswith(path, sp_cat(root, "/", NULL));
}

/**
 * @brief Adds implementation files, keeping only those inside the session's tree.
 *
 * @param self   Evidence state.
 * @param paths  Files a reading tool showed; empty ones skipped. May be NULL.
 * @return self.
 */

struct evidence_state *evidence_state_observe_implementation(struct evidence_state *self,
							     const struct sp_strv *paths)
{
	size_t i;

	for (i = 0; paths && i < paths->len; i++) {
		const char *path = paths->items[i];

		if (!sp_empty(path) && inside(self, path))
			sp_set_add(self->implementation_files, path);
	}

	return self;
}

/**
 * @brief Whether anything was retrieved from the authoritative source.
 *
 * @param self  Evidence state.
 * @return True when a key or a unit of text is held.
 */

bool evidence_state_has_authority(const struct evidence_state *self)
{
	return sp_set_len(self->authority_keys) || self->authority_units > 0;
}

/**
 * @brief Whether any implementation file was read.
 *
 * @param self  Evidence state.
 * @return True when at least one file is held.
 */

bool evidence_state_has_implementation(const struct evidence_state *self)
{
	return sp_set_len(self->implementation_files) > 0;
}

/**
 * @brief Whether the cited provision was actually retrieved.
 *
 * A handle matches exactly. A section matches when that section was read, or
 * something inside it; reading a chapter heading does not back the rule under it.
 *
 * @param self      Evidence state.
 * @param citation  The citation as the plan item wrote it.
 * @return True when the citation is backed.
 */

bool evidence_state_backs_requirement(const struct evidence_state *self, const char *citation)
{
	struct sp_set *read = sp_set_new();
	struct sp_strv *keys, *cited, *deeper;
	size_t i, j;

	if (!sp_set_isdisjoint(handles(citation), self->authority_keys))
		return true;

	keys = sp_set_items(self->authority_keys);
	for (i = 0; i < keys->len; i++) {
		const char *key = keys->items[i];

		if (*key && sp_isdigit(sp_cpslice(key, 0, 1)))
			sp_set_add(read, key);
	}

	cited = sp_set_items(sections(citation));
	deeper = sp_set_items(read);

	for (i = 0; i < cited->len; i++) {
		char *prefix = sp_cat(cited->items[i], ".", NULL);

		if (sp_set_has(read, cited->items[i]))
			return true;

		for (j = 0; j < deeper->len; j++) {
			if (sp_startswith(deeper->items[j], prefix))
				return true;
		}
	}

	return false;
}

/**
 * @brief Reads a file as text, undecodable bytes replaced.
 *
 * @param path  File to read.
 * @return Its text; NULL when it cannot be opened or read.
 */

static char *read_text(const char *path)
{
	struct sp_buf *buf = sp_buf_new();
	char chunk[65536];
	size_t n;
	FILE *handle = fopen(path, "rb");

	if (!handle)
		return NULL;

	while ((n = fread(chunk, 1, sizeof(chunk), handle)) > 0)
		sp_buf_addn(buf, chunk, n);

	if (ferror(handle)) {
		fclose(handle);

		return NULL;
	}

	fclose(handle);

	return sp_utf8_replace(buf->data ? buf->data : "", buf->len);
}

/**
 * @brief A path joined under a root, as a path join does it.
 *
 * @param root  Root directory; may be "".
 * @param path  Path to join; an absolute one stands alone.
 * @return The joined path.
 */

static char *join_path(const char *root, const char *path)
{
	if (sp_empty(root) || sp_startswith(path, "/"))
		return sp_strdup(path);

	if (sp_endswith(root, "/"))
		return sp_cat(root, path, NULL);

	return sp_cat(root, "/", path, NULL);
}

/**
 * @brief Whether the citation quotes the tree's own statement of a requirement.
 *
 * A quotation of at least 24 characters must appear verbatim, as prose, in a
 * file the citation names and the turn read.
 *
 * @param self      Evidence state.
 * @param citation  The citation as the plan item wrote it.
 * @return True when such a quotation is found; unreadable files back nothing.
 */

bool evidence_state_backs_contract(const struct evidence_state *self, const char *citation)
{
	static const struct sp_re *quote_re;
	struct sp_strv *raw, *quotes = sp_strv_new(), *files;
	struct sp_set *named = sp_set_new();
	size_t i, j, k;

	raw = sp_re_findall(rx(&quote_re, QUOTE_PATTERN, 0), citation ? citation : "");
	for (i = 0; i < raw->len; i++) {
		char *quote = sp_rstrip_chars(flat(raw->items[i]), ".\xE2\x80\xA6 ");

		if (sp_cplen(quote) >= 24)
			sp_strv_push(quotes, quote);
	}

	if (!quotes->len)
		return false;

	raw = paths_found(citation);
	for (i = 0; i < raw->len; i++)
		sp_set_add(named, base_name(raw->items[i]));

	files = sp_set_items(self->implementation_files);
	for (i = 0; i < files->len; i++) {
		const char *path = files->items[i];
		const char *candidates[2];

		if (!sp_set_has(named, base_name(path)))
			continue;

		candidates[0] = path;
		candidates[1] = join_path(self->root, path);

		for (j = 0; j < 2; j++) {
			char *text = read_text(candidates[j]);

			if (!text)
				continue;

			text = flat(text);
			for (k = 0; k < quotes->len; k++) {
				if (strstr(text, quotes->items[k]))
					return true;
			}

			break;
		}
	}

	return false;
}

/**
 * @brief Whether a file the citation names was actually read.
 *
 * @param self      Evidence state.
 * @param citation  Text naming files, with or without their directory.
 * @return True when one of the named base names was read.
 */

bool evidence_state_backs_implementation(const struct evidence_state *self, const char *citation)
{
	struct sp_set *names = sp_set_new();
	struct sp_strv *files = sp_set_items(self->implementation_files);
	struct sp_strv *found;
	size_t i;

	for (i = 0; i < files->len; i++)
		sp_set_add(names, base_name(files->items[i]));

	sp_set_del(names, "");

	found = paths_found(citation);
	for (i = 0; i < found->len; i++) {
		if (sp_set_has(names, base_name(found->items[i])))
			return true;
	}

	return false;
}

/**
 * @brief What the session holds, in the spelling it holds it.
 *
 * @param self            Evidence state.
 * @param implementation  True lists the files read, false the authority keys.
 * @param limit           How many to show before "and N more"; 12 by default.
 * @return The sorted list, or "(nothing read yet)".
 */

const char *evidence_state_summary(const struct evidence_state *self, bool implementation,
				   int64_t limit)
{
	struct sp_strv *found = sp_set_sorted(implementation ? self->implementation_files :
							       self->authority_keys);
	char *shown;

	if (!found->len)
		return "(nothing read yet)";

	shown = sp_join(", ", sp_strv_slice(found, 0, limit));

	if ((int64_t)found->len > limit)
		return sp_fmt("%s and %lld more", shown, (long long)((int64_t)found->len - limit));

	return shown;
}

/**
 * @brief The evidence as a dict, for diagnostics.
 *
 * @param self  Evidence state.
 * @return {"authority_units", "authority_keys", "implementation_files"}, lists sorted.
 */

sp_val *evidence_state_to_val(const struct evidence_state *self)
{
	return spv_dict_of("authority_units", spv_int(self->authority_units),
			   "authority_keys", spv_from_strv(sp_set_sorted(self->authority_keys)),
			   "implementation_files",
			   spv_from_strv(sp_set_sorted(self->implementation_files)), NULL);
}

/**
 * @brief The names of the seven fields a plan item must fill, in declaration order.
 *
 * @return "requirement", "requirement_evidence", "current_behaviour",
 *         "implementation_evidence", "gap", "correction", "validation".
 */

const struct sp_strv *gap_item_fields(void)
{
	static struct sp_strv *fields;

	if (!fields)
		fields = sp_strv_of("requirement", "requirement_evidence", "current_behaviour",
				    "implementation_evidence", "gap", "correction", "validation",
				    NULL);

	return fields;
}

/**
 * @brief An empty plan item with the default disposition.
 *
 * @return The item.
 */

struct gap_item *gap_item_new(void)
{
	struct gap_item *self = SP_NEW(struct gap_item);

	self->requirement = "";
	self->requirement_evidence = "";
	self->current_behaviour = "";
	self->implementation_evidence = "";
	self->gap = "";
	self->correction = "";
	self->validation = "";
	self->disposition = disposition_str(DISPOSITION_CHANGE_PLANNED);
	self->bound_to = "";
	self->branch_gap = "";
	self->testability = "";

	return self;
}

/**
 * @brief A copy of a plan item, to change without touching the original.
 *
 * @param item  Plan item.
 * @return The copy.
 */

static struct gap_item *gap_item_copy(const struct gap_item *item)
{
	struct gap_item *copy = SP_NEW(struct gap_item);

	*copy = *item;

	return copy;
}

/**
 * @brief The address of one of the seven text fields, by name.
 *
 * @param self  Plan item.
 * @param name  One of gap_item_fields().
 * @return The field.
 */

static const char **gap_item_field(struct gap_item *self, const char *name)
{
	if (sp_streq(name, "requirement"))
		return &self->requirement;
	if (sp_streq(name, "requirement_evidence"))
		return &self->requirement_evidence;
	if (sp_streq(name, "current_behaviour"))
		return &self->current_behaviour;
	if (sp_streq(name, "implementation_evidence"))
		return &self->implementation_evidence;
	if (sp_streq(name, "gap"))
		return &self->gap;
	if (sp_streq(name, "correction"))
		return &self->correction;

	return &self->validation;
}

/**
 * @brief The text of a value as an argument field: "" for a missing or falsy one.
 *
 * @param value  The value; may be NULL.
 * @return Its text, stripped.
 */

static char *arg_text(const sp_val *value)
{
	return sp_strip(spv_truthy(value) ? spv_to_str(value) : "");
}

/**
 * @brief Reads a plan item from a tool call's arguments.
 *
 * Each of the seven fields is stripped. A disposition the plan tool may not
 * state falls back to the default.
 *
 * @param raw  Arguments dict; anything else reads as empty.
 * @return The item.
 */

struct gap_item *gap_item_from_mapping(const sp_val *raw)
{
	struct gap_item *self = gap_item_new();
	const struct sp_strv *fields = gap_item_fields();
	char *stated;
	size_t i;

	if (!spv_is_dict(raw))
		raw = NULL;

	stated = sp_lower(arg_text(spv_get(raw, "disposition")));
	if (sp_set_has(requirement_set_stated(), stated))
		self->disposition = stated;

	for (i = 0; i < fields->len; i++)
		*gap_item_field(self, fields->items[i]) = arg_text(spv_get(raw, fields->items[i]));

	return self;
}

/**
 * @brief The fields this item left empty.
 *
 * @param self  Plan item.
 * @return Their names, in declaration order.
 */

struct sp_strv *gap_item_missing(const struct gap_item *self)
{
	const struct sp_strv *fields = gap_item_fields();
	struct sp_strv *empty = sp_strv_new();
	size_t i;

	for (i = 0; i < fields->len; i++) {
		if (sp_empty(*gap_item_field((struct gap_item *)self, fields->items[i])))
			sp_strv_push(empty, fields->items[i]);
	}

	return empty;
}

/**
 * @brief The disposition, corrected by the item's own content.
 *
 * An item labelled undetermined that names a gap and a place to change has
 * determined it: the fields decide, not the label.
 *
 * @param self  Plan item.
 * @return The disposition to record.
 */

const char *gap_item_settled_disposition(const struct gap_item *self)
{
	static const struct sp_re *call_re;
	struct sp_strv *names;

	if (!sp_streq(self->disposition, disposition_str(DISPOSITION_UNDETERMINED)))
		return self->disposition;

	names = paths_found(self->correction);
	if (!names->len)
		names = sp_re_findall(rx(&call_re, "\\b\\w+\\(\\)", 0), self->correction);

	return names->len && !sp_empty(self->gap) ? disposition_str(DISPOSITION_CHANGE_PLANNED) :
						    self->disposition;
}

/**
 * @brief What makes two plan items the same item.
 *
 * The provision when one was resolved, else the normalised citation; never the
 * free-text requirement, which a model rewords between calls.
 *
 * @param self  Plan item.
 * @return The identity.
 */

const char *gap_item_identity(const struct gap_item *self)
{
	if (!sp_empty(self->bound_to))
		return self->bound_to;

	return sp_cpslice(sp_join(" ", sp_split(sp_lower(self->requirement_evidence), NULL)), 0,
			  120);
}

/**
 * @brief The item as a dict, for diagnostics.
 *
 * @param self  Plan item.
 * @return The seven fields, then "disposition" and "bound_to".
 */

sp_val *gap_item_to_val(const struct gap_item *self)
{
	const struct sp_strv *fields = gap_item_fields();
	sp_val *out = spv_dict();
	size_t i;

	for (i = 0; i < fields->len; i++)
		spv_set_str(out, fields->items[i],
			    *gap_item_field((struct gap_item *)self, fields->items[i]));

	spv_set_str(out, "disposition", self->disposition);
	spv_set_str(out, "bound_to", self->bound_to);

	return out;
}

/**
 * @brief An open work item with empty sets.
 *
 * @param key  Its name, e.g. "work-1".
 * @return The work item.
 */

struct work_item *work_item_new(const char *key)
{
	struct work_item *self = SP_NEW(struct work_item);

	self->key = key;
	self->requirements = sp_set_new();
	self->paths = sp_set_new();
	self->symbols = sp_set_new();
	self->coupled = sp_set_new();
	self->depends_on = sp_set_new();
	self->closed = false;
	self->reopened = 0;

	return self;
}

/**
 * @brief Whether this work item authorises an edit to a file.
 *
 * @param self  Work item.
 * @param path  File about to be written; may be NULL.
 * @return True when the file's base name is among the item's paths.
 */

bool work_item_covers(const struct work_item *self, const char *path)
{
	return sp_set_has(self->paths, base_name(path ? path : ""));
}

/**
 * @brief The work item as a dict, for diagnostics.
 *
 * @param self  Work item.
 * @return {"key", "requirements", "paths", "symbols", "coupled", "depends_on",
 *         "closed", "reopened"}, sets as sorted lists.
 */

sp_val *work_item_to_val(const struct work_item *self)
{
	return spv_dict_of("key", spv_str(self->key),
			   "requirements", spv_from_strv(sp_set_sorted(self->requirements)),
			   "paths", spv_from_strv(sp_set_sorted(self->paths)),
			   "symbols", spv_from_strv(sp_set_sorted(self->symbols)),
			   "coupled", spv_from_strv(sp_set_sorted(self->coupled)),
			   "depends_on", spv_from_strv(sp_set_sorted(self->depends_on)),
			   "closed", spv_bool(self->closed),
			   "reopened", spv_int(self->reopened), NULL);
}

/**
 * @brief The functions and types a plan item names, as it names them.
 *
 * @param text  Text to scan; may be NULL.
 * @return The set of symbols.
 */

static struct sp_set *symbols_in(const char *text)
{
	static const struct sp_re *call_re, *constant_re;
	struct sp_set *out = sp_set_new();
	struct sp_strv *found;
	size_t i;

	text = text ? text : "";
	found = sp_re_findall(rx(&call_re, "\\b[A-Za-z_]\\w{2,}\\s*\\(\\)", 0), text);
	for (i = 0; i < found->len; i++)
		sp_set_add(out, sp_rstrip_chars(found->items[i], "()"));

	found = sp_re_findall(rx(&constant_re, "\\b[A-Z][A-Za-z0-9]*_[A-Z0-9_]{2,}\\b", 0), text);
	for (i = 0; i < found->len; i++)
		sp_set_add(out, found->items[i]);

	return out;
}

/**
 * @brief The files a plan item names, by base name.
 *
 * @param text  Text to scan; may be NULL.
 * @return The set of base names, abbreviations such as "e.g" left out.
 */

static struct sp_set *paths_in(const char *text)
{
	static const struct sp_re *abbreviation;
	struct sp_strv *found = paths_found(text);
	struct sp_set *out = sp_set_new();
	size_t i;

	for (i = 0; i < found->len; i++) {
		const char *base = base_name(found->items[i]);

		if (strchr(base, '.') &&
		    !sp_re_fullmatch(rx(&abbreviation, "(?:e\\.g|i\\.e|etc)\\.?", SP_RE_I), base))
			sp_set_add(out, base);
	}

	return out;
}

/**
 * @brief Builds a verdict.
 *
 * @param item      The item judged.
 * @param accepted  Whether it stands.
 * @param reason    Why not; NULL reads as "".
 * @return The verdict.
 */

struct item_verdict *item_verdict_new(struct gap_item *item, bool accepted, const char *reason)
{
	struct item_verdict *self = SP_NEW(struct item_verdict);

	self->item = item;
	self->accepted = accepted;
	self->reason = reason ? reason : "";

	return self;
}

/**
 * @brief Builds a plan acceptance.
 *
 * @param accepted  Verdicts that stand (struct item_verdict *); NULL for none.
 * @param rejected  Verdicts refused (struct item_verdict *); NULL for none.
 * @return The acceptance.
 */

struct plan_acceptance *plan_acceptance_new(struct sp_vec *accepted, struct sp_vec *rejected)
{
	struct plan_acceptance *self = SP_NEW(struct plan_acceptance);

	self->accepted = accepted ? accepted : sp_vec_new();
	self->rejected = rejected ? rejected : sp_vec_new();

	return self;
}

/**
 * @brief Whether at least one item was accepted.
 *
 * @param self  Plan acceptance.
 * @return True when the accepted list is not empty.
 */

bool plan_acceptance_any_accepted(const struct plan_acceptance *self)
{
	return self->accepted->len > 0;
}

/**
 * @brief What to tell the model when something was refused.
 *
 * @param self  Plan acceptance.
 * @return A numbered list of the refused items with their reasons, or "".
 */

const char *plan_acceptance_report(const struct plan_acceptance *self)
{
	struct sp_strv *lines;
	size_t i;

	if (!self->rejected->len)
		return "";

	lines = sp_strv_of(sp_fmt("%zu plan item(s) were not accepted:", self->rejected->len),
			   NULL);

	for (i = 0; i < self->rejected->len; i++) {
		const struct item_verdict *verdict =
			SP_VEC_AT(struct item_verdict, self->rejected, i);
		const char *head = sp_or(verdict->item->requirement, "(unnamed requirement)");

		sp_strv_push(lines, sp_fmt("  %zu. %s \xE2\x80\x94 %s", i + 1,
					   sp_cpslice(head, 0, 90), verdict->reason));
	}

	return sp_join("\n", lines);
}

/**
 * @brief Builds a write decision.
 *
 * @param allowed  Whether the write may run.
 * @param reason   Refusal token; NULL reads as "".
 * @param message  Refusal text; NULL reads as "".
 * @return The decision.
 */

struct write_decision *write_decision_new(bool allowed, const char *reason, const char *message)
{
	struct write_decision *self = SP_NEW(struct write_decision);

	self->allowed = allowed;
	self->reason = reason ? reason : "";
	self->message = message ? message : "";

	return self;
}

/**
 * @brief Builds a replan record.
 *
 * @param reason       Why the plan changed.
 * @param invalidated  Requirement of the item at fault; may be "".
 * @param evidence     What was found; may be "".
 * @return The record.
 */

struct replan *replan_new(const char *reason, const char *invalidated, const char *evidence)
{
	struct replan *self = SP_NEW(struct replan);

	self->reason = reason;
	self->invalidated = invalidated ? invalidated : "";
	self->evidence = evidence ? evidence : "";

	return self;
}

/**
 * @brief A disengaged ledger in INVESTIGATE, holding nothing.
 *
 * @return The ledger.
 */

struct work_phase_ledger *work_phase_ledger_new(void)
{
	struct work_phase_ledger *self = SP_NEW(struct work_phase_ledger);

	self->engaged = false;
	self->phase = PHASE_INVESTIGATE;
	self->evidence = evidence_state_new();
	self->requirements = requirement_set_new(NULL, NULL);
	self->items = sp_vec_new();
	self->rejected = sp_vec_new();
	self->replans = sp_vec_new();
	self->revised = spv_list();
	self->idle_revisions = 0;
	self->replan_pending = false;
	self->_planned_at = spv_dict();
	self->work_items = sp_vec_new();
	self->_branch_asked = sp_set_new();
	self->_context_asked = sp_set_new();
	self->_point_asked = sp_set_new();
	self->first_write_phase = "";
	self->writes = 0;
	self->refusals = 0;
	self->validations = spv_list();
	self->failed_validations = spv_dict();
	self->written = sp_set_new();
	self->consecutive_without_evidence = 0;
	self->syntheses_forced = 0;
	self->calls_since_investigated = 0;
	self->plan_demands = 0;

	return self;
}

/**
 * @brief Decides whether this lifecycle governs the turn at all.
 *
 * Both halves, and only both: a bound source and a requested change. Evidence
 * the session already holds settles the authority half; the implementation
 * still has to be read in this turn.
 *
 * @param self             Ledger.
 * @param authority_bound  The turn is bound to an authoritative source.
 * @param write_requested  The user asked for the code to change.
 * @param root             Tree the session is about; NULL or "" for no boundary.
 * @param prior_authority  Clauses earlier turns retrieved; may be NULL.
 * @param requirements     The carried contract; NULL when the turn set its own scope.
 * @return Whether the ledger is engaged.
 */

bool work_phase_ledger_engage(struct work_phase_ledger *self, bool authority_bound,
			      bool write_requested, const char *root,
			      const struct sp_strv *prior_authority,
			      struct requirement_set *requirements)
{
	struct sp_set *carried_keys;
	struct sp_strv *keys;
	size_t i;

	self->engaged = authority_bound && write_requested;
	self->evidence->root = root ? root : "";

	/* Evidence the session holds settles the authority half only. */

	evidence_state_observe_authority(self->evidence, prior_authority, 0);

	if (requirements && self->engaged) {
		self->requirements = requirements;
		carried_keys = sp_set_new();

		for (i = 0; i < requirements->items->len; i++) {
			const struct requirement *item =
				SP_VEC_AT(struct requirement, requirements->items, i);

			sp_set_update(carried_keys, requirement_set_citations_in(item->key));

			if (!sp_empty(item->section))
				sp_set_add(carried_keys, item->section);

			if (!sp_empty(item->source_id))
				sp_set_add(carried_keys, item->source_id);
		}

		/* ...and the section each printed citation sits in, ordinal stripped. */

		keys = sp_set_items(carried_keys);
		for (i = 0; i < keys->len; i++) {
			char *head;

			if (strchr(keys->items[i], '-') &&
			    sp_rpartition(keys->items[i], "-", &head, NULL))
				sp_set_add(carried_keys, head);
		}

		evidence_state_observe_authority(self->evidence, sp_set_items(carried_keys), 0);
	}

	return self->engaged;
}

/**
 * @brief Counts a call as progress or as barren.
 *
 * @param self    Ledger.
 * @param gained  Whether the call added evidence.
 */

static void count_progress(struct work_phase_ledger *self, bool gained)
{
	if (gained)
		self->consecutive_without_evidence = 0;
	else
		self->consecutive_without_evidence++;
}

/**
 * @brief Moves an engaged turn to PLAN once both halves are in hand.
 *
 * @param self  Ledger.
 */

static void open_plan(struct work_phase_ledger *self)
{
	if (self->engaged && self->phase == PHASE_INVESTIGATE &&
	    evidence_state_has_authority(self->evidence) &&
	    evidence_state_has_implementation(self->evidence))
		self->phase = PHASE_PLAN;
}

/**
 * @brief Records one tool call and what it added to either side of the gap.
 *
 * Totals are passed, not deltas. A call that established nothing is counted
 * as barren; only a run of them means the session is circling.
 *
 * @param self                  Ledger.
 * @param authority_keys        Sections and handles retrieved so far; may be NULL.
 * @param authority_units       Units of authoritative text shown so far.
 * @param implementation_paths  Files read so far; may be NULL.
 * @return self.
 */

struct work_phase_ledger *work_phase_ledger_observe_call(
	struct work_phase_ledger *self, const struct sp_strv *authority_keys,
	int64_t authority_units, const struct sp_strv *implementation_paths)
{
	size_t keys_before = sp_set_len(self->evidence->authority_keys);
	int64_t units_before = self->evidence->authority_units;
	size_t files_before = sp_set_len(self->evidence->implementation_files);
	bool planning;

	evidence_state_observe_authority(self->evidence, authority_keys, 0);
	if (authority_units > self->evidence->authority_units)
		self->evidence->authority_units = authority_units;
	evidence_state_observe_implementation(self->evidence, implementation_paths);

	count_progress(self, keys_before != sp_set_len(self->evidence->authority_keys) ||
				     units_before != self->evidence->authority_units ||
				     files_before !=
					     sp_set_len(self->evidence->implementation_files));

	/*
	 * Counted only when the turn was already past investigating: the call
	 * that completes it earned the right to plan.
	 */

	planning = self->phase == PHASE_PLAN;
	open_plan(self);

	if (planning)
		self->calls_since_investigated++;

	return self;
}

/**
 * @brief Which half of the question is still unanswered.
 *
 * @param self  Ledger.
 * @return WORK_PHASE_NO_AUTHORITY and/or WORK_PHASE_NO_IMPLEMENTATION, in that order.
 */

struct sp_strv *work_phase_ledger_investigation_gaps(const struct work_phase_ledger *self)
{
	struct sp_strv *missing = sp_strv_new();

	if (!evidence_state_has_authority(self->evidence))
		sp_strv_push(missing, WORK_PHASE_NO_AUTHORITY);

	if (!evidence_state_has_implementation(self->evidence))
		sp_strv_push(missing, WORK_PHASE_NO_IMPLEMENTATION);

	return missing;
}

/**
 * @brief Whether both halves of the gap are in hand.
 *
 * @param self  Ledger.
 * @return True when no investigation gap remains.
 */

bool work_phase_ledger_investigation_complete(const struct work_phase_ledger *self)
{
	return work_phase_ledger_investigation_gaps(self)->len == 0;
}

static struct gap_item *bound(struct work_phase_ledger *self, struct gap_item *item);
static struct item_verdict *judge(struct work_phase_ledger *self, struct gap_item *item,
				  bool declared);
static sp_val *evidence_mark(const struct work_phase_ledger *self);
static struct work_item *place(struct work_phase_ledger *self, const struct gap_item *item);

/**
 * @brief Takes a plan, keeping only the items the evidence actually backs.
 *
 * A second item for the same provision revises the first. Rejected items are
 * kept with their reason. An accepted plan moves the turn to EDIT.
 *
 * @param self          Ledger.
 * @param raw_items     List of argument dicts, one per item; may be NULL.
 * @param supersedes    Requirement of the item this call replaces; NULL or "" for none.
 * @param reason        Why the plan changed; NULL or "" for none.
 * @param new_evidence  What was found since; NULL or "" for none.
 * @return What was accepted and what was refused.
 */

struct plan_acceptance *work_phase_ledger_record_plan(struct work_phase_ledger *self,
						      const sp_val *raw_items,
						      const char *supersedes, const char *reason,
						      const char *new_evidence)
{
	struct sp_vec *accepted = sp_vec_new(), *rejected = sp_vec_new();
	bool declared;
	sp_val *raw;
	size_t i, j;

	/*
	 * A supersede that names what it found is a revision with its evidence
	 * stated, and is not held to the counters.
	 */

	declared = !sp_empty(supersedes) || !sp_empty(new_evidence);

	SPV_LIST_FOREACH(raw_items, raw) {
		struct item_verdict *verdict =
			judge(self, bound(self, gap_item_from_mapping(raw)), declared);

		sp_vec_push(verdict->accepted ? accepted : rejected, verdict);
	}

	if (!sp_empty(supersedes) || !sp_empty(reason))
		sp_vec_push(self->replans, replan_new(sp_or(reason, "replanned"),
						      supersedes ? supersedes : "",
						      new_evidence ? new_evidence : ""));

	/* Only once a replacement is accepted, or the requirement is left with nothing. */

	if (!sp_empty(supersedes) && accepted->len) {
		struct sp_vec *kept = sp_vec_new();

		for (i = 0; i < self->items->len; i++) {
			struct gap_item *item = SP_VEC_AT(struct gap_item, self->items, i);

			if (!sp_streq(item->requirement, supersedes))
				sp_vec_push(kept, item);
		}

		self->items = kept;
	}

	/* One item per provision: a second call for the same requirement revises it. */

	for (i = 0; i < accepted->len; i++) {
		struct item_verdict *verdict = SP_VEC_AT(struct item_verdict, accepted, i);
		const char *identity = gap_item_identity(verdict->item);
		ssize_t at = -1;
		sp_val *mark;

		for (j = 0; j < self->items->len; j++) {
			if (sp_streq(gap_item_identity(SP_VEC_AT(struct gap_item, self->items, j)),
				     identity))
				at = (ssize_t)j;
		}

		if (at < 0) {
			sp_vec_push(self->items, verdict->item);
			spv_set(self->_planned_at, identity, evidence_mark(self));
			work_phase_ledger_couple(self, place(self, verdict->item));
		} else {
			bool fresh;

			mark = evidence_mark(self);
			fresh = !spv_eq(mark, spv_get(self->_planned_at, identity));
			spv_append(self->revised,
				   spv_dict_of("requirement", spv_str(identity),
					       "from",
					       spv_str(SP_VEC_AT(struct gap_item, self->items, at)
							       ->disposition),
					       "to", spv_str(verdict->item->disposition),
					       "new_evidence", spv_bool(fresh), NULL));

			if (!fresh)
				self->idle_revisions++;

			self->items->items[at] = verdict->item;
			spv_set(self->_planned_at, identity, mark);
			work_phase_ledger_couple(self, place(self, verdict->item));
		}
	}

	sp_vec_extend(self->rejected, rejected);

	if (accepted->len)
		self->replan_pending = false;

	/*
	 * Bind each accepted item to the carried requirement it answers; an
	 * item that answers nothing carried closes nothing either.
	 */

	for (i = 0; i < accepted->len; i++) {
		const struct gap_item *item = SP_VEC_AT(struct item_verdict, accepted, i)->item;

		requirement_set_dispose(self->requirements, item->requirement_evidence,
					gap_item_settled_disposition(item),
					sp_cpslice(item->correction, 0, 200), NULL);
	}

	if (self->items->len && (self->phase == PHASE_INVESTIGATE || self->phase == PHASE_PLAN ||
				 self->phase == PHASE_REVIEW))
		self->phase = PHASE_EDIT;

	self->consecutive_without_evidence = 0;

	return plan_acceptance_new(accepted, rejected);
}

/**
 * @brief Puts a plan item in the work item it belongs to, or opens one.
 *
 * Belonging is decided by the code: an item touching a file or a symbol
 * another item already touches is the same piece of work. A test file is
 * where the proof goes, not what the change is about, so it does not group.
 *
 * @param self  Ledger.
 * @param item  Accepted plan item.
 * @return The work item it now belongs to.
 */

static struct work_item *place(struct work_phase_ledger *self, const struct gap_item *item)
{
	struct sp_set *named = sp_set_union(paths_in(item->implementation_evidence),
					    paths_in(item->correction));
	struct sp_set *symbols = sp_set_union(symbols_in(item->correction),
					      symbols_in(item->current_behaviour));
	struct sp_set *paths = sp_set_new();
	struct sp_strv *listed = sp_set_items(named);
	const char *key = sp_or(item->bound_to, gap_item_identity(item));
	struct work_item *work;
	size_t i;

	for (i = 0; i < listed->len; i++) {
		if (!looks_like_a_test(listed->items[i]))
			sp_set_add(paths, listed->items[i]);
	}

	for (i = 0; i < self->work_items->len; i++) {
		work = SP_VEC_AT(struct work_item, self->work_items, i);

		if (!sp_set_isdisjoint(paths, work->paths) ||
		    !sp_set_isdisjoint(symbols, work->symbols)) {
			sp_set_add(work->requirements, key);
			sp_set_update(work->paths, paths);
			sp_set_update(work->symbols, symbols);

			return work;
		}
	}

	work = work_item_new(sp_fmt("work-%zu", self->work_items->len + 1));
	sp_set_add(work->requirements, key);
	work->paths = sp_set_copy(paths);
	work->symbols = sp_set_copy(symbols);
	sp_vec_push(self->work_items, work);

	return work;
}

/**
 * @brief The work item that authorises an edit to a file.
 *
 * @param self  Ledger.
 * @param path  File about to be written.
 * @return The first work item covering it, or NULL.
 */

struct work_item *work_phase_ledger_work_item_for(const struct work_phase_ledger *self,
						  const char *path)
{
	size_t i;

	for (i = 0; i < self->work_items->len; i++) {
		struct work_item *work = SP_VEC_AT(struct work_item, self->work_items, i);

		if (work_item_covers(work, path))
			return work;
	}

	return NULL;
}

/**
 * @brief Pulls in every carried requirement constraining the same behaviour.
 *
 * A requirement joins when its own words name a symbol this change touches.
 *
 * @param self  Ledger.
 * @param work  Work item to widen.
 * @return work.
 */

struct work_item *work_phase_ledger_couple(struct work_phase_ledger *self, struct work_item *work)
{
	static const struct sp_re *word_re;
	struct sp_vec *required = requirement_set_required(self->requirements);
	size_t i;

	for (i = 0; i < required->len; i++) {
		const struct requirement *found = SP_VEC_AT(struct requirement, required, i);
		char *text;
		struct sp_set *named;

		if (sp_set_has(work->requirements, found->key))
			continue;

		text = sp_fmt("%s %s", found->statement, found->trigger);
		named = symbols_in(text);
		sp_set_update(named, sp_set_from_strv(sp_re_findall(
					     rx(&word_re, "\\b[A-Za-z_]\\w{3,}\\b", 0), text)));

		if (!sp_set_isdisjoint(work->symbols, named)) {
			sp_set_add(work->requirements, found->key);
			sp_set_add(work->coupled, found->key);
		}
	}

	return work;
}

/**
 * @brief What a work item still owes before it may be written.
 *
 * Only its own requirements, never the whole contract.
 *
 * @param self  Ledger.
 * @param work  Work item to check.
 * @return A list of two-item lists [requirement key, what is missing].
 */

sp_val *work_phase_ledger_local_gaps(const struct work_phase_ledger *self,
				     const struct work_item *work)
{
	struct sp_strv *keys = sp_set_sorted(work->requirements);
	sp_val *missing = spv_list();
	size_t i, j;

	for (i = 0; i < keys->len; i++) {
		const char *key = keys->items[i];
		const struct requirement *found = requirement_set_get(self->requirements, key);
		const struct gap_item *planned = NULL;

		if (!found)
			continue;

		if (!found->stated) {
			spv_append(missing, spv_list_of(2, spv_str(key), spv_str("no disposition")));
			continue;
		}

		if (!sp_streq(found->disposition, disposition_str(DISPOSITION_CHANGE_PLANNED)))
			continue;

		for (j = 0; j < self->items->len && !planned; j++) {
			const struct gap_item *item = SP_VEC_AT(struct gap_item, self->items, j);

			if (sp_streq(sp_or(item->bound_to, gap_item_identity(item)), key))
				planned = item;
		}

		if (!planned || sp_empty(planned->testability))
			spv_append(missing,
				   spv_list_of(2, spv_str(key), spv_str("no validation design")));
	}

	return missing;
}

/**
 * @brief Open work items waiting on another that is not finished yet.
 *
 * @param self  Ledger.
 * @return Unfinished dependency key -> keys of the work items waiting on it
 *         (struct sp_set *).
 */

struct sp_map *work_phase_ledger_blocked_work_items(const struct work_phase_ledger *self)
{
	struct sp_set *closed = sp_set_new();
	struct sp_map *blocked = sp_map_new();
	struct sp_vec *open = work_phase_ledger_open_work_items(self);
	size_t i, j;

	for (i = 0; i < self->work_items->len; i++) {
		const struct work_item *work = SP_VEC_AT(struct work_item, self->work_items, i);

		if (work->closed)
			sp_set_add(closed, work->key);
	}

	for (i = 0; i < open->len; i++) {
		const struct work_item *work = SP_VEC_AT(struct work_item, open, i);
		struct sp_strv *waiting = sp_set_items(sp_set_difference(work->depends_on, closed));

		for (j = 0; j < waiting->len; j++) {
			struct sp_set *waiters = static_cast<struct sp_set*>(sp_map_get(blocked, waiting->items[j]));

			waiters = waiters ? sp_set_copy(waiters) : sp_set_new();
			sp_set_add(waiters, work->key);
			sp_map_set(blocked, waiting->items[j], waiters);
		}
	}

	return blocked;
}

/**
 * @brief The work items not finished yet.
 *
 * @param self  Ledger.
 * @return The open work items (struct work_item *), in creation order.
 */

struct sp_vec *work_phase_ledger_open_work_items(const struct work_phase_ledger *self)
{
	struct sp_vec *open = sp_vec_new();
	size_t i;

	for (i = 0; i < self->work_items->len; i++) {
		struct work_item *work = SP_VEC_AT(struct work_item, self->work_items, i);

		if (!work->closed)
			sp_vec_push(open, work);
	}

	return open;
}

/**
 * @brief Freezes a work item; only named new evidence reopens it.
 *
 * @param self  Ledger.
 * @param work  Work item to close.
 * @return work.
 */

struct work_item *work_phase_ledger_close_work_item(struct work_phase_ledger *self,
						    struct work_item *work)
{
	work->closed = true;

	return work;
}

/**
 * @brief A stamp of what the turn knows, so a revision can be asked what changed.
 *
 * Counts, not contents: anything that moves one of them is new evidence.
 *
 * @param self  Ledger.
 * @return The list [authority keys, authority units, implementation files, validations].
 */

static sp_val *evidence_mark(const struct work_phase_ledger *self)
{
	return spv_list_of(4, spv_int((int64_t)sp_set_len(self->evidence->authority_keys)),
			   spv_int(self->evidence->authority_units),
			   spv_int((int64_t)sp_set_len(self->evidence->implementation_files)),
			   spv_int((int64_t)spv_len(self->validations)));
}

/**
 * @brief Resolves the item's citation to a carried provision, once.
 *
 * Done before the item is judged, so identity is settled by the ledger rather
 * than by whatever the model typed.
 *
 * @param self  Ledger.
 * @param item  Plan item as read from the call.
 * @return A copy with its testability and, when resolved, its provision.
 */

static struct gap_item *bound(struct work_phase_ledger *self, struct gap_item *item)
{
	const struct requirement *found =
		requirement_set_match(self->requirements, item->requirement_evidence);

	item = gap_item_copy(item);
	item->testability = work_phase_validation_design(item->validation,
							 self->evidence->implementation_files);

	if (found)
		item->bound_to = found->key;

	return item;
}

/**
 * @brief Decides whether one plan item stands, and why not.
 *
 * A restatement or a revision with nothing new to go on is refused, and so is
 * re-planning finished work unless the caller names new evidence. Then the
 * seven fields, the backing of the citation, the lifecycle point of a
 * conditioned provision, both ends of a moved call, a validation design and
 * the implementation file are asked for in that order. The three judgements
 * about wording are asked once per item and then recorded as a coverage gap.
 *
 * @param self      Ledger.
 * @param item      Plan item, already bound.
 * @param declared  The call names what it found.
 * @return The verdict.
 */

static struct item_verdict *judge(struct work_phase_ledger *self, struct gap_item *item,
				  bool declared)
{
	static const struct sp_re *names_a_path, *moves_a_call, *negative, *run_the_suite;
	const char *identity = gap_item_identity(item);
	const char *key = sp_or(item->bound_to, identity);
	const struct gap_item *standing = NULL;
	const struct work_item *done = NULL;
	const struct requirement *carried;
	struct sp_strv *empty;
	size_t i;

	for (i = 0; i < self->items->len && !standing; i++) {
		const struct gap_item *known = SP_VEC_AT(struct gap_item, self->items, i);

		if (sp_streq(gap_item_identity(known), identity))
			standing = known;
	}

	/* Work that is finished stays finished unless the caller names new evidence. */

	if (standing && !declared) {
		for (i = 0; i < self->work_items->len && !done; i++) {
			const struct work_item *work =
				SP_VEC_AT(struct work_item, self->work_items, i);

			if (work->closed && sp_set_has(work->requirements, key))
				done = work;
		}

		if (done)
			return item_verdict_new(
				item, false,
				sp_fmt("%s is finished: the change was made, it built and its "
				       "validation passed. If something you have found since makes "
				       "that wrong, say what it is -- pass `supersedes` and "
				       "`new_evidence` -- and it will be reopened. Otherwise there "
				       "are other requirements still open.",
				       done->key));
	}

	if (standing && !declared &&
	    spv_eq(evidence_mark(self), spv_get(self->_planned_at, identity))) {
		if (sp_streq(standing->disposition, item->disposition) &&
		    sp_streq(standing->correction, item->correction) &&
		    sp_streq(standing->validation, item->validation))
			return item_verdict_new(item, false,
						"this is the entry that already stands, word for "
						"word. It is recorded; nothing further is needed "
						"for it.");

		return item_verdict_new(item, false,
					"nothing has been read, retrieved or run since this "
					"requirement was last planned, so there is no new "
					"evidence to revise it on. Go and establish the fact that "
					"would change it, or leave the entry as it stands.");
	}

	empty = gap_item_missing(item);
	if (empty->len)
		return item_verdict_new(item, false, sp_cat("missing: ", sp_join(", ", empty), NULL));

	/*
	 * An item resolved to a carried provision is backed by construction:
	 * that provision was retrieved in this session out of the bound document.
	 */

	if (sp_empty(item->bound_to) &&
	    !evidence_state_backs_requirement(self->evidence, item->requirement_evidence) &&
	    !evidence_state_backs_contract(self->evidence, item->requirement_evidence))
		return item_verdict_new(
			item, false,
			sp_fmt("the cited provision %s is not among the evidence this session "
			       "holds. Retrieve it, cite one of: %s, or, when the tree itself "
			       "states the requirement, quote that statement verbatim and name the "
			       "file you read it in",
			       sp_repr(item->requirement_evidence),
			       evidence_state_summary(self->evidence, false, 12)));

	/* A requirement that says when is not satisfied by the right thing eventually. */

	carried = requirement_set_match(self->requirements, item->requirement_evidence);

	if (carried && !sp_empty(carried->trigger) &&
	    !found_in(&names_a_path, NAMES_A_PATH_PATTERN, 0, item->correction) &&
	    !sp_set_has(self->_point_asked, identity)) {
		sp_set_add(self->_point_asked, identity);

		return item_verdict_new(
			item, false,
			sp_fmt("this provision conditions its obligation \xE2\x80\x94 \"%s\" "
			       "\xE2\x80\x94 so the correction has to name the point in the code "
			       "where that condition is reached: the function or file the change "
			       "lands in, not only what it will do",
			       carried->trigger));
	}

	/* Two sites, two readings: a moved call has to show both ends were read. */

	if (found_in(&moves_a_call, MOVES_A_CALL_PATTERN, SP_RE_I, item->correction)) {
		struct sp_set *sites = sp_set_new();
		struct sp_strv *found = paths_found(item->implementation_evidence);

		for (i = 0; i < found->len; i++)
			sp_set_add(sites, base_name(found->items[i]));

		if (sp_set_len(sites) < 2 && !sp_set_has(self->_context_asked, identity)) {
			sp_set_add(self->_context_asked, identity);

			return item_verdict_new(
				item, false,
				"this change calls something from a place it is not called from "
				"today. Name BOTH files in `implementation_evidence` -- where the "
				"thing being called is defined and where the new call goes -- and "
				"say in `current_behaviour` what the existing callers assume about "
				"thread, lock or lifetime. A function that is safe where it is "
				"called now is not safe from anywhere.");
		}

		if (sp_set_len(sites) < 2) {
			item = gap_item_copy(item);
			item->branch_gap = sp_cat(sp_empty(item->branch_gap) ?
							  "" :
							  sp_cat(item->branch_gap, "; ", NULL),
						  "moves a call without evidence from the site it is "
						  "called from today",
						  NULL);
		}
	}

	/* A change to behaviour needs a design for proving it before the code is written. */

	if (sp_streq(item->disposition, disposition_str(DISPOSITION_CHANGE_PLANNED))) {
		const char *design = work_phase_validation_design(
			item->validation, self->evidence->implementation_files);

		/*
		 * The other side of a condition, asked for once; after that it is
		 * recorded as a known gap and reported in the closing matrix.
		 */

		if (sp_streq(design, WORK_PHASE_FOCUSED_PLANNED) && carried &&
		    !sp_empty(carried->trigger) &&
		    !found_in(&negative, NEGATIVE_BRANCH_PATTERN, SP_RE_I, item->validation)) {
			if (!sp_set_has(self->_branch_asked, identity)) {
				sp_set_add(self->_branch_asked, identity);

				return item_verdict_new(
					item, false,
					sp_fmt("this provision only applies \"%s\", so a test of "
					       "the case where it does apply can pass while the "
					       "condition itself is ignored. Say what the test "
					       "expects in the other case too -- when the condition "
					       "does not hold, or when only one of the cases is "
					       "asked for. If that is genuinely not distinguishable "
					       "here, say so and this will be recorded as a gap in "
					       "the coverage.",
					       sp_cpslice(carried->trigger, 0, 80)));
			}

			item = gap_item_copy(item);
			item->branch_gap = sp_fmt("tests only the case where the condition holds (%s)",
						  sp_cpslice(carried->trigger, 0, 60));
		}

		if (!*design)
			return item_verdict_new(
				item, false,
				sp_cat("this behaviour has no validation design yet. ",
				       found_in(&run_the_suite, RUN_THE_SUITE_PATTERN, SP_RE_I,
						item->validation) ?
					       sp_fmt("\"%s\" names no scenario and no expected "
						      "result",
						      sp_cpslice(item->validation, 0, 70)) :
					       "Say what makes the behaviour happen and what result "
					       "proves it worked",
				       ". A suite that already passes without entering your new "
				       "branch proves nothing about it. Give the condition, the "
				       "expected result, and where the check belongs -- or say "
				       "plainly that no automated test can reach it, and why, and "
				       "what you will do instead.",
				       NULL));
	}

	if (!evidence_state_backs_implementation(self->evidence, item->implementation_evidence))
		return item_verdict_new(
			item, false,
			sp_fmt("no file named by %s was read this turn. Read the implementation "
			       "before planning a change to it, or name one of: %s",
			       sp_repr(item->implementation_evidence),
			       evidence_state_summary(self->evidence, true, 12)));

	return item_verdict_new(item, true, NULL);
}

/**
 * @brief Whether at least one plan item stands.
 *
 * @param self  Ledger.
 * @return True when the plan is not empty.
 */

bool work_phase_ledger_has_plan(const struct work_phase_ledger *self)
{
	return self->items->len > 0;
}

/**
 * @brief Records that new information has made the current plan wrong.
 *
 * Every work item reopens and the turn goes back to PLAN, whether or not the
 * item at fault could be named.
 *
 * @param self         Ledger.
 * @param reason       Why the plan no longer holds.
 * @param invalidated  Requirement of the item to drop; NULL or "" for none.
 * @param evidence     What was found; NULL or "" for none.
 * @return self.
 */

struct work_phase_ledger *work_phase_ledger_invalidate(struct work_phase_ledger *self,
						       const char *reason,
						       const char *invalidated,
						       const char *evidence)
{
	size_t i;

	sp_vec_push(self->replans, replan_new(reason, invalidated ? invalidated : "",
					      evidence ? evidence : ""));
	self->replan_pending = true;

	for (i = 0; i < self->work_items->len; i++) {
		struct work_item *work = SP_VEC_AT(struct work_item, self->work_items, i);

		work->closed = false;
		work->reopened++;
	}

	if (!sp_empty(invalidated)) {
		struct sp_vec *kept = sp_vec_new();

		for (i = 0; i < self->items->len; i++) {
			struct gap_item *item = SP_VEC_AT(struct gap_item, self->items, i);

			if (!sp_streq(item->requirement, invalidated))
				sp_vec_push(kept, item);
		}

		self->items = kept;
	}

	/* Always back to PLAN, whether or not the caller could name the item at fault. */

	self->phase = PHASE_PLAN;
	self->consecutive_without_evidence = 0;

	return self;
}

/**
 * @brief Carried requirements this turn has said nothing about yet.
 *
 * @param self  Ledger.
 * @return The silent in-scope requirements (struct requirement *).
 */

struct sp_vec *work_phase_ledger_uncovered_requirements(const struct work_phase_ledger *self)
{
	return requirement_set_unstated(self->requirements);
}

static const char *investigation_detail(const struct sp_strv *missing);
static const char *rejection_hint(const struct work_phase_ledger *self);

/**
 * @brief The rejection hint preceded by a space, or "" when nothing was refused.
 *
 * @param self  Ledger.
 * @return The suffix of a refusal.
 */

static const char *hint_suffix(const struct work_phase_ledger *self)
{
	return self->rejected->len ? sp_cat(" ", rejection_hint(self), NULL) : "";
}

/**
 * @brief Whether a mutating action may run, and why not.
 *
 * The permission belongs to a work item: which one authorises this edit, and
 * has it answered for its own requirements. A disengaged ledger allows everything.
 *
 * @param self  Ledger.
 * @param path  File about to be written; NULL or "" asks about writing in general.
 * @return The decision.
 */

struct write_decision *work_phase_ledger_may_write(struct work_phase_ledger *self,
						   const char *path)
{
	struct sp_vec *candidates;
	struct work_item *work = NULL;
	struct sp_strv *missing, *listed;
	sp_val *gaps, *gap;
	size_t i;

	if (!self->engaged)
		return write_decision_new(true, NULL, NULL);

	if (self->phase == PHASE_REVIEW)
		return write_decision_new(
			false, WORK_PHASE_REVIEW_IS_READ_ONLY,
			"The normative review is read-only. If it found something the "
			"implementation must answer, record the replan and the new evidence "
			"first; the write gate reopens with the plan.");

	missing = work_phase_ledger_investigation_gaps(self);
	if (missing->len)
		return write_decision_new(false, missing->items[0],
					  sp_cat(WORK_PHASE_WRITE_BLOCKED " ",
						 investigation_detail(missing), NULL));

	if (self->replan_pending)
		return write_decision_new(
			false, WORK_PHASE_NO_PLAN,
			sp_cat(WORK_PHASE_WRITE_BLOCKED " New evidence has made the current plan "
						      "wrong and nothing has replaced it. Record "
						      "what you now intend with `" WORK_PHASE_PLAN_TOOL
						      "` before changing anything further.",
			       hint_suffix(self), NULL));

	if (!self->work_items->len)
		return write_decision_new(
			false, WORK_PHASE_NO_PLAN,
			sp_cat(WORK_PHASE_WRITE_BLOCKED
			       " Nothing has been planned yet. Call `" WORK_PHASE_PLAN_TOOL
			       "` for the requirement you intend to satisfy first -- not for all "
			       "of them: plan the one change you are about to make, with the "
			       "provision, what the code does now, the gap, the change, and how "
			       "it will be proved. The rest of the contract stays open and is "
			       "asked for at the end.",
			       hint_suffix(self), NULL));

	/* A write outside every planned change is a change nobody planned. */

	if (!sp_empty(path))
		work = work_phase_ledger_work_item_for(self, path);

	if (!sp_empty(path) && !work) {
		struct sp_set *known = sp_set_new();
		const char *joined;

		for (i = 0; i < self->work_items->len; i++)
			sp_set_update(known, SP_VEC_AT(struct work_item, self->work_items, i)->paths);

		joined = sp_join(", ", sp_set_sorted(known));

		return write_decision_new(
			false, WORK_PHASE_OUTSIDE_WORK_ITEM,
			sp_fmt("no planned change covers %s. The work planned so far touches: %s. "
			       "If this file is part of the change you planned, say so in a `%s` "
			       "call naming it; if it is a different change, plan that one.",
			       base_name(path), sp_or(joined, "nothing"), WORK_PHASE_PLAN_TOOL));
	}

	if (work) {
		candidates = sp_vec_new();
		sp_vec_push(candidates, work);
	} else {
		candidates = work_phase_ledger_open_work_items(self);
	}

	for (i = 0; i < candidates->len; i++) {
		struct work_item *item = SP_VEC_AT(struct work_item, candidates, i);

		work_phase_ledger_couple(self, item);
		if (!spv_len(work_phase_ledger_local_gaps(self, item)))
			return write_decision_new(true, NULL, NULL);
	}

	if (!candidates->len)
		return write_decision_new(
			false, WORK_PHASE_OUTSIDE_WORK_ITEM,
			"every planned change is finished and none of them covers this. If there "
			"is more to do, plan it with `" WORK_PHASE_PLAN_TOOL "`.");

	work = SP_VEC_AT(struct work_item, candidates, 0);
	gaps = work_phase_ledger_local_gaps(self, work);
	listed = sp_strv_new();

	SPV_LIST_FOREACH(spv_slice(gaps, 0, 6), gap) {
		const char *key = spv_as_str(spv_at(gap, 0));
		const struct requirement *found = requirement_set_get(self->requirements, key);
		const char *members = "";

		if (found && found->members->len)
			members = sp_fmt(" [covers each of: %s]", sp_join(", ", found->members));

		sp_strv_push(listed,
			     sp_fmt("%s (%s)%s", key, spv_as_str(spv_at(gap, 1)), members));
	}

	return write_decision_new(
		false, WORK_PHASE_PLAN_INCOMPLETE,
		sp_cat(sp_fmt(WORK_PHASE_WRITE_BLOCKED " This change is governed by %zu "
						       "requirement(s) and %zu of them are not "
						       "answered yet: %s. Only these -- the rest "
						       "of the contract does not block this edit.",
			      sp_set_len(work->requirements), spv_len(gaps), sp_join("; ", listed)),
		       hint_suffix(self), NULL));
}

/**
 * @brief Which half of the gap a refusal says is missing, in words.
 *
 * @param missing  Investigation gaps, not empty.
 * @return The sentence that follows WORK_PHASE_WRITE_BLOCKED.
 */

static const char *investigation_detail(const struct sp_strv *missing)
{
	bool no_authority = sp_strv_contains(missing, WORK_PHASE_NO_AUTHORITY);

	if (no_authority && sp_strv_contains(missing, WORK_PHASE_NO_IMPLEMENTATION))
		return "Neither the authoritative requirements nor the current implementation has "
		       "been read this turn.";

	if (no_authority)
		return "The implementation has been read, but no requirement has been retrieved "
		       "from the authoritative source, so there is nothing to be compliant with.";

	return "Requirements have been retrieved, but no source file has been read, so what the "
	       "code does today is unknown and the gap cannot be stated.";
}

/**
 * @brief Quotes the reason of the last refused plan item.
 *
 * @param self  Ledger.
 * @return "(Last plan item refused: ...)", or "" when nothing was refused.
 */

static const char *rejection_hint(const struct work_phase_ledger *self)
{
	const struct item_verdict *last;

	if (!self->rejected->len)
		return "";

	last = SP_VEC_AT(struct item_verdict, self->rejected, self->rejected->len - 1);

	return sp_fmt("(Last plan item refused: %s)", last->reason);
}

/**
 * @brief Records that the gate turned a write away.
 *
 * @param self  Ledger.
 * @return self.
 */

struct work_phase_ledger *work_phase_ledger_refuse_write(struct work_phase_ledger *self)
{
	self->refusals++;

	return self;
}

/**
 * @brief Records a mutation that reached the tree, and the phase it landed in.
 *
 * A planned requirement whose files were touched becomes "code changed,
 * awaiting validation" here, from the paths and not from what the model says.
 *
 * @param self   Ledger.
 * @param paths  Paths the write touched; may be NULL.
 * @return self.
 */

struct work_phase_ledger *work_phase_ledger_note_write(struct work_phase_ledger *self,
						       const struct sp_strv *paths)
{
	struct sp_set *touched = sp_set_new();
	const char *awaiting = disposition_str(DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION);
	size_t i, j;

	self->writes++;

	if (sp_empty(self->first_write_phase))
		self->first_write_phase = phase_str(self->phase);

	for (i = 0; paths && i < paths->len; i++) {
		if (sp_empty(paths->items[i]))
			continue;

		sp_set_add(touched, base_name(paths->items[i]));
		sp_set_add(self->written, paths->items[i]);
	}

	if (!sp_set_len(touched))
		return self;

	for (i = 0; i < self->items->len; i++) {
		const struct gap_item *item = SP_VEC_AT(struct gap_item, self->items, i);
		struct sp_strv *found = paths_found(
			sp_cat(item->implementation_evidence, " ", item->correction, NULL));
		struct sp_set *named = sp_set_new();
		const struct requirement *carried;

		for (j = 0; j < found->len; j++)
			sp_set_add(named, base_name(found->items[j]));

		if (sp_set_isdisjoint(named, touched))
			continue;

		carried = requirement_set_match(self->requirements, item->requirement_evidence);

		/* Promoted from undetermined too: the file was written. */

		if (carried &&
		    (sp_streq(carried->disposition, disposition_str(DISPOSITION_CHANGE_PLANNED)) ||
		     sp_streq(carried->disposition, disposition_str(DISPOSITION_UNDETERMINED))))
			requirement_set_dispose(self->requirements, carried->key, awaiting,
						carried->note, "harness");
	}

	return self;
}

/**
 * @brief Whether this exact command already passed on this exact state.
 *
 * @param self     Ledger.
 * @param command  Validation command.
 * @return True when it passed since the last write.
 */

bool work_phase_ledger_already_validated(const struct work_phase_ledger *self,
					 const char *command)
{
	sp_val *run;

	SPV_LIST_FOREACH(self->validations, run) {
		if (sp_streq(spv_get_str(run, "command"), command) &&
		    sp_streq(spv_get_str(run, "status"), "passed") &&
		    spv_eq(spv_get(run, "generation"), spv_int(self->writes)))
			return true;
	}

	return false;
}

/**
 * @brief Whether every known requirement of a work item is stated and settled.
 *
 * @param self  Ledger.
 * @param work  Work item.
 * @return True when none of its requirements is silent or open.
 */

static bool work_settled(const struct work_phase_ledger *self, const struct work_item *work)
{
	struct sp_strv *keys = sp_set_items(work->requirements);
	size_t i;

	for (i = 0; i < keys->len; i++) {
		const struct requirement *found =
			requirement_set_get(self->requirements, keys->items[i]);

		if (found && !(found->stated && !requirement_open(found)))
			return false;
	}

	return true;
}

/**
 * @brief Records one validation action: what ran, what it said, what it covers.
 *
 * A pass promotes what it proves and closes the work items it settles; any
 * validation moves an editing turn to TEST.
 *
 * @param self     Ledger.
 * @param command  What ran.
 * @param status   "passed", or anything else for a failure.
 * @param covers   Requirements it names outright; may be NULL.
 * @return self.
 */

struct work_phase_ledger *work_phase_ledger_note_validation(struct work_phase_ledger *self,
							    const char *command,
							    const char *status,
							    const struct sp_strv *covers)
{
	bool passed = sp_streq(status, "passed");

	spv_append(self->validations,
		   spv_dict_of("command", spv_str(command), "status", spv_str(status),
			       "covers", spv_from_strv(covers ? covers : sp_strv_new()),
			       "generation", spv_int(self->writes), NULL));

	if (!passed)
		spv_set_int(self->failed_validations, command,
			    spv_get_int(self->failed_validations, command, 0) + 1);
	else
		spv_del(self->failed_validations, command);

	if (passed) {
		struct sp_set *unproven = sp_set_new();
		struct sp_vec *unvalidated, *open;
		size_t i;

		work_phase_ledger_settle_validated(self);

		/*
		 * A work item whose requirements are settled and whose change is
		 * proved is finished, so the turn moves on instead of revisiting it.
		 */

		unvalidated = work_phase_ledger_unvalidated_requirements(self);
		for (i = 0; i < unvalidated->len; i++)
			sp_set_add(unproven, SP_VEC_AT(struct requirement, unvalidated, i)->key);

		open = work_phase_ledger_open_work_items(self);
		for (i = 0; i < open->len; i++) {
			struct work_item *work = SP_VEC_AT(struct work_item, open, i);

			if (!sp_set_isdisjoint(work->requirements, unproven))
				continue;

			if (work_settled(self, work))
				work_phase_ledger_close_work_item(self, work);
		}
	}

	if (self->phase == PHASE_EDIT)
		self->phase = PHASE_TEST;

	self->consecutive_without_evidence = 0;

	return self;
}

/**
 * @brief Whether this exact command has failed unchanged often enough to stop.
 *
 * @param self     Ledger.
 * @param command  Validation command.
 * @return True at WORK_PHASE_FAILED_VALIDATION_LIMIT consecutive failures.
 */

bool work_phase_ledger_validation_exhausted(const struct work_phase_ledger *self,
					    const char *command)
{
	return spv_get_int(self->failed_validations, command, 0) >=
	       WORK_PHASE_FAILED_VALIDATION_LIMIT;
}

/**
 * @brief The words of a text, split on runs of non-word characters, lower-cased.
 *
 * @param text      Text to split.
 * @param min_len   Shortest word kept, in code points.
 * @param into      Set the words are added to.
 */

static void add_words(const char *text, size_t min_len, struct sp_set *into)
{
	static const struct sp_re *re;
	struct sp_strv *words = sp_re_split(rx(&re, "\\W+", 0), sp_lower(text ? text : ""), 0);
	size_t i;

	for (i = 0; i < words->len; i++) {
		if (words->items[i] && *words->items[i] && sp_cplen(words->items[i]) >= min_len)
			sp_set_add(into, words->items[i]);
	}
}

/**
 * @brief Plan items nothing that ran claims to cover.
 *
 * Reported, not enforced. An item is covered when a validation named it, or a
 * command that passed shares a word of four letters or more with its
 * validation statement.
 *
 * @param self  Ledger.
 * @return The uncovered items (struct gap_item *).
 */

struct sp_vec *work_phase_ledger_unresolved_items(const struct work_phase_ledger *self)
{
	struct sp_set *covered = sp_set_new(), *ran = sp_set_new();
	struct sp_vec *unresolved = sp_vec_new();
	sp_val *run;
	size_t i;

	SPV_LIST_FOREACH(self->validations, run) {
		sp_set_update(covered, sp_set_from_strv(spv_to_strv(spv_get(run, "covers"))));

		/* Compared as words, not substrings: "test" is inside "latest". */

		if (sp_streq(spv_get_str(run, "status"), "passed"))
			add_words(spv_get_str(run, "command"), 1, ran);
	}

	for (i = 0; i < self->items->len; i++) {
		struct gap_item *item = SP_VEC_AT(struct gap_item, self->items, i);
		struct sp_set *words = sp_set_new();

		if (sp_set_has(covered, item->requirement))
			continue;

		add_words(item->validation, 4, words);
		if (sp_set_isdisjoint(words, ran))
			sp_vec_push(unresolved, item);
	}

	return unresolved;
}

/**
 * @brief Requirements whose behaviour changed and nothing proves it.
 *
 * Decided by the design each item committed to and whether the work that
 * design calls for actually happened.
 *
 * @param self  Ledger.
 * @return The unproven requirements (struct requirement *); empty when disengaged.
 */

struct sp_vec *work_phase_ledger_unvalidated_requirements(const struct work_phase_ledger *self)
{
	struct sp_set *proven = sp_set_new();
	struct sp_vec *result = sp_vec_new();
	struct sp_strv *written;
	bool wrote_a_test = false, validated;
	size_t i;

	if (!self->engaged || !requirement_set_len(self->requirements))
		return result;

	written = sp_set_items(self->written);
	for (i = 0; i < written->len && !wrote_a_test; i++)
		wrote_a_test = looks_like_a_test(written->items[i]);

	validated = work_phase_ledger_validated(self);

	for (i = 0; i < self->items->len; i++) {
		const struct gap_item *item = SP_VEC_AT(struct gap_item, self->items, i);
		const char *key = sp_or(item->bound_to, gap_item_identity(item));

		if (sp_streq(item->testability, WORK_PHASE_NOT_PRACTICAL))
			sp_set_add(proven, key);
		else if (sp_streq(item->testability, WORK_PHASE_EXISTING_PROVEN) && validated)
			sp_set_add(proven, key);
		else if (sp_streq(item->testability, WORK_PHASE_FOCUSED_PLANNED) && validated &&
			 wrote_a_test)
			sp_set_add(proven, key);
	}

	for (i = 0; i < self->requirements->items->len; i++) {
		struct requirement *found =
			SP_VEC_AT(struct requirement, self->requirements->items, i);
		bool awaiting =
			sp_streq(found->disposition,
				 disposition_str(DISPOSITION_CHANGE_IMPLEMENTED)) ||
			sp_streq(found->disposition,
				 disposition_str(DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION));

		if (awaiting && !sp_set_has(proven, found->key))
			sp_vec_push(result, found);
	}

	return result;
}

/**
 * @brief Promotes to implemented what the validation just proved, and nothing else.
 *
 * @param self  Ledger.
 * @return self.
 */

struct work_phase_ledger *work_phase_ledger_settle_validated(struct work_phase_ledger *self)
{
	struct sp_set *unproven = sp_set_new();
	struct sp_vec *unvalidated;
	const char *awaiting = disposition_str(DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION);
	size_t i;

	if (!self->engaged || !requirement_set_len(self->requirements))
		return self;

	unvalidated = work_phase_ledger_unvalidated_requirements(self);
	for (i = 0; i < unvalidated->len; i++)
		sp_set_add(unproven, SP_VEC_AT(struct requirement, unvalidated, i)->key);

	for (i = 0; i < self->requirements->items->len; i++) {
		const struct requirement *found =
			SP_VEC_AT(struct requirement, self->requirements->items, i);

		if (sp_streq(found->disposition, awaiting) && !sp_set_has(unproven, found->key))
			requirement_set_dispose(self->requirements, found->key,
						disposition_str(DISPOSITION_CHANGE_IMPLEMENTED),
						found->note, "harness");
	}

	return self;
}

/**
 * @brief Whether a validation ran and passed.
 *
 * @param self  Ledger.
 * @return True when any recorded validation passed.
 */

bool work_phase_ledger_validated(const struct work_phase_ledger *self)
{
	sp_val *run;

	SPV_LIST_FOREACH(self->validations, run) {
		if (sp_streq(spv_get_str(run, "status"), "passed"))
			return true;
	}

	return false;
}

/**
 * @brief Whether the session has stopped learning and may still be told so.
 *
 * @param self  Ledger.
 * @return True at the repetition limit, until the synthesis limit is reached.
 */

bool work_phase_ledger_repeating(const struct work_phase_ledger *self)
{
	return self->consecutive_without_evidence >= WORK_PHASE_REPETITION_LIMIT &&
	       self->syntheses_forced < WORK_PHASE_MAX_SYNTHESES;
}

/**
 * @brief Whether to remind the turn that a plan is owed, counting the reminder.
 *
 * True at most WORK_PHASE_MAX_PLAN_DEMANDS times, each after `after` calls
 * spent in PLAN. A reminder, not a second gate.
 *
 * @param self   Ledger.
 * @param after  Calls to wait; WORK_PHASE_PLAN_PATIENCE by default.
 * @return True when the reminder is due.
 */

bool work_phase_ledger_owes_a_plan(struct work_phase_ledger *self, int64_t after)
{
	if (!self->engaged || self->phase != PHASE_PLAN ||
	    self->plan_demands >= WORK_PHASE_MAX_PLAN_DEMANDS ||
	    self->calls_since_investigated < after)
		return false;

	self->plan_demands++;
	self->calls_since_investigated = 0;

	return true;
}

/**
 * @brief Whether the turn was asked for a plan as often as allowed and went on reading.
 *
 * @param self  Ledger.
 * @return True when the round's tool list should be narrowed instead of asking again.
 */

bool work_phase_ledger_plan_demand_ignored(const struct work_phase_ledger *self)
{
	return self->engaged && self->plan_demands >= WORK_PHASE_MAX_PLAN_DEMANDS &&
	       self->phase == PHASE_PLAN;
}

/**
 * @brief Coverage the turn was asked for and did not give, by requirement.
 *
 * @param self  Ledger.
 * @return A dict requirement key -> description of the gap.
 */

sp_val *work_phase_ledger_branch_gaps(const struct work_phase_ledger *self)
{
	sp_val *gaps = spv_dict();
	size_t i;

	for (i = 0; i < self->items->len; i++) {
		const struct gap_item *item = SP_VEC_AT(struct gap_item, self->items, i);

		if (!sp_empty(item->branch_gap))
			spv_set_str(gaps, sp_or(item->bound_to, gap_item_identity(item)),
				    item->branch_gap);
	}

	return gaps;
}

/**
 * @brief Requirements whose code changed and whose proof is still owed.
 *
 * @param self  Ledger.
 * @return The requirements (struct requirement *).
 */

struct sp_vec *work_phase_ledger_awaiting_validation(const struct work_phase_ledger *self)
{
	const char *awaiting = disposition_str(DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION);
	struct sp_vec *result = sp_vec_new();
	size_t i;

	for (i = 0; i < self->requirements->items->len; i++) {
		struct requirement *found =
			SP_VEC_AT(struct requirement, self->requirements->items, i);

		if (sp_streq(found->disposition, awaiting))
			sp_vec_push(result, found);
	}

	return result;
}

/**
 * @brief The requirements a failing project build leaves unproven.
 *
 * @param self     Ledger.
 * @param command  The failing command; unused, may be NULL.
 * @return The requirements awaiting validation (struct requirement *) while a
 *         validation is failing, else empty.
 */

struct sp_vec *work_phase_ledger_build_broken_for(const struct work_phase_ledger *self,
						  const char *command)
{
	if (!spv_len(self->failed_validations))
		return sp_vec_new();

	return work_phase_ledger_awaiting_validation(self);
}

/**
 * @brief Binding requirements no work item has taken on yet.
 *
 * @param self  Ledger.
 * @return The open in-scope requirements (struct requirement *) outside every work item.
 */

struct sp_vec *work_phase_ledger_next_open_requirements(const struct work_phase_ledger *self)
{
	struct sp_set *taken = sp_set_new();
	struct sp_vec *required = requirement_set_required(self->requirements);
	struct sp_vec *result = sp_vec_new();
	size_t i;

	for (i = 0; i < self->work_items->len; i++)
		sp_set_update(taken, SP_VEC_AT(struct work_item, self->work_items, i)->requirements);

	for (i = 0; i < required->len; i++) {
		struct requirement *found = SP_VEC_AT(struct requirement, required, i);

		if (!sp_set_has(taken, found->key) && requirement_open(found))
			sp_vec_push(result, found);
	}

	return result;
}

/**
 * @brief Whether every in-scope requirement is disposed, none open, none unvalidated.
 *
 * @param self  Ledger.
 * @return True when the contract is closed and no validation is failing.
 */

bool work_phase_ledger_contract_closed(const struct work_phase_ledger *self)
{
	if (!self->engaged || !requirement_set_len(self->requirements))
		return false;

	return !requirement_set_open_items(self->requirements)->len &&
	       !requirement_set_unstated(self->requirements)->len &&
	       !work_phase_ledger_unvalidated_requirements(self)->len &&
	       !spv_len(self->failed_validations);
}

/**
 * @brief Counts a forced synthesis and resets the barren-call count.
 *
 * @param self  Ledger.
 * @return The current phase.
 */

enum phase work_phase_ledger_force_synthesis(struct work_phase_ledger *self)
{
	self->syntheses_forced++;
	self->consecutive_without_evidence = 0;

	return self->phase;
}

/**
 * @brief Moves an engaged turn from EDIT or TEST to REVIEW.
 *
 * @param self  Ledger.
 * @return self.
 */

struct work_phase_ledger *work_phase_ledger_begin_review(struct work_phase_ledger *self)
{
	if (self->engaged && (self->phase == PHASE_EDIT || self->phase == PHASE_TEST))
		self->phase = PHASE_REVIEW;

	return self;
}

/**
 * @brief Moves an engaged turn to DONE.
 *
 * @param self  Ledger.
 * @return self.
 */

struct work_phase_ledger *work_phase_ledger_finish(struct work_phase_ledger *self)
{
	if (self->engaged)
		self->phase = PHASE_DONE;

	return self;
}

/**
 * @brief The whole ledger as a dict, for diagnostics.
 *
 * @param self  Ledger.
 * @return The record, schema version 1.
 */

sp_val *work_phase_ledger_to_val(const struct work_phase_ledger *self)
{
	sp_val *plan_items = spv_list(), *rejected = spv_list(), *replans = spv_list();
	sp_val *work_items = spv_list(), *unresolved = spv_list(), *open = spv_list();
	struct sp_vec *items;
	size_t i;

	for (i = 0; i < self->items->len; i++)
		spv_append(plan_items, gap_item_to_val(SP_VEC_AT(struct gap_item, self->items, i)));

	for (i = 0; i < self->rejected->len; i++) {
		const struct item_verdict *verdict =
			SP_VEC_AT(struct item_verdict, self->rejected, i);
		sp_val *entry = spv_dict_of("reason", spv_str(verdict->reason), NULL);

		spv_update(entry, gap_item_to_val(verdict->item));
		spv_append(rejected, entry);
	}

	for (i = 0; i < self->replans->len; i++) {
		const struct replan *r = SP_VEC_AT(struct replan, self->replans, i);

		spv_append(replans, spv_dict_of("reason", spv_str(r->reason),
						"invalidated", spv_str(r->invalidated),
						"evidence", spv_str(r->evidence), NULL));
	}

	items = work_phase_ledger_unresolved_items(self);
	for (i = 0; i < items->len; i++)
		spv_append(unresolved, spv_str(SP_VEC_AT(struct gap_item, items, i)->requirement));

	for (i = 0; i < self->work_items->len; i++)
		spv_append(work_items,
			   work_item_to_val(SP_VEC_AT(struct work_item, self->work_items, i)));

	items = requirement_set_open_items(self->requirements);
	for (i = 0; i < items->len; i++)
		spv_append(open, spv_str(SP_VEC_AT(struct requirement, items, i)->key));

	return spv_dict_of("schema_version", spv_int(1),
			   "engaged", spv_bool(self->engaged),
			   "phase", spv_str(phase_str(self->phase)),
			   "evidence", evidence_state_to_val(self->evidence),
			   "plan_items", plan_items,
			   "rejected_items", rejected,
			   "replans", replans,
			   "first_write_phase", spv_str(self->first_write_phase),
			   "writes", spv_int(self->writes),
			   "write_refusals", spv_int(self->refusals),
			   "validations", spv_copy(self->validations),
			   "unresolved_items", unresolved,
			   "syntheses_forced", spv_int(self->syntheses_forced),
			   "work_items", work_items,
			   "requirements", requirement_set_to_val(self->requirements),
			   "requirement_matrix", requirement_set_matrix(self->requirements),
			   "requirements_open", open, NULL);
}
