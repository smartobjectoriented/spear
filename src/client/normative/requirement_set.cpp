/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What one grounded answer established, in a form the next turn can be held
 * to: the requirements a bound turn retrieved, and what became of each.
 */

#include <client/normative/requirement_set.h>

#include <client/normative/normative_claims.h>
#include <client/normative/normative_force.h>
#include <client/normative/provision_identity.h>
#include <common/sp_re.h>
#include <client/standard/standard_answer_policy.h>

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
	"satisfied_already", /* DISPOSITION_SATISFIED_ALREADY */
	"change_planned", /* DISPOSITION_CHANGE_PLANNED */
	"code_changed_awaiting_validation", /* DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION */
	"change_implemented", /* DISPOSITION_CHANGE_IMPLEMENTED */
	"explicitly_out_of_scope", /* DISPOSITION_EXPLICITLY_OUT_OF_SCOPE */
	"undetermined", /* DISPOSITION_UNDETERMINED */
};
static_assert(DISPOSITION_SATISFIED_ALREADY == 0 && DISPOSITION_CHANGE_PLANNED == 1 &&
	      DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION == 2 &&
	      DISPOSITION_CHANGE_IMPLEMENTED == 3 && DISPOSITION_EXPLICITLY_OUT_OF_SCOPE == 4 &&
	      DISPOSITION_UNDETERMINED == 5,
	      "the table follows the order of its enum");

static Vec *ordered(const Vec *items);

/**
 * @brief Gives the stored spelling of a disposition.
 *
 * @param disposition  Disposition.
 * @return "satisfied_already", "change_planned",
 *         "code_changed_awaiting_validation", "change_implemented",
 *         "explicitly_out_of_scope" or "undetermined".
 */

const char *disposition_str(enum disposition disposition)
{
	if ((size_t)disposition >= SP_ARRAY_LEN(disposition_names))
		return "";

	return disposition_names[disposition];
}

/**
 * @brief Reads a disposition from its stored spelling.
 *
 * @param value        Spelling, as disposition_str() gives it.
 * @param disposition  Receives the disposition.
 * @return false when value is not one of the spellings.
 */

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

/**
 * @brief Gives the dispositions that leave work unfinished.
 *
 * Done is not honest while a requirement is still in one of them.
 *
 * @return The spellings of CHANGE_PLANNED, CODE_CHANGED_AWAITING_VALIDATION
 *         and UNDETERMINED.
 */

const Set *RequirementSet::unfinished()
{
	return Set::of(disposition_str(DISPOSITION_CHANGE_PLANNED),
			 disposition_str(DISPOSITION_CODE_CHANGED_AWAITING_VALIDATION),
			 disposition_str(DISPOSITION_UNDETERMINED), NULL);
}

/**
 * @brief Gives the dispositions a turn may state through the plan tool.
 *
 * CHANGE_IMPLEMENTED is absent on purpose: whether a change was made is a
 * fact about the tree, observed by the harness.
 *
 * @return The spellings of SATISFIED_ALREADY, CHANGE_PLANNED,
 *         EXPLICITLY_OUT_OF_SCOPE and UNDETERMINED.
 */

const Set *RequirementSet::stated()
{
	return Set::of(disposition_str(DISPOSITION_SATISFIED_ALREADY),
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

static void add_lowered(const char *pattern, int flags, const char *text, Set *into)
{
	Strv *found = Re::findall_p(pattern, flags, sp_or(text, ""));

	for (size_t i = 0; found && i < found->len; i++)
		Set::add(into, sp_lower(found->items[i]));
}

/**
 * @brief Lists the provisions a piece of text names, normalised for comparison.
 *
 * A citation is a number introduced by a provision word ("Rule 8.4.1.1-3",
 * "Table 8.3-1", "section 8.5") or by "§".
 *
 * @param text  Text to read; NULL reads as empty.
 * @return The cited numbers, in lower case.
 */

Set *RequirementSet::citations_in(const char *text)
{
	Set *found = Set::create();

	add_lowered(CITED, SP_RE_I, text, found);

	return found;
}

/**
 * @brief Gives the clause a provision conditions its obligation on, if any.
 *
 * The clause opened by the first ordinary connective (when, after, if,
 * unless, upon, ...), kept whole and in the provision's own words.
 *
 * @param text  Provision text; NULL reads as empty.
 * @return The clause, blanks collapsed, at most 200 code points; "" for an
 *         unconditional provision.
 */

const char *RequirementSet::trigger_of(const char *text)
{
	Match *found = Re::search_p(TRIGGER, SP_RE_I, sp_or(text, ""));

	if (!found)
		return "";

	return sp_cpslice(sp_join(" ", sp_split(Match::group(found, 0), NULL)), 0, 200);
}

/**
 * @brief Lists the members of a coordinated list a provision states, if any.
 *
 * Inferred from the provision's own words: "one for each of A, B or C" states
 * that A, B and C are three cases of one obligation.
 *
 * @param text  Provision text; NULL reads as empty.
 * @return The members of the first such list, each once, in order; empty when
 *         there is no list of at least two.
 */

Strv *RequirementSet::family_of(const char *text)
{
	Match *found = Re::search_p(FAMILY, 0, sp_or(text, ""));
	Strv *members = Strv::create();
	Strv *tokens;

	if (!found)
		return members;

	tokens = Re::findall_p("\\b[A-Za-z][\\w\\-]{1,31}\\b", 0, Match::group(found, 0));

	for (size_t i = 0; tokens && i < tokens->len; i++) {
		const char *token = tokens->items[i];

		if (not_a_member(sp_lower(token)) || members->contains(token))
			continue;

		members->push(token);
	}

	return members->len > 1 ? members : Strv::create();
}

/**
 * @brief Creates a requirement with only its key set.
 *
 * @param key  Printed key.
 * @return A requirement with force "requirement", origin "cited", disposition
 *         undetermined, not stated, no members and an empty history.
 */

Requirement *Requirement::create(const char *key)
{
	Requirement *self = SP_NEW(Requirement);

	self->key = sp_or(key, "");
	self->section = "";
	self->source_id = "";
	self->force = "requirement";
	self->statement = "";
	self->members = Strv::create();
	self->trigger = "";
	self->origin = "cited";
	self->disposition = disposition_str(DISPOSITION_UNDETERMINED);
	self->note = "";
	self->stated = false;
	self->history = spv_list();

	return self;
}

/**
 * @brief Tells whether this requirement is part of what the turn must close.
 *
 * @return false when its origin marks it as carried for the record only.
 */

bool Requirement::required() const
{
	return !sp_startswith(this->origin, REQUIREMENT_NOT_REQUIRED);
}

/**
 * @brief Tells whether a requirement in scope is still unfinished.
 *
 * @return true when it is required and its disposition is an unfinished one.
 */

bool Requirement::open() const
{
	return this->required() &&
	       Set::has(RequirementSet::unfinished(), this->disposition);
}

/**
 * @brief Gives a requirement as a dict.
 *
 * @return {"key", "section", "source_id", "force", "statement", "members",
 *         "trigger", "origin", "disposition", "note", "stated", "history"}.
 */

sp_val *Requirement::to_val() const
{
	sp_val *history = spv_list();
	sp_val *entry;

	SPV_LIST_FOREACH(this->history, entry)
		spv_append(history, spv_copy(entry));

	return spv_dict_of("key", spv_str(this->key), "section", spv_str(this->section),
			   "source_id", spv_str(this->source_id), "force", spv_str(this->force),
			   "statement", spv_str(this->statement),
			   "members", spv_from_strv(this->members),
			   "trigger", spv_str(this->trigger), "origin", spv_str(this->origin),
			   "disposition", spv_str(this->disposition), "note", spv_str(this->note),
			   "stated", spv_bool(this->stated), "history", history, NULL);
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

/**
 * @brief Reads a requirement back from its dict.
 *
 * @param raw  Dict as Requirement::to_val() gives it; anything else reads as an
 *             empty dict, and a missing or empty field takes its default.
 * @return The requirement.
 */

Requirement *Requirement::from_val(const sp_val *raw)
{
	Requirement *self;
	const sp_val *members, *history;
	sp_val *entry;

	if (!spv_is_dict(raw))
		raw = spv_dict();

	self = Requirement::create(text_field(raw, "key", ""));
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
			self->members->push(sp_strndup(start, (size_t)(p - start)));
		}
	}

	history = spv_get(raw, "history");

	if (spv_truthy(history) && !spv_is_list(history))
		return static_cast<Requirement*>(sp_raise(&TypeError, "history is not a list of entries"));

	SPV_LIST_FOREACH(history, entry) {
		if (!spv_is_dict(entry))
			return static_cast<Requirement*>(sp_raise(&TypeError, "a history entry is not a mapping"));

		spv_append(self->history, spv_copy(entry));
	}

	return self;
}

/**
 * @brief Creates a requirement set.
 *
 * @param items   Vector of Requirement *; NULL gives an empty set.
 * @param origin  Turn that published it; NULL reads as "".
 * @return The set.
 */

RequirementSet *RequirementSet::create(Vec *items, const char *origin)
{
	RequirementSet *self = SP_NEW(RequirementSet);

	self->items = items ? items : Vec::create();
	self->origin = sp_or(origin, "");

	return self;
}

/**
 * @brief Counts the requirements in scope.
 *
 * The excluded ones are carried for the record and are not counted.
 *
 * @return How many items are required.
 */

size_t RequirementSet::len() const
{
	return this->required()->len;
}

/**
 * @brief Lists the requirements in scope, by printed key.
 *
 * @return The keys, in item order.
 */

Strv *RequirementSet::keys() const
{
	Vec *required = this->required();
	Strv *keys = Strv::create();

	for (size_t i = 0; i < required->len; i++)
		keys->push(SP_VEC_AT(Requirement, required, i)->key);

	return keys;
}

/**
 * @brief Finds a requirement by its printed key.
 *
 * @param key   Printed key; blanks around it and case are ignored.
 * @return The first item with that key, or NULL.
 */

Requirement *RequirementSet::get(const char *key) const
{
	const char *wanted = sp_lower(sp_strip(sp_or(key, "")));

	for (size_t i = 0; i < this->items->len; i++) {
		Requirement *item = static_cast<Requirement*>(this->items->items[i]);

		if (sp_streq(sp_lower(item->key), wanted))
			return item;
	}

	return NULL;
}

/**
 * @brief Lists the requirements that are in scope and unfinished.
 *
 * @return Vector of Requirement *.
 */

Vec *RequirementSet::open_items() const
{
	Vec *found = Vec::create();

	for (size_t i = 0; i < this->items->len; i++) {
		if ((static_cast<const Requirement*>(this->items->items[i]))->open())
			found->push(this->items->items[i]);
	}

	return found;
}

/**
 * @brief Lists the requirements in scope for closure.
 *
 * @return Vector of Requirement *.
 */

Vec *RequirementSet::required() const
{
	Vec *found = Vec::create();

	for (size_t i = 0; i < this->items->len; i++) {
		if ((static_cast<const Requirement*>(this->items->items[i]))->required())
			found->push(this->items->items[i]);
	}

	return found;
}

/**
 * @brief Lists the requirements carried for the record, with why.
 *
 * @return Vector of Requirement *.
 */

Vec *RequirementSet::excluded() const
{
	Vec *found = Vec::create();

	for (size_t i = 0; i < this->items->len; i++) {
		if (!(static_cast<const Requirement*>(this->items->items[i]))->required())
			found->push(this->items->items[i]);
	}

	return found;
}

/**
 * @brief Lists the in-scope requirements this turn has said nothing at all about.
 *
 * @return Vector of Requirement *.
 */

Vec *RequirementSet::unstated() const
{
	Vec *found = Vec::create();

	for (size_t i = 0; i < this->items->len; i++) {
		Requirement *item = static_cast<Requirement*>(this->items->items[i]);

		if (item->required() && !item->stated)
			found->push(item);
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
	Strv *words = sp_split(sp_lower(key), NULL);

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

/**
 * @brief Finds the carried requirement a plan item's citation refers to.
 *
 * Written against what a model actually writes in that field, which is rarely
 * the bare printed key: "<document> <revision> §<section>, p.<page>, source
 * <handle>". Tried in turn: the retrieval handle, the printed key, the
 * ordinal or the recorded section, the section the provision is printed
 * under, and a broader section that contains it.
 *
 * @param citation  The citation as written; NULL reads as empty.
 * @return The first item it refers to, or NULL.
 */

Requirement *RequirementSet::match(const char *citation) const
{
	Set *wanted = RequirementSet::citations_in(citation);
	Set *handles = Set::create();
	Strv *candidates;

	add_lowered(BARE, 0, citation, wanted);
	add_lowered(HANDLE, 0, citation, handles);

	/* The handle is the strongest signal there is. */

	for (size_t i = 0; i < this->items->len; i++) {
		Requirement *item = static_cast<Requirement*>(this->items->items[i]);

		if (!sp_empty(item->source_id) && Set::has(handles, sp_lower(item->source_id)))
			return item;
	}

	if (!Set::len(wanted))
		return NULL;

	for (size_t i = 0; i < this->items->len; i++) {
		Requirement *item = static_cast<Requirement*>(this->items->items[i]);

		if (Set::has(wanted, sp_lower(item->key)))
			return item;
	}

	for (size_t i = 0; i < this->items->len; i++) {
		Requirement *item = static_cast<Requirement*>(this->items->items[i]);
		const char *bare = bare_of(item->key);

		if (!sp_empty(bare) && Set::has(wanted, bare))
			return item;

		if (!sp_empty(item->section) && Set::has(wanted, sp_lower(item->section)))
			return item;
	}

	/*
	 * The section a provision sits in: citing the section is how a turn
	 * refers to the rule printed under it.
	 */

	for (size_t i = 0; i < this->items->len; i++) {
		Requirement *item = static_cast<Requirement*>(this->items->items[i]);
		const char *owning = owning_of(bare_of(item->key));

		if (!sp_empty(owning) && Set::has(wanted, owning))
			return item;

		if (!sp_empty(item->section) && Set::has(wanted, sp_lower(item->section)))
			return item;
	}

	/* A broader section that contains it. */

	candidates = Set::items(wanted);

	for (size_t i = 0; i < this->items->len; i++) {
		Requirement *item = static_cast<Requirement*>(this->items->items[i]);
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

/**
 * @brief Records what became of one requirement.
 *
 * The item, found by key or else by citation, is replaced in the set by a
 * copy with the new disposition, marked as stated, its history extended.
 *
 * @param key          Printed key or citation of the requirement.
 * @param disposition  New disposition, as disposition_str() spells it.
 * @param note         Why; NULL or "" keeps the item's note. The history entry
 *                     keeps its first 200 code points.
 * @param by           Who says so: "model" for what the turn stated (NULL reads
 *                     as that), "harness" for what was observed.
 * @return The replacing item, or NULL when nothing matches.
 */

Requirement *RequirementSet::dispose(const char *key, const char *disposition,
					    const char *note, const char *by)
{
	Requirement *found = this->get(key);
	Requirement *updated;
	ssize_t index;

	if (!found)
		found = this->match(key);

	if (!found)
		return NULL;

	note = sp_or(note, "");
	index = Vec::index(this->items, found);
	updated = SP_NEW(Requirement);
	*updated = *found;
	updated->disposition = sp_or(disposition, "");
	updated->note = sp_empty(note) ? found->note : note;
	updated->stated = true;
	updated->history = spv_copy(found->history);
	spv_append(updated->history,
		   spv_dict_of("disposition", spv_str(updated->disposition),
			       "note", spv_str(sp_cpslice(note, 0, 200)),
			       "by", spv_str(by ? by : "model"), NULL));
	this->items->items[index] = updated;

	return updated;
}

/**
 * @brief Gives the set as a dict.
 *
 * @return {"schema_version": 1, "origin", "items": list of requirement dicts}.
 */

sp_val *RequirementSet::to_val() const
{
	sp_val *items = spv_list();

	for (size_t i = 0; i < this->items->len; i++)
		spv_append(items, (static_cast<const Requirement*>(this->items->items[i]))->to_val());

	return spv_dict_of("schema_version", spv_int(1), "origin", spv_str(this->origin),
			   "items", items, NULL);
}

/**
 * @brief Reads a set back from its dict.
 *
 * @param raw  Dict as RequirementSet::to_val() gives it.
 * @return The set; an empty one when raw is not a dict of schema version 1.
 */

RequirementSet *RequirementSet::from_val(const sp_val *raw)
{
	Vec *items = Vec::create();
	sp_val *item;

	if (!spv_is_dict(raw) || !spv_eq(spv_get(raw, "schema_version"), spv_int(1)))
		return RequirementSet::create(NULL, "");

	SPV_LIST_FOREACH(spv_get(raw, "items"), item) {
		Requirement *requirement = Requirement::from_val(item);

		if (!requirement)
			return NULL;

		items->push(requirement);
	}

	return RequirementSet::create(items, text_field(raw, "origin", ""));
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

/**
 * @brief Lists the requirements the turn changed its mind about, and how often.
 *
 * Only what the turn itself stated counts, not what the harness observed.
 *
 * @return Dict from a printed key to the list of dispositions the turn gave it,
 *         for the items it dispositioned more than once.
 */

sp_val *RequirementSet::revisions() const
{
	sp_val *found = spv_dict();

	for (size_t i = 0; i < this->items->len; i++) {
		Requirement *item = static_cast<Requirement*>(this->items->items[i]);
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

/**
 * @brief Counts how many times the turn stated a disposition for an item.
 *
 * @param item  Requirement.
 * @return The number of history entries made by the model.
 */

int64_t RequirementSet::stated_revisions(const Requirement *item) const
{
	int64_t count = 0;
	sp_val *entry;

	SPV_LIST_FOREACH(item->history, entry) {
		if (by_model(entry))
			count++;
	}

	return count;
}

/**
 * @brief Gives the requirement table a review owes its reader.
 *
 * @return List of dicts {"requirement", "revisions", "force", "evidence",
 *         "statement", "disposition", "note", "stated"}, one per item.
 */

sp_val *RequirementSet::matrix() const
{
	sp_val *rows = spv_list();

	for (size_t i = 0; i < this->items->len; i++) {
		Requirement *item = static_cast<Requirement*>(this->items->items[i]);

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
 * @param named  Citations of the answer, as RequirementSet::citations_in() gives them.
 * @return true when the printed key or its number is among them.
 */

static bool cited_in(const Requirement *item, const Set *named)
{
	return Set::has(named, sp_lower(item->key)) || Set::has(named, bare_of(item->key));
}

/**
 * @brief Builds the requirement set a bound turn established, from its own evidence.
 *
 * Built from the provision ledger of the policy's claim evidence rather than
 * from the reply, so a turn whose answer was withheld still hands its
 * successor a contract. When the answer survived and named provisions, those
 * are the set, and the other requirement-force provisions retrieved are
 * carried as excluded, capped. When it named none, the requirement-force
 * provisions the turn retrieved are the set, capped. Items are ordered by
 * section, then by printed key.
 *
 * @param policy  Answer policy of the turn; NULL gives an empty set.
 * @param answer  The turn's final answer; NULL reads as empty.
 * @param origin  What to record as the publishing turn; NULL reads as "".
 * @param limit   Cap on carried provisions: REQUIREMENT_SET_CARRY_LIMIT unless
 *                the caller has a reason.
 * @return The set, empty when the turn retrieved no requirement.
 */

RequirementSet *RequirementSet::publish(const StandardAnswerPolicy *policy,
						const char *answer, const char *origin,
						int64_t limit)
{
	ProvisionLedger *ledger = NULL;
	Vec *binding = Vec::create();
	Vec *chosen, *rest, *items;
	Map *records;
	Set *named;
	const char *key;
	void *value;

	if (policy && policy->claim_evidence)
		ledger = policy->claim_evidence->provisions;

	if (!ledger)
		return RequirementSet::create(NULL, "");

	records = ledger->records();

	SP_MAP_FOREACH(records, key, value) {
		const ProvisionRecord *record = static_cast<const ProvisionRecord*>(value);
		Requirement *item;
		const char *text;
		int64_t force;

		force = record->effective_force();

		if (sp_err_is(&Exception)) {
			sp_err_clear();
			continue;
		}

		if (sp_err())
			return NULL;

		if (force < NORMATIVE_FORCE_REQUIREMENT_FORCE)
			continue;

		text = sp_join(" ", sp_split(record->text, NULL));
		item = Requirement::create(key);
		item->section = sp_or(record->key->section, "");
		item->source_id = sp_or(record->source_id, "");
		item->statement = sp_cpslice(text, 0, 400);
		item->trigger = RequirementSet::trigger_of(text);
		item->members = RequirementSet::family_of(text);
		binding->push(item);
	}

	if (!binding->len)
		return RequirementSet::create(NULL, "");

	named = RequirementSet::citations_in(answer);

	if (Set::len(named)) {
		chosen = Vec::create();
		rest = Vec::create();

		for (size_t i = 0; i < binding->len; i++) {
			Requirement *item = static_cast<Requirement*>(binding->items[i]);

			if (cited_in(item, named)) {
				chosen->push(item);
			} else {
				/*
				 * Carried as excluded rather than dropped: a
				 * decision that leaves no trace is
				 * indistinguishable from an oversight.
				 */

				Requirement *left = SP_NEW(Requirement);

				*left = *item;
				left->origin = "retrieved, not named in the answer";
				rest->push(left);
			}
		}

		if (chosen->len) {
			items = ordered(chosen);
			items->extend(Vec::slice(ordered(rest), 0, limit));

			return RequirementSet::create(items, origin);
		}
	}

	return RequirementSet::create(Vec::slice(ordered(binding), 0, limit), origin);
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
	const Requirement *left = static_cast<const Requirement*>(a), *right = static_cast<const Requirement*>(b);
	Strv *x = Re::findall_p("\\d+", 0, sp_or(left->section, ""));
	Strv *y = Re::findall_p("\\d+", 0, sp_or(right->section, ""));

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
 * @param items  Vector of Requirement *.
 * @return A new vector, by the numbers of the section, then by printed key.
 */

static Vec *ordered(const Vec *items)
{
	Vec *sorted = items->copy();

	sorted->sort(requirement_cmp, NULL);

	return sorted;
}

/**
 * @brief Tells whether a turn points at what the previous one established.
 *
 * Deliberately narrow: a demonstrative with nothing of its own to name, or an
 * explicit word for the thing that was just established. A new,
 * self-contained task names its own subject and inherits nothing.
 *
 * @param question  The turn's request; NULL reads as empty.
 * @return true when it refers back.
 */

bool RequirementSet::refers_back(const char *question)
{
	return Re::search_p(REFERS_BACK, SP_RE_I, sp_or(question, "")) != NULL;
}
