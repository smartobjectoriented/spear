/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

static const Re *rx(const Re **slot, const char *pattern, int flags)
{
	if (!*slot)
		*slot = Re::compile(pattern, flags);

	return *slot;
}

/**
 * @brief The path pattern, compiled.
 *
 * @return The compiled pattern.
 */

static const Re *path_re(void)
{
	static const Re *re;

	return rx(&re, PATH_PATTERN, 0);
}

/**
 * @brief The path pattern's matches in a text.
 *
 * @param text  Text to scan; NULL reads as "".
 * @return The matches in order.
 */

static Strv *paths_found(const char *text)
{
	return Re::findall(path_re(), text ? text : "");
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
	static const Re *re;
	char *text = sp_lower(sp_replace(path ? path : "", "\\", "/"));

	return rx(&re, TEST_PATH_PATTERN, 0)->search(text) != NULL;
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

static bool found_in(const Re **slot, const char *pattern, int flags, const char *text)
{
	return rx(slot, pattern, flags)->search(text ? text : "") != NULL;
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

const char *work_phase_validation_design(const char *statement, const Set *read_files)
{
	static const Re *no_test, *scenario_re, *outcome_re, *plans_new;
	char *text = sp_strip(statement ? statement : "");
	Set *named = Set::create(), *opened = Set::create();
	Strv *found, *read;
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
		Set::add(named, base_name(found->items[i]));

	read = read_files ? Set::items(read_files) : Strv::create();
	for (i = 0; i < read->len; i++)
		Set::add(opened, base_name(read->items[i]));

	if (!named->isdisjoint(opened) &&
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

static Set *sections(const char *text)
{
	static const Re *re;

	return Set::from_strv(Re::findall(rx(&re, SECTION_PATTERN, 0), text ? text : ""));
}

/**
 * @brief The retrieval handles a text cites, lower-cased.
 *
 * @param text  Text to scan; may be NULL.
 * @return The set of handles.
 */

static Set *handles(const char *text)
{
	static const Re *re;
	Strv *found = Re::findall(rx(&re, HANDLE_PATTERN, 0), text ? text : "");
	Set *out = Set::create();
	size_t i;

	for (i = 0; i < found->len; i++)
		Set::add(out, sp_lower(found->items[i]));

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
	static const Re *re;
	char *bare = rx(&re, COMMENT_LEADER_PATTERN, 0)->sub("", text ? text : "", 0);

	return sp_join(" ", sp_split(bare, NULL));
}

/**
 * @brief An evidence state holding nothing.
 *
 * @return The state.
 */

EvidenceState *EvidenceState::create()
{
	EvidenceState *self = SP_NEW(EvidenceState);

	self->authority_keys = Set::create();
	self->authority_units = 0;
	self->implementation_files = Set::create();
	self->root = "";

	return self;
}

/**
 * @brief Adds authoritative evidence.
 *
 * @param keys   Sections and handles returned; lower-cased, empty ones skipped. May be NULL.
 * @param units  Units of text to add; negative counts as 0.
 * @return self.
 */

EvidenceState *EvidenceState::observe_authority(const Strv *keys, int64_t units)
{
	size_t i;

	for (i = 0; keys && i < keys->len; i++) {
		if (!sp_empty(keys->items[i]))
			Set::add(this->authority_keys, sp_lower(keys->items[i]));
	}

	this->authority_units += units > 0 ? units : 0;

	return this;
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

static bool inside(const EvidenceState *self, const char *path)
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
 * @param paths  Files a reading tool showed; empty ones skipped. May be NULL.
 * @return self.
 */

EvidenceState *EvidenceState::observe_implementation(const Strv *paths)
{
	size_t i;

	for (i = 0; paths && i < paths->len; i++) {
		const char *path = paths->items[i];

		if (!sp_empty(path) && inside(this, path))
			Set::add(this->implementation_files, path);
	}

	return this;
}

/**
 * @brief Whether anything was retrieved from the authoritative source.
 *
 * @return True when a key or a unit of text is held.
 */

bool EvidenceState::has_authority() const
{
	return Set::len(this->authority_keys) || this->authority_units > 0;
}

/**
 * @brief Whether any implementation file was read.
 *
 * @return True when at least one file is held.
 */

bool EvidenceState::has_implementation() const
{
	return Set::len(this->implementation_files) > 0;
}

/**
 * @brief Whether the cited provision was actually retrieved.
 *
 * A handle matches exactly. A section matches when that section was read, or
 * something inside it; reading a chapter heading does not back the rule under it.
 *
 * @param citation  The citation as the plan item wrote it.
 * @return True when the citation is backed.
 */

bool EvidenceState::backs_requirement(const char *citation) const
{
	Set *read = Set::create();
	Strv *keys, *cited, *deeper;
	size_t i, j;

	if (!handles(citation)->isdisjoint(this->authority_keys))
		return true;

	keys = Set::items(this->authority_keys);
	for (i = 0; i < keys->len; i++) {
		const char *key = keys->items[i];

		if (*key && sp_isdigit(sp_cpslice(key, 0, 1)))
			Set::add(read, key);
	}

	cited = Set::items(sections(citation));
	deeper = Set::items(read);

	for (i = 0; i < cited->len; i++) {
		char *prefix = sp_cat(cited->items[i], ".", NULL);

		if (Set::has(read, cited->items[i]))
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
	Buf *buf = Buf::create();
	char chunk[65536];
	size_t n;
	FILE *handle = fopen(path, "rb");

	if (!handle)
		return NULL;

	while ((n = fread(chunk, 1, sizeof(chunk), handle)) > 0)
		buf->addn(chunk, n);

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
 * @param citation  The citation as the plan item wrote it.
 * @return True when such a quotation is found; unreadable files back nothing.
 */

bool EvidenceState::backs_contract(const char *citation) const
{
	static const Re *quote_re;
	Strv *raw, *quotes = Strv::create(), *files;
	Set *named = Set::create();
	size_t i, j, k;

	raw = Re::findall(rx(&quote_re, QUOTE_PATTERN, 0), citation ? citation : "");
	for (i = 0; i < raw->len; i++) {
		char *quote = sp_rstrip_chars(flat(raw->items[i]), ".\xE2\x80\xA6 ");

		if (sp_cplen(quote) >= 24)
			quotes->push(quote);
	}

	if (!quotes->len)
		return false;

	raw = paths_found(citation);
	for (i = 0; i < raw->len; i++)
		Set::add(named, base_name(raw->items[i]));

	files = Set::items(this->implementation_files);
	for (i = 0; i < files->len; i++) {
		const char *path = files->items[i];
		const char *candidates[2];

		if (!Set::has(named, base_name(path)))
			continue;

		candidates[0] = path;
		candidates[1] = join_path(this->root, path);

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
 * @param citation  Text naming files, with or without their directory.
 * @return True when one of the named base names was read.
 */

bool EvidenceState::backs_implementation(const char *citation) const
{
	Set *names = Set::create();
	Strv *files = Set::items(this->implementation_files);
	Strv *found;
	size_t i;

	for (i = 0; i < files->len; i++)
		Set::add(names, base_name(files->items[i]));

	Set::del(names, "");

	found = paths_found(citation);
	for (i = 0; i < found->len; i++) {
		if (Set::has(names, base_name(found->items[i])))
			return true;
	}

	return false;
}

/**
 * @brief What the session holds, in the spelling it holds it.
 *
 * @param implementation  True lists the files read, false the authority keys.
 * @param limit           How many to show before "and N more"; 12 by default.
 * @return The sorted list, or "(nothing read yet)".
 */

const char *EvidenceState::summary(bool implementation, int64_t limit) const
{
	Strv *found = (implementation ? this->implementation_files :
							       this->authority_keys)->sorted();
	char *shown;

	if (!found->len)
		return "(nothing read yet)";

	shown = sp_join(", ", Strv::slice(found, 0, limit));

	if ((int64_t)found->len > limit)
		return sp_fmt("%s and %lld more", shown, (long long)((int64_t)found->len - limit));

	return shown;
}

/**
 * @brief The evidence as a dict, for diagnostics.
 *
 * @return {"authority_units", "authority_keys", "implementation_files"}, lists sorted.
 */

sp_val *EvidenceState::to_val() const
{
	return spv_dict_of("authority_units", spv_int(this->authority_units),
			   "authority_keys", spv_from_strv(this->authority_keys->sorted()),
			   "implementation_files",
			   spv_from_strv(this->implementation_files->sorted()), NULL);
}

/**
 * @brief The names of the seven fields a plan item must fill, in declaration order.
 *
 * @return "requirement", "requirement_evidence", "current_behaviour",
 *         "implementation_evidence", "gap", "correction", "validation".
 */

const Strv *GapItem::fields()
{
	static Strv *fields;

	if (!fields)
		fields = Strv::of("requirement", "requirement_evidence", "current_behaviour",
				    "implementation_evidence", "gap", "correction", "validation",
				    NULL);

	return fields;
}

/**
 * @brief An empty plan item with the default disposition.
 *
 * @return The item.
 */

GapItem *GapItem::create()
{
	GapItem *self = SP_NEW(GapItem);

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

static GapItem *gap_item_copy(const GapItem *item)
{
	GapItem *copy = SP_NEW(GapItem);

	*copy = *item;

	return copy;
}

/**
 * @brief The address of one of the seven text fields, by name.
 *
 * @param self  Plan item.
 * @param name  One of GapItem::fields().
 * @return The field.
 */

static const char **gap_item_field(GapItem *self, const char *name)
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

GapItem *GapItem::from_mapping(const sp_val *raw)
{
	GapItem *self = GapItem::create();
	const Strv *fields = GapItem::fields();
	char *stated;
	size_t i;

	if (!spv_is_dict(raw))
		raw = NULL;

	stated = sp_lower(arg_text(spv_get(raw, "disposition")));
	if (Set::has(RequirementSet::stated(), stated))
		self->disposition = stated;

	for (i = 0; i < fields->len; i++)
		*gap_item_field(self, fields->items[i]) = arg_text(spv_get(raw, fields->items[i]));

	return self;
}

/**
 * @brief The fields this item left empty.
 *
 * @return Their names, in declaration order.
 */

Strv *GapItem::missing() const
{
	const Strv *fields = GapItem::fields();
	Strv *empty = Strv::create();
	size_t i;

	for (i = 0; i < fields->len; i++) {
		if (sp_empty(*gap_item_field((GapItem *)this, fields->items[i])))
			empty->push(fields->items[i]);
	}

	return empty;
}

/**
 * @brief The disposition, corrected by the item's own content.
 *
 * An item labelled undetermined that names a gap and a place to change has
 * determined it: the fields decide, not the label.
 *
 * @return The disposition to record.
 */

const char *GapItem::settled_disposition() const
{
	static const Re *call_re;
	Strv *names;

	if (!sp_streq(this->disposition, disposition_str(DISPOSITION_UNDETERMINED)))
		return this->disposition;

	names = paths_found(this->correction);
	if (!names->len)
		names = Re::findall(rx(&call_re, "\\b\\w+\\(\\)", 0), this->correction);

	return names->len && !sp_empty(this->gap) ? disposition_str(DISPOSITION_CHANGE_PLANNED) :
						    this->disposition;
}

/**
 * @brief What makes two plan items the same item.
 *
 * The provision when one was resolved, else the normalised citation; never the
 * free-text requirement, which a model rewords between calls.
 *
 * @return The identity.
 */

const char *GapItem::identity() const
{
	if (!sp_empty(this->bound_to))
		return this->bound_to;

	return sp_cpslice(sp_join(" ", sp_split(sp_lower(this->requirement_evidence), NULL)), 0,
			  120);
}

/**
 * @brief The item as a dict, for diagnostics.
 *
 * @return The seven fields, then "disposition" and "bound_to".
 */

sp_val *GapItem::to_val() const
{
	const Strv *fields = GapItem::fields();
	sp_val *out = spv_dict();
	size_t i;

	for (i = 0; i < fields->len; i++)
		spv_set_str(out, fields->items[i],
			    *gap_item_field((GapItem *)this, fields->items[i]));

	spv_set_str(out, "disposition", this->disposition);
	spv_set_str(out, "bound_to", this->bound_to);

	return out;
}

/**
 * @brief An open work item with empty sets.
 *
 * @param key  Its name, e.g. "work-1".
 * @return The work item.
 */

WorkItem *WorkItem::create(const char *key)
{
	WorkItem *self = SP_NEW(WorkItem);

	self->key = key;
	self->requirements = Set::create();
	self->paths = Set::create();
	self->symbols = Set::create();
	self->coupled = Set::create();
	self->depends_on = Set::create();
	self->closed = false;
	self->reopened = 0;

	return self;
}

/**
 * @brief Whether this work item authorises an edit to a file.
 *
 * @param path  File about to be written; may be NULL.
 * @return True when the file's base name is among the item's paths.
 */

bool WorkItem::covers(const char *path) const
{
	return Set::has(this->paths, base_name(path ? path : ""));
}

/**
 * @brief The work item as a dict, for diagnostics.
 *
 * @return {"key", "requirements", "paths", "symbols", "coupled", "depends_on",
 *         "closed", "reopened"}, sets as sorted lists.
 */

sp_val *WorkItem::to_val() const
{
	return spv_dict_of("key", spv_str(this->key),
			   "requirements", spv_from_strv(this->requirements->sorted()),
			   "paths", spv_from_strv(this->paths->sorted()),
			   "symbols", spv_from_strv(this->symbols->sorted()),
			   "coupled", spv_from_strv(this->coupled->sorted()),
			   "depends_on", spv_from_strv(this->depends_on->sorted()),
			   "closed", spv_bool(this->closed),
			   "reopened", spv_int(this->reopened), NULL);
}

/**
 * @brief The functions and types a plan item names, as it names them.
 *
 * @param text  Text to scan; may be NULL.
 * @return The set of symbols.
 */

static Set *symbols_in(const char *text)
{
	static const Re *call_re, *constant_re;
	Set *out = Set::create();
	Strv *found;
	size_t i;

	text = text ? text : "";
	found = Re::findall(rx(&call_re, "\\b[A-Za-z_]\\w{2,}\\s*\\(\\)", 0), text);
	for (i = 0; i < found->len; i++)
		Set::add(out, sp_rstrip_chars(found->items[i], "()"));

	found = Re::findall(rx(&constant_re, "\\b[A-Z][A-Za-z0-9]*_[A-Z0-9_]{2,}\\b", 0), text);
	for (i = 0; i < found->len; i++)
		Set::add(out, found->items[i]);

	return out;
}

/**
 * @brief The files a plan item names, by base name.
 *
 * @param text  Text to scan; may be NULL.
 * @return The set of base names, abbreviations such as "e.g" left out.
 */

static Set *paths_in(const char *text)
{
	static const Re *abbreviation;
	Strv *found = paths_found(text);
	Set *out = Set::create();
	size_t i;

	for (i = 0; i < found->len; i++) {
		const char *base = base_name(found->items[i]);

		if (strchr(base, '.') &&
		    !rx(&abbreviation, "(?:e\\.g|i\\.e|etc)\\.?", SP_RE_I)->fullmatch(base))
			Set::add(out, base);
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

ItemVerdict *ItemVerdict::create(GapItem *item, bool accepted, const char *reason)
{
	ItemVerdict *self = SP_NEW(ItemVerdict);

	self->item = item;
	self->accepted = accepted;
	self->reason = reason ? reason : "";

	return self;
}

/**
 * @brief Builds a plan acceptance.
 *
 * @param accepted  Verdicts that stand (ItemVerdict *); NULL for none.
 * @param rejected  Verdicts refused (ItemVerdict *); NULL for none.
 * @return The acceptance.
 */

PlanAcceptance *PlanAcceptance::create(Vec *accepted, Vec *rejected)
{
	PlanAcceptance *self = SP_NEW(PlanAcceptance);

	self->accepted = accepted ? accepted : Vec::create();
	self->rejected = rejected ? rejected : Vec::create();

	return self;
}

/**
 * @brief Whether at least one item was accepted.
 *
 * @return True when the accepted list is not empty.
 */

bool PlanAcceptance::any_accepted() const
{
	return this->accepted->len > 0;
}

/**
 * @brief What to tell the model when something was refused.
 *
 * @return A numbered list of the refused items with their reasons, or "".
 */

const char *PlanAcceptance::report() const
{
	Strv *lines;
	size_t i;

	if (!this->rejected->len)
		return "";

	lines = Strv::of(sp_fmt("%zu plan item(s) were not accepted:", this->rejected->len),
			   NULL);

	for (i = 0; i < this->rejected->len; i++) {
		const ItemVerdict *verdict =
			SP_VEC_AT(ItemVerdict, this->rejected, i);
		const char *head = sp_or(verdict->item->requirement, "(unnamed requirement)");

		lines->push(sp_fmt("  %zu. %s \xE2\x80\x94 %s", i + 1,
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

WriteDecision *WriteDecision::create(bool allowed, const char *reason, const char *message)
{
	WriteDecision *self = SP_NEW(WriteDecision);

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

Replan *Replan::create(const char *reason, const char *invalidated, const char *evidence)
{
	Replan *self = SP_NEW(Replan);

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

WorkPhaseLedger *WorkPhaseLedger::create()
{
	WorkPhaseLedger *self = SP_NEW(WorkPhaseLedger);

	self->engaged = false;
	self->phase = PHASE_INVESTIGATE;
	self->evidence = EvidenceState::create();
	self->requirements = RequirementSet::create(NULL, NULL);
	self->items = Vec::create();
	self->rejected = Vec::create();
	self->replans = Vec::create();
	self->revised = spv_list();
	self->idle_revisions = 0;
	self->replan_pending = false;
	self->_planned_at = spv_dict();
	self->work_items = Vec::create();
	self->_branch_asked = Set::create();
	self->_context_asked = Set::create();
	self->_point_asked = Set::create();
	self->first_write_phase = "";
	self->writes = 0;
	self->refusals = 0;
	self->validations = spv_list();
	self->failed_validations = spv_dict();
	self->written = Set::create();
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
 * @param authority_bound  The turn is bound to an authoritative source.
 * @param write_requested  The user asked for the code to change.
 * @param root             Tree the session is about; NULL or "" for no boundary.
 * @param prior_authority  Clauses earlier turns retrieved; may be NULL.
 * @param requirements     The carried contract; NULL when the turn set its own scope.
 * @return Whether the ledger is engaged.
 */

bool WorkPhaseLedger::engage(bool authority_bound, bool write_requested, const char *root,
			     const Strv *prior_authority,
			     RequirementSet *requirements)
{
	Set *carried_keys;
	Strv *keys;
	size_t i;

	this->engaged = authority_bound && write_requested;
	this->evidence->root = root ? root : "";

	/* Evidence the session holds settles the authority half only. */

	this->evidence->observe_authority(prior_authority, 0);

	if (requirements && this->engaged) {
		this->requirements = requirements;
		carried_keys = Set::create();

		for (i = 0; i < requirements->items->len; i++) {
			const Requirement *item =
				SP_VEC_AT(Requirement, requirements->items, i);

			carried_keys->update(RequirementSet::citations_in(item->key));

			if (!sp_empty(item->section))
				Set::add(carried_keys, item->section);

			if (!sp_empty(item->source_id))
				Set::add(carried_keys, item->source_id);
		}

		/* ...and the section each printed citation sits in, ordinal stripped. */

		keys = Set::items(carried_keys);
		for (i = 0; i < keys->len; i++) {
			char *head;

			if (strchr(keys->items[i], '-') &&
			    sp_rpartition(keys->items[i], "-", &head, NULL))
				Set::add(carried_keys, head);
		}

		this->evidence->observe_authority(Set::items(carried_keys), 0);
	}

	return this->engaged;
}

/**
 * @brief Counts a call as progress or as barren.
 *
 * @param self    Ledger.
 * @param gained  Whether the call added evidence.
 */

static void count_progress(WorkPhaseLedger *self, bool gained)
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

static void open_plan(WorkPhaseLedger *self)
{
	if (self->engaged && self->phase == PHASE_INVESTIGATE &&
	    self->evidence->has_authority() &&
	    self->evidence->has_implementation())
		self->phase = PHASE_PLAN;
}

/**
 * @brief Records one tool call and what it added to either side of the gap.
 *
 * Totals are passed, not deltas. A call that established nothing is counted
 * as barren; only a run of them means the session is circling.
 *
 * @param authority_keys        Sections and handles retrieved so far; may be NULL.
 * @param authority_units       Units of authoritative text shown so far.
 * @param implementation_paths  Files read so far; may be NULL.
 * @return self.
 */

WorkPhaseLedger *WorkPhaseLedger::observe_call(const Strv *authority_keys,
							int64_t authority_units,
							const Strv *implementation_paths)
{
	size_t keys_before = Set::len(this->evidence->authority_keys);
	int64_t units_before = this->evidence->authority_units;
	size_t files_before = Set::len(this->evidence->implementation_files);
	bool planning;

	this->evidence->observe_authority(authority_keys, 0);
	if (authority_units > this->evidence->authority_units)
		this->evidence->authority_units = authority_units;
	this->evidence->observe_implementation(implementation_paths);

	count_progress(this, keys_before != Set::len(this->evidence->authority_keys) ||
				     units_before != this->evidence->authority_units ||
				     files_before !=
					     Set::len(this->evidence->implementation_files));

	/*
	 * Counted only when the turn was already past investigating: the call
	 * that completes it earned the right to plan.
	 */

	planning = this->phase == PHASE_PLAN;
	open_plan(this);

	if (planning)
		this->calls_since_investigated++;

	return this;
}

/**
 * @brief Which half of the question is still unanswered.
 *
 * @return WORK_PHASE_NO_AUTHORITY and/or WORK_PHASE_NO_IMPLEMENTATION, in that order.
 */

Strv *WorkPhaseLedger::investigation_gaps() const
{
	Strv *missing = Strv::create();

	if (!this->evidence->has_authority())
		missing->push(WORK_PHASE_NO_AUTHORITY);

	if (!this->evidence->has_implementation())
		missing->push(WORK_PHASE_NO_IMPLEMENTATION);

	return missing;
}

/**
 * @brief Whether both halves of the gap are in hand.
 *
 * @return True when no investigation gap remains.
 */

bool WorkPhaseLedger::investigation_complete() const
{
	return this->investigation_gaps()->len == 0;
}

static GapItem *bound(WorkPhaseLedger *self, GapItem *item);
static ItemVerdict *judge(WorkPhaseLedger *self, GapItem *item,
				  bool declared);
static sp_val *evidence_mark(const WorkPhaseLedger *self);
static WorkItem *place(WorkPhaseLedger *self, const GapItem *item);

/**
 * @brief Takes a plan, keeping only the items the evidence actually backs.
 *
 * A second item for the same provision revises the first. Rejected items are
 * kept with their reason. An accepted plan moves the turn to EDIT.
 *
 * @param raw_items     List of argument dicts, one per item; may be NULL.
 * @param supersedes    Requirement of the item this call replaces; NULL or "" for none.
 * @param reason        Why the plan changed; NULL or "" for none.
 * @param new_evidence  What was found since; NULL or "" for none.
 * @return What was accepted and what was refused.
 */

PlanAcceptance *WorkPhaseLedger::record_plan(const sp_val *raw_items,
						     const char *supersedes, const char *reason,
						     const char *new_evidence)
{
	Vec *accepted = Vec::create(), *rejected = Vec::create();
	bool declared;
	sp_val *raw;
	size_t i, j;

	/*
	 * A supersede that names what it found is a revision with its evidence
	 * stated, and is not held to the counters.
	 */

	declared = !sp_empty(supersedes) || !sp_empty(new_evidence);

	SPV_LIST_FOREACH(raw_items, raw) {
		ItemVerdict *verdict =
			judge(this, bound(this, GapItem::from_mapping(raw)), declared);

		(verdict->accepted ? accepted : rejected)->push(verdict);
	}

	if (!sp_empty(supersedes) || !sp_empty(reason))
		this->replans->push(Replan::create(sp_or(reason, "replanned"),
						      supersedes ? supersedes : "",
						      new_evidence ? new_evidence : ""));

	/* Only once a replacement is accepted, or the requirement is left with nothing. */

	if (!sp_empty(supersedes) && accepted->len) {
		Vec *kept = Vec::create();

		for (i = 0; i < this->items->len; i++) {
			GapItem *item = SP_VEC_AT(GapItem, this->items, i);

			if (!sp_streq(item->requirement, supersedes))
				kept->push(item);
		}

		this->items = kept;
	}

	/* One item per provision: a second call for the same requirement revises it. */

	for (i = 0; i < accepted->len; i++) {
		ItemVerdict *verdict = SP_VEC_AT(ItemVerdict, accepted, i);
		const char *identity = verdict->item->identity();
		ssize_t at = -1;
		sp_val *mark;

		for (j = 0; j < this->items->len; j++) {
			if (sp_streq(SP_VEC_AT(GapItem, this->items, j)->identity(),
				     identity))
				at = (ssize_t)j;
		}

		if (at < 0) {
			this->items->push(verdict->item);
			spv_set(this->_planned_at, identity, evidence_mark(this));
			this->couple(place(this, verdict->item));
		} else {
			bool fresh;

			mark = evidence_mark(this);
			fresh = !spv_eq(mark, spv_get(this->_planned_at, identity));
			spv_append(this->revised,
				   spv_dict_of("requirement", spv_str(identity),
					       "from",
					       spv_str(SP_VEC_AT(GapItem, this->items, at)
							       ->disposition),
					       "to", spv_str(verdict->item->disposition),
					       "new_evidence", spv_bool(fresh), NULL));

			if (!fresh)
				this->idle_revisions++;

			this->items->items[at] = verdict->item;
			spv_set(this->_planned_at, identity, mark);
			this->couple(place(this, verdict->item));
		}
	}

	this->rejected->extend(rejected);

	if (accepted->len)
		this->replan_pending = false;

	/*
	 * Bind each accepted item to the carried requirement it answers; an
	 * item that answers nothing carried closes nothing either.
	 */

	for (i = 0; i < accepted->len; i++) {
		const GapItem *item = SP_VEC_AT(ItemVerdict, accepted, i)->item;

		this->requirements->dispose(item->requirement_evidence,
					item->settled_disposition(),
					sp_cpslice(item->correction, 0, 200), NULL);
	}

	if (this->items->len && (this->phase == PHASE_INVESTIGATE || this->phase == PHASE_PLAN ||
				 this->phase == PHASE_REVIEW))
		this->phase = PHASE_EDIT;

	this->consecutive_without_evidence = 0;

	return PlanAcceptance::create(accepted, rejected);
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

static WorkItem *place(WorkPhaseLedger *self, const GapItem *item)
{
	Set *named = paths_in(item->implementation_evidence)->union_(
					    paths_in(item->correction));
	Set *symbols = symbols_in(item->correction)->union_(
					      symbols_in(item->current_behaviour));
	Set *paths = Set::create();
	Strv *listed = Set::items(named);
	const char *key = sp_or(item->bound_to, item->identity());
	WorkItem *work;
	size_t i;

	for (i = 0; i < listed->len; i++) {
		if (!looks_like_a_test(listed->items[i]))
			Set::add(paths, listed->items[i]);
	}

	for (i = 0; i < self->work_items->len; i++) {
		work = SP_VEC_AT(WorkItem, self->work_items, i);

		if (!paths->isdisjoint(work->paths) ||
		    !symbols->isdisjoint(work->symbols)) {
			Set::add(work->requirements, key);
			work->paths->update(paths);
			work->symbols->update(symbols);

			return work;
		}
	}

	work = WorkItem::create(sp_fmt("work-%zu", self->work_items->len + 1));
	Set::add(work->requirements, key);
	work->paths = paths->copy();
	work->symbols = symbols->copy();
	self->work_items->push(work);

	return work;
}

/**
 * @brief The work item that authorises an edit to a file.
 *
 * @param path  File about to be written.
 * @return The first work item covering it, or NULL.
 */

WorkItem *WorkPhaseLedger::work_item_for(const char *path) const
{
	size_t i;

	for (i = 0; i < this->work_items->len; i++) {
		WorkItem *work = SP_VEC_AT(WorkItem, this->work_items, i);

		if (work->covers(path))
			return work;
	}

	return NULL;
}

/**
 * @brief Pulls in every carried requirement constraining the same behaviour.
 *
 * A requirement joins when its own words name a symbol this change touches.
 *
 * @param work  Work item to widen.
 * @return work.
 */

WorkItem *WorkPhaseLedger::couple(WorkItem *work)
{
	static const Re *word_re;
	Vec *required = this->requirements->required();
	size_t i;

	for (i = 0; i < required->len; i++) {
		const Requirement *found = SP_VEC_AT(Requirement, required, i);
		char *text;
		Set *named;

		if (Set::has(work->requirements, found->key))
			continue;

		text = sp_fmt("%s %s", found->statement, found->trigger);
		named = symbols_in(text);
		named->update(Set::from_strv(Re::findall(
					     rx(&word_re, "\\b[A-Za-z_]\\w{3,}\\b", 0), text)));

		if (!work->symbols->isdisjoint(named)) {
			Set::add(work->requirements, found->key);
			Set::add(work->coupled, found->key);
		}
	}

	return work;
}

/**
 * @brief What a work item still owes before it may be written.
 *
 * Only its own requirements, never the whole contract.
 *
 * @param work  Work item to check.
 * @return A list of two-item lists [requirement key, what is missing].
 */

sp_val *WorkPhaseLedger::local_gaps(const WorkItem *work) const
{
	Strv *keys = work->requirements->sorted();
	sp_val *missing = spv_list();
	size_t i, j;

	for (i = 0; i < keys->len; i++) {
		const char *key = keys->items[i];
		const Requirement *found = this->requirements->get(key);
		const GapItem *planned = NULL;

		if (!found)
			continue;

		if (!found->stated) {
			spv_append(missing, spv_list_of(2, spv_str(key), spv_str("no disposition")));
			continue;
		}

		if (!sp_streq(found->disposition, disposition_str(DISPOSITION_CHANGE_PLANNED)))
			continue;

		for (j = 0; j < this->items->len && !planned; j++) {
			const GapItem *item = SP_VEC_AT(GapItem, this->items, j);

			if (sp_streq(sp_or(item->bound_to, item->identity()), key))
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
 * @return Unfinished dependency key -> keys of the work items waiting on it
 *         (Set *).
 */

Map *WorkPhaseLedger::blocked_work_items() const
{
	Set *closed = Set::create();
	Map *blocked = Map::create();
	Vec *open = this->open_work_items();
	size_t i, j;

	for (i = 0; i < this->work_items->len; i++) {
		const WorkItem *work = SP_VEC_AT(WorkItem, this->work_items, i);

		if (work->closed)
			Set::add(closed, work->key);
	}

	for (i = 0; i < open->len; i++) {
		const WorkItem *work = SP_VEC_AT(WorkItem, open, i);
		Strv *waiting = Set::items(work->depends_on->difference(closed));

		for (j = 0; j < waiting->len; j++) {
			Set *waiters = static_cast<Set*>(blocked->get(waiting->items[j]));

			waiters = waiters ? waiters->copy() : Set::create();
			Set::add(waiters, work->key);
			blocked->set(waiting->items[j], waiters);
		}
	}

	return blocked;
}

/**
 * @brief The work items not finished yet.
 *
 * @return The open work items (WorkItem *), in creation order.
 */

Vec *WorkPhaseLedger::open_work_items() const
{
	Vec *open = Vec::create();
	size_t i;

	for (i = 0; i < this->work_items->len; i++) {
		WorkItem *work = SP_VEC_AT(WorkItem, this->work_items, i);

		if (!work->closed)
			open->push(work);
	}

	return open;
}

/**
 * @brief Freezes a work item; only named new evidence reopens it.
 *
 * @param work  Work item to close.
 * @return work.
 */

WorkItem *WorkPhaseLedger::close_work_item(WorkItem *work)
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

static sp_val *evidence_mark(const WorkPhaseLedger *self)
{
	return spv_list_of(4, spv_int((int64_t)Set::len(self->evidence->authority_keys)),
			   spv_int(self->evidence->authority_units),
			   spv_int((int64_t)Set::len(self->evidence->implementation_files)),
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

static GapItem *bound(WorkPhaseLedger *self, GapItem *item)
{
	const Requirement *found =
		self->requirements->match(item->requirement_evidence);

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

static ItemVerdict *judge(WorkPhaseLedger *self, GapItem *item,
				  bool declared)
{
	static const Re *names_a_path, *moves_a_call, *negative, *run_the_suite;
	const char *identity = item->identity();
	const char *key = sp_or(item->bound_to, identity);
	const GapItem *standing = NULL;
	const WorkItem *done = NULL;
	const Requirement *carried;
	Strv *empty;
	size_t i;

	for (i = 0; i < self->items->len && !standing; i++) {
		const GapItem *known = SP_VEC_AT(GapItem, self->items, i);

		if (sp_streq(known->identity(), identity))
			standing = known;
	}

	/* Work that is finished stays finished unless the caller names new evidence. */

	if (standing && !declared) {
		for (i = 0; i < self->work_items->len && !done; i++) {
			const WorkItem *work =
				SP_VEC_AT(WorkItem, self->work_items, i);

			if (work->closed && Set::has(work->requirements, key))
				done = work;
		}

		if (done)
			return ItemVerdict::create(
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
			return ItemVerdict::create(item, false,
						"this is the entry that already stands, word for "
						"word. It is recorded; nothing further is needed "
						"for it.");

		return ItemVerdict::create(item, false,
					"nothing has been read, retrieved or run since this "
					"requirement was last planned, so there is no new "
					"evidence to revise it on. Go and establish the fact that "
					"would change it, or leave the entry as it stands.");
	}

	empty = item->missing();
	if (empty->len)
		return ItemVerdict::create(item, false, sp_cat("missing: ", sp_join(", ", empty), NULL));

	/*
	 * An item resolved to a carried provision is backed by construction:
	 * that provision was retrieved in this session out of the bound document.
	 */

	if (sp_empty(item->bound_to) &&
	    !self->evidence->backs_requirement(item->requirement_evidence) &&
	    !self->evidence->backs_contract(item->requirement_evidence))
		return ItemVerdict::create(
			item, false,
			sp_fmt("the cited provision %s is not among the evidence this session "
			       "holds. Retrieve it, cite one of: %s, or, when the tree itself "
			       "states the requirement, quote that statement verbatim and name the "
			       "file you read it in",
			       sp_repr(item->requirement_evidence),
			       self->evidence->summary(false, 12)));

	/* A requirement that says when is not satisfied by the right thing eventually. */

	carried = self->requirements->match(item->requirement_evidence);

	if (carried && !sp_empty(carried->trigger) &&
	    !found_in(&names_a_path, NAMES_A_PATH_PATTERN, 0, item->correction) &&
	    !Set::has(self->_point_asked, identity)) {
		Set::add(self->_point_asked, identity);

		return ItemVerdict::create(
			item, false,
			sp_fmt("this provision conditions its obligation \xE2\x80\x94 \"%s\" "
			       "\xE2\x80\x94 so the correction has to name the point in the code "
			       "where that condition is reached: the function or file the change "
			       "lands in, not only what it will do",
			       carried->trigger));
	}

	/* Two sites, two readings: a moved call has to show both ends were read. */

	if (found_in(&moves_a_call, MOVES_A_CALL_PATTERN, SP_RE_I, item->correction)) {
		Set *sites = Set::create();
		Strv *found = paths_found(item->implementation_evidence);

		for (i = 0; i < found->len; i++)
			Set::add(sites, base_name(found->items[i]));

		if (Set::len(sites) < 2 && !Set::has(self->_context_asked, identity)) {
			Set::add(self->_context_asked, identity);

			return ItemVerdict::create(
				item, false,
				"this change calls something from a place it is not called from "
				"today. Name BOTH files in `implementation_evidence` -- where the "
				"thing being called is defined and where the new call goes -- and "
				"say in `current_behaviour` what the existing callers assume about "
				"thread, lock or lifetime. A function that is safe where it is "
				"called now is not safe from anywhere.");
		}

		if (Set::len(sites) < 2) {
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
			if (!Set::has(self->_branch_asked, identity)) {
				Set::add(self->_branch_asked, identity);

				return ItemVerdict::create(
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
			return ItemVerdict::create(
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

	if (!self->evidence->backs_implementation(item->implementation_evidence))
		return ItemVerdict::create(
			item, false,
			sp_fmt("no file named by %s was read this turn. Read the implementation "
			       "before planning a change to it, or name one of: %s",
			       sp_repr(item->implementation_evidence),
			       self->evidence->summary(true, 12)));

	return ItemVerdict::create(item, true, NULL);
}

/**
 * @brief Whether at least one plan item stands.
 *
 * @return True when the plan is not empty.
 */

bool WorkPhaseLedger::has_plan() const
{
	return this->items->len > 0;
}

/**
 * @brief Records that new information has made the current plan wrong.
 *
 * Every work item reopens and the turn goes back to PLAN, whether or not the
 * item at fault could be named.
 *
 * @param reason       Why the plan no longer holds.
 * @param invalidated  Requirement of the item to drop; NULL or "" for none.
 * @param evidence     What was found; NULL or "" for none.
 * @return self.
 */

WorkPhaseLedger *WorkPhaseLedger::invalidate(const char *reason, const char *invalidated,
						      const char *evidence)
{
	size_t i;

	this->replans->push(Replan::create(reason, invalidated ? invalidated : "",
					      evidence ? evidence : ""));
	this->replan_pending = true;

	for (i = 0; i < this->work_items->len; i++) {
		WorkItem *work = SP_VEC_AT(WorkItem, this->work_items, i);

		work->closed = false;
		work->reopened++;
	}

	if (!sp_empty(invalidated)) {
		Vec *kept = Vec::create();

		for (i = 0; i < this->items->len; i++) {
			GapItem *item = SP_VEC_AT(GapItem, this->items, i);

			if (!sp_streq(item->requirement, invalidated))
				kept->push(item);
		}

		this->items = kept;
	}

	/* Always back to PLAN, whether or not the caller could name the item at fault. */

	this->phase = PHASE_PLAN;
	this->consecutive_without_evidence = 0;

	return this;
}

/**
 * @brief Carried requirements this turn has said nothing about yet.
 *
 * @return The silent in-scope requirements (Requirement *).
 */

Vec *WorkPhaseLedger::uncovered_requirements() const
{
	return this->requirements->unstated();
}

static const char *investigation_detail(const Strv *missing);
static const char *rejection_hint(const WorkPhaseLedger *self);

/**
 * @brief The rejection hint preceded by a space, or "" when nothing was refused.
 *
 * @param self  Ledger.
 * @return The suffix of a refusal.
 */

static const char *hint_suffix(const WorkPhaseLedger *self)
{
	return self->rejected->len ? sp_cat(" ", rejection_hint(self), NULL) : "";
}

/**
 * @brief Whether a mutating action may run, and why not.
 *
 * The permission belongs to a work item: which one authorises this edit, and
 * has it answered for its own requirements. A disengaged ledger allows everything.
 *
 * @param path  File about to be written; NULL or "" asks about writing in general.
 * @return The decision.
 */

WriteDecision *WorkPhaseLedger::may_write(const char *path)
{
	Vec *candidates;
	WorkItem *work = NULL;
	Strv *missing, *listed;
	sp_val *gaps, *gap;
	size_t i;

	if (!this->engaged)
		return WriteDecision::create(true, NULL, NULL);

	if (this->phase == PHASE_REVIEW)
		return WriteDecision::create(
			false, WORK_PHASE_REVIEW_IS_READ_ONLY,
			"The normative review is read-only. If it found something the "
			"implementation must answer, record the replan and the new evidence "
			"first; the write gate reopens with the plan.");

	missing = this->investigation_gaps();
	if (missing->len)
		return WriteDecision::create(false, missing->items[0],
					  sp_cat(WORK_PHASE_WRITE_BLOCKED " ",
						 investigation_detail(missing), NULL));

	if (this->replan_pending)
		return WriteDecision::create(
			false, WORK_PHASE_NO_PLAN,
			sp_cat(WORK_PHASE_WRITE_BLOCKED " New evidence has made the current plan "
						      "wrong and nothing has replaced it. Record "
						      "what you now intend with `" WORK_PHASE_PLAN_TOOL
						      "` before changing anything further.",
			       hint_suffix(this), NULL));

	if (!this->work_items->len)
		return WriteDecision::create(
			false, WORK_PHASE_NO_PLAN,
			sp_cat(WORK_PHASE_WRITE_BLOCKED
			       " Nothing has been planned yet. Call `" WORK_PHASE_PLAN_TOOL
			       "` for the requirement you intend to satisfy first -- not for all "
			       "of them: plan the one change you are about to make, with the "
			       "provision, what the code does now, the gap, the change, and how "
			       "it will be proved. The rest of the contract stays open and is "
			       "asked for at the end.",
			       hint_suffix(this), NULL));

	/* A write outside every planned change is a change nobody planned. */

	if (!sp_empty(path))
		work = this->work_item_for(path);

	if (!sp_empty(path) && !work) {
		Set *known = Set::create();
		const char *joined;

		for (i = 0; i < this->work_items->len; i++)
			known->update(SP_VEC_AT(WorkItem, this->work_items, i)->paths);

		joined = sp_join(", ", known->sorted());

		return WriteDecision::create(
			false, WORK_PHASE_OUTSIDE_WORK_ITEM,
			sp_fmt("no planned change covers %s. The work planned so far touches: %s. "
			       "If this file is part of the change you planned, say so in a `%s` "
			       "call naming it; if it is a different change, plan that one.",
			       base_name(path), sp_or(joined, "nothing"), WORK_PHASE_PLAN_TOOL));
	}

	if (work) {
		candidates = Vec::create();
		candidates->push(work);
	} else {
		candidates = this->open_work_items();
	}

	for (i = 0; i < candidates->len; i++) {
		WorkItem *item = SP_VEC_AT(WorkItem, candidates, i);

		this->couple(item);
		if (!spv_len(this->local_gaps(item)))
			return WriteDecision::create(true, NULL, NULL);
	}

	if (!candidates->len)
		return WriteDecision::create(
			false, WORK_PHASE_OUTSIDE_WORK_ITEM,
			"every planned change is finished and none of them covers this. If there "
			"is more to do, plan it with `" WORK_PHASE_PLAN_TOOL "`.");

	work = SP_VEC_AT(WorkItem, candidates, 0);
	gaps = this->local_gaps(work);
	listed = Strv::create();

	SPV_LIST_FOREACH(spv_slice(gaps, 0, 6), gap) {
		const char *key = spv_as_str(spv_at(gap, 0));
		const Requirement *found = this->requirements->get(key);
		const char *members = "";

		if (found && found->members->len)
			members = sp_fmt(" [covers each of: %s]", sp_join(", ", found->members));

		listed->push(
			     sp_fmt("%s (%s)%s", key, spv_as_str(spv_at(gap, 1)), members));
	}

	return WriteDecision::create(
		false, WORK_PHASE_PLAN_INCOMPLETE,
		sp_cat(sp_fmt(WORK_PHASE_WRITE_BLOCKED " This change is governed by %zu "
						       "requirement(s) and %zu of them are not "
						       "answered yet: %s. Only these -- the rest "
						       "of the contract does not block this edit.",
			      Set::len(work->requirements), spv_len(gaps), sp_join("; ", listed)),
		       hint_suffix(this), NULL));
}

/**
 * @brief Which half of the gap a refusal says is missing, in words.
 *
 * @param missing  Investigation gaps, not empty.
 * @return The sentence that follows WORK_PHASE_WRITE_BLOCKED.
 */

static const char *investigation_detail(const Strv *missing)
{
	bool no_authority = missing->contains(WORK_PHASE_NO_AUTHORITY);

	if (no_authority && missing->contains(WORK_PHASE_NO_IMPLEMENTATION))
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

static const char *rejection_hint(const WorkPhaseLedger *self)
{
	const ItemVerdict *last;

	if (!self->rejected->len)
		return "";

	last = SP_VEC_AT(ItemVerdict, self->rejected, self->rejected->len - 1);

	return sp_fmt("(Last plan item refused: %s)", last->reason);
}

/**
 * @brief Records that the gate turned a write away.
 *
 * @return self.
 */

WorkPhaseLedger *WorkPhaseLedger::refuse_write()
{
	this->refusals++;

	return this;
}

/**
 * @brief Records a mutation that reached the tree, and the phase it landed in.
 *
 * A planned requirement whose files were touched becomes "code changed,
 * awaiting validation" here, from the paths and not from what the model says.
 *
 * @param paths  Paths the write touched; may be NULL.
 * @return self.
 */

WorkPhaseLedger *WorkPhaseLedger::note_write(const Strv *paths)
{
	Set *touched = Set::create();
	const char *awaiting = disposition_str(DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION);
	size_t i, j;

	this->writes++;

	if (sp_empty(this->first_write_phase))
		this->first_write_phase = phase_str(this->phase);

	for (i = 0; paths && i < paths->len; i++) {
		if (sp_empty(paths->items[i]))
			continue;

		Set::add(touched, base_name(paths->items[i]));
		Set::add(this->written, paths->items[i]);
	}

	if (!Set::len(touched))
		return this;

	for (i = 0; i < this->items->len; i++) {
		const GapItem *item = SP_VEC_AT(GapItem, this->items, i);
		Strv *found = paths_found(
			sp_cat(item->implementation_evidence, " ", item->correction, NULL));
		Set *named = Set::create();
		const Requirement *carried;

		for (j = 0; j < found->len; j++)
			Set::add(named, base_name(found->items[j]));

		if (named->isdisjoint(touched))
			continue;

		carried = this->requirements->match(item->requirement_evidence);

		/* Promoted from undetermined too: the file was written. */

		if (carried &&
		    (sp_streq(carried->disposition, disposition_str(DISPOSITION_CHANGE_PLANNED)) ||
		     sp_streq(carried->disposition, disposition_str(DISPOSITION_UNDETERMINED))))
			this->requirements->dispose(carried->key, awaiting,
						carried->note, "harness");
	}

	return this;
}

/**
 * @brief Whether this exact command already passed on this exact state.
 *
 * @param command  Validation command.
 * @return True when it passed since the last write.
 */

bool WorkPhaseLedger::already_validated(const char *command) const
{
	sp_val *run;

	SPV_LIST_FOREACH(this->validations, run) {
		if (sp_streq(spv_get_str(run, "command"), command) &&
		    sp_streq(spv_get_str(run, "status"), "passed") &&
		    spv_eq(spv_get(run, "generation"), spv_int(this->writes)))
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

static bool work_settled(const WorkPhaseLedger *self, const WorkItem *work)
{
	Strv *keys = Set::items(work->requirements);
	size_t i;

	for (i = 0; i < keys->len; i++) {
		const Requirement *found =
			self->requirements->get(keys->items[i]);

		if (found && !(found->stated && !found->open()))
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
 * @param command  What ran.
 * @param status   "passed", or anything else for a failure.
 * @param covers   Requirements it names outright; may be NULL.
 * @return self.
 */

WorkPhaseLedger *WorkPhaseLedger::note_validation(const char *command, const char *status,
							   const Strv *covers)
{
	bool passed = sp_streq(status, "passed");

	spv_append(this->validations,
		   spv_dict_of("command", spv_str(command), "status", spv_str(status),
			       "covers", spv_from_strv(covers ? covers : Strv::create()),
			       "generation", spv_int(this->writes), NULL));

	if (!passed)
		spv_set_int(this->failed_validations, command,
			    spv_get_int(this->failed_validations, command, 0) + 1);
	else
		spv_del(this->failed_validations, command);

	if (passed) {
		Set *unproven = Set::create();
		Vec *unvalidated, *open;
		size_t i;

		this->settle_validated();

		/*
		 * A work item whose requirements are settled and whose change is
		 * proved is finished, so the turn moves on instead of revisiting it.
		 */

		unvalidated = this->unvalidated_requirements();
		for (i = 0; i < unvalidated->len; i++)
			Set::add(unproven, SP_VEC_AT(Requirement, unvalidated, i)->key);

		open = this->open_work_items();
		for (i = 0; i < open->len; i++) {
			WorkItem *work = SP_VEC_AT(WorkItem, open, i);

			if (!work->requirements->isdisjoint(unproven))
				continue;

			if (work_settled(this, work))
				this->close_work_item(work);
		}
	}

	if (this->phase == PHASE_EDIT)
		this->phase = PHASE_TEST;

	this->consecutive_without_evidence = 0;

	return this;
}

/**
 * @brief Whether this exact command has failed unchanged often enough to stop.
 *
 * @param command  Validation command.
 * @return True at WORK_PHASE_FAILED_VALIDATION_LIMIT consecutive failures.
 */

bool WorkPhaseLedger::validation_exhausted(const char *command) const
{
	return spv_get_int(this->failed_validations, command, 0) >=
	       WORK_PHASE_FAILED_VALIDATION_LIMIT;
}

/**
 * @brief The words of a text, split on runs of non-word characters, lower-cased.
 *
 * @param text      Text to split.
 * @param min_len   Shortest word kept, in code points.
 * @param into      Set the words are added to.
 */

static void add_words(const char *text, size_t min_len, Set *into)
{
	static const Re *re;
	Strv *words = Re::split(rx(&re, "\\W+", 0), sp_lower(text ? text : ""), 0);
	size_t i;

	for (i = 0; i < words->len; i++) {
		if (words->items[i] && *words->items[i] && sp_cplen(words->items[i]) >= min_len)
			Set::add(into, words->items[i]);
	}
}

/**
 * @brief Plan items nothing that ran claims to cover.
 *
 * Reported, not enforced. An item is covered when a validation named it, or a
 * command that passed shares a word of four letters or more with its
 * validation statement.
 *
 * @return The uncovered items (GapItem *).
 */

Vec *WorkPhaseLedger::unresolved_items() const
{
	Set *covered = Set::create(), *ran = Set::create();
	Vec *unresolved = Vec::create();
	sp_val *run;
	size_t i;

	SPV_LIST_FOREACH(this->validations, run) {
		covered->update(Set::from_strv(spv_to_strv(spv_get(run, "covers"))));

		/* Compared as words, not substrings: "test" is inside "latest". */

		if (sp_streq(spv_get_str(run, "status"), "passed"))
			add_words(spv_get_str(run, "command"), 1, ran);
	}

	for (i = 0; i < this->items->len; i++) {
		GapItem *item = SP_VEC_AT(GapItem, this->items, i);
		Set *words = Set::create();

		if (Set::has(covered, item->requirement))
			continue;

		add_words(item->validation, 4, words);
		if (words->isdisjoint(ran))
			unresolved->push(item);
	}

	return unresolved;
}

/**
 * @brief Requirements whose behaviour changed and nothing proves it.
 *
 * Decided by the design each item committed to and whether the work that
 * design calls for actually happened.
 *
 * @return The unproven requirements (Requirement *); empty when disengaged.
 */

Vec *WorkPhaseLedger::unvalidated_requirements() const
{
	Set *proven = Set::create();
	Vec *result = Vec::create();
	Strv *written;
	bool wrote_a_test = false, validated;
	size_t i;

	if (!this->engaged || !this->requirements->len())
		return result;

	written = Set::items(this->written);
	for (i = 0; i < written->len && !wrote_a_test; i++)
		wrote_a_test = looks_like_a_test(written->items[i]);

	validated = this->validated();

	for (i = 0; i < this->items->len; i++) {
		const GapItem *item = SP_VEC_AT(GapItem, this->items, i);
		const char *key = sp_or(item->bound_to, item->identity());

		if (sp_streq(item->testability, WORK_PHASE_NOT_PRACTICAL))
			Set::add(proven, key);
		else if (sp_streq(item->testability, WORK_PHASE_EXISTING_PROVEN) && validated)
			Set::add(proven, key);
		else if (sp_streq(item->testability, WORK_PHASE_FOCUSED_PLANNED) && validated &&
			 wrote_a_test)
			Set::add(proven, key);
	}

	for (i = 0; i < this->requirements->items->len; i++) {
		Requirement *found =
			SP_VEC_AT(Requirement, this->requirements->items, i);
		bool awaiting =
			sp_streq(found->disposition,
				 disposition_str(DISPOSITION_CHANGE_IMPLEMENTED)) ||
			sp_streq(found->disposition,
				 disposition_str(DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION));

		if (awaiting && !Set::has(proven, found->key))
			result->push(found);
	}

	return result;
}

/**
 * @brief Promotes to implemented what the validation just proved, and nothing else.
 *
 * @return self.
 */

WorkPhaseLedger *WorkPhaseLedger::settle_validated()
{
	Set *unproven = Set::create();
	Vec *unvalidated;
	const char *awaiting = disposition_str(DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION);
	size_t i;

	if (!this->engaged || !this->requirements->len())
		return this;

	unvalidated = this->unvalidated_requirements();
	for (i = 0; i < unvalidated->len; i++)
		Set::add(unproven, SP_VEC_AT(Requirement, unvalidated, i)->key);

	for (i = 0; i < this->requirements->items->len; i++) {
		const Requirement *found =
			SP_VEC_AT(Requirement, this->requirements->items, i);

		if (sp_streq(found->disposition, awaiting) && !Set::has(unproven, found->key))
			this->requirements->dispose(found->key,
						disposition_str(DISPOSITION_CHANGE_IMPLEMENTED),
						found->note, "harness");
	}

	return this;
}

/**
 * @brief Whether a validation ran and passed.
 *
 * @return True when any recorded validation passed.
 */

bool WorkPhaseLedger::validated() const
{
	sp_val *run;

	SPV_LIST_FOREACH(this->validations, run) {
		if (sp_streq(spv_get_str(run, "status"), "passed"))
			return true;
	}

	return false;
}

/**
 * @brief Whether the session has stopped learning and may still be told so.
 *
 * @return True at the repetition limit, until the synthesis limit is reached.
 */

bool WorkPhaseLedger::repeating() const
{
	return this->consecutive_without_evidence >= WORK_PHASE_REPETITION_LIMIT &&
	       this->syntheses_forced < WORK_PHASE_MAX_SYNTHESES;
}

/**
 * @brief Whether to remind the turn that a plan is owed, counting the reminder.
 *
 * True at most WORK_PHASE_MAX_PLAN_DEMANDS times, each after `after` calls
 * spent in PLAN. A reminder, not a second gate.
 *
 * @param after  Calls to wait; WORK_PHASE_PLAN_PATIENCE by default.
 * @return True when the reminder is due.
 */

bool WorkPhaseLedger::owes_a_plan(int64_t after)
{
	if (!this->engaged || this->phase != PHASE_PLAN ||
	    this->plan_demands >= WORK_PHASE_MAX_PLAN_DEMANDS ||
	    this->calls_since_investigated < after)
		return false;

	this->plan_demands++;
	this->calls_since_investigated = 0;

	return true;
}

/**
 * @brief Whether the turn was asked for a plan as often as allowed and went on reading.
 *
 * @return True when the round's tool list should be narrowed instead of asking again.
 */

bool WorkPhaseLedger::plan_demand_ignored() const
{
	return this->engaged && this->plan_demands >= WORK_PHASE_MAX_PLAN_DEMANDS &&
	       this->phase == PHASE_PLAN;
}

/**
 * @brief Coverage the turn was asked for and did not give, by requirement.
 *
 * @return A dict requirement key -> description of the gap.
 */

sp_val *WorkPhaseLedger::branch_gaps() const
{
	sp_val *gaps = spv_dict();
	size_t i;

	for (i = 0; i < this->items->len; i++) {
		const GapItem *item = SP_VEC_AT(GapItem, this->items, i);

		if (!sp_empty(item->branch_gap))
			spv_set_str(gaps, sp_or(item->bound_to, item->identity()),
				    item->branch_gap);
	}

	return gaps;
}

/**
 * @brief Requirements whose code changed and whose proof is still owed.
 *
 * @return The requirements (Requirement *).
 */

Vec *WorkPhaseLedger::awaiting_validation() const
{
	const char *awaiting = disposition_str(DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION);
	Vec *result = Vec::create();
	size_t i;

	for (i = 0; i < this->requirements->items->len; i++) {
		Requirement *found =
			SP_VEC_AT(Requirement, this->requirements->items, i);

		if (sp_streq(found->disposition, awaiting))
			result->push(found);
	}

	return result;
}

/**
 * @brief The requirements a failing project build leaves unproven.
 *
 * @param command  The failing command; unused, may be NULL.
 * @return The requirements awaiting validation (Requirement *) while a
 *         validation is failing, else empty.
 */

Vec *WorkPhaseLedger::build_broken_for(const char *command) const
{
	if (!spv_len(this->failed_validations))
		return Vec::create();

	return this->awaiting_validation();
}

/**
 * @brief Binding requirements no work item has taken on yet.
 *
 * @return The open in-scope requirements (Requirement *) outside every work item.
 */

Vec *WorkPhaseLedger::next_open_requirements() const
{
	Set *taken = Set::create();
	Vec *required = this->requirements->required();
	Vec *result = Vec::create();
	size_t i;

	for (i = 0; i < this->work_items->len; i++)
		taken->update(SP_VEC_AT(WorkItem, this->work_items, i)->requirements);

	for (i = 0; i < required->len; i++) {
		Requirement *found = SP_VEC_AT(Requirement, required, i);

		if (!Set::has(taken, found->key) && found->open())
			result->push(found);
	}

	return result;
}

/**
 * @brief Whether every in-scope requirement is disposed, none open, none unvalidated.
 *
 * @return True when the contract is closed and no validation is failing.
 */

bool WorkPhaseLedger::contract_closed() const
{
	if (!this->engaged || !this->requirements->len())
		return false;

	return !this->requirements->open_items()->len &&
	       !this->requirements->unstated()->len &&
	       !this->unvalidated_requirements()->len &&
	       !spv_len(this->failed_validations);
}

/**
 * @brief Counts a forced synthesis and resets the barren-call count.
 *
 * @return The current phase.
 */

enum phase WorkPhaseLedger::force_synthesis()
{
	this->syntheses_forced++;
	this->consecutive_without_evidence = 0;

	return this->phase;
}

/**
 * @brief Moves an engaged turn from EDIT or TEST to REVIEW.
 *
 * @return self.
 */

WorkPhaseLedger *WorkPhaseLedger::begin_review()
{
	if (this->engaged && (this->phase == PHASE_EDIT || this->phase == PHASE_TEST))
		this->phase = PHASE_REVIEW;

	return this;
}

/**
 * @brief Moves an engaged turn to DONE.
 *
 * @return self.
 */

WorkPhaseLedger *WorkPhaseLedger::finish()
{
	if (this->engaged)
		this->phase = PHASE_DONE;

	return this;
}

/**
 * @brief The whole ledger as a dict, for diagnostics.
 *
 * @return The record, schema version 1.
 */

sp_val *WorkPhaseLedger::to_val() const
{
	sp_val *plan_items = spv_list(), *rejected = spv_list(), *replans = spv_list();
	sp_val *work_items = spv_list(), *unresolved = spv_list(), *open = spv_list();
	Vec *items;
	size_t i;

	for (i = 0; i < this->items->len; i++)
		spv_append(plan_items, SP_VEC_AT(GapItem, this->items, i)->to_val());

	for (i = 0; i < this->rejected->len; i++) {
		const ItemVerdict *verdict =
			SP_VEC_AT(ItemVerdict, this->rejected, i);
		sp_val *entry = spv_dict_of("reason", spv_str(verdict->reason), NULL);

		spv_update(entry, verdict->item->to_val());
		spv_append(rejected, entry);
	}

	for (i = 0; i < this->replans->len; i++) {
		const Replan *r = SP_VEC_AT(Replan, this->replans, i);

		spv_append(replans, spv_dict_of("reason", spv_str(r->reason),
						"invalidated", spv_str(r->invalidated),
						"evidence", spv_str(r->evidence), NULL));
	}

	items = this->unresolved_items();
	for (i = 0; i < items->len; i++)
		spv_append(unresolved, spv_str(SP_VEC_AT(GapItem, items, i)->requirement));

	for (i = 0; i < this->work_items->len; i++)
		spv_append(work_items,
			   SP_VEC_AT(WorkItem, this->work_items, i)->to_val());

	items = this->requirements->open_items();
	for (i = 0; i < items->len; i++)
		spv_append(open, spv_str(SP_VEC_AT(Requirement, items, i)->key));

	return spv_dict_of("schema_version", spv_int(1),
			   "engaged", spv_bool(this->engaged),
			   "phase", spv_str(phase_str(this->phase)),
			   "evidence", this->evidence->to_val(),
			   "plan_items", plan_items,
			   "rejected_items", rejected,
			   "replans", replans,
			   "first_write_phase", spv_str(this->first_write_phase),
			   "writes", spv_int(this->writes),
			   "write_refusals", spv_int(this->refusals),
			   "validations", spv_copy(this->validations),
			   "unresolved_items", unresolved,
			   "syntheses_forced", spv_int(this->syntheses_forced),
			   "work_items", work_items,
			   "requirements", this->requirements->to_val(),
			   "requirement_matrix", this->requirements->matrix(),
			   "requirements_open", open, NULL);
}
