/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A provision, not a section and not a source unit.
 *
 * Normative identity in a standards document is finer than either container
 * the store has. One section holds many provisions, one extracted unit holds
 * several of them, and the document numbers each kind independently, so the
 * same section and ordinal name different provisions with different modality:
 *
 *     Rule 8.3.1.5-1          shall ...
 *     Permission 8.3.1.5-1    may ...
 *     Observation 8.3.1.5-1   (informative)
 *
 * So identity is (section, kind, ordinal) and nothing less. A reference that
 * does not determine all three is ambiguous, and ambiguity is reported rather
 * than resolved by picking one. The document also reuses printed labels, so a
 * printed key names zero, one or several declarations: an instance id is what
 * identifies one of them.
 *
 * Table rows, table cells, scope lead-ins and unnumbered body text carry
 * evidence but are not provisions: they get keys of their own, never a
 * provision key with a made-up ordinal. Nothing here is specific to any
 * document.
 */

#ifndef NORMATIVE_PROVISION_IDENTITY_H
#define NORMATIVE_PROVISION_IDENTITY_H

#include <common/sp.h>

struct force_assessment;

/* Inline provision labels, as the document writes them. */

#define PROVISION_IDENTITY_RULE "Rule"
#define PROVISION_IDENTITY_RECOMMENDATION "Recommendation"
#define PROVISION_IDENTITY_PERMISSION "Permission"
#define PROVISION_IDENTITY_OBSERVATION "Observation"
#define PROVISION_IDENTITY_DEFINITION "Definition"

/* The extractor's taxonomy, for text that carries no inline label. */

#define PROVISION_IDENTITY_REQUIREMENT "Requirement"
#define PROVISION_IDENTITY_INFORMATIVE "Informative"

/*
 * Normative or scope-bearing text with no ordinal at all: a section's lead-in
 * that says which packet its regulations are about.
 */

#define PROVISION_IDENTITY_SCOPE_PREAMBLE "ScopePreamble"

/* A row of an extracted table, keyed by the number that opens it. */

#define PROVISION_IDENTITY_TABLE_ROW "TableRow"

/* How one occurrence of a label reads: see provision_identity_classify_label(). */

#define PROVISION_IDENTITY_DECLARATION "DECLARATION"
#define PROVISION_IDENTITY_CANDIDATE "CANDIDATE" /* review required; grounds no claim */
#define PROVISION_IDENTITY_REFERENCE "REFERENCE"

/* Where a row's table identity came from. */

#define PROVISION_IDENTITY_NATIVE "NATIVE"
#define PROVISION_IDENTITY_RECONSTRUCTED "RECONSTRUCTED"

/*
 * A printed label, as a regular expression source with the named groups kind,
 * section and ordinal. Whether an occurrence declares the provision or refers
 * to it is decided by provision_identity_classify_label(), not by the pattern.
 */

#define PROVISION_IDENTITY_LABEL_PATTERN                                      \
	"\\b(?P<kind>Rule|Recommendation|Permission|Observation|Definition)\\s+" \
	"(?P<section>\\d+(?:\\.\\d+)*)-(?P<ordinal>\\d+)"

/*
 * A table row whose first token is its key and whose second is a short name,
 * as a regular expression source with the named groups key and name. It is
 * matched at the start of a text whose whitespace runs were collapsed.
 */

#define PROVISION_IDENTITY_TABLE_ROW_PATTERN \
	"^(?P<key>\\d{1,3})\\s+(?P<name>[A-Za-z][\\w./-]{0,24})\\b"

/**
 * @brief Gives the kinds a label can print.
 *
 * @return Rule, Recommendation, Permission, Observation, Definition, in this order.
 */

const struct sp_strv *provision_identity_labelled_kinds(void);

/**
 * @brief Gives every kind of evidence the store contains.
 *
 * @return The labelled kinds, then Requirement, Informative, ScopePreamble and
 *         TableRow.
 */

const struct sp_strv *provision_identity_kinds(void);

/**
 * @brief One occurrence of a printed label in a text.
 */

struct provision_identity_label {
	const char *kind;    /**< one of the labelled kinds */
	const char *section; /**< dotted section number */
	int64_t ordinal;
	size_t start;        /**< byte offset of the label in the text */
	size_t end;          /**< byte offset just past its ordinal */
};

/**
 * @brief Finds every printed label of a text, declarations and references alike.
 *
 * @param text  Text to scan; NULL reads as empty.
 * @return Vector of struct provision_identity_label *, in text order.
 */

struct sp_vec *provision_identity_labels_in(const char *text);

/**
 * @brief Reads the key and the name a table row opens with.
 *
 * @param text  Row text, whitespace runs already collapsed; NULL reads as empty.
 * @param key   Receives the row's leading number; may be NULL.
 * @param name  Receives the short name that follows it; may be NULL.
 * @return true when the text has the shape of a row.
 */

bool provision_identity_table_row_match(const char *text, int64_t *key, const char **name);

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
					      const struct provision_identity_label *match);

/**
 * @brief The class of an evidence key.
 */

enum provision_identity_key_type {
	PROVISION_IDENTITY_KEY_PROVISION,       /**< struct provision_key */
	PROVISION_IDENTITY_KEY_TABLE_ROW,       /**< struct table_row_key */
	PROVISION_IDENTITY_KEY_UNLABELLED_BODY, /**< struct unlabelled_body_key */
	PROVISION_IDENTITY_KEY_TABLE_CELL,      /**< struct table_cell_key */
	PROVISION_IDENTITY_KEY_SCOPE_PREAMBLE,  /**< struct scope_preamble_key */
};

/**
 * @brief What every evidence key starts with.
 *
 * A record's key is any of the five key structs below. Each embeds this one
 * as its first member, base: a key is passed around as a pointer to its base
 * and narrowed with the *_key_of() functions. Keys are immutable values.
 */

struct provision_identity_key {
	enum provision_identity_key_type type;
	const char *section;
	const char *kind; /**< the printed kind; a fixed class name for structural keys */
};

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

char *provision_identity_key_str(const struct provision_identity_key *key);

/**
 * @brief Gives a string that is equal for two keys exactly when the keys are equal.
 *
 * This is what the maps and sets of the ledger are keyed by, since the printed
 * form of a structural key leaves fields out.
 *
 * @param key  Key of any class.
 * @return The identity string: the class and every field.
 */

char *provision_identity_key_id(const struct provision_identity_key *key);

/**
 * @brief Tells whether two keys are the same class with the same fields.
 *
 * @param a  Key, or NULL.
 * @param b  Key, or NULL.
 * @return true when they are equal; NULL equals only NULL.
 */

bool provision_identity_key_eq(const struct provision_identity_key *a,
			       const struct provision_identity_key *b);

/**
 * @brief Orders two keys.
 *
 * Keys of one class compare field by field in declaration order, the fixed
 * kind of a structural key last; a missing ordinal sorts before any ordinal.
 * Keys of different classes are ordered by class.
 *
 * @param a  Key.
 * @param b  Key.
 * @return Negative, zero or positive.
 */

int provision_identity_key_cmp(const struct provision_identity_key *a,
			       const struct provision_identity_key *b);

/**
 * @brief Wraps a key as a value, to carry it in a dict or a list.
 *
 * @param key  Key of any class.
 * @return A SPV_PTR to the key, tagged with the name of its struct:
 *         "provision_key", "table_row_key", "unlabelled_body_key",
 *         "table_cell_key" or "scope_preamble_key". NULL when key is NULL.
 */

sp_val *provision_identity_key_to_val(const struct provision_identity_key *key);

/**
 * @brief Reads a key back from a value.
 *
 * @param value  Value as provision_identity_key_to_val() gives it.
 * @return The key, or NULL when value is not a pointer tagged as a key.
 */

const struct provision_identity_key *provision_identity_key_from_val(const sp_val *value);

/**
 * @brief One row of one table.
 */

struct table_row_key {
	struct provision_identity_key base; /**< kind is "TableRow" */
	const char *table;                  /**< the table's own identity */
	int64_t row;
};

/**
 * @brief Creates a table row key.
 *
 * @param section  Section the row sits in.
 * @param table    Identity of its table.
 * @param row      The row's own printed number.
 * @return The key.
 */

struct table_row_key *table_row_key_new(const char *section, const char *table, int64_t row);

/**
 * @brief Narrows a key to a table row key.
 *
 * @param key  Key of any class, or NULL.
 * @return The row key, or NULL when key is of another class.
 */

const struct table_row_key *table_row_key_of(const struct provision_identity_key *key);

/**
 * @brief Normative body text the document did not number.
 *
 * Structural evidence, like a scope preamble: not citable, and discriminated
 * by the unit it came from, so that the blocks of one section do not collapse
 * onto one identity.
 */

struct unlabelled_body_key {
	struct provision_identity_key base; /**< kind is "UnlabelledBody" */
	const char *body_kind;              /**< Requirement, Informative, ... */
	const char *discriminator;          /**< id of the parent unit */
};

/**
 * @brief Creates an unlabelled body key.
 *
 * @param section        Section the text sits in.
 * @param body_kind      Kind the extractor gave the text.
 * @param discriminator  Id of the unit that carries it.
 * @return The key.
 */

struct unlabelled_body_key *unlabelled_body_key_new(const char *section, const char *body_kind,
						    const char *discriminator);

/**
 * @brief Narrows a key to an unlabelled body key.
 *
 * @param key  Key of any class, or NULL.
 * @return The body key, or NULL when key is of another class.
 */

const struct unlabelled_body_key *unlabelled_body_key_of(const struct provision_identity_key *key);

/**
 * @brief One cell: its table, its row, and its column.
 *
 * A row is the grouping identity; a cell is what a claim is actually about.
 * Columns are named from the header where the table has one, and by position
 * where it does not.
 */

struct table_cell_key {
	struct provision_identity_key base; /**< kind is "TableCell" */
	const char *table;
	int64_t row;
	const char *column;
};

/**
 * @brief Creates a table cell key.
 *
 * @param section  Section the table sits in.
 * @param table    Identity of the table.
 * @param row      The row's own printed number.
 * @param column   Name of the column.
 * @return The key.
 */

struct table_cell_key *table_cell_key_new(const char *section, const char *table, int64_t row,
					  const char *column);

/**
 * @brief Narrows a key to a table cell key.
 *
 * @param key  Key of any class, or NULL.
 * @return The cell key, or NULL when key is of another class.
 */

const struct table_cell_key *table_cell_key_of(const struct provision_identity_key *key);

/**
 * @brief One unnumbered scope-bearing block.
 *
 * The discriminator localises the block within its section. It is not a
 * normative name and nothing resolves a citation to it.
 */

struct scope_preamble_key {
	struct provision_identity_key base; /**< kind is "ScopePreamble" */
	const char *discriminator;          /**< id of the parent unit */
};

/**
 * @brief Creates a scope preamble key.
 *
 * @param section        Section the block opens.
 * @param discriminator  Id of the unit that carries it.
 * @return The key.
 */

struct scope_preamble_key *scope_preamble_key_new(const char *section,
						  const char *discriminator);

/**
 * @brief Narrows a key to a scope preamble key.
 *
 * @param key  Key of any class, or NULL.
 * @return The preamble key, or NULL when key is of another class.
 */

const struct scope_preamble_key *scope_preamble_key_of(const struct provision_identity_key *key);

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

const char *provision_identity_table_identity(const sp_val *caption);

/**
 * @brief The printed citation key: what the document calls a provision.
 *
 * A faithful record of the printed label, and not a unique provision
 * identity: the document itself reuses labels, so a citation key resolves to
 * zero, one or several declarations.
 */

struct provision_key {
	struct provision_identity_key base; /**< kind is the printed kind */
	sp_val *ordinal;                    /**< int, or NULL for a provision without one */
};

/**
 * @brief Creates a provision key.
 *
 * @param section  Dotted section number.
 * @param kind     Printed kind.
 * @param ordinal  Ordinal, or NULL.
 * @return The key.
 */

struct provision_key *provision_key_new(const char *section, const char *kind, sp_val *ordinal);

/**
 * @brief Narrows a key to a provision key.
 *
 * @param key  Key of any class, or NULL.
 * @return The provision key, or NULL when key is of another class.
 */

const struct provision_key *provision_key_of(const struct provision_identity_key *key);

/**
 * @brief Gives what a careless citation would write. Not an identity.
 *
 * @param self  Provision key.
 * @return "<section>-<ordinal>", or the section alone without ordinal.
 */

char *provision_key_bare_label(const struct provision_key *self);

/**
 * @brief One declaration, distinct from any other sharing its printed label.
 *
 * The document, the printed key, and a digest of the declaring span: its
 * parent unit and its own text. Page and source id are provenance, not
 * identity. The digest changes when the extracted text changes, so an
 * approval recorded against an instance is reviewable rather than silently
 * carried onto different words.
 */

struct provision_instance_id {
	const char *standard_id;
	const char *revision;
	const struct provision_identity_key *key;
	const char *digest; /**< 12 hex digits */
};

/**
 * @brief Creates an instance id from its fields.
 *
 * @param standard_id  Standard the declaration belongs to.
 * @param revision     Its revision.
 * @param key          Printed key.
 * @param digest       Digest of the declaring span.
 * @return The instance id.
 */

struct provision_instance_id *provision_instance_id_new(const char *standard_id,
							const char *revision,
							const struct provision_identity_key *key,
							const char *digest);

/**
 * @brief Writes an instance id: the printed key, "@", the digest.
 *
 * This is the identity string the ledger's instance map is keyed by.
 *
 * @param self  Instance id.
 * @return The text.
 */

char *provision_instance_id_str(const struct provision_instance_id *self);

/**
 * @brief Gives the human citation of an instance.
 *
 * The document's real printed label, plus only as much locator as is needed
 * to tell two of them apart.
 *
 * @param self  Instance id.
 * @param page  Page to add as " (p. N)", or NULL for the label alone.
 * @return The citation.
 */

char *provision_instance_id_render(const struct provision_instance_id *self, const sp_val *page);

/**
 * @brief Tells whether two instance ids name the same declaration.
 *
 * @param a  Instance id, or NULL.
 * @param b  Instance id, or NULL.
 * @return true when standard, revision, key and digest are equal.
 */

bool provision_instance_id_eq(const struct provision_instance_id *a,
			      const struct provision_instance_id *b);

/**
 * @brief Orders two instance ids by standard, revision, key, then digest.
 *
 * @param a  Instance id.
 * @param b  Instance id.
 * @return Negative, zero or positive.
 */

int provision_instance_id_cmp(const struct provision_instance_id *a,
			      const struct provision_instance_id *b);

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

struct provision_instance_id *provision_identity_instance_id(
	const struct provision_identity_key *key, const char *standard_id, const char *revision,
	const char *source_id, const char *text);

/**
 * @brief One cell of a table row record.
 */

struct provision_record_cell {
	const struct table_cell_key *key;
	const char *text;  /**< the cell's text, whitespace runs collapsed */
	sp_val *span_ids;  /**< list of the canonical spans the cell occupies */
};

/**
 * @brief One provision, and the unit it was carried in.
 */

struct provision_record {
	const struct provision_identity_key *key;
	const char *source_id;
	sp_val *page; /**< as the unit gives it: usually an int, NULL when unknown */
	const char *text;

	/**
	 * The strongest modal verb occurring in the text: SHALL, SHOULD, MAY or
	 * NONE. A lexical fact, not a normative one; what the provision is
	 * entitled to establish is provision_record_effective_force().
	 */

	const char *modality;
	const char *unit_modality;      /**< what the container is stored as */
	const char *declaration_status; /**< DECLARATION, or CANDIDATE when unproven */
	const char *content_type;
	bool needs_review;
	const char *unit_text;          /**< the container's text, to revalidate an approval */

	/**
	 * List of {"source_id", "page"} dicts: every extraction span this one
	 * logical provision occupies. Several when a declaration split across
	 * a page boundary was reconstructed.
	 */

	sp_val *spans;
	struct sp_vec *cells;         /**< struct provision_record_cell *, for a table row */
	const char *structure_origin; /**< NATIVE or RECONSTRUCTED for a table row, else "" */

	/**
	 * What the document calls this provision: RULE, RECOMMENDATION,
	 * PERMISSION, OBSERVATION, DEFINITION or UNLABELLED. Structure, never
	 * inferred from a modal verb.
	 */

	const char *provision_role;
	const char *standard_id;
	const char *revision;
};

/**
 * @brief Creates a record with only its key set.
 *
 * @param key  Key of the record.
 * @return A record with empty strings, no page, modality and unit modality
 *         NONE, declaration status DECLARATION, an empty span list and an
 *         empty cell vector.
 */

struct provision_record *provision_record_new(const struct provision_identity_key *key);

/**
 * @brief Gives the record's printed role.
 *
 * @param self  Record.
 * @return provision_role, or the role its key's kind stands for when unset.
 */

const char *provision_record_role(const struct provision_record *self);

/**
 * @brief Assesses what this provision may be used as evidence for, and why.
 *
 * Its own words, capped by what its printed role is entitled to establish
 * under the taxonomy its standard declares.
 *
 * @param self  Record.
 * @return The assessment; NULL with a pending error when it fails.
 */

struct force_assessment *provision_record_force(const struct provision_record *self);

/**
 * @brief Lists every modal verb in the text, whoever it belongs to.
 *
 * @param self  Record.
 * @return The modal words in lower case, each once, in order of first occurrence;
 *         NULL with a pending error when the assessment fails.
 */

struct sp_strv *provision_record_lexical_modalities(const struct provision_record *self);

/**
 * @brief Gives the ceiling: the strongest force this role could ever establish.
 *
 * @param self  Record.
 * @return A NORMATIVE_FORCE_*_FORCE level; test sp_err() after the call.
 */

int64_t provision_record_normative_authority(const struct provision_record *self);

/**
 * @brief Gives the ceiling and the words together: what grounds a claim.
 *
 * @param self  Record.
 * @return A NORMATIVE_FORCE_*_FORCE level; test sp_err() after the call.
 */

int64_t provision_record_effective_force(const struct provision_record *self);

/**
 * @brief Gives what the document prints. May not be unique.
 *
 * @param self  Record.
 * @return The record's key.
 */

const struct provision_identity_key *provision_record_citation_key(
	const struct provision_record *self);

/**
 * @brief Gives what identifies this declaration.
 *
 * @param self  Record.
 * @return The instance id derived from the key, the standard, the revision,
 *         the source id and the text.
 */

struct provision_instance_id *provision_record_instance_id(const struct provision_record *self);

/**
 * @brief Gives the printed label, with a locator only when one is needed.
 *
 * @param self          Record.
 * @param disambiguate  Add the page, for a label the document reuses.
 * @return The citation.
 */

char *provision_record_rendered_citation(const struct provision_record *self, bool disambiguate);

/**
 * @brief Hashes the provision's own text.
 *
 * @param self  Record.
 * @return SHA-256 of the text, 64 hex digits.
 */

char *provision_record_text_sha256(const struct provision_record *self);

/**
 * @brief Hashes the text of the unit that carries the provision.
 *
 * @param self  Record.
 * @return SHA-256 of the unit text, 64 hex digits.
 */

char *provision_record_unit_text_sha256(const struct provision_record *self);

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
 * @return Vector of struct provision_record *, possibly empty.
 */

struct sp_vec *provision_identity_records_from_unit(const sp_val *unit, const char *table);

/**
 * @brief Infers tables from what sits next to what: the legacy fallback.
 *
 * Only the units the store could not describe are considered: a store whose
 * rows all carry their own grid does no reconstruction at all.
 *
 * @param units  List of unit dicts.
 * @return Vector of struct table * (evidence/evidence_graph.h), empty when no
 *         unit needs it; NULL with a pending error on failure.
 */

struct sp_vec *provision_identity_reconstructed_tables(const sp_val *units);

/**
 * @brief Derives every provision in a set of units, with table context applied.
 *
 * A unit that carries its own grid needs nothing from here. For the rest, a
 * row is owned by the table whose rows hold its source id, and a unit that
 * names its own table ("table") overrides that.
 *
 * @param units   List of unit dicts; other items are skipped.
 * @param tables  Vector of struct table * (evidence/evidence_graph.h) that
 *                knows which rows belong together; NULL runs the legacy
 *                reconstruction over the units that need it.
 * @return Vector of struct provision_record *, in unit order; NULL with a
 *         pending error on failure.
 */

struct sp_vec *provision_identity_records_for_units(const sp_val *units,
						    const struct sp_vec *tables);

/**
 * @brief Joins a declaration split across an extraction boundary, read-only.
 *
 * One logical provision occupying two extraction units is one instance with
 * two provenance spans. The conditions are strict: exactly two records share
 * a provision key (or a section and body kind, for unlabelled body text), on
 * adjacent pages, the first one stopping mid-clause and the second not
 * declaring the label again. Anything else stays as it is.
 *
 * @param records  Vector of struct provision_record *.
 * @param joined   Receives the keys of the joined records (const struct
 *                 provision_identity_key *), sorted by printed form; may be NULL.
 * @return Vector of struct provision_record *: the records, each joined pair
 *         replaced by one record.
 */

struct sp_vec *provision_identity_reconstruct_page_splits(const struct sp_vec *records,
							  struct sp_vec **joined);

/**
 * @brief A citation that names more than one provision.
 *
 * Raised with a struct ambiguous_reference as payload:
 * spv_as_ptr(sp_err_payload()).
 */

SP_EXC_DECLARE(AmbiguousReference);

/**
 * @brief What an AmbiguousReference carries.
 */

struct ambiguous_reference {
	const char *message;   /**< "<reference> names N provisions: <a>, <b>", sorted */
	const char *reference; /**< the citation as written */

	/**
	 * The candidates, in ledger order: const struct provision_key * for a
	 * citation that leaves the kind out, struct provision_instance_id *
	 * for a label the document declares several times.
	 */

	struct sp_vec *candidates;
	bool instances;        /**< whether the candidates are instance ids */
	struct sp_strv *names; /**< printed form of each candidate, in the same order */
};

/**
 * @brief The declarations carrying one printed key of a ledger.
 */

struct provision_ledger_citation {
	const struct provision_identity_key *key;
	struct sp_vec *ids; /**< struct provision_instance_id *, in arrival order */
};

/**
 * @brief Which provisions a turn retrieved, not which sections.
 *
 * The ledger holds instances, because a printed label may name several
 * declarations and keeping one per label throws the others away.
 */

struct provision_ledger {
	/** provision_instance_id_str() -> struct provision_record *. */

	struct sp_map *instances;

	/** provision_identity_key_id() -> struct provision_ledger_citation *. */

	struct sp_map *by_key;

	/**
	 * Key id and parent source id -> struct provision_record *. One
	 * declaration cannot be made twice in one unit, so this is what
	 * collapses a snippet and the full unit into a single instance.
	 */

	struct sp_map *by_slot;

	/**
	 * Key ids naming more than one declaration. Not a defect: the document
	 * reuses labels. The printed citation alone cannot say which is meant.
	 */

	struct sp_set *duplicated;
};

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

struct provision_ledger *provision_ledger_new(void);

/**
 * @brief Gives the records of the labels naming exactly one declaration.
 *
 * Deliberately lossy and narrow: a reused label has no single record, and a
 * caller that wants one must ask for instances.
 *
 * @param self  Ledger.
 * @return Map from the printed form of a key, provision_identity_key_str(), to
 *         its struct provision_record *, in arrival order of the keys.
 */

struct sp_map *provision_ledger_records(const struct provision_ledger *self);

/**
 * @brief Collects the provisions of one tool result. The payload is untouched.
 *
 * Every dict with "text" or "snippet", at any depth, is read as a unit, the
 * inside of a "table_structure" excepted. Table context comes from the
 * payload itself. The same declaration seen again in the same unit is kept
 * once, the longest text winning: a snippet is a prefix of the truth.
 *
 * @param self     Ledger.
 * @param payload  Tool result.
 * @return self; NULL with a pending error on failure.
 */

struct provision_ledger *provision_ledger_observe(struct provision_ledger *self,
						  const sp_val *payload);

/**
 * @brief Lists every declaration carrying a printed label.
 *
 * @param self  Ledger.
 * @param key   Printed key.
 * @return Vector of struct provision_record *, in arrival order; empty when
 *         the label was not retrieved.
 */

struct sp_vec *provision_ledger_instances_for(const struct provision_ledger *self,
					      const struct provision_identity_key *key);

/**
 * @brief Tells whether a declaration is in the ledger.
 *
 * @param self      Ledger.
 * @param identity  Instance id.
 * @return true when it is.
 */

bool provision_ledger_contains_instance(const struct provision_ledger *self,
					const struct provision_instance_id *identity);

/**
 * @brief Tells whether this declaration was retrieved and is a proven declaration.
 *
 * @param self      Ledger.
 * @param identity  Instance id.
 * @return true when it is present with status DECLARATION.
 */

bool provision_ledger_covers_instance(const struct provision_ledger *self,
				      const struct provision_instance_id *identity);

/**
 * @brief Tells whether at least one proven declaration carries this printed label.
 *
 * Weaker than it looks when the label is reused: it says something with that
 * label was read, never which one.
 *
 * @param self  Ledger.
 * @param key   Printed key.
 * @return true when one is present.
 */

bool provision_ledger_covers_citation(const struct provision_ledger *self,
				      const struct provision_identity_key *key);

/**
 * @brief Tells whether a printed label was retrieved and is unambiguous.
 *
 * False when the label names several declarations: grounding a claim on it
 * would be picking one.
 *
 * @param self  Ledger.
 * @param key   Printed key.
 * @return true when exactly one declaration carries it and it is proven.
 */

bool provision_ledger_has(const struct provision_ledger *self,
			  const struct provision_identity_key *key);

/**
 * @brief Lists the occurrences that could not be proven declarations.
 *
 * Preserved rather than discarded, so an extraction diagnostic can show them.
 * They ground nothing.
 *
 * @param self  Ledger.
 * @return Map from provision_instance_id_str() to struct provision_record *.
 */

struct sp_map *provision_ledger_candidates(const struct provision_ledger *self);

/**
 * @brief Gives the sole declaration for a label.
 *
 * @param self  Ledger.
 * @param key   Printed key, or NULL.
 * @return The record, or NULL when the label is absent or reused.
 */

struct provision_record *provision_ledger_get(const struct provision_ledger *self,
					      const struct provision_identity_key *key);

/**
 * @brief Lists every provision kind sharing one section and ordinal.
 *
 * @param self     Ledger.
 * @param section  Dotted section number.
 * @param ordinal  Ordinal, or NULL for the provisions without one.
 * @return The kinds, sorted, each once.
 */

struct sp_strv *provision_ledger_kinds_for(const struct provision_ledger *self,
					   const char *section, const sp_val *ordinal);

/**
 * @brief Tells whether something from a section was read. Informational only.
 *
 * It never establishes that the provision an answer relies on was among it,
 * and must not satisfy a provision-level grounding requirement.
 *
 * @param self     Ledger.
 * @param section  Dotted section number.
 * @return true when a key of the ledger sits in the section or below it.
 */

bool provision_ledger_covers_section(const struct provision_ledger *self, const char *section);

/**
 * @brief Finds the provision a citation names.
 *
 * A citation with its kind names that key when exactly one proven declaration
 * carries it. A bare "8.3.1.5-2" names the only kind with a proven
 * declaration at that section and ordinal, and is never resolved by picking
 * one of several. Only numbered provisions are citable.
 *
 * @param self       Ledger.
 * @param reference  Citation, as an answer writes it.
 * @return The key; NULL without a pending error when the citation names
 *         nothing retrieved.
 * @exception AmbiguousReference when it names several kinds, or a label the
 *            document declares more than once.
 */

const struct provision_key *provision_ledger_resolve(const struct provision_ledger *self,
						     const char *reference);

/**
 * @brief Collects every citation an answer makes, resolved or reported ambiguous.
 *
 * A bare section is not a citation, and a number introduced by "Table",
 * "Figure", "Section" and the like names something that is not a provision.
 *
 * @param self       Ledger.
 * @param text       Answer; NULL reads as empty.
 * @param resolved   Receives the keys resolved (const struct provision_key *),
 *                   in text order, repeats included.
 * @param ambiguous  Receives a struct ambiguous_reference * per ambiguous
 *                   citation, in text order.
 * @return 0; -1 with a pending error on failure.
 */

int provision_ledger_references_in(const struct provision_ledger *self, const char *text,
				   struct sp_vec **resolved, struct sp_vec **ambiguous);

#endif
