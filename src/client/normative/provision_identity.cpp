/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A provision, not a section and not a source unit: the keys that identify
 * provisions and the structural evidence around them, the records derived
 * from returned units, and the ledger of what one turn retrieved.
 */

#include <client/normative/provision_identity.h>

#include <client/evidence/evidence_graph.h>
#include <client/normative/normative_force.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>

SP_EXC_DEFINE(AmbiguousReference, Exception);

#define KINDS_ALTERNATION "Rule|Recommendation|Permission|Observation|Definition"
#define SECTION "\\d+(?:\\.\\d+)*"

/*
 * A section's lead-in, recognised by what it says: the block that says what
 * the regulations below are about is scope-bearing whether or not the
 * extractor had a name for it.
 */

#define SCOPE_LEAD                                                  \
	"^\\s*(?:the following|this (?:section|subsection|clause)|"  \
	"the regulations|regulations (?:below|in this))\\b"

/*
 * Generic citation language: the words any technical document uses to point
 * at a provision rather than to state one.
 */

#define REFERRING                                                                 \
	"(?:\\b(?:see|per|pursuant to|according to|described in|given in|"        \
	"expressed in|governed by|specified in|defined in|refer to|as in|"        \
	"violat\\w*|follow\\w*|apply\\w*|abide by|coupled with|together with|"    \
	"in|of|by|with|from|to|and|than)\\s*$)"

/* The end of the previous sentence, a bullet, or the start of the unit. */

#define SENTENCE_END "(?:^|[.!?:\\u2022]\\s*|\\u2022\\s*)$"

/*
 * A label followed by a reporting verb points at the provision: these verbs
 * report what some other text does, and a provision never opens by reporting
 * itself.
 */

#define REPORTING                                                                    \
	"^\\s+(?:says?|state[sd]?|implies|implied|requires?|required|establishes?|"   \
	"permits?|permitted|allows?|allowed|prevents?|limits?|restricts?|"            \
	"indicates?|specifies|specified|differs?|considers?|applies|apply|"           \
	"holds?|creates?|makes?|saves?|has|have|had|and|or|is|are|was|were|"          \
	"shall|must|may)\\b"

/* A label a sentence runs through: a comma after it, or a word closing up on it. */

#define RUNS_ON "^(?:\\s*,|[a-z])"

/* A letter suffix on the ordinal, then the declaring colon: "Rule 5.2-1a:". */

#define SUFFIXED "^[a-z]{1,2}\\s*:"

/* Body text after a label starts with a word, not with a connective. */

#define BODY_START "^\\s+[\"\\u201c(]?[A-Z]"

/* What a document numbers like a provision without it being one. */

#define NOT_A_PROVISION \
	"\\b(?:table|figure|section|clause|annex|appendix|chapter|equation)\\s*$"

#define REFERENCE                                                       \
	"\\b(?:(?P<kind>" KINDS_ALTERNATION ")\\s+)?"                   \
	"(?P<section>" SECTION ")(?:-(?P<ordinal>\\d+))?\\b"

/* A caption's own label, "Table 8.3.1-1: ...", stable across re-extraction. */

#define TABLE_LABEL "^\\s*table\\s+(?P<label>[0-9]+(?:[.\\-][0-9]+)*)"

/* A fragment that stops mid-clause: the declaration continues elsewhere. */

#define INCOMPLETE "[a-z0-9,;(\\-]\\s*$"

/* The extractor's content type, and the kind an unlabelled unit contributes. */

static const char *const from_content_type[][2] = {
	{ "REQUIREMENT", PROVISION_IDENTITY_REQUIREMENT },
	{ "RECOMMENDATION", PROVISION_IDENTITY_RECOMMENDATION },
	{ "INFORMATIVE", PROVISION_IDENTITY_INFORMATIVE },
	{ "DEFINITION", PROVISION_IDENTITY_DEFINITION },
	{ "SCOPE_PREAMBLE", PROVISION_IDENTITY_SCOPE_PREAMBLE },
};

/* The tags a key carries when wrapped as a value, by class. */

static const char *const key_tags[] = {
	"provision_key", /* PROVISION_IDENTITY_KEY_PROVISION */
	"table_row_key", /* PROVISION_IDENTITY_KEY_TABLE_ROW */
	"unlabelled_body_key", /* PROVISION_IDENTITY_KEY_UNLABELLED_BODY */
	"table_cell_key", /* PROVISION_IDENTITY_KEY_TABLE_CELL */
	"scope_preamble_key", /* PROVISION_IDENTITY_KEY_SCOPE_PREAMBLE */
};
static_assert(PROVISION_IDENTITY_KEY_PROVISION == 0 &&
	      PROVISION_IDENTITY_KEY_TABLE_ROW == 1 &&
	      PROVISION_IDENTITY_KEY_UNLABELLED_BODY == 2 &&
	      PROVISION_IDENTITY_KEY_TABLE_CELL == 3 && PROVISION_IDENTITY_KEY_SCOPE_PREAMBLE == 4,
	      "the table follows the order of its enum");

/**
 * @brief Gives the kinds a label can print.
 *
 * @return Rule, Recommendation, Permission, Observation, Definition, in this order.
 */

const Strv *provision_identity_labelled_kinds(void)
{
	return Strv::of(PROVISION_IDENTITY_RULE, PROVISION_IDENTITY_RECOMMENDATION,
			  PROVISION_IDENTITY_PERMISSION, PROVISION_IDENTITY_OBSERVATION,
			  PROVISION_IDENTITY_DEFINITION, NULL);
}

/**
 * @brief Gives every kind of evidence the store contains.
 *
 * @return The labelled kinds, then Requirement, Informative, ScopePreamble and
 *         TableRow.
 */

const Strv *provision_identity_kinds(void)
{
	Strv *kinds = provision_identity_labelled_kinds()->copy();

	kinds->push(PROVISION_IDENTITY_REQUIREMENT);
	kinds->push(PROVISION_IDENTITY_INFORMATIVE);
	kinds->push(PROVISION_IDENTITY_SCOPE_PREAMBLE);
	kinds->push(PROVISION_IDENTITY_TABLE_ROW);

	return kinds;
}

/**
 * @brief Finds every printed label of a text, declarations and references alike.
 *
 * @param text  Text to scan; NULL reads as empty.
 * @return Vector of struct provision_identity_label *, in text order.
 */

Vec *provision_identity_labels_in(const char *text)
{
	Vec *matches = Re::finditer_p(PROVISION_IDENTITY_LABEL_PATTERN, 0, text);
	Vec *labels = Vec::create();

	for (size_t i = 0; matches && i < matches->len; i++) {
		const Match *m = static_cast<const Match*>(matches->items[i]);
		struct provision_identity_label *label = SP_NEW(struct provision_identity_label);

		label->kind = Match::named(m, "kind");
		label->section = Match::named(m, "section");
		label->ordinal = sp_to_int(Match::named(m, "ordinal"));
		label->start = (size_t)Match::start(m, 0);
		label->end = (size_t)Match::end(m, 0);
		labels->push(label);
	}

	return labels;
}

/**
 * @brief Reads the key and the name a table row opens with.
 *
 * @param text  Row text, whitespace runs already collapsed; NULL reads as empty.
 * @param key   Receives the row's leading number; may be NULL.
 * @param name  Receives the short name that follows it; may be NULL.
 * @return true when the text has the shape of a row.
 */

bool provision_identity_table_row_match(const char *text, int64_t *key, const char **name)
{
	Match *m = Re::match_p(PROVISION_IDENTITY_TABLE_ROW_PATTERN, 0, text);

	if (!m)
		return false;

	if (key)
		*key = sp_to_int(Match::named(m, "key"));

	if (name)
		*name = Match::named(m, "name");

	return true;
}

/**
 * @brief Tells whether one label occurrence declares a provision or mentions one.
 *
 * Several signals, because no single one is safe. A colon after the label
 * (possibly after a letter suffix of the ordinal) is decisive. Otherwise
 * position decides: a label that follows citation language mid-sentence, that
 * is followed by a reporting verb, or that a sentence runs through, is a
 * reference; a label opening a sentence is a declaration whose colon was
 * lost, kept as a candidate because that cannot be proven.
 *
 * @param text   Text the label occurs in.
 * @param match  The occurrence, as provision_identity_labels_in() gives it.
 * @return PROVISION_IDENTITY_DECLARATION, _CANDIDATE or _REFERENCE.
 */

const char *provision_identity_classify_label(const char *text,
					      const struct provision_identity_label *match)
{
	const char *right = sp_or(text, "") + match->end;
	const char *left = sp_strndup(sp_or(text, ""), match->start);
	bool sentence_initial, referring, body_like;

	if (right[0] == ':')
		return PROVISION_IDENTITY_DECLARATION;

	/*
	 * A sub-lettered ordinal leaves "a:" behind the digits the label
	 * matched; the colon is still the decisive signal.
	 */

	if (Re::match_p(SUFFIXED, 0, right))
		return PROVISION_IDENTITY_DECLARATION;

	sentence_initial = Re::search_p(SENTENCE_END, 0, left) != NULL;
	referring = Re::search_p(REFERRING, SP_RE_I, left) != NULL;
	body_like = Re::match_p(BODY_START, 0, right) != NULL;

	if (referring && !sentence_initial)
		return PROVISION_IDENTITY_REFERENCE;

	if (Re::match_p(REPORTING, SP_RE_I, right) || Re::match_p(RUNS_ON, 0, right))
		return PROVISION_IDENTITY_REFERENCE;

	if (sentence_initial && body_like)
		return PROVISION_IDENTITY_CANDIDATE;

	if (!sentence_initial)
		return PROVISION_IDENTITY_REFERENCE;

	return PROVISION_IDENTITY_CANDIDATE;
}

/**
 * @brief Writes an ordinal as text.
 *
 * @param ordinal  Ordinal, or NULL.
 * @return Its decimal form, "None" without one.
 */

static char *ordinal_str(const sp_val *ordinal)
{
	return spv_to_str(ordinal);
}

/**
 * @brief Tells whether two ordinals are equal, a missing one equalling only another.
 *
 * @param a  Ordinal, or NULL.
 * @param b  Ordinal, or NULL.
 * @return true when they are equal.
 */

static bool ordinal_eq(const sp_val *a, const sp_val *b)
{
	if (spv_is_none(a) || spv_is_none(b))
		return spv_is_none(a) && spv_is_none(b);

	return spv_eq(a, b);
}

/**
 * @brief Writes a key as its class prints it.
 *
 * "Rule 8.3.1.5-1" or "Rule §8.3" for a provision key without ordinal,
 * "TableRow <table>:<row>", "TableCell <table>:<row>[<column>]",
 * "ScopePreamble §<section>@<discriminator>" and
 * "<body kind> §<section>@<discriminator>", the discriminator cut to 12 code
 * points. The structural forms are for a reader and are not unique.
 *
 * @param key  Key of any class.
 * @return The text; "" when key is NULL.
 */

char *ProvisionIdentityKey::str(const ProvisionIdentityKey *key)
{
	const ProvisionKey *provision;
	const TableRowKey *row;
	const UnlabelledBodyKey *body;
	const TableCellKey *cell;
	const ScopePreambleKey *scope;

	if (!key)
		return (char*)"";

	switch (key->type) {
	case PROVISION_IDENTITY_KEY_PROVISION:
		provision = ProvisionKey::of(key);

		if (spv_is_none(provision->ordinal))
			return sp_fmt("%s §%s", key->kind, key->section);

		return sp_fmt("%s %s-%s", key->kind, key->section, ordinal_str(provision->ordinal));
	case PROVISION_IDENTITY_KEY_TABLE_ROW:
		row = TableRowKey::of(key);

		return sp_fmt("TableRow %s:%lld", row->table, (long long)row->row);
	case PROVISION_IDENTITY_KEY_UNLABELLED_BODY:
		body = UnlabelledBodyKey::of(key);

		return sp_fmt("%s §%s@%s", body->body_kind, key->section,
			      sp_cpslice(body->discriminator, 0, 12));
	case PROVISION_IDENTITY_KEY_TABLE_CELL:
		cell = TableCellKey::of(key);

		return sp_fmt("TableCell %s:%lld[%s]", cell->table, (long long)cell->row,
			      cell->column);
	case PROVISION_IDENTITY_KEY_SCOPE_PREAMBLE:
		scope = ScopePreambleKey::of(key);

		return sp_fmt("ScopePreamble §%s@%s", key->section,
			      sp_cpslice(scope->discriminator, 0, 12));
	}

	return (char*)"";
}

/**
 * @brief Gives a string that is equal for two keys exactly when the keys are equal.
 *
 * This is what the maps and sets of the ledger are keyed by, since the printed
 * form of a structural key leaves fields out.
 *
 * @param key  Key of any class.
 * @return The identity string: the class and every field.
 */

char *ProvisionIdentityKey::id(const ProvisionIdentityKey *key)
{
	sp_val *fields = spv_list();
	const ProvisionKey *provision;
	const TableRowKey *row;
	const UnlabelledBodyKey *body;
	const TableCellKey *cell;
	const ScopePreambleKey *scope;

	if (!key)
		return (char*)"";

	spv_append(fields, spv_str(key_tags[key->type]));
	spv_append(fields, spv_str(key->section));
	spv_append(fields, spv_str(key->kind));

	switch (key->type) {
	case PROVISION_IDENTITY_KEY_PROVISION:
		provision = ProvisionKey::of(key);
		spv_append(fields, provision->ordinal);
		break;
	case PROVISION_IDENTITY_KEY_TABLE_ROW:
		row = TableRowKey::of(key);
		spv_append(fields, spv_str(row->table));
		spv_append(fields, spv_int(row->row));
		break;
	case PROVISION_IDENTITY_KEY_UNLABELLED_BODY:
		body = UnlabelledBodyKey::of(key);
		spv_append(fields, spv_str(body->body_kind));
		spv_append(fields, spv_str(body->discriminator));
		break;
	case PROVISION_IDENTITY_KEY_TABLE_CELL:
		cell = TableCellKey::of(key);
		spv_append(fields, spv_str(cell->table));
		spv_append(fields, spv_int(cell->row));
		spv_append(fields, spv_str(cell->column));
		break;
	case PROVISION_IDENTITY_KEY_SCOPE_PREAMBLE:
		scope = ScopePreambleKey::of(key);
		spv_append(fields, spv_str(scope->discriminator));
		break;
	}

	return sp_json_dumps_ex(fields, SP_JSON_UNICODE | SP_JSON_COMPACT, -1);
}

/**
 * @brief Tells whether two keys are the same class with the same fields.
 *
 * @param a  Key, or NULL.
 * @param b  Key, or NULL.
 * @return true when they are equal; NULL equals only NULL.
 */

bool ProvisionIdentityKey::eq(const ProvisionIdentityKey *a,
			      const ProvisionIdentityKey *b)
{
	if (!a || !b)
		return a == b;

	return sp_streq(ProvisionIdentityKey::id(a), ProvisionIdentityKey::id(b));
}

/**
 * @brief Orders two strings by code point.
 *
 * @param a  String; NULL reads as "".
 * @param b  String; NULL reads as "".
 * @return Negative, zero or positive.
 */

static int str_cmp(const char *a, const char *b)
{
	int order = strcmp(sp_or(a, ""), sp_or(b, ""));

	return (order > 0) - (order < 0);
}

/**
 * @brief Orders two integers.
 *
 * @param a  First.
 * @param b  Second.
 * @return -1, 0 or 1.
 */

static int int_cmp(int64_t a, int64_t b)
{
	return (a > b) - (a < b);
}

/**
 * @brief Orders two keys.
 *
 * Keys of one class compare field by field in declaration order, the fixed
 * kind of a structural key last; a missing ordinal sorts before any ordinal.
 * Keys of different classes are ordered by class.
 *
 * @param b  Key.
 * @return Negative, zero or positive.
 */

int ProvisionIdentityKey::cmp(const ProvisionIdentityKey *b) const
{
	int order;

	if (this->type != b->type)
		return int_cmp(this->type, b->type);

	order = str_cmp(this->section, b->section);

	if (order)
		return order;

	switch (this->type) {
	case PROVISION_IDENTITY_KEY_PROVISION: {
		const sp_val *x = ProvisionKey::of(this)->ordinal;
		const sp_val *y = ProvisionKey::of(b)->ordinal;

		order = str_cmp(this->kind, b->kind);

		if (order)
			return order;

		if (spv_is_none(x) || spv_is_none(y))
			return int_cmp(!spv_is_none(x), !spv_is_none(y));

		return spv_cmp(x, y);
	}
	case PROVISION_IDENTITY_KEY_TABLE_ROW:
		order = str_cmp(TableRowKey::of(this)->table, TableRowKey::of(b)->table);

		if (!order)
			order = int_cmp(TableRowKey::of(this)->row, TableRowKey::of(b)->row);

		break;
	case PROVISION_IDENTITY_KEY_UNLABELLED_BODY:
		order = str_cmp(UnlabelledBodyKey::of(this)->body_kind,
				UnlabelledBodyKey::of(b)->body_kind);

		if (!order)
			order = str_cmp(UnlabelledBodyKey::of(this)->discriminator,
					UnlabelledBodyKey::of(b)->discriminator);

		break;
	case PROVISION_IDENTITY_KEY_TABLE_CELL:
		order = str_cmp(TableCellKey::of(this)->table, TableCellKey::of(b)->table);

		if (!order)
			order = int_cmp(TableCellKey::of(this)->row, TableCellKey::of(b)->row);

		if (!order)
			order = str_cmp(TableCellKey::of(this)->column, TableCellKey::of(b)->column);

		break;
	case PROVISION_IDENTITY_KEY_SCOPE_PREAMBLE:
		order = str_cmp(ScopePreambleKey::of(this)->discriminator,
				ScopePreambleKey::of(b)->discriminator);
		break;
	}

	return order ? order : str_cmp(this->kind, b->kind);
}

/**
 * @brief Wraps a key as a value, to carry it in a dict or a list.
 *
 * @param key  Key of any class.
 * @return A SPV_PTR to the key, tagged with the name of its struct:
 *         "provision_key", "table_row_key", "unlabelled_body_key",
 *         "table_cell_key" or "scope_preamble_key". NULL when key is NULL.
 */

sp_val *ProvisionIdentityKey::to_val(const ProvisionIdentityKey *key)
{
	if (!key)
		return NULL;

	return spv_ptr((void *)key, key_tags[key->type]);
}

/**
 * @brief Reads a key back from a value.
 *
 * @param value  Value as ProvisionIdentityKey::to_val() gives it.
 * @return The key, or NULL when value is not a pointer tagged as a key.
 */

const ProvisionIdentityKey *ProvisionIdentityKey::from_val(const sp_val *value)
{
	if (spv_kind(value) != SPV_PTR)
		return NULL;

	for (size_t i = 0; i < SP_ARRAY_LEN(key_tags); i++) {
		if (sp_streq(value->tag, key_tags[i]))
			return static_cast<const ProvisionIdentityKey*>(value->u.ptr);
	}

	return NULL;
}

/**
 * @brief Creates a table row key.
 *
 * @param section  Section the row sits in.
 * @param table    Identity of its table.
 * @param row      The row's own printed number.
 * @return The key.
 */

TableRowKey *TableRowKey::create(const char *section, const char *table, int64_t row)
{
	TableRowKey *self = SP_NEW(TableRowKey);

	self->base.type = PROVISION_IDENTITY_KEY_TABLE_ROW;
	self->base.section = sp_or(section, "");
	self->base.kind = "TableRow";
	self->table = sp_or(table, "");
	self->row = row;

	return self;
}

/**
 * @brief Narrows a key to a table row key.
 *
 * @param key  Key of any class, or NULL.
 * @return The row key, or NULL when key is of another class.
 */

const TableRowKey *TableRowKey::of(const ProvisionIdentityKey *key)
{
	if (!key || key->type != PROVISION_IDENTITY_KEY_TABLE_ROW)
		return NULL;

	return (const TableRowKey *)key;
}

/**
 * @brief Creates an unlabelled body key.
 *
 * @param section        Section the text sits in.
 * @param body_kind      Kind the extractor gave the text.
 * @param discriminator  Id of the unit that carries it.
 * @return The key.
 */

UnlabelledBodyKey *UnlabelledBodyKey::create(const char *section, const char *body_kind,
						      const char *discriminator)
{
	UnlabelledBodyKey *self = SP_NEW(UnlabelledBodyKey);

	self->base.type = PROVISION_IDENTITY_KEY_UNLABELLED_BODY;
	self->base.section = sp_or(section, "");
	self->base.kind = "UnlabelledBody";
	self->body_kind = sp_or(body_kind, "");
	self->discriminator = sp_or(discriminator, "");

	return self;
}

/**
 * @brief Narrows a key to an unlabelled body key.
 *
 * @param key  Key of any class, or NULL.
 * @return The body key, or NULL when key is of another class.
 */

const UnlabelledBodyKey *UnlabelledBodyKey::of(const ProvisionIdentityKey *key)
{
	if (!key || key->type != PROVISION_IDENTITY_KEY_UNLABELLED_BODY)
		return NULL;

	return (const UnlabelledBodyKey *)key;
}

/**
 * @brief Creates a table cell key.
 *
 * @param section  Section the table sits in.
 * @param table    Identity of the table.
 * @param row      The row's own printed number.
 * @param column   Name of the column.
 * @return The key.
 */

TableCellKey *TableCellKey::create(const char *section, const char *table, int64_t row,
					    const char *column)
{
	TableCellKey *self = SP_NEW(TableCellKey);

	self->base.type = PROVISION_IDENTITY_KEY_TABLE_CELL;
	self->base.section = sp_or(section, "");
	self->base.kind = "TableCell";
	self->table = sp_or(table, "");
	self->row = row;
	self->column = sp_or(column, "");

	return self;
}

/**
 * @brief Narrows a key to a table cell key.
 *
 * @param key  Key of any class, or NULL.
 * @return The cell key, or NULL when key is of another class.
 */

const TableCellKey *TableCellKey::of(const ProvisionIdentityKey *key)
{
	if (!key || key->type != PROVISION_IDENTITY_KEY_TABLE_CELL)
		return NULL;

	return (const TableCellKey *)key;
}

/**
 * @brief Creates a scope preamble key.
 *
 * @param section        Section the block opens.
 * @param discriminator  Id of the unit that carries it.
 * @return The key.
 */

ScopePreambleKey *ScopePreambleKey::create(const char *section, const char *discriminator)
{
	ScopePreambleKey *self = SP_NEW(ScopePreambleKey);

	self->base.type = PROVISION_IDENTITY_KEY_SCOPE_PREAMBLE;
	self->base.section = sp_or(section, "");
	self->base.kind = "ScopePreamble";
	self->discriminator = sp_or(discriminator, "");

	return self;
}

/**
 * @brief Narrows a key to a scope preamble key.
 *
 * @param key  Key of any class, or NULL.
 * @return The preamble key, or NULL when key is of another class.
 */

const ScopePreambleKey *ScopePreambleKey::of(const ProvisionIdentityKey *key)
{
	if (!key || key->type != PROVISION_IDENTITY_KEY_SCOPE_PREAMBLE)
		return NULL;

	return (const ScopePreambleKey *)key;
}

/**
 * @brief Collapses every whitespace run of a text to one space and trims it.
 *
 * @param text  Text; NULL reads as empty.
 * @return The cleaned text.
 */

static char *clean(const char *text)
{
	return sp_join(" ", sp_split(sp_or(text, ""), NULL));
}

/**
 * @brief Reads a field of a dict as text, or a default when it is missing or empty.
 *
 * @param d     Dict.
 * @param key   Field name.
 * @param dflt  Default.
 * @return The field's text form when it is truthy, else dflt.
 */

static const char *text_of(const sp_val *d, const char *key, const char *dflt)
{
	const sp_val *value = spv_get(d, key);

	return spv_truthy(value) ? spv_to_str(value) : dflt;
}

/**
 * @brief Gives a stable identity for a table, from the best evidence available.
 *
 * The caption's printed label first ("Table 8.3.1-1: ..." gives "8.3.1-1"):
 * it is what the document calls the table and it survives re-extraction.
 * Failing that, the caption unit's id with a hash of its text. Never array
 * position.
 *
 * @param caption  Caption unit, a dict with "text" and "source_id".
 * @return The identity; "" when caption is not a dict or carries neither.
 */

const char *provision_identity_table_identity(const sp_val *caption)
{
	Match *match;
	const char *text, *source;

	if (!spv_is_dict(caption))
		return "";

	text = clean(text_of(caption, "text", ""));
	match = Re::match_p(TABLE_LABEL, SP_RE_I, text);

	if (match)
		return Match::named(match, "label");

	source = text_of(caption, "source_id", "");

	if (sp_empty(source) && sp_empty(text))
		return "";

	return sp_fmt("%s:%s", source, sp_slice(sp_sha256_hex(text), 0, 12));
}

/**
 * @brief Creates a provision key.
 *
 * @param section  Dotted section number.
 * @param kind     Printed kind.
 * @param ordinal  Ordinal, or NULL.
 * @return The key.
 */

ProvisionKey *ProvisionKey::create(const char *section, const char *kind, sp_val *ordinal)
{
	ProvisionKey *self = SP_NEW(ProvisionKey);

	self->base.type = PROVISION_IDENTITY_KEY_PROVISION;
	self->base.section = sp_or(section, "");
	self->base.kind = sp_or(kind, "");
	self->ordinal = spv_is_none(ordinal) ? NULL : ordinal;

	return self;
}

/**
 * @brief Narrows a key to a provision key.
 *
 * @param key  Key of any class, or NULL.
 * @return The provision key, or NULL when key is of another class.
 */

const ProvisionKey *ProvisionKey::of(const ProvisionIdentityKey *key)
{
	if (!key || key->type != PROVISION_IDENTITY_KEY_PROVISION)
		return NULL;

	return (const ProvisionKey *)key;
}

/**
 * @brief Gives what a careless citation would write. Not an identity.
 *
 * @return "<section>-<ordinal>", or the section alone without ordinal.
 */

char *ProvisionKey::bare_label() const
{
	if (spv_is_none(this->ordinal))
		return sp_strdup(this->base.section);

	return sp_fmt("%s-%s", this->base.section, ordinal_str(this->ordinal));
}

/**
 * @brief Reads the modality a provision's own words speak.
 *
 * The parent unit's stored modality is a property of the container, and
 * inheriting it would report a permission as a requirement.
 *
 * @param text  Provision text; NULL reads as empty.
 * @return SHALL, SHOULD, MAY or NONE: the strongest modal word present.
 */

static const char *modality_of(const char *text)
{
	static const struct {
		const char *pattern;
		const char *name;
	} spoken[] = {
		{ "\\bshall\\b|\\bmust\\b", "SHALL" },
		{ "\\bshould\\b", "SHOULD" },
		{ "\\bmay\\b|\\bcan\\b", "MAY" },
	};
	const char *lowered = sp_lower(sp_or(text, ""));

	for (size_t i = 0; i < SP_ARRAY_LEN(spoken); i++) {
		if (Re::search_p(spoken[i].pattern, 0, lowered))
			return spoken[i].name;
	}

	return "NONE";
}

/**
 * @brief Creates an instance id from its fields.
 *
 * @param standard_id  Standard the declaration belongs to.
 * @param revision     Its revision.
 * @param key          Printed key.
 * @param digest       Digest of the declaring span.
 * @return The instance id.
 */

ProvisionInstanceId *ProvisionInstanceId::create(const char *standard_id,
							  const char *revision,
							  const ProvisionIdentityKey *key,
							  const char *digest)
{
	ProvisionInstanceId *self = SP_NEW(ProvisionInstanceId);

	self->standard_id = sp_or(standard_id, "");
	self->revision = sp_or(revision, "");
	self->key = key;
	self->digest = sp_or(digest, "");

	return self;
}

/**
 * @brief Writes an instance id: the printed key, "@", the digest.
 *
 * This is the identity string the ledger's instance map is keyed by.
 *
 * @return The text.
 */

char *ProvisionInstanceId::str() const
{
	return sp_fmt("%s@%s", ProvisionIdentityKey::str(this->key), this->digest);
}

/**
 * @brief Gives the human citation of an instance.
 *
 * The document's real printed label, plus only as much locator as is needed
 * to tell two of them apart.
 *
 * @param page  Page to add as " (p. N)", or NULL for the label alone.
 * @return The citation.
 */

char *ProvisionInstanceId::render(const sp_val *page) const
{
	char *printed = ProvisionIdentityKey::str(this->key);

	if (spv_is_none(page))
		return printed;

	return sp_fmt("%s (p. %s)", printed, spv_to_str(page));
}

/**
 * @brief Tells whether two instance ids name the same declaration.
 *
 * @param a  Instance id, or NULL.
 * @param b  Instance id, or NULL.
 * @return true when standard, revision, key and digest are equal.
 */

bool ProvisionInstanceId::eq(const ProvisionInstanceId *a,
			     const ProvisionInstanceId *b)
{
	if (!a || !b)
		return a == b;

	return sp_streq(a->standard_id, b->standard_id) && sp_streq(a->revision, b->revision) &&
	       ProvisionIdentityKey::eq(a->key, b->key) && sp_streq(a->digest, b->digest);
}

/**
 * @brief Orders two instance ids by standard, revision, key, then digest.
 *
 * @param b  Instance id.
 * @return Negative, zero or positive.
 */

int ProvisionInstanceId::cmp(const ProvisionInstanceId *b) const
{
	int order = str_cmp(this->standard_id, b->standard_id);

	if (!order)
		order = str_cmp(this->revision, b->revision);

	if (!order)
		order = this->key->cmp(b->key);

	if (!order)
		order = str_cmp(this->digest, b->digest);

	return order;
}

/**
 * @brief Derives the instance id of one declaration.
 *
 * The digest is the first 12 hex digits of the SHA-256 of
 * "<standard_id>|<revision>|<printed key>|<source_id>|<text>".
 *
 * @param key          Printed key of the declaration.
 * @param standard_id  Standard the declaration belongs to.
 * @param revision     Its revision.
 * @param source_id    Id of the unit that carries the declaration.
 * @param text         The declaration's own text.
 * @return The instance id.
 */

ProvisionInstanceId *provision_identity_instance_id(
	const ProvisionIdentityKey *key, const char *standard_id, const char *revision,
	const char *source_id, const char *text)
{
	char *digest = sp_sha256_hex(sp_fmt("%s|%s|%s|%s|%s", sp_or(standard_id, ""),
					    sp_or(revision, ""), ProvisionIdentityKey::str(key),
					    sp_or(source_id, ""), sp_or(text, "")));

	return ProvisionInstanceId::create(standard_id, revision, key, sp_slice(digest, 0, 12));
}

/**
 * @brief Creates a record with only its key set.
 *
 * @param key  Key of the record.
 * @return A record with empty strings, no page, modality and unit modality
 *         NONE, declaration status DECLARATION, an empty span list and an
 *         empty cell vector.
 */

ProvisionRecord *ProvisionRecord::create(const ProvisionIdentityKey *key)
{
	ProvisionRecord *self = SP_NEW(ProvisionRecord);

	self->key = key;
	self->source_id = "";
	self->page = NULL;
	self->text = "";
	self->modality = "NONE";
	self->unit_modality = "NONE";
	self->declaration_status = PROVISION_IDENTITY_DECLARATION;
	self->content_type = "";
	self->needs_review = false;
	self->unit_text = "";
	self->spans = spv_list();
	self->cells = Vec::create();
	self->structure_origin = "";
	self->provision_role = "";
	self->standard_id = "";
	self->revision = "";

	return self;
}

/**
 * @brief Gives the record's printed role.
 *
 * @return provision_role, or the role its key's kind stands for when unset.
 */

const char *ProvisionRecord::role() const
{
	if (!sp_empty(this->provision_role))
		return this->provision_role;

	return normative_force_role_of(this->key ? this->key->kind : "");
}

/**
 * @brief Assesses what this provision may be used as evidence for, and why.
 *
 * Its own words, capped by what its printed role is entitled to establish
 * under the taxonomy its standard declares.
 *
 * @return The assessment; NULL with a pending error when it fails.
 */

ForceAssessment *ProvisionRecord::force() const
{
	RoleTaxonomy *taxonomy = normative_force_taxonomy_for(this->standard_id,
								      this->revision);

	if (sp_err())
		return NULL;

	return normative_force_assess(this->text, this->role(), NULL, taxonomy);
}

/**
 * @brief Lists every modal verb in the text, whoever it belongs to.
 *
 * @return The modal words in lower case, each once, in order of first occurrence;
 *         NULL with a pending error when the assessment fails.
 */

Strv *ProvisionRecord::lexical_modalities() const
{
	ForceAssessment *force = this->force();
	Strv *words = Strv::create();

	if (!force)
		return NULL;

	for (size_t i = 0; i < force->lexical->len; i++) {
		const Modal *item = static_cast<const Modal*>(force->lexical->items[i]);
		const char *word = sp_lower(item->word);

		if (!words->contains(word))
			words->push(word);
	}

	return words;
}

/**
 * @brief Gives the ceiling: the strongest force this role could ever establish.
 *
 * @return A NORMATIVE_FORCE_*_FORCE level; test sp_err() after the call.
 */

int64_t ProvisionRecord::normative_authority() const
{
	ForceAssessment *force = this->force();

	return force ? force->authority : 0;
}

/**
 * @brief Gives the ceiling and the words together: what grounds a claim.
 *
 * @return A NORMATIVE_FORCE_*_FORCE level; test sp_err() after the call.
 */

int64_t ProvisionRecord::effective_force() const
{
	ForceAssessment *force = this->force();

	return force ? force->effective() : 0;
}

/**
 * @brief Gives what the document prints. May not be unique.
 *
 * @return The record's key.
 */

const ProvisionIdentityKey *ProvisionRecord::citation_key() const
{
	return this->key;
}

/**
 * @brief Gives what identifies this declaration.
 *
 * @return The instance id derived from the key, the standard, the revision,
 *         the source id and the text.
 */

ProvisionInstanceId *ProvisionRecord::instance_id() const
{
	return provision_identity_instance_id(this->key, this->standard_id, this->revision,
					      this->source_id, this->text);
}

/**
 * @brief Gives the printed label, with a locator only when one is needed.
 *
 * @param disambiguate  Add the page, for a label the document reuses.
 * @return The citation.
 */

char *ProvisionRecord::rendered_citation(bool disambiguate) const
{
	if (disambiguate)
		return this->instance_id()->render(this->page);

	return ProvisionIdentityKey::str(this->key);
}

/**
 * @brief Hashes the provision's own text.
 *
 * @return SHA-256 of the text, 64 hex digits.
 */

char *ProvisionRecord::text_sha256() const
{
	return sp_sha256_hex(sp_or(this->text, ""));
}

/**
 * @brief Hashes the text of the unit that carries the provision.
 *
 * @return SHA-256 of the unit text, 64 hex digits.
 */

char *ProvisionRecord::unit_text_sha256() const
{
	return sp_sha256_hex(sp_or(this->unit_text, ""));
}

/**
 * @brief Collects every unit-shaped dict of a payload, at any depth.
 *
 * The inside of a "table_structure" is shaped like units and is not: a table
 * cell walked as a unit became a record of its own.
 *
 * @param node   Payload or part of it.
 * @param found  List the units are appended to.
 */

static void collect_units(const sp_val *node, sp_val *found)
{
	const char *name;
	sp_val *value;

	if (spv_is_dict(node)) {
		if (spv_truthy(spv_get(node, "text")) || spv_truthy(spv_get(node, "snippet")))
			spv_append(found, (sp_val *)node);

		SPV_DICT_FOREACH(node, name, value) {
			if (sp_streq(name, "table_structure"))
				continue;

			if (spv_is_dict(value) || spv_is_list(value))
				collect_units(value, found);
		}
	} else if (spv_is_list(node)) {
		SPV_LIST_FOREACH(node, value)
			collect_units(value, found);
	}
}

/**
 * @brief Names a cell's column: its printed header, else its position.
 *
 * @param structure  The grid the store kept for the row.
 * @param cell       One cell of it.
 * @return The column name, "col<N>" by position, or "col?".
 */

static const char *column_name(const sp_val *structure, const sp_val *cell)
{
	const sp_val *columns = spv_get(structure, "columns");
	const sp_val *index = spv_get(cell, "column_index");

	if (spv_truthy(spv_get(cell, "column")))
		return spv_to_str(spv_get(cell, "column"));

	if (spv_is_int(index)) {
		int64_t at = spv_as_int(index, 0);

		if (spv_is_list(columns) && at < (int64_t)spv_len(columns) &&
		    spv_truthy(spv_at(columns, at)))
			return spv_to_str(spv_at(columns, at));

		return sp_fmt("col%lld", (long long)at);
	}

	return "col?";
}

/**
 * @brief Copies the span ids of a cell.
 *
 * @param cell  Cell dict.
 * @return A list of its "span_ids", empty when it has none.
 */

static sp_val *span_ids_of(const sp_val *cell)
{
	const sp_val *ids = spv_get(cell, "span_ids");

	return spv_is_list(ids) ? spv_copy(ids) : spv_list();
}

/**
 * @brief Gives the text a unit carries: its text, else its snippet.
 *
 * @param unit  Unit dict.
 * @return The text, "" when it has neither.
 */

static const char *unit_text_of(const sp_val *unit)
{
	const char *text = text_of(unit, "text", NULL);

	return text ? text : text_of(unit, "snippet", "");
}

/**
 * @brief Creates a record carrying the fields every record of one unit shares.
 *
 * @param key     Key of the record.
 * @param common  Template whose provenance fields are copied.
 * @return The record.
 */

static ProvisionRecord *record_from(const ProvisionIdentityKey *key,
					    const ProvisionRecord *common)
{
	ProvisionRecord *record = ProvisionRecord::create(key);

	record->source_id = common->source_id;
	record->page = common->page;
	record->unit_modality = common->unit_modality;
	record->content_type = common->content_type;
	record->needs_review = common->needs_review;
	record->unit_text = common->unit_text;
	record->standard_id = common->standard_id;
	record->revision = common->revision;
	record->spans = common->spans;

	return record;
}

/**
 * @brief Derives the identity of a row whose grid the store kept.
 *
 * The row's own printed key is what the document numbers it by. A table that
 * numbers nothing gives its rows no citable identity here: position in a grid
 * is not a name.
 *
 * @param unit     Unit carrying a "table_structure".
 * @param section  Section of the unit.
 * @param common   Provenance shared by the unit's records.
 * @return Vector holding the row record, or NULL when the grid gives none.
 */

static Vec *native_row(const sp_val *unit, const char *section,
				 const ProvisionRecord *common)
{
	const sp_val *structure = spv_get(unit, "table_structure");
	ProvisionRecord *record;
	Vec *found;
	const char *key, *owner, *text;
	int64_t row_number;
	sp_val *cell;

	if (!spv_is_dict(structure) || !spv_truthy(spv_get(structure, "table_id")))
		return NULL;

	key = sp_strip(text_of(structure, "row_key", ""));

	if (sp_empty(section) || !sp_isdigit(key))
		return NULL;

	owner = spv_to_str(spv_get(structure, "table_id"));
	row_number = sp_to_int(key);

	if (sp_err())
		return NULL;

	text = clean(unit_text_of(unit));
	record = record_from(&TableRowKey::create(section, owner, row_number)->base, common);
	record->text = text;
	record->modality = modality_of(text);
	record->structure_origin = PROVISION_IDENTITY_NATIVE;
	record->provision_role = normative_force_role_of(PROVISION_IDENTITY_TABLE_ROW);

	SPV_LIST_FOREACH(spv_get(structure, "cells"), cell) {
		struct provision_record_cell *item;

		if (!spv_is_dict(cell))
			continue;

		item = SP_NEW(struct provision_record_cell);
		item->key = TableCellKey::create(section, owner, row_number,
					       column_name(structure, cell));
		item->text = clean(text_of(cell, "text", ""));
		item->span_ids = span_ids_of(cell);
		record->cells->push(item);
	}

	found = Vec::create();
	found->push(record);

	return found;
}

/**
 * @brief Derives a row from a unit whose store recorded no grid: the legacy route.
 *
 * @param unit     Unit dict.
 * @param text     Its text, as it arrived.
 * @param section  Its section.
 * @param table    Identity of its table, or NULL to fall back on the unit.
 * @param row      Row number the text opens with.
 * @param common   Provenance shared by the unit's records.
 * @return The row record.
 */

static ProvisionRecord *legacy_row(const sp_val *unit, const char *text,
					   const char *section, const char *table, int64_t row,
					   const ProvisionRecord *common)
{
	const char *owner = !sp_empty(table) ? table : sp_cat("unit:", common->source_id, NULL);
	const sp_val *header = spv_get(unit, "table_header");
	ProvisionRecord *record;
	sp_val *item;

	record = record_from(&TableRowKey::create(section, owner, row)->base, common);
	record->text = clean(text);
	record->modality = modality_of(text);
	record->structure_origin = PROVISION_IDENTITY_RECONSTRUCTED;
	record->provision_role = normative_force_role_of(PROVISION_IDENTITY_TABLE_ROW);

	SPV_LIST_FOREACH(spv_get(unit, "cells"), item) {
		const sp_val *index = spv_get(item, "col");
		struct provision_record_cell *cell = SP_NEW(struct provision_record_cell);
		const char *name = "";

		if (spv_is_int(index)) {
			int64_t at = spv_as_int(index, 0);

			if (spv_is_list(header) && at < (int64_t)spv_len(header) &&
			    spv_truthy(spv_at(header, at)))
				name = spv_to_str(spv_at(header, at));
			else
				name = sp_fmt("col%lld", (long long)at);
		}

		cell->key = TableCellKey::create(section, owner, row, sp_empty(name) ? "col?" : name);
		cell->text = clean(text_of(item, "text", ""));
		cell->span_ids = span_ids_of(item);
		record->cells->push(cell);
	}

	return record;
}

/**
 * @brief Derives every provision a returned unit carries.
 *
 * A unit is the storage and retrieval container; it is not the provision. A
 * row whose grid the store kept gives one table row record with its cells. A
 * unit without grid that opens with a row key gives a reconstructed row,
 * owned by table or, failing that, by "unit:<source id>". Any other unit
 * gives one record per declared or candidate label, each running to the next
 * declaration, and one structural record for the text before the first label
 * or for an unlabelled unit: a scope preamble, or unlabelled body text of the
 * kind its content type names.
 *
 * @param unit   Unit as a dict ("text" or "snippet", "section", "source_id",
 *               "page", "modality", "content_type", "needs_review",
 *               "standard_id", "revision", "table_structure", "table_header",
 *               "cells"); anything else gives no record.
 * @param table  Identity of the table a legacy row belongs to, or NULL.
 * @return Vector of ProvisionRecord *, possibly empty.
 */

Vec *provision_identity_records_from_unit(const sp_val *unit, const char *table)
{
	Vec *found = Vec::create();
	Vec *labels, *statuses;
	ProvisionRecord *common;
	Set *claimed;
	const sp_val *structure;
	const char *text, *section, *head;
	int64_t row;

	if (!spv_is_dict(unit))
		return found;

	text = unit_text_of(unit);
	section = text_of(unit, "section", "");

	common = ProvisionRecord::create(NULL);
	common->source_id = text_of(unit, "source_id", "");
	common->page = spv_get(unit, "page");
	common->unit_modality = text_of(unit, "modality", "NONE");
	common->content_type = text_of(unit, "content_type", "");
	common->needs_review = spv_truthy(spv_get(unit, "needs_review"));
	common->unit_text = text;
	common->standard_id = text_of(unit, "standard_id", "");
	common->revision = text_of(unit, "revision", "");
	common->spans = spv_list_of(1, spv_dict_of("source_id", spv_str(common->source_id),
						   "page", common->page, NULL));

	/*
	 * The grid the parser recorded is preferred over every other route to
	 * a row's identity, and a unit the store described is never guessed at.
	 */

	structure = spv_get(unit, "table_structure");

	if (spv_truthy(structure)) {
		Vec *native = native_row(unit, section, common);

		if (native)
			return native;

		if (sp_err())
			return NULL;
	}

	if (!spv_truthy(structure) && !sp_empty(section) &&
	    provision_identity_table_row_match(clean(text), &row, NULL)) {
		found->push(legacy_row(unit, text, section, table, row, common));

		return found;
	}

	labels = provision_identity_labels_in(text);
	statuses = Vec::create();
	claimed = Set::create();

	for (size_t i = 0; i < labels->len; i++)
		statuses->push((void *)provision_identity_classify_label(text,
										static_cast<const struct provision_identity_label*>(labels->items[i])));

	for (size_t i = 0; i < labels->len; i++) {
		const struct provision_identity_label *label = static_cast<const struct provision_identity_label*>(labels->items[i]);
		const char *status = static_cast<const char*>(statuses->items[i]);
		ProvisionRecord *record;
		ProvisionKey *key;
		size_t end = strlen(text);
		const char *id;

		if (sp_streq(status, PROVISION_IDENTITY_REFERENCE))
			continue;

		/*
		 * The provision runs to the next declaration, not to the next
		 * label: a reference inside it is the provision's own prose.
		 */

		for (size_t later = i + 1; later < labels->len; later++) {
			if (!sp_streq(static_cast<const char*>(statuses->items[later]), PROVISION_IDENTITY_REFERENCE)) {
				end = ((const struct provision_identity_label *)
					       labels->items[later])->start;
				break;
			}
		}

		key = ProvisionKey::create(label->section, label->kind, spv_int(label->ordinal));
		id = ProvisionIdentityKey::id(&key->base);

		/* A second occurrence in one unit is a mention, not a second provision. */

		if (Set::has(claimed, id))
			continue;

		Set::add(claimed, id);
		record = record_from(&key->base, common);
		record->text = clean(sp_strndup(text + label->start, end - label->start));
		record->modality = modality_of(record->text);
		record->declaration_status = status;
		record->provision_role = normative_force_role_of(key->base.kind);
		found->push(record);
	}

	/*
	 * Text before the first label, or a unit with no label at all, is
	 * evidence of its own kind, never given an invented ordinal.
	 */

	if (labels->len)
		head = clean(sp_strndup(text, ((const struct provision_identity_label *)
						      labels->items[0])->start));
	else
		head = clean(text);

	if (!sp_empty(head) && !sp_empty(section)) {
		const char *kind = NULL;

		if (labels->len || Re::match_p(SCOPE_LEAD, SP_RE_I, head)) {
			kind = PROVISION_IDENTITY_SCOPE_PREAMBLE;
		} else {
			const char *type = sp_upper(common->content_type);

			for (size_t i = 0; i < SP_ARRAY_LEN(from_content_type); i++) {
				if (sp_streq(type, from_content_type[i][0]))
					kind = from_content_type[i][1];
			}
		}

		if (kind) {
			const ProvisionIdentityKey *key;
			ProvisionRecord *record;

			if (sp_streq(kind, PROVISION_IDENTITY_SCOPE_PREAMBLE))
				key = &ScopePreambleKey::create(section, common->source_id)->base;
			else
				key = &UnlabelledBodyKey::create(section, kind, common->source_id)->base;

			/* The document printed no role here, whatever the words say. */

			record = record_from(key, common);
			record->text = head;
			record->modality = modality_of(head);
			record->provision_role = NORMATIVE_FORCE_UNLABELLED;
			found->push(record);
		}
	}

	return found;
}

/**
 * @brief Infers tables from what sits next to what: the legacy fallback.
 *
 * Only the units the store could not describe are considered: a store whose
 * rows all carry their own grid does no reconstruction at all.
 *
 * @param units  List of unit dicts.
 * @return Vector of Table * (evidence/evidence_graph.h), empty when no
 *         unit needs it; NULL with a pending error on failure.
 */

Vec *provision_identity_reconstructed_tables(const sp_val *units)
{
	sp_val *legacy = spv_list();
	sp_val *unit;

	SPV_LIST_FOREACH(units, unit) {
		if (spv_is_dict(unit) && !spv_truthy(spv_get(unit, "table_structure")))
			spv_append(legacy, unit);
	}

	return spv_len(legacy) ? evidence_graph_tables_in(legacy) : Vec::create();
}

/**
 * @brief Derives every provision in a set of units, with table context applied.
 *
 * A unit that carries its own grid needs nothing from here. For the rest, a
 * row is owned by the table whose rows hold its source id, and a unit that
 * names its own table ("table") overrides that.
 *
 * @param units   List of unit dicts; other items are skipped.
 * @param tables  Vector of Table * (evidence/evidence_graph.h) that
 *                knows which rows belong together; NULL runs the legacy
 *                reconstruction over the units that need it.
 * @return Vector of ProvisionRecord *, in unit order; NULL with a
 *         pending error on failure.
 */

Vec *provision_identity_records_for_units(const sp_val *units,
						    const Vec *tables)
{
	Map *owner = Map::create();
	Vec *found = Vec::create();
	sp_val *unit, *row;

	if (!tables) {
		tables = provision_identity_reconstructed_tables(units);

		if (!tables)
			return NULL;
	}

	for (size_t i = 0; i < tables->len; i++) {
		const Table *table = static_cast<const Table*>(tables->items[i]);
		const char *identity = provision_identity_table_identity(table->caption);

		SPV_LIST_FOREACH(table->rows, row)
			owner->set(text_of(row, "source_id", ""), (void *)identity);
	}

	/* A unit that names its own table is told, not guessed at. */

	SPV_LIST_FOREACH(units, unit) {
		if (spv_is_dict(unit) && spv_truthy(spv_get(unit, "table")))
			owner->set(text_of(unit, "source_id", ""),
				   spv_to_str(spv_get(unit, "table")));
	}

	SPV_LIST_FOREACH(units, unit) {
		Vec *records;

		if (!spv_is_dict(unit))
			continue;

		records = provision_identity_records_from_unit(
			unit, static_cast<const char*>(owner->get(text_of(unit, "source_id", ""))));

		if (!records)
			return NULL;

		found->extend(records);
	}

	return found;
}

/**
 * @brief The records sharing what reconstruct_page_splits() groups them by.
 */

struct split_group {
	const ProvisionIdentityKey *key; /**< key of the first record */
	bool unlabelled;      /**< grouped by section and body kind, not by key */
	Vec *records; /**< ProvisionRecord *, in input order */
};

/**
 * @brief Gives the page a record sits on, for ordering; 0 without one.
 *
 * @param record  Record.
 * @return Its page number.
 */

static int64_t page_of(const ProvisionRecord *record)
{
	return spv_truthy(record->page) ? spv_as_int(record->page, 0) : 0;
}

/**
 * @brief Orders two records by page.
 *
 * @param a    First record.
 * @param b    Second record.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int page_cmp(const void *a, const void *b, void *ctx)
{
	return int_cmp(page_of(static_cast<const ProvisionRecord*>(a)), page_of(static_cast<const ProvisionRecord*>(b)));
}

/**
 * @brief Orders two keys by their printed form.
 *
 * @param a    First key.
 * @param b    Second key.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int printed_cmp(const void *a, const void *b, void *ctx)
{
	return str_cmp(ProvisionIdentityKey::str(static_cast<const ProvisionIdentityKey*>(a)), ProvisionIdentityKey::str(static_cast<const ProvisionIdentityKey*>(b)));
}

/**
 * @brief Joins a declaration split across an extraction boundary, read-only.
 *
 * One logical provision occupying two extraction units is one instance with
 * two provenance spans. The conditions are strict: exactly two records share
 * a provision key (or a section and body kind, for unlabelled body text), on
 * adjacent pages, the first one stopping mid-clause and the second not
 * declaring the label again. Anything else stays as it is.
 *
 * @param records  Vector of ProvisionRecord *.
 * @param joined   Receives the keys of the joined records (const struct
 *                 provision_identity_key *), sorted by printed form; may be NULL.
 * @return Vector of ProvisionRecord *: the records, each joined pair
 *         replaced by one record.
 */

Vec *provision_identity_reconstruct_page_splits(const Vec *records,
							  Vec **joined)
{
	Map *grouped = Map::create();
	Map *joined_keys = Map::create();
	Vec *found = Vec::create();
	Vec *sorted_keys;

	for (size_t i = 0; i < records->len; i++) {
		ProvisionRecord *record = static_cast<ProvisionRecord*>(records->items[i]);
		const UnlabelledBodyKey *body = UnlabelledBodyKey::of(record->key);
		struct split_group *group;
		const char *id;

		/*
		 * Unlabelled body text is discriminated per unit, so two fragments
		 * of one split provision are grouped by section and body kind.
		 */

		if (body)
			id = sp_json_dumps(spv_list_of(3, spv_str("unlabelled"),
						       spv_str(body->base.section),
						       spv_str(body->body_kind)));
		else
			id = ProvisionIdentityKey::id(record->key);

		group = static_cast<struct split_group*>(grouped->get(id));

		if (!group) {
			group = SP_NEW(struct split_group);
			group->key = record->key;
			group->unlabelled = body != NULL;
			group->records = Vec::create();
			grouped->set(id, group);
		}

		group->records->push(record);
	}

	for (size_t at = 0; at < (grouped)->len; at++) {
		void *value = (grouped)->entries[at].value;
		struct split_group *group = static_cast<struct split_group*>(value);
		const ProvisionRecord *first, *second;
		ProvisionRecord *merged;
		Vec *pair;
		bool declares_again = false;
		int64_t gap;

		if (group->records->len != 2 ||
		    !(group->unlabelled || ProvisionKey::of(group->key))) {
			found->extend(group->records);
			continue;
		}

		pair = group->records->copy();
		pair->sort(page_cmp, NULL);
		first = static_cast<const ProvisionRecord*>(pair->items[0]);
		second = static_cast<const ProvisionRecord*>(pair->items[1]);
		gap = page_of(second) - page_of(first);

		if (!group->unlabelled)
			declares_again = sp_startswith(second->text,
						       sp_fmt("%s %s-", group->key->kind,
							      group->key->section));

		if ((gap == 1 || gap == -1) && Re::search_p(INCOMPLETE, 0, first->text) &&
		    !declares_again) {
			merged = ProvisionRecord::create(first->key);
			merged->source_id = first->source_id;
			merged->page = first->page;
			merged->text = sp_cat(first->text, " ", second->text, NULL);
			merged->modality = modality_of(merged->text);
			merged->unit_modality = first->unit_modality;
			merged->content_type = first->content_type;
			merged->needs_review = first->needs_review || second->needs_review;
			merged->unit_text = first->unit_text;
			merged->spans = spv_copy(first->spans);
			spv_extend(merged->spans, second->spans);
			merged->standard_id = first->standard_id;
			merged->revision = first->revision;
			merged->declaration_status = first->declaration_status;
			found->push(merged);
			joined_keys->set(ProvisionIdentityKey::id(first->key),
				   (void *)first->key);
		} else {
			found->extend(group->records);
		}
	}

	if (joined) {
		sorted_keys = Map::values(joined_keys);
		sorted_keys->sort(printed_cmp, NULL);
		*joined = sorted_keys;
	}

	return found;
}

/**
 * @brief Orders two candidates of an ambiguous reference.
 *
 * @param a    First candidate.
 * @param b    Second candidate.
 * @param ctx  Non-NULL when the candidates are instance ids, else provision keys.
 * @return Negative, zero or positive.
 */

static int candidate_cmp(const void *a, const void *b, void *ctx)
{
	if (ctx)
		return (static_cast<const ProvisionInstanceId*>(a))->cmp(static_cast<const ProvisionInstanceId*>(b));

	return (static_cast<const ProvisionIdentityKey*>(a))->cmp(static_cast<const ProvisionIdentityKey*>(b));
}

/**
 * @brief Raises AmbiguousReference for a citation naming several provisions.
 *
 * @param reference   The citation, as it is to be reported.
 * @param candidates  Instance ids or provision keys, in ledger order.
 * @param instances   Whether the candidates are instance ids.
 * @return NULL, with AmbiguousReference pending.
 */

static void *raise_ambiguous(const char *reference, Vec *candidates, bool instances)
{
	struct ambiguous_reference *problem = SP_NEW(struct ambiguous_reference);
	Vec *sorted = candidates->copy();
	Strv *listed = Strv::create();

	problem->reference = reference;
	problem->candidates = candidates;
	problem->instances = instances;
	problem->names = Strv::create();

	for (size_t i = 0; i < candidates->len; i++)
		problem->names->push(
			     instances ? (static_cast<const ProvisionInstanceId*>(candidates->items[i]))->str()
				       : ProvisionIdentityKey::str(static_cast<const ProvisionIdentityKey*>(candidates->items[i])));

	sorted->sort(candidate_cmp, instances ? (void *)1 : NULL);

	for (size_t i = 0; i < sorted->len; i++)
		listed->push(instances ? (static_cast<const ProvisionInstanceId*>(sorted->items[i]))->str()
					       : ProvisionIdentityKey::str(static_cast<const ProvisionIdentityKey*>(sorted->items[i])));

	problem->message = sp_fmt("%s names %zu provisions: %s", reference, candidates->len,
				  sp_join(", ", listed));

	return sp_raise_with(&AmbiguousReference, spv_ptr(problem, "ambiguous_reference"), "%s",
			     problem->message);
}

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

ProvisionLedger *ProvisionLedger::create()
{
	ProvisionLedger *self = SP_NEW(ProvisionLedger);

	self->instances = Map::create();
	self->by_key = Map::create();
	self->by_slot = Map::create();
	self->duplicated = Set::create();

	return self;
}

/**
 * @brief Gives the records of the labels naming exactly one declaration.
 *
 * Deliberately lossy and narrow: a reused label has no single record, and a
 * caller that wants one must ask for instances.
 *
 * @return Map from the printed form of a key, ProvisionIdentityKey::str(), to
 *         its ProvisionRecord *, in arrival order of the keys.
 */

Map *ProvisionLedger::records() const
{
	Map *found = Map::create();

	for (size_t at = 0; at < (this->by_key)->len; at++) {
		void *value = (this->by_key)->entries[at].value;
		const struct provision_ledger_citation *citation = static_cast<const struct provision_ledger_citation*>(value);

		if (citation->ids->len == 1)
			found->set(ProvisionIdentityKey::str(citation->key),
				   this->instances->get(
					      (static_cast<const ProvisionInstanceId*>(citation->ids->items[0]))->str()));
	}

	return found;
}

/**
 * @brief Adds records to the ledger, one declaration per printed key and parent unit.
 *
 * The same declaration reaches a turn more than once and not always whole: a
 * search returns a truncated snippet and a fetch the full unit. A label
 * cannot be declared twice in one unit, so the unit settles it, and the
 * longest text wins because a snippet is a prefix of the truth.
 *
 * @param self     Ledger.
 * @param records  Vector of ProvisionRecord *.
 */

static void ledger_add(ProvisionLedger *self, const Vec *records)
{
	for (size_t i = 0; i < records->len; i++) {
		ProvisionRecord *record = static_cast<ProvisionRecord*>(records->items[i]);
		const char *key_id = ProvisionIdentityKey::id(record->key);
		const char *slot = sp_json_dumps(spv_list_of(2, spv_str(key_id),
							     spv_str(record->source_id)));
		const ProvisionRecord *seen = static_cast<const ProvisionRecord*>(self->by_slot->get(slot));
		struct provision_ledger_citation *arrived;
		ProvisionInstanceId *identity;

		if (seen) {
			ProvisionInstanceId *old = seen->instance_id();

			if (sp_cplen(record->text) <= sp_cplen(seen->text))
				continue;

			/* A fuller reading replaces the snippet, identity and all. */

			Map::pop(self->instances, old->str());
			arrived = static_cast<struct provision_ledger_citation*>(self->by_key->get(key_id));

			for (size_t j = 0; arrived && j < arrived->ids->len; j++) {
				if (ProvisionInstanceId::eq(static_cast<const ProvisionInstanceId*>(arrived->ids->items[j]), old)) {
					arrived->ids->pop((int64_t)j);
					break;
				}
			}
		}

		identity = record->instance_id();

		if (self->instances->has(identity->str()))
			continue;

		self->by_slot->set(slot, record);
		self->instances->set(identity->str(), record);
		arrived = static_cast<struct provision_ledger_citation*>(self->by_key->get(key_id));

		if (!arrived) {
			arrived = SP_NEW(struct provision_ledger_citation);
			arrived->key = record->key;
			arrived->ids = Vec::create();
			self->by_key->set(key_id, arrived);
		}

		arrived->ids->push(identity);

		if (arrived->ids->len > 1)
			Set::add(self->duplicated, key_id);
		else if (Set::has(self->duplicated, key_id) && arrived->ids->len == 1)
			Set::del(self->duplicated, key_id);
	}
}

/**
 * @brief Collects the provisions of one tool result. The payload is untouched.
 *
 * Every dict with "text" or "snippet", at any depth, is read as a unit, the
 * inside of a "table_structure" excepted. Table context comes from the
 * payload itself. The same declaration seen again in the same unit is kept
 * once, the longest text winning: a snippet is a prefix of the truth.
 *
 * @param payload  Tool result.
 * @return self; NULL with a pending error on failure.
 */

ProvisionLedger *ProvisionLedger::observe(const sp_val *payload)
{
	sp_val *units = spv_list();
	Vec *records;

	collect_units(payload, units);
	records = provision_identity_records_for_units(units, NULL);

	if (!records)
		return NULL;

	ledger_add(this, records);

	return this;
}

/**
 * @brief Lists every declaration carrying a printed label.
 *
 * @param key   Printed key.
 * @return Vector of ProvisionRecord *, in arrival order; empty when
 *         the label was not retrieved.
 */

Vec *ProvisionLedger::instances_for(const ProvisionIdentityKey *key) const
{
	const struct provision_ledger_citation *citation;
	Vec *found = Vec::create();

	if (!key)
		return found;

	citation = static_cast<const struct provision_ledger_citation*>(this->by_key->get(ProvisionIdentityKey::id(key)));

	for (size_t i = 0; citation && i < citation->ids->len; i++)
		found->push(this->instances->get(
					      (static_cast<const ProvisionInstanceId*>(citation->ids->items[i]))->str()));

	return found;
}

/**
 * @brief Tells whether a declaration is in the ledger.
 *
 * @param identity  Instance id.
 * @return true when it is.
 */

bool ProvisionLedger::contains_instance(const ProvisionInstanceId *identity) const
{
	return this->instances->has(identity->str());
}

/**
 * @brief Tells whether this declaration was retrieved and is a proven declaration.
 *
 * @param identity  Instance id.
 * @return true when it is present with status DECLARATION.
 */

bool ProvisionLedger::covers_instance(const ProvisionInstanceId *identity) const
{
	const ProvisionRecord *record =
		static_cast<const ProvisionRecord*>(this->instances->get(identity->str()));

	return record && sp_streq(record->declaration_status, PROVISION_IDENTITY_DECLARATION);
}

/**
 * @brief Tells whether at least one proven declaration carries this printed label.
 *
 * Weaker than it looks when the label is reused: it says something with that
 * label was read, never which one.
 *
 * @param key   Printed key.
 * @return true when one is present.
 */

bool ProvisionLedger::covers_citation(const ProvisionIdentityKey *key) const
{
	Vec *found = this->instances_for(key);

	for (size_t i = 0; i < found->len; i++) {
		const ProvisionRecord *record = static_cast<const ProvisionRecord*>(found->items[i]);

		if (sp_streq(record->declaration_status, PROVISION_IDENTITY_DECLARATION))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether a printed label was retrieved and is unambiguous.
 *
 * False when the label names several declarations: grounding a claim on it
 * would be picking one.
 *
 * @param key   Printed key.
 * @return true when exactly one declaration carries it and it is proven.
 */

bool ProvisionLedger::has(const ProvisionIdentityKey *key) const
{
	Vec *found = this->instances_for(key);

	return found->len == 1 &&
	       sp_streq(((const ProvisionRecord *)found->items[0])->declaration_status,
			PROVISION_IDENTITY_DECLARATION);
}

/**
 * @brief Lists the occurrences that could not be proven declarations.
 *
 * Preserved rather than discarded, so an extraction diagnostic can show them.
 * They ground nothing.
 *
 * @return Map from ProvisionInstanceId::str() to ProvisionRecord *.
 */

Map *ProvisionLedger::candidates() const
{
	Map *found = Map::create();

	for (size_t at = 0; at < (this->instances)->len; at++) {
		void *value = (this->instances)->entries[at].value;
		const ProvisionRecord *record = static_cast<const ProvisionRecord*>(value);

		if (!sp_streq(record->declaration_status, PROVISION_IDENTITY_DECLARATION))
			found->set(record->instance_id()->str(),
				   value);
	}

	return found;
}

/**
 * @brief Gives the sole declaration for a label.
 *
 * @param key   Printed key, or NULL.
 * @return The record, or NULL when the label is absent or reused.
 */

ProvisionRecord *ProvisionLedger::get(const ProvisionIdentityKey *key) const
{
	Vec *found = this->instances_for(key);

	return static_cast<ProvisionRecord*>(found->len == 1 ? found->items[0] : NULL);
}

/**
 * @brief Lists every provision kind sharing one section and ordinal.
 *
 * @param section  Dotted section number.
 * @param ordinal  Ordinal, or NULL for the provisions without one.
 * @return The kinds, sorted, each once.
 */

Strv *ProvisionLedger::kinds_for(const char *section, const sp_val *ordinal) const
{
	Set *kinds = Set::create();

	for (size_t at = 0; at < (this->by_key)->len; at++) {
		void *value = (this->by_key)->entries[at].value;
		const struct provision_ledger_citation *citation = static_cast<const struct provision_ledger_citation*>(value);
		const ProvisionKey *key = ProvisionKey::of(citation->key);

		if (key && sp_streq(key->base.section, section) &&
		    ordinal_eq(key->ordinal, ordinal))
			Set::add(kinds, key->base.kind);
	}

	return kinds->sorted();
}

/**
 * @brief Tells whether something from a section was read. Informational only.
 *
 * It never establishes that the provision an answer relies on was among it,
 * and must not satisfy a provision-level grounding requirement.
 *
 * @param section  Dotted section number.
 * @return true when a key of the ledger sits in the section or below it.
 */

bool ProvisionLedger::covers_section(const char *section) const
{
	const char *below = sp_cat(sp_or(section, ""), ".", NULL);

	for (size_t at = 0; at < (this->by_key)->len; at++) {
		void *value = (this->by_key)->entries[at].value;
		const struct provision_ledger_citation *citation = static_cast<const struct provision_ledger_citation*>(value);

		if (sp_streq(citation->key->section, sp_or(section, "")) ||
		    sp_startswith(citation->key->section, below))
			return true;
	}

	return false;
}

/**
 * @brief Finds the provision a citation names.
 *
 * A citation with its kind names that key when exactly one proven declaration
 * carries it. A bare "8.3.1.5-2" names the only kind with a proven
 * declaration at that section and ordinal, and is never resolved by picking
 * one of several. Only numbered provisions are citable.
 *
 * @param reference  Citation, as an answer writes it.
 * @return The key; NULL without a pending error when the citation names
 *         nothing retrieved.
 * @exception AmbiguousReference when it names several kinds, or a label the
 *            document declares more than once.
 */

const ProvisionKey *ProvisionLedger::resolve(const char *reference) const
{
	Match *match = Re::fullmatch_p(REFERENCE, 0, clean(reference));
	const char *section, *kind, *ordinal_text;
	Vec *candidates;
	sp_val *ordinal = NULL;

	if (!match)
		return NULL;

	section = Match::named(match, "section");
	kind = Match::named(match, "kind");
	ordinal_text = Match::named(match, "ordinal");

	if (ordinal_text) {
		ordinal = spv_int(sp_to_int(ordinal_text));

		if (sp_err())
			return NULL;
	}

	if (!sp_empty(kind)) {
		ProvisionKey *key = ProvisionKey::create(section, kind, ordinal);
		Vec *found = this->instances_for(&key->base);
		Vec *declared = Vec::create();

		for (size_t i = 0; i < found->len; i++) {
			const ProvisionRecord *record = static_cast<const ProvisionRecord*>(found->items[i]);

			if (sp_streq(record->declaration_status, PROVISION_IDENTITY_DECLARATION))
				declared->push(record->instance_id());
		}

		/*
		 * Naming the kind is not enough when the document reuses the
		 * label: returning nothing would read as "not retrieved".
		 */

		if (declared->len > 1)
			return static_cast<const ProvisionKey*>(raise_ambiguous(reference, declared, true));

		return declared->len == 1 ? key : NULL;
	}

	/*
	 * Only numbered provisions are citable, and only proven declarations
	 * may ground a claim.
	 */

	candidates = Vec::create();

	for (size_t at = 0; at < (this->by_key)->len; at++) {
		void *value = (this->by_key)->entries[at].value;
		const struct provision_ledger_citation *citation = static_cast<const struct provision_ledger_citation*>(value);
		const ProvisionKey *key = ProvisionKey::of(citation->key);
		bool declared = false;

		if (!key || !sp_streq(key->base.section, section) ||
		    !ordinal_eq(key->ordinal, ordinal))
			continue;

		for (size_t i = 0; i < citation->ids->len && !declared; i++) {
			const ProvisionRecord *record = static_cast<const ProvisionRecord*>(this->instances->get((static_cast<const ProvisionInstanceId*>(citation->ids->items[i]))->str()));

			declared = record && sp_streq(record->declaration_status,
						      PROVISION_IDENTITY_DECLARATION);
		}

		if (declared)
			candidates->push((void *)key);
	}

	if (!candidates->len)
		return NULL;

	if (candidates->len > 1)
		return static_cast<const ProvisionKey*>(raise_ambiguous(clean(reference), candidates, false));

	return static_cast<const ProvisionKey*>(candidates->items[0]);
}

/**
 * @brief Collects every citation an answer makes, resolved or reported ambiguous.
 *
 * A bare section is not a citation, and a number introduced by "Table",
 * "Figure", "Section" and the like names something that is not a provision.
 *
 * @param text       Answer; NULL reads as empty.
 * @param resolved   Receives the keys resolved (const ProvisionKey *),
 *                   in text order, repeats included.
 * @param ambiguous  Receives a struct ambiguous_reference * per ambiguous
 *                   citation, in text order.
 * @return 0; -1 with a pending error on failure.
 */

int ProvisionLedger::references_in(const char *text, Vec **resolved,
				   Vec **ambiguous) const
{
	Vec *matches = Re::finditer_p(REFERENCE, 0, sp_or(text, ""));
	Vec *keys = Vec::create();
	Vec *problems = Vec::create();

	*resolved = keys;
	*ambiguous = problems;

	for (size_t i = 0; matches && i < matches->len; i++) {
		const Match *match = static_cast<const Match*>(matches->items[i]);
		const char *kind = Match::named(match, "kind");
		const ProvisionKey *key;

		/* A bare section is not a citation. */

		if (!Match::named(match, "ordinal") && sp_empty(kind))
			continue;

		/*
		 * "Table 8.4.1.5-1" names a table: the document numbers its
		 * tables and its provisions alike.
		 */

		if (sp_empty(kind) &&
		    Re::search_p(NOT_A_PROVISION, SP_RE_I,
				   sp_strndup(text, (size_t)Match::start(match, 0))))
			continue;

		key = this->resolve(Match::group(match, 0));

		if (!key && sp_err_is(&AmbiguousReference)) {
			problems->push(spv_as_ptr(sp_err_payload()));
			sp_err_clear();
			continue;
		}

		if (sp_err())
			return -1;

		if (key)
			keys->push((void *)key);
	}

	return 0;
}
