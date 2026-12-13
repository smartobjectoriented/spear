/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What one grounded answer established, in a form the next turn can be held
 * to: the requirements a bound turn retrieved, and what became of each.
 */

#include "normative/requirement_set.h"

#include "normative/normative_claims.h"
#include "normative/normative_force.h"
#include "normative/provision_identity.h"
#include "sp_re.h"
#include "standard/standard_answer_policy.h"

/*
 * A printed citation, as the documents write them and as an answer repeats
 * them. Matched only to ask whether an answer named a provision the turn
 * retrieved.
 */

#define CITED                                                                  \
	"(?:\\b(?:rule|observation|recommendation|permission|definition|"      \
	"requirement|table|figure|section|clause)\\s*|§\\s*)"                  \
	"(\\d+(?:\\.\\d+)*(?:-\\d+)?)"

/* A retrieval handle, which names one retrieved unit and nothing else. */

#define HANDLE "\\b[a-z]{2,4}-[0-9a-f]{8,}\\b"

/*
 * A bare dotted ordinal. Used only where the whole string is meant as a
 * citation, never when scanning prose, where a bare number is as likely to be
 * a version, a count or a byte offset.
 */

#define BARE "\\b(\\d+(?:\\.\\d+)+(?:-\\d+)?)\\b"

/*
 * A coordinated list of technical identifiers inside one provision. Two
 * shapes: "A, B or C", and the bare "A, B, C", which needs three members
 * before it is a list rather than a comma doing ordinary work in a sentence.
 */

#define WORD "[A-Za-z][\\w\\-]{1,31}"
#define FAMILY                                                              \
	"\\b" WORD "\\b(?:\\s*,\\s*\\b" WORD "\\b)+\\s*,?\\s+(?:or|and)\\s+\\b" WORD "\\b" \
	"|\\b" WORD "\\b\\s*,\\s*\\b" WORD "\\b\\s*,\\s*\\b" WORD "\\b"

/*
 * How a provision conditions its obligation. The clause a connective opens
 * is kept whole and is never parsed into a model of time.
 */

#define TRIGGER                                                               \
	"\\b(?:when|whenever|after|before|prior\\s+to|upon|once|while|during|" \
	"if|unless|in\\s+response\\s+to|as\\s+a\\s+result\\s+of|following)\\b" \
	"[^.;]{0,200}"

/*
 * How a follow-up turn points back at the answer before it: a demonstrative
 * with nothing of its own to name, or an explicit word for the thing that was
 * just established.
 */

#define REFERS_BACK                                                                 \
	"\\b(?:with|to|against|for|per|following|using)\\s+(?:this|that|these|those|it)\\b" \
	"|\\b(?:this|that|these|those)\\s+(?:requirement|requirements|rule|rules|"  \
	"clause|clauses|provision|provisions|spec|specification|standard|answer|"   \
	"finding|findings|analysis)\\b"                                             \
	"|\\b(?:implement|apply|do|make|bring)\\s+(?:it|this|that|these|those)\\b"  \
	"|\\bcomply\\s+with\\s+(?:this|that|these|those|it)\\b"                     \
	"|\\b(?:as|like)\\s+(?:described|stated|explained|said)\\s+above\\b"        \
	"|\\b(?:the\\s+)?above\\b"

static const char *const disposition_names[] = {
	[DISPOSITION_SATISFIED_ALREADY] = "satisfied_already",
	[DISPOSITION_CHANGE_PLANNED] = "change_planned",
	[DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION] = "code_changed_awaiting_validation",
	[DISPOSITION_CHANGE_IMPLEMENTED] = "change_implemented",
	[DISPOSITION_EXPLICITLY_OUT_OF_SCOPE] = "explicitly_out_of_scope",
	[DISPOSITION_UNDETERMINED] = "undetermined",
};

static struct sp_vec *ordered(const struct sp_vec *items);

const char *disposition_str(enum disposition disposition)
{
	if ((size_t)disposition >= SP_ARRAY_LEN(disposition_names))
		return "";

	return disposition_names[disposition];
}

bool disposition_parse(const char *value, enum disposition *disposition)
{
	for (size_t i = 0; i < SP_ARRAY_LEN(disposition_names); i++) {
		if (sp_streq(value, disposition_names[i])) {
			*disposition = (enum disposition)i;

			return true;
		}
	}

	return false;
}

const struct sp_set *requirement_set_unfinished(void)
{
	return sp_set_of(disposition_str(DISPOSITION_CHANGE_PLANNED),
			 disposition_str(DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION),
			 disposition_str(DISPOSITION_UNDETERMINED), NULL);
}

const struct sp_set *requirement_set_stated(void)
{
	return sp_set_of(disposition_str(DISPOSITION_SATISFIED_ALREADY),
			 disposition_str(DISPOSITION_CHANGE_PLANNED),
			 disposition_str(DISPOSITION_EXPLICITLY_OUT_OF_SCOPE),
			 disposition_str(DISPOSITION_UNDETERMINED), NULL);
}

/**
 * @brief Tells whether a word a coordination lists is not a technical identifier.
 *
 * @param word  Word, in lower case.
 * @return true for articles, connectives, modal verbs and generic nouns.
 */

static bool not_a_member(const char *word)
{
	static const char *const words[] = {
		"the", "a", "an", "and", "or", "of", "to", "in", "for", "with", "by",
		"is", "are", "be", "shall", "should", "may", "must", "will", "not",
		"one", "each", "any", "all", "more", "than", "when", "that", "this",
		"packet", "packets", "bit", "bits", "field", "fields", "set", "sent",
	};

	for (size_t i = 0; i < SP_ARRAY_LEN(words); i++) {
		if (sp_streq(word, words[i]))
			return true;
	}

	return false;
}

/**
 * @brief Collects the lower-cased texts a pattern finds in a text.
 *
 * @param pattern  Pattern with at most one group.
 * @param flags    Flags of the pattern.
 * @param text     Text to scan; NULL reads as empty.
 * @param into     Set the texts are added to.
 */

static void add_lowered(const char *pattern, int flags, const char *text, struct sp_set *into)
{
	struct sp_strv *found = sp_re_findall_p(pattern, flags, sp_or(text, ""));

	for (size_t i = 0; found && i < found->len; i++)
		sp_set_add(into, sp_lower(found->items[i]));
}

struct sp_set *requirement_set_citations_in(const char *text)
{
	struct sp_set *found = sp_set_new();

	add_lowered(CITED, SP_RE_I, text, found);

	return found;
}

const char *requirement_set_trigger_of(const char *text)
{
	struct sp_match *found = sp_re_search_p(TRIGGER, SP_RE_I, sp_or(text, ""));

	if (!found)
		return "";

	return sp_cpslice(sp_join(" ", sp_split(sp_match_group(found, 0), NULL)), 0, 200);
}

struct sp_strv *requirement_set_family_of(const char *text)
{
	struct sp_match *found = sp_re_search_p(FAMILY, 0, sp_or(text, ""));
	struct sp_strv *members = sp_strv_new();
	struct sp_strv *tokens;

	if (!found)
		return members;

	tokens = sp_re_findall_p("\\b[A-Za-z][\\w\\-]{1,31}\\b", 0, sp_match_group(found, 0));

	for (size_t i = 0; tokens && i < tokens->len; i++) {
		const char *token = tokens->items[i];

		if (not_a_member(sp_lower(token)) || sp_strv_contains(members, token))
			continue;

		sp_strv_push(members, token);
	}

	return members->len > 1 ? members : sp_strv_new();
}

struct requirement *requirement_new(const char *key)
{
	struct requirement *self = SP_NEW(struct requirement);

	self->key = sp_or(key, "");
	self->section = "";
	self->source_id = "";
	self->force = "requirement";
	self->statement = "";
	self->members = sp_strv_new();
	self->trigger = "";
	self->origin = "cited";
	self->disposition = disposition_str(DISPOSITION_UNDETERMINED);
	self->note = "";
	self->stated = false;
	self->history = spv_list();

	return self;
}

bool requirement_required(const struct requirement *self)
{
	return !sp_startswith(self->origin, REQUIREMENT_NOT_REQUIRED);
}

bool requirement_open(const struct requirement *self)
{
	return requirement_required(self) &&
	       sp_set_has(requirement_set_unfinished(), self->disposition);
}

sp_val *requirement_to_val(const struct requirement *self)
{
	sp_val *history = spv_list();
	sp_val *entry;

	SPV_LIST_FOREACH(self->history, entry)
		spv_append(history, spv_copy(entry));

	return spv_dict_of("key", spv_str(self->key), "section", spv_str(self->section),
			   "source_id", spv_str(self->source_id), "force", spv_str(self->force),
			   "statement", spv_str(self->statement),
			   "members", spv_from_strv(self->members),
			   "trigger", spv_str(self->trigger), "origin", spv_str(self->origin),
			   "disposition", spv_str(self->disposition), "note", spv_str(self->note),
			   "stated", spv_bool(self->stated), "history", history, NULL);
}

/**
 * @brief Reads a field as text, or its default when it is missing or empty.
 *
 * @param raw   Dict.
 * @param key   Field name.
 * @param dflt  Default.
 * @return The field's text form when it is truthy, else dflt.
 */

static const char *text_field(const sp_val *raw, const char *key, const char *dflt)
{
	const sp_val *value = spv_get(raw, key);

	return spv_truthy(value) ? spv_to_str(value) : dflt;
}

struct requirement *requirement_from_val(const sp_val *raw)
{
	struct requirement *self;
	const sp_val *members, *history;
	sp_val *entry;

	if (!spv_is_dict(raw))
		raw = spv_dict();

	self = requirement_new(text_field(raw, "key", ""));
	self->section = text_field(raw, "section", "");
	self->source_id = text_field(raw, "source_id", "");
	self->force = text_field(raw, "force", "requirement");
	self->statement = text_field(raw, "statement", "");
	self->trigger = text_field(raw, "trigger", "");
	self->origin = text_field(raw, "origin", "cited");
	self->disposition = text_field(raw, "disposition",
				       disposition_str(DISPOSITION_UNDETERMINED));
	self->note = text_field(raw, "note", "");
	self->stated = spv_truthy(spv_get(raw, "stated"));

	members = spv_get(raw, "members");

	if (spv_is_list(members)) {
		self->members = spv_to_strv(members);
	} else if (spv_is_dict(members)) {
		self->members = spv_keys(members);
	} else if (spv_is_str(members)) {
		const char *p = spv_as_str(members);

		while (*p) {
			const char *start = p;

			sp_utf8_next(&p);
			sp_strv_push(self->members, sp_strndup(start, (size_t)(p - start)));
		}
	}

	history = spv_get(raw, "history");

	if (spv_truthy(history) && !spv_is_list(history))
		return sp_raise(&TypeError, "history is not a list of entries");

	SPV_LIST_FOREACH(history, entry) {
		if (!spv_is_dict(entry))
			return sp_raise(&TypeError, "a history entry is not a mapping");

		spv_append(self->history, spv_copy(entry));
	}

	return self;
}

struct requirement_set *requirement_set_new(struct sp_vec *items, const char *origin)
{
	struct requirement_set *self = SP_NEW(struct requirement_set);

	self->items = items ? items : sp_vec_new();
	self->origin = sp_or(origin, "");

	return self;
}

size_t requirement_set_len(const struct requirement_set *self)
{
	return requirement_set_required(self)->len;
}

struct sp_strv *requirement_set_keys(const struct requirement_set *self)
{
	struct sp_vec *required = requirement_set_required(self);
	struct sp_strv *keys = sp_strv_new();

	for (size_t i = 0; i < required->len; i++)
		sp_strv_push(keys, SP_VEC_AT(struct requirement, required, i)->key);

	return keys;
}

struct requirement *requirement_set_get(const struct requirement_set *self, const char *key)
{
	const char *wanted = sp_lower(sp_strip(sp_or(key, "")));

	for (size_t i = 0; i < self->items->len; i++) {
		struct requirement *item = self->items->items[i];

		if (sp_streq(sp_lower(item->key), wanted))
			return item;
	}

	return NULL;
}

struct sp_vec *requirement_set_open_items(const struct requirement_set *self)
{
	struct sp_vec *found = sp_vec_new();

	for (size_t i = 0; i < self->items->len; i++) {
		if (requirement_open(self->items->items[i]))
			sp_vec_push(found, self->items->items[i]);
	}

	return found;
}

struct sp_vec *requirement_set_required(const struct requirement_set *self)
{
	struct sp_vec *found = sp_vec_new();

	for (size_t i = 0; i < self->items->len; i++) {
		if (requirement_required(self->items->items[i]))
			sp_vec_push(found, self->items->items[i]);
	}

	return found;
}

struct sp_vec *requirement_set_excluded(const struct requirement_set *self)
{
	struct sp_vec *found = sp_vec_new();

	for (size_t i = 0; i < self->items->len; i++) {
		if (!requirement_required(self->items->items[i]))
			sp_vec_push(found, self->items->items[i]);
	}

	return found;
}

struct sp_vec *requirement_set_unstated(const struct requirement_set *self)
{
	struct sp_vec *found = sp_vec_new();

	for (size_t i = 0; i < self->items->len; i++) {
		struct requirement *item = self->items->items[i];

		if (requirement_required(item) && !item->stated)
			sp_vec_push(found, item);
	}

	return found;
}

/**
 * @brief Gives the last word of a printed key, in lower case: its number.
 *
 * @param key  Printed key, e.g. "Rule 8.4.1.1-3".
 * @return "8.4.1.1-3" for the example; "" for an empty key.
 */

static const char *bare_of(const char *key)
{
	struct sp_strv *words = sp_split(sp_lower(key), NULL);

	return words->len ? words->items[words->len - 1] : "";
}

/**
 * @brief Gives the section a bare number is printed under.
 *
 * @param bare  Number as bare_of() gives it.
 * @return The part before the last "-", or the number itself without one.
 */

static const char *owning_of(const char *bare)
{
	char *head;

	if (!sp_contains(bare, "-"))
		return bare;

	sp_rpartition(bare, "-", &head, NULL);

	return head;
}

struct requirement *requirement_set_match(const struct requirement_set *self,
					  const char *citation)
{
	struct sp_set *wanted = requirement_set_citations_in(citation);
	struct sp_set *handles = sp_set_new();
	struct sp_strv *candidates;

	add_lowered(BARE, 0, citation, wanted);
	add_lowered(HANDLE, 0, citation, handles);

	/* The handle is the strongest signal there is. */

	for (size_t i = 0; i < self->items->len; i++) {
		struct requirement *item = self->items->items[i];

		if (!sp_empty(item->source_id) && sp_set_has(handles, sp_lower(item->source_id)))
			return item;
	}

	if (!sp_set_len(wanted))
		return NULL;

	for (size_t i = 0; i < self->items->len; i++) {
		struct requirement *item = self->items->items[i];

		if (sp_set_has(wanted, sp_lower(item->key)))
			return item;
	}

	for (size_t i = 0; i < self->items->len; i++) {
		struct requirement *item = self->items->items[i];
		const char *bare = bare_of(item->key);

		if (!sp_empty(bare) && sp_set_has(wanted, bare))
			return item;

		if (!sp_empty(item->section) && sp_set_has(wanted, sp_lower(item->section)))
			return item;
	}

	/*
	 * The section a provision sits in: citing the section is how a turn
	 * refers to the rule printed under it.
	 */

	for (size_t i = 0; i < self->items->len; i++) {
		struct requirement *item = self->items->items[i];
		const char *owning = owning_of(bare_of(item->key));

		if (!sp_empty(owning) && sp_set_has(wanted, owning))
			return item;

		if (!sp_empty(item->section) && sp_set_has(wanted, sp_lower(item->section)))
			return item;
	}

	/* A broader section that contains it. */

	candidates = sp_set_items(wanted);

	for (size_t i = 0; i < self->items->len; i++) {
		struct requirement *item = self->items->items[i];
		const char *under = sp_lower(item->section);

		if (sp_empty(under))
			under = owning_of(bare_of(item->key));

		for (size_t j = 0; j < candidates->len; j++) {
			if (!sp_empty(under) &&
			    sp_startswith(under, sp_cat(candidates->items[j], ".", NULL)))
				return item;
		}
	}

	return NULL;
}

struct requirement *requirement_set_dispose(struct requirement_set *self, const char *key,
					    const char *disposition, const char *note,
					    const char *by)
{
	struct requirement *found = requirement_set_get(self, key);
	struct requirement *updated;
	ssize_t index;

	if (!found)
		found = requirement_set_match(self, key);

	if (!found)
		return NULL;

	note = sp_or(note, "");
	index = sp_vec_index(self->items, found);
	updated = SP_NEW(struct requirement);
	*updated = *found;
	updated->disposition = sp_or(disposition, "");
	updated->note = sp_empty(note) ? found->note : note;
	updated->stated = true;
	updated->history = spv_copy(found->history);
	spv_append(updated->history,
		   spv_dict_of("disposition", spv_str(updated->disposition),
			       "note", spv_str(sp_cpslice(note, 0, 200)),
			       "by", spv_str(by ? by : "model"), NULL));
	self->items->items[index] = updated;

	return updated;
}

sp_val *requirement_set_to_val(const struct requirement_set *self)
{
	sp_val *items = spv_list();

	for (size_t i = 0; i < self->items->len; i++)
		spv_append(items, requirement_to_val(self->items->items[i]));

	return spv_dict_of("schema_version", spv_int(1), "origin", spv_str(self->origin),
			   "items", items, NULL);
}

struct requirement_set *requirement_set_from_val(const sp_val *raw)
{
	struct sp_vec *items = sp_vec_new();
	sp_val *item;

	if (!spv_is_dict(raw) || !spv_eq(spv_get(raw, "schema_version"), spv_int(1)))
		return requirement_set_new(NULL, "");

	SPV_LIST_FOREACH(spv_get(raw, "items"), item) {
		struct requirement *requirement = requirement_from_val(item);

		if (!requirement)
			return NULL;

		sp_vec_push(items, requirement);
	}

	return requirement_set_new(items, text_field(raw, "origin", ""));
}

/**
 * @brief Tells whether a history entry was stated by the turn itself.
 *
 * @param entry  History entry.
 * @return true when its "by" is "model" or is missing.
 */

static bool by_model(const sp_val *entry)
{
	if (!spv_has(entry, "by"))
		return true;

	return sp_streq(spv_as_str(spv_get(entry, "by")), "model");
}

sp_val *requirement_set_revisions(const struct requirement_set *self)
{
	sp_val *found = spv_dict();

	for (size_t i = 0; i < self->items->len; i++) {
		struct requirement *item = self->items->items[i];
		sp_val *said = spv_list();
		sp_val *entry;

		SPV_LIST_FOREACH(item->history, entry) {
			if (by_model(entry))
				spv_append(said, spv_get(entry, "disposition"));
		}

		if (spv_len(said) > 1)
			spv_set(found, item->key, said);
	}

	return found;
}

int64_t requirement_set_stated_revisions(const struct requirement_set *self,
					 const struct requirement *item)
{
	int64_t count = 0;
	sp_val *entry;

	SPV_LIST_FOREACH(item->history, entry) {
		if (by_model(entry))
			count++;
	}

	return count;
}

sp_val *requirement_set_matrix(const struct requirement_set *self)
{
	sp_val *rows = spv_list();

	for (size_t i = 0; i < self->items->len; i++) {
		struct requirement *item = self->items->items[i];

		spv_append(rows, spv_dict_of(
			"requirement", spv_str(item->key),
			"revisions", spv_int((int64_t)spv_len(item->history)),
			"force", spv_str(item->force),
			"evidence", spv_str(sp_empty(item->source_id) ? item->section
								       : item->source_id),
			"statement", spv_str(item->statement),
			"disposition", spv_str(item->disposition),
			"note", spv_str(item->note),
			"stated", spv_bool(item->stated), NULL));
	}

	return rows;
}

/**
 * @brief Tells whether an answer's citations name a requirement.
 *
 * @param item   Requirement.
 * @param named  Citations of the answer, as requirement_set_citations_in() gives them.
 * @return true when the printed key or its number is among them.
 */

static bool cited_in(const struct requirement *item, const struct sp_set *named)
{
	return sp_set_has(named, sp_lower(item->key)) || sp_set_has(named, bare_of(item->key));
}

struct requirement_set *requirement_set_publish(const struct standard_answer_policy *policy,
						const char *answer, const char *origin,
						int64_t limit)
{
	struct provision_ledger *ledger = NULL;
	struct sp_vec *binding = sp_vec_new();
	struct sp_vec *chosen, *rest, *items;
	struct sp_map *records;
	struct sp_set *named;
	const char *key;
	void *value;

	if (policy && policy->claim_evidence)
		ledger = policy->claim_evidence->provisions;

	if (!ledger)
		return requirement_set_new(NULL, "");

	records = provision_ledger_records(ledger);

	SP_MAP_FOREACH(records, key, value) {
		const struct provision_record *record = value;
		struct requirement *item;
		const char *text;
		int64_t force;

		force = provision_record_effective_force(record);

		if (sp_err_is(&Exception)) {
			sp_err_clear();
			continue;
		}

		if (sp_err())
			return NULL;

		if (force < NORMATIVE_FORCE_REQUIREMENT_FORCE)
			continue;

		text = sp_join(" ", sp_split(record->text, NULL));
		item = requirement_new(key);
		item->section = sp_or(record->key->section, "");
		item->source_id = sp_or(record->source_id, "");
		item->statement = sp_cpslice(text, 0, 400);
		item->trigger = requirement_set_trigger_of(text);
		item->members = requirement_set_family_of(text);
		sp_vec_push(binding, item);
	}

	if (!binding->len)
		return requirement_set_new(NULL, "");

	named = requirement_set_citations_in(answer);

	if (sp_set_len(named)) {
		chosen = sp_vec_new();
		rest = sp_vec_new();

		for (size_t i = 0; i < binding->len; i++) {
			struct requirement *item = binding->items[i];

			if (cited_in(item, named)) {
				sp_vec_push(chosen, item);
			} else {
				/*
				 * Carried as excluded rather than dropped: a
				 * decision that leaves no trace is
				 * indistinguishable from an oversight.
				 */

				struct requirement *left = SP_NEW(struct requirement);

				*left = *item;
				left->origin = "retrieved, not named in the answer";
				sp_vec_push(rest, left);
			}
		}

		if (chosen->len) {
			items = ordered(chosen);
			sp_vec_extend(items, sp_vec_slice(ordered(rest), 0, limit));

			return requirement_set_new(items, origin);
		}
	}

	return requirement_set_new(sp_vec_slice(ordered(binding), 0, limit), origin);
}

/**
 * @brief Orders two requirements by section, then by printed key.
 *
 * @param a    First requirement.
 * @param b    Second requirement.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int requirement_cmp(const void *a, const void *b, void *ctx)
{
	const struct requirement *left = a, *right = b;
	struct sp_strv *x = sp_re_findall_p("\\d+", 0, sp_or(left->section, ""));
	struct sp_strv *y = sp_re_findall_p("\\d+", 0, sp_or(right->section, ""));

	for (size_t i = 0; i < x->len && i < y->len; i++) {
		int64_t m = 0, n = 0;

		sp_parse_int(x->items[i], &m);
		sp_parse_int(y->items[i], &n);

		if (m != n)
			return m < n ? -1 : 1;
	}

	if (x->len != y->len)
		return x->len < y->len ? -1 : 1;

	return strcmp(left->key, right->key);
}

/**
 * @brief Puts requirements in a stable order two runs agree on.
 *
 * @param items  Vector of struct requirement *.
 * @return A new vector, by the numbers of the section, then by printed key.
 */

static struct sp_vec *ordered(const struct sp_vec *items)
{
	struct sp_vec *sorted = sp_vec_copy(items);

	sp_vec_sort(sorted, requirement_cmp, NULL);

	return sorted;
}

bool requirement_set_refers_back(const char *question)
{
	return sp_re_search_p(REFERS_BACK, SP_RE_I, sp_or(question, "")) != NULL;
}
