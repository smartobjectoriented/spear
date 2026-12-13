/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Schema-versioned identities for local canonical technical standards: the
 * records a corpus, its indexes and a binding are made of, their validation
 * and the one serialization every fingerprint is taken over.
 *
 * A record is built in two steps: <record>_new() gives one holding the
 * defaults, the caller fills its fields, then <record>_post_init() validates
 * it. A validated record is not modified afterwards; to change one, copy the
 * struct, edit the copy and validate it again.
 */

#ifndef STANDARD_STANDARD_SCHEMA_H
#define STANDARD_STANDARD_SCHEMA_H

#include <common/sp.h>

#define STANDARD_SCHEMA_STANDARD_SCHEMA_VERSION 1

/*
 * A v2 unit carries layout evidence and a v3 unit the table it came out of.
 * Older units keep their exact serialization, so an already-ingested corpus
 * keeps its fingerprint and stays verifiable.
 */

#define STANDARD_SCHEMA_STANDARD_UNIT_SCHEMA_VERSION 3
#define STANDARD_SCHEMA_INDEX_SCHEMA_VERSION 1

/** Unit schema versions a corpus may hold: 1, 2, 3. */

extern const int64_t standard_schema_supported_unit_schema_versions[3];

/** Corpus schema versions a manifest or a binding may name: 1, 2, 3. */

extern const int64_t standard_schema_supported_corpus_schema_versions[3];

/**
 * How a vector index stores its vectors. The JSON one is still parsed, so a
 * store holding it can be told what to do; only the npy one is searched.
 */

extern const char *const standard_schema_vector_index_formats[2];

/** Raised on any record that breaks its schema. Derives from ValueError. */

SP_EXC_DECLARE(StandardSchemaError);

/** What a canonical unit is. */

enum standard_content_type {
	STANDARD_CONTENT_TYPE_REQUIREMENT,
	STANDARD_CONTENT_TYPE_RECOMMENDATION,
	STANDARD_CONTENT_TYPE_DEFINITION,
	STANDARD_CONTENT_TYPE_INFORMATIVE,
	STANDARD_CONTENT_TYPE_EXAMPLE,
	STANDARD_CONTENT_TYPE_TABLE,
	STANDARD_CONTENT_TYPE_FIGURE,
	STANDARD_CONTENT_TYPE_FORMULA,
	STANDARD_CONTENT_TYPE_FRONT_MATTER,
	STANDARD_CONTENT_TYPE_PAGE_FURNITURE,
	STANDARD_CONTENT_TYPE_UNKNOWN,
};

/**
 * @brief Gives the stored name of a content type.
 *
 * @param value  Content type.
 * @return Its name, e.g. "REQUIREMENT".
 */

const char *standard_content_type_str(enum standard_content_type value);

/**
 * @brief Reads a content type from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the content type.
 * @return false when the name is not a content type.
 */

bool standard_content_type_parse(const char *text, enum standard_content_type *out);

/** How a unit sat on the page, as evidence for a later geometry-aware pass. */

enum standard_layout_kind {
	STANDARD_LAYOUT_KIND_PROSE,
	STANDARD_LAYOUT_KIND_HEADING,
	STANDARD_LAYOUT_KIND_COLUMNAR,
	STANDARD_LAYOUT_KIND_FURNITURE,
	STANDARD_LAYOUT_KIND_TOC_ENTRY,
};

/**
 * @brief Gives the stored name of a layout kind.
 *
 * @param value  Layout kind.
 * @return Its name, e.g. "PROSE".
 */

const char *standard_layout_kind_str(enum standard_layout_kind value);

/**
 * @brief Reads a layout kind from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the layout kind.
 * @return false when the name is not a layout kind.
 */

bool standard_layout_kind_parse(const char *text, enum standard_layout_kind *out);

/** The normative keyword a unit uses. */

enum standard_modality {
	STANDARD_MODALITY_SHALL,
	STANDARD_MODALITY_SHOULD,
	STANDARD_MODALITY_MAY,
	STANDARD_MODALITY_MUST,
	STANDARD_MODALITY_NONE,
	STANDARD_MODALITY_UNKNOWN,
};

/**
 * @brief Gives the stored name of a modality.
 *
 * @param value  Modality.
 * @return Its name, e.g. "SHALL".
 */

const char *standard_modality_str(enum standard_modality value);

/**
 * @brief Reads a modality from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the modality.
 * @return false when the name is not a modality.
 */

bool standard_modality_parse(const char *text, enum standard_modality *out);

/** How far an operator has reviewed an ingested corpus. */

enum human_validation_status {
	HUMAN_VALIDATION_STATUS_NOT_REVIEWED,
	HUMAN_VALIDATION_STATUS_PARTIALLY_REVIEWED,
	HUMAN_VALIDATION_STATUS_APPROVED,
	HUMAN_VALIDATION_STATUS_REJECTED,
};

/**
 * @brief Gives the stored name of a validation status.
 *
 * @param value  Validation status.
 * @return Its name, e.g. "NOT_REVIEWED".
 */

const char *human_validation_status_str(enum human_validation_status value);

/**
 * @brief Reads a validation status from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the validation status.
 * @return false when the name is not a validation status.
 */

bool human_validation_status_parse(const char *text, enum human_validation_status *out);

/**
 * @brief Builds the default retrieval configuration recorded with a binding.
 *
 * @return A fresh dict (version, fusion, rrf_constant, candidate counts,
 *         final_top_k, neighbor_context_size, cross_reference_expansion_limit).
 */

sp_val *standard_schema_default_standard_retrieval_configuration(void);

/**
 * @brief Serializes a value the one way every fingerprint is taken over.
 *
 * Sorted keys, compact separators and unescaped UTF-8 make the bytes depend
 * on the value alone, so a hash of them identifies content rather than a
 * particular dump.
 *
 * @param value  Value to serialize.
 * @return The UTF-8 bytes, followed by a NUL that len does not count; data is
 *         NULL with a pending error on failure.
 * @exception ValueError when the value holds a NaN or an infinity.
 */

struct sp_bytes standard_schema_canonical_json(const sp_val *value);

/**
 * @brief Hashes the canonical serialization of a value.
 *
 * @param value  Value to fingerprint.
 * @return 64 lowercase hex digits; NULL with a pending error on failure.
 * @exception ValueError when the value holds a NaN or an infinity.
 */

char *standard_schema_sha256_json(const sp_val *value);

/**
 * @brief Hashes the text of a canonical unit.
 *
 * @param text  Unit text.
 * @return 64 lowercase hex digits.
 */

char *standard_schema_source_content_sha256(const char *text);

/**
 * @brief Builds an index-independent unit identity that includes the text.
 *
 * A re-extraction that changes what a unit says produces a different id.
 * Position is included as well, so two units with identical text on one page
 * stay distinguishable.
 *
 * @param standard_id    Standard the unit belongs to.
 * @param revision       Revision of that standard.
 * @param page           Page the unit sits on.
 * @param section        Clause number, NULL when the unit has none.
 * @param unit_position  Position of the unit in reading order.
 * @param text           Canonical text of the unit.
 * @return "std-" followed by 32 lowercase hex digits.
 */

char *standard_schema_make_source_id(const char *standard_id, const char *revision,
				     int64_t page, const char *section,
				     int64_t unit_position, const char *text);

/** A session's pin on one ingested revision and the indexes built from it. */

struct standard_binding {
	const char *standard_id;
	const char *revision;
	const char *pdf_sha256;
	const char *corpus_manifest_sha256;
	const char *index_fingerprint;
	const char *extractor_version;
	int64_t corpus_schema_version;	/**< defaults to the schema version */
	const char *bound_at;		/**< NULL when not recorded */
	const char *data_origin;	/**< defaults to "LICENSED_STANDARD" */
	const char *vector_index_fingerprint;		/**< NULL when absent */
	const char *cross_reference_index_fingerprint;	/**< NULL when absent */
	const char *retrieval_fingerprint;		/**< NULL when absent */
};

/**
 * @brief Allocates a binding holding the defaults.
 *
 * @return The binding; its required fields are NULL until the caller sets them.
 */

struct standard_binding *standard_binding_new(void);

/**
 * @brief Validates a binding once its fields are set.
 *
 * @param self  Binding to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when a fingerprint is not a lowercase
 *            SHA-256, an identifier is empty or the corpus schema is unknown.
 */

int standard_binding_post_init(const struct standard_binding *self);

/**
 * @brief Serializes a binding, fields in declaration order.
 *
 * @param self  Binding to serialize.
 * @return A dict with one key per field.
 */

sp_val *standard_binding_to_val(const struct standard_binding *self);

/**
 * @brief Reads and validates a binding; keys that are not fields are ignored.
 *
 * @param raw  Dict to read.
 * @return The binding; NULL with a pending error on failure.
 * @exception StandardSchemaError "malformed standard binding: ..." when a
 *            required field is missing, mistyped or invalid.
 */

struct standard_binding *standard_binding_from_val(const sp_val *raw);

/**
 * One cell of a table row, and the canonical spans it was read from.
 *
 * column is the header the document printed above it. A table with no header
 * row leaves it empty, and identity then falls back to position.
 */

struct standard_schema_standard_table_cell {
	int64_t column_index;
	const char *text;
	const char *column;		/**< defaults to "" */
	struct sp_strv *span_ids;	/**< defaults to empty */
	const double *bbox;		/**< four numbers, NULL when absent */
};

/**
 * @brief Allocates a table cell holding the defaults.
 *
 * @return The cell; column_index is 0 and text NULL until the caller sets them.
 */

struct standard_schema_standard_table_cell *standard_schema_standard_table_cell_new(void);

/**
 * @brief Validates a table cell once its fields are set.
 *
 * @param self  Cell to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when the column position is negative.
 */

int standard_schema_standard_table_cell_post_init(
	const struct standard_schema_standard_table_cell *self);

/**
 * @brief Serializes a table cell, fields in declaration order.
 *
 * @param self  Cell to serialize.
 * @return A dict; span_ids and bbox are lists, an absent bbox is None.
 */

sp_val *standard_schema_standard_table_cell_to_val(
	const struct standard_schema_standard_table_cell *self);

/**
 * @brief Reads and validates a table cell.
 *
 * @param raw  Dict to read.
 * @return The cell; NULL with a pending error on failure.
 * @exception StandardSchemaError when the cell is invalid or its bbox does
 *            not hold four numbers.
 * @exception TypeError when a required field is missing or a key is unknown.
 * @exception ValueError when a bbox item is not a number.
 */

struct standard_schema_standard_table_cell *standard_schema_standard_table_cell_from_val(
	const sp_val *raw);

/**
 * The grid a row unit came out of, as the parser read it.
 *
 * Held on the row, not on the table, because a row is what retrieval hands
 * back and identity has to survive a unit arriving on its own. row_key is
 * what the document prints in the row's own key column; it is a string
 * because a document may key its rows with anything.
 */

struct standard_table_structure {
	const char *table_id;
	int64_t row_index;
	struct sp_strv *columns;	/**< defaults to empty */
	struct sp_vec *cells;		/**< struct standard_schema_standard_table_cell * */
	const char *row_key;		/**< defaults to "" */
	const char *caption;		/**< defaults to "" */
	sp_val *page;			/**< int, NULL when unknown */
	const double *bbox;		/**< four numbers, NULL when absent */
	bool is_header;
};

/**
 * @brief Allocates a table structure holding the defaults.
 *
 * @return The structure; table_id is NULL until the caller sets it.
 */

struct standard_table_structure *standard_table_structure_new(void);

/**
 * @brief Validates a table structure once its fields are set.
 *
 * @param self  Structure to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when the table identity is empty, the row
 *            position negative or two cells claim one column.
 */

int standard_table_structure_post_init(const struct standard_table_structure *self);

/**
 * @brief Names the column of a cell: the printed header, or its position.
 *
 * @param self  Structure the cell belongs to.
 * @param cell  Cell to name.
 * @return The cell's own header, else the header at its index, else "col<index>".
 */

const char *standard_table_structure_column_of(
	const struct standard_table_structure *self,
	const struct standard_schema_standard_table_cell *cell);

/**
 * @brief Serializes a table structure.
 *
 * @param self  Structure to serialize.
 * @return A dict: table_id, row_index, columns, cells, row_key, caption, page,
 *         bbox, is_header.
 */

sp_val *standard_table_structure_to_val(const struct standard_table_structure *self);

/**
 * @brief Reads and validates a table structure and its cells.
 *
 * @param raw  Dict to read.
 * @return The structure; NULL with a pending error on failure.
 * @exception StandardSchemaError when the structure or one of its cells is
 *            invalid, or a bbox does not hold four numbers.
 * @exception TypeError when a required field is missing or a key is unknown.
 * @exception ValueError when a bbox item is not a number.
 */

struct standard_table_structure *standard_table_structure_from_val(const sp_val *raw);

/** One canonical unit of an ingested standard: the thing a citation names. */

struct standard_document_unit {
	const char *source_id;
	const char *standard_id;
	const char *revision;
	const char *section;		/**< NULL when the unit sits under no clause */
	int64_t page;
	struct sp_strv *heading_path;
	enum standard_content_type content_type;
	enum standard_modality modality;
	const char *text;
	const char *source_pdf_sha256;
	const char *source_content_sha256;
	const char *extractor_version;
	const char *parent_source_id;	/**< NULL when the unit has no parent */
	struct sp_strv *cross_references;	/**< defaults to empty */
	struct sp_strv *warnings;	/**< defaults to empty */
	bool needs_review;
	bool needs_structured_review;
	int64_t schema_version;		/**< defaults to the unit schema version */

	/* Schema 2: layout evidence for a later geometry-aware pass. */

	enum standard_layout_kind layout_kind;	/**< defaults to PROSE */
	bool retrievable;		/**< defaults to true */
	bool is_front_matter;
	bool is_toc_entry;
	bool possible_table_continuation;
	int64_t unit_position;

	/* Schema 3: the grid this unit came out of. */

	struct standard_table_structure *table_structure;	/**< NULL when none */
};

/**
 * @brief Allocates a unit holding the defaults.
 *
 * @return The unit; its required fields are zero until the caller sets them.
 */

struct standard_document_unit *standard_document_unit_new(void);

/**
 * @brief Validates a unit once its fields are set.
 *
 * The recorded content hash must be a hash of this very text: a unit whose
 * content and fingerprint disagree would make the whole corpus unverifiable.
 *
 * @param self  Unit to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when an identity is malformed, the page is
 *            not positive, the text is blank, the schema version is unknown
 *            or older than the evidence the unit carries, or a hash is
 *            malformed or does not match the text.
 */

int standard_document_unit_post_init(const struct standard_document_unit *self);

/**
 * @brief Serializes a unit exactly as its schema version stored it.
 *
 * @param self  Unit to serialize.
 * @return A dict, fields in declaration order; a unit older than schema 3
 *         has no table_structure key and one older than schema 2 no layout
 *         keys.
 */

sp_val *standard_document_unit_to_val(const struct standard_document_unit *self);

/**
 * @brief Reads and validates a unit; an absent schema_version means 1.
 *
 * Fields newer than the unit's own schema version are dropped, so the unit
 * keeps producing the fingerprint it was stored under.
 *
 * @param raw  Dict to read.
 * @return The unit; NULL with a pending error on failure.
 * @exception StandardSchemaError "malformed source unit: ..." when a field
 *            is missing, mistyped, unknown or invalid.
 */

struct standard_document_unit *standard_document_unit_from_val(const sp_val *raw);

/** What one ingestion produced, and the fingerprint of the corpus it wrote. */

struct standard_ingestion_manifest {
	const char *standard_id;
	const char *revision;
	const char *source_pdf_sha256;
	const char *logical_source_filename;
	const char *ingestion_timestamp;
	const char *extractor_version;
	int64_t page_count;
	int64_t canonical_unit_count;
	int64_t section_count;
	int64_t requirement_count;
	int64_t recommendation_count;
	int64_t definition_count;
	int64_t table_figure_marker_count;
	struct sp_strv *warnings;
	struct sp_strv *extraction_errors;
	enum human_validation_status human_validation_status;
	const char *corpus_manifest_sha256;
	const char *source_origin;	/**< defaults to "LICENSED_STANDARD" */
	bool raw_pdf_retained;
	int64_t corpus_schema_version;	/**< defaults to the schema version */
	int64_t schema_version;		/**< defaults to the schema version */
};

/**
 * @brief Allocates an ingestion manifest holding the defaults.
 *
 * @return The manifest; its required fields are zero until the caller sets
 *         them, warnings and extraction_errors are empty.
 */

struct standard_ingestion_manifest *standard_ingestion_manifest_new(void);

/**
 * @brief Validates an ingestion manifest once its fields are set.
 *
 * @param self  Manifest to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when a hash is malformed, the document is
 *            empty or a schema version is unsupported.
 */

int standard_ingestion_manifest_post_init(const struct standard_ingestion_manifest *self);

/**
 * @brief Serializes an ingestion manifest, fields in declaration order.
 *
 * @param self  Manifest to serialize.
 * @return A dict with one key per field.
 */

sp_val *standard_ingestion_manifest_to_val(const struct standard_ingestion_manifest *self);

/**
 * @brief Reads and validates an ingestion manifest.
 *
 * @param raw  Dict to read.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardSchemaError "malformed ingestion manifest: ..." when a
 *            field is missing, mistyped, unknown or invalid.
 */

struct standard_ingestion_manifest *standard_ingestion_manifest_from_val(const sp_val *raw);

/** The lexical index built over one corpus. */

struct standard_index_manifest {
	const char *standard_id;
	const char *revision;
	const char *source_pdf_sha256;
	const char *source_corpus_sha256;
	const char *index_type;		/**< only "bm25" is supported */
	int64_t index_version;
	const char *indexer_version;
	const char *tokenizer_config_fingerprint;
	const char *index_fingerprint;
	const char *created_at;
	int64_t schema_version;		/**< defaults to the index schema version */
};

/**
 * @brief Allocates an index manifest holding the defaults.
 *
 * @return The manifest; its required fields are zero until the caller sets them.
 */

struct standard_index_manifest *standard_index_manifest_new(void);

/**
 * @brief Validates an index manifest once its fields are set.
 *
 * @param self  Manifest to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when a hash is malformed or the index is
 *            not a supported lexical index.
 */

int standard_index_manifest_post_init(const struct standard_index_manifest *self);

/**
 * @brief Serializes an index manifest, fields in declaration order.
 *
 * @param self  Manifest to serialize.
 * @return A dict with one key per field.
 */

sp_val *standard_index_manifest_to_val(const struct standard_index_manifest *self);

/**
 * @brief Reads and validates an index manifest.
 *
 * @param raw  Dict to read.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardSchemaError "malformed index manifest: ..." when a
 *            field is missing, mistyped, unknown or invalid.
 */

struct standard_index_manifest *standard_index_manifest_from_val(const sp_val *raw);

/** The vector index built over one corpus, and the embedding it used. */

struct standard_vector_index_manifest {
	const char *standard_id;
	const char *revision;
	const char *source_pdf_sha256;
	const char *source_corpus_sha256;
	const char *embedding_model_id;
	const char *embedding_model_revision;
	int64_t embedding_dimension;
	const char *normalization_policy;	/**< only "l2-unit" is supported */
	const char *vector_index_format;
	int64_t vector_index_version;
	int64_t indexed_source_count;
	const char *embedding_config_fingerprint;
	const char *vector_index_fingerprint;
	const char *created_at;
	int64_t schema_version;		/**< defaults to the index schema version */
};

/**
 * @brief Allocates a vector index manifest holding the defaults.
 *
 * @return The manifest; its required fields are zero until the caller sets them.
 */

struct standard_vector_index_manifest *standard_vector_index_manifest_new(void);

/**
 * @brief Validates a vector index manifest once its fields are set.
 *
 * @param self  Manifest to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when a hash is malformed or the index is
 *            not a supported vector index.
 */

int standard_vector_index_manifest_post_init(
	const struct standard_vector_index_manifest *self);

/**
 * @brief Serializes a vector index manifest, fields in declaration order.
 *
 * @param self  Manifest to serialize.
 * @return A dict with one key per field.
 */

sp_val *standard_vector_index_manifest_to_val(
	const struct standard_vector_index_manifest *self);

/**
 * @brief Reads and validates a vector index manifest.
 *
 * @param raw  Dict to read.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardSchemaError "malformed vector index manifest: ..." when
 *            a field is missing, mistyped, unknown or invalid.
 */

struct standard_vector_index_manifest *standard_vector_index_manifest_from_val(
	const sp_val *raw);

/** The cross-reference index resolved over one corpus. */

struct standard_cross_reference_index_manifest {
	const char *standard_id;
	const char *revision;
	const char *source_pdf_sha256;
	const char *source_corpus_sha256;
	const char *resolver_version;
	int64_t resolved_count;
	int64_t ambiguous_count;
	int64_t unresolved_count;
	const char *cross_reference_index_fingerprint;
	const char *created_at;
	int64_t schema_version;		/**< defaults to the index schema version */
};

/**
 * @brief Allocates a cross-reference index manifest holding the defaults.
 *
 * @return The manifest; its required fields are zero until the caller sets them.
 */

struct standard_cross_reference_index_manifest *standard_cross_reference_index_manifest_new(
	void);

/**
 * @brief Validates a cross-reference index manifest once its fields are set.
 *
 * @param self  Manifest to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when a hash is malformed, the resolver is
 *            unnamed, the schema unknown or a count negative.
 */

int standard_cross_reference_index_manifest_post_init(
	const struct standard_cross_reference_index_manifest *self);

/**
 * @brief Serializes a cross-reference index manifest, fields in declaration order.
 *
 * @param self  Manifest to serialize.
 * @return A dict with one key per field.
 */

sp_val *standard_cross_reference_index_manifest_to_val(
	const struct standard_cross_reference_index_manifest *self);

/**
 * @brief Reads and validates a cross-reference index manifest.
 *
 * @param raw  Dict to read.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardSchemaError "malformed cross-reference index manifest:
 *            ..." when a field is missing, mistyped, unknown or invalid.
 */

struct standard_cross_reference_index_manifest *
standard_cross_reference_index_manifest_from_val(const sp_val *raw);

/** Where an answer's statement comes from, down to the canonical unit. */

struct standard_citation {
	const char *standard_id;
	const char *revision;
	const char *section;	/**< NULL when the unit sits under no clause */
	int64_t page;
	const char *source_id;
};

/**
 * @brief Allocates an empty citation.
 *
 * @return The citation; every field is zero until the caller sets it.
 */

struct standard_citation *standard_citation_new(void);

/**
 * @brief Validates a citation once its fields are set.
 *
 * @param self  Citation to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when the source id is malformed or the page
 *            is not positive.
 */

int standard_citation_post_init(const struct standard_citation *self);

/**
 * @brief Renders a citation the way an answer prints it.
 *
 * @param self  Citation to render.
 * @return "[<standard> <revision> §<section>, p.<page>, source <id>]", the
 *         section part left out when there is none.
 */

char *standard_citation_render(const struct standard_citation *self);

/**
 * @brief Serializes a citation together with its rendered form.
 *
 * @param self  Citation to serialize.
 * @return A dict with one key per field, then "rendered".
 */

sp_val *standard_citation_to_val(const struct standard_citation *self);

#endif
