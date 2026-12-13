/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Semantic bitfield structure derived from human-approved geometry.
 *
 * Geometry says where the ink is. This says what a reviewed operator decided
 * it means, and only that.
 *
 * A field's position comes from one of two places, in this order. If the
 * label states its own bit range, that range is the position: the document
 * outranks any measurement of it. Otherwise the position comes from the
 * visible ruler labels the span covers. Never from a model, and never from
 * the two blended together: where a stated range and the geometry disagree
 * the stated range wins outright and the disagreement is recorded for audit.
 *
 * A position is local to its word, so fields are grouped by the word the
 * diagram assigns them before anything is checked for overlap.
 *
 * Nothing here promotes anything on its own. A definition exists only when a
 * person approved the candidate it came from, classified its fields, and the
 * corpus, layout and structure it was approved against are still the current
 * ones.
 */

#ifndef STANDARD_STANDARD_SEMANTIC_H
#define STANDARD_STANDARD_SEMANTIC_H

#include <common/sp.h>
#include <client/standard/standard_stated_range.h>
#include <client/standard/standard_value_pair.h>
#include <client/standard/standard_word_association.h>

class FieldCandidate;
class Re;
class StandardBitfieldApproval;
class StandardBitfieldCandidate;
class StandardBitfieldDefinition;
class StandardDocumentUnit;
class StandardFieldDefinition;
class StandardNormativeRangeLink;
class StandardPackedSlot;
class StandardPacketDefinition;
class StandardReviewedLink;
class StandardSemanticPosition;
class StandardSemanticSet;
class StandardStatedBitRange;
class StandardStructureSet;
class StandardTableCandidate;
class StandardUnresolvedLabel;
class StandardUnresolvedWord;
class StandardValueSegment;
class StandardWordAssociation;

/** @brief Version of the shape of a serialized definition. */

#define STANDARD_SEMANTIC_SEMANTIC_SCHEMA_VERSION 7

/**
 * @brief Version of the promotion model: what becomes a field, where, in what role.
 *
 * It is bound into a reviewer's evidence, so a change here expires every
 * approval and must mean the promotion model itself moved.
 */

#define STANDARD_SEMANTIC_SEMANTIC_MODEL_VERSION "prose-linked-bitfields-v2"

/**
 * @brief Version of the decision model a reviewer is bound to.
 *
 * It is written into review evidence, so moving it expires every approval in
 * the store.
 */

#define STANDARD_SEMANTIC_APPROVAL_SCHEMA_VERSION 2

/** @brief Width of one word unless a caller says otherwise. */

#define STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH

/**
 * @brief Warning of a position measured against a piece of a ruler.
 *
 * A bit number measured against a piece of a ruler is a bit number in that
 * piece's numbering, which need not be the document's.
 */

#define STANDARD_SEMANTIC_PARTIAL_RULER_WARNING \
	"position measured against a ruler that is not a whole one"

/** @brief Warning of a definition whose ruler is not a whole one. */

#define STANDARD_SEMANTIC_RULER_FRAGMENTED "RULER_FRAGMENTED"

/**
 * @brief Gives the verdicts that approve a promotion.
 *
 * @return "PASS" and "ACCEPTABLE_WARNING"; shared, never modified.
 */

const Strv *standard_semantic_approving_verdicts(void);

/**
 * @brief Gives the pattern of a reviewer name that is an assistant's.
 *
 * A review recorded by the assistant is evidence for a person, never a
 * substitute for one: these identities can never approve a promotion. The
 * pattern is anchored at the start and ignores case.
 *
 * @return The compiled pattern; shared, never modified.
 */

const Re *standard_semantic_assistant_identity(void);

/** @brief Direction the ruler's numbers run in. */

enum bit_order {
	BIT_ORDER_MSB_TO_LSB,
	BIT_ORDER_LSB_TO_MSB,
	BIT_ORDER_UNKNOWN,
};

/**
 * @brief Gives the serialized name of a bit order.
 *
 * @param order  Bit order.
 * @return "MSB_TO_LSB", "LSB_TO_MSB" or "UNKNOWN".
 */

const char *bit_order_str(enum bit_order order);

/** @brief What an operator decided a geometric span actually is. */

enum span_role {
	SPAN_ROLE_FIELD,
	SPAN_ROLE_RESERVED,
	SPAN_ROLE_STRUCTURAL_LABEL,
	SPAN_ROLE_ROW_LABEL,
	SPAN_ROLE_IGNORE,
	SPAN_ROLE_UNKNOWN,
};

/**
 * @brief Gives the serialized name of a span role.
 *
 * @param role  Span role.
 * @return The role's name, spelled as its enumerator without the prefix.
 */

const char *span_role_str(enum span_role role);

/**
 * @brief Reads a span role from its serialized name.
 *
 * @param text  Name of a role; NULL names none.
 * @param role  Receives the role; may be NULL when only the test is wanted.
 * @return true when @p text names a role.
 */

bool span_role_parse(const char *text, enum span_role *role);

/** @brief The roles that become a field of a definition: FIELD and RESERVED. */

extern const enum span_role standard_semantic_promoting_roles[2];

/** @brief What a promoted field is. */

enum semantic_role {
	SEMANTIC_ROLE_FIELD,
	SEMANTIC_ROLE_RESERVED,
};

/**
 * @brief Gives the serialized name of a semantic role.
 *
 * @param role  Semantic role.
 * @return "FIELD" or "RESERVED".
 */

const char *semantic_role_str(enum semantic_role role);

/**
 * @brief Where a field's msb and lsb actually came from, strongest first.
 *
 * STATED_RANGE is the diagram's own label. VALUE_LOCAL_PROJECTION is also the
 * diagram's own label, but one that states its bits inside a wider value: the
 * word-local position was derived from a proven pairing.
 * NORMATIVE_SUBFIELD_PROJECTION is a label that numbers its own bits from
 * zero, placed by a rule saying which half of the word they are.
 * NORMATIVE_PROSE_RANGE is a rule elsewhere in the text that names the field
 * and gives its bits; it is kept distinct so an audit can always see the bits
 * did not come from the diagram.
 */

enum position_source {
	POSITION_SOURCE_STATED_RANGE,
	POSITION_SOURCE_VALUE_LOCAL_PROJECTION,
	POSITION_SOURCE_NORMATIVE_SUBFIELD_PROJECTION,
	POSITION_SOURCE_NORMATIVE_PROSE_RANGE,
	POSITION_SOURCE_GEOMETRIC_RULER,
	POSITION_SOURCE_UNKNOWN,
};

/**
 * @brief Gives the serialized name of a position source.
 *
 * @param source  Position source.
 * @return The source's name, spelled as its enumerator without the prefix.
 */

const char *position_source_str(enum position_source source);

/** @brief Whether every span a reviewer called a field resolved to a position. */

enum definition_completeness {
	DEFINITION_COMPLETENESS_COMPLETE,
	DEFINITION_COMPLETENESS_PARTIAL,
};

/**
 * @brief Gives the serialized name of a resolution completeness.
 *
 * @param completeness  Completeness.
 * @return "COMPLETE" or "PARTIAL".
 */

const char *definition_completeness_str(enum definition_completeness completeness);

/**
 * @brief Whether the definition describes the words it covers, or only part of them.
 *
 * Resolution completeness asks whether everything a reviewer classified got a
 * position. This is the stronger question: a word can resolve every candidate
 * it has and still leave bits to a field the diagram names but never
 * positions.
 */

enum structural_completeness {
	STRUCTURAL_COMPLETENESS_STRUCTURALLY_COMPLETE,
	STRUCTURAL_COMPLETENESS_STRUCTURALLY_INCOMPLETE,
};

/**
 * @brief Gives the serialized name of a structural completeness.
 *
 * @param completeness  Completeness.
 * @return "STRUCTURALLY_COMPLETE" or "STRUCTURALLY_INCOMPLETE".
 */

const char *structural_completeness_str(enum structural_completeness completeness);

/**
 * @brief Why a label the diagram names carries no position.
 *
 * A label stating bits of a wider value is understood and deferred; a label
 * stating nothing is not understood at all. Those are different facts about
 * the document.
 */

enum unresolved_cause {
	UNRESOLVED_CAUSE_NO_DETERMINISTIC_RANGE,
	UNRESOLVED_CAUSE_VALUE_LOCAL_DEFERRED,
};

/**
 * @brief Gives the serialized name of an unresolved cause.
 *
 * @param cause  Cause.
 * @return "NO_DETERMINISTIC_RANGE" or "VALUE_LOCAL_DEFERRED".
 */

const char *unresolved_cause_str(enum unresolved_cause cause);

/**
 * @brief Raised when an approval or a definition is malformed or stale.
 *
 * Derives from RuntimeError.
 */

SP_EXC_DECLARE(StandardSemanticError);

/** @brief One person's decision about one candidate, tied to what they saw. */

class StandardBitfieldApproval {
public:
	const char *candidate_id;
	const char *verdict;
	const char *reviewer;
	const char *reviewed_at;
	const char *structure_fingerprint;
	Strv *span_roles;                /**< Span role names, one per candidate. */
	const char *packet_identity;               /**< NULL when the reviewer stated none. */
	const char *notes;                         /**< NULL when there are none. */
	int64_t schema_version;
	Vec *reviewed_links;             /**< StandardReviewedLink *. */
	const char *review_evidence_fingerprint;   /**< NULL in a record that bound none. */

	/**
	 * Which recorded decision this approval is, and the one it replaced.
	 * NULL in an approval taken before decisions were logged: absence
	 * means "written earlier", never "invalid".
	 */

	const char *event_id;
	const char *supersedes;

	/**
	 * @brief Creates an empty approval.
	 *
	 * The caller fills the fields in, then calls
	 * StandardBitfieldApproval::validate() before using the approval.
	 *
	 * @return A zeroed approval with no span role, no reviewed link and the
	 *         schema version STANDARD_SEMANTIC_APPROVAL_SCHEMA_VERSION.
	 */

	static StandardBitfieldApproval *create();

	/**
	 * @brief Checks an approval as its construction requires.
	 *
	 * @return 0 when the approval is well formed; -1 with a pending error otherwise.
	 * @exception StandardSemanticError when the candidate id or the structure
	 *            fingerprint is malformed, the verdict or a span role is unknown,
	 *            the reviewer is missing or is an assistant identity, the schema
	 *            version is newer than this build, or a link is reviewed twice.
	 */

	int validate() const;

	/**
	 * @brief Tells whether the verdict approves the promotion.
	 *
	 * @return true when the verdict is one of standard_semantic_approving_verdicts().
	 */

	bool approves() const;

	/**
	 * @brief Serializes an approval.
	 *
	 * @return A dict with one key per field, in declaration order; the reviewed
	 *         links are serialized too.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Reads an approval back from its serialized form, and validates it.
	 *
	 * A record written before links existed has no "schema_version" and reads as
	 * version 1 with no reviewed link. Empty optional strings read as absent.
	 *
	 * @param raw  Dict written by StandardBitfieldApproval::to_val().
	 * @return The approval; NULL with a pending error on failure.
	 * @exception StandardSemanticError when a required key is missing, a value
	 *            has the wrong type, a reviewed link is malformed, or the
	 *            approval does not validate.
	 */

	static StandardBitfieldApproval *from_val(const sp_val *raw);
};

/**
 * @brief Gives the links the reviewer accepted.
 *
 * @param self  Approval.
 * @return Vector of StandardReviewedLink *, in review order.
 */

Vec *
standard_bitfield_approval_accepted_links(const StandardBitfieldApproval *self);

/**
 * @brief Finds the reviewer's decision about the link positioning one cell.
 *
 * @param self     Approval.
 * @param cell_id  Cell a link positions.
 * @return The first reviewed link targeting the cell; NULL when the approval
 *         reviews none.
 */

StandardReviewedLink *
standard_bitfield_approval_reviewed(const StandardBitfieldApproval *self,
				    const char *cell_id);

/**
 * @brief One promoted field: its name, its word and its bits.
 *
 * `msb` and `lsb` are always in the physical word, because that is what
 * coverage, overlap and completeness are computed in. `declared_msb` and
 * `declared_lsb` are what the label actually says. For every ordinary field
 * the two are the same; for a projected half of a wider value they are not.
 *
 * A packing group is not a value group. Its members share a physical word and
 * nothing else: each stays its own quantity of its own width.
 */

class StandardFieldDefinition {
public:
	const char *field_id;
	const char *label;
	const char *display_label;
	const char *normalized_identifier;
	enum semantic_role semantic_role;
	sp_val *word_index;                    /**< Int, or NULL when the word has no number. */
	int64_t msb;
	int64_t lsb;
	int64_t width;
	sp_val *covered_bit_labels;            /**< List of int. */
	Strv *source_cell_ids;
	Strv *supporting_source_ids;
	Strv *provenance_grades;
	const char *word_label;                /**< NULL when the word has no label. */
	enum association_source word_association_source;
	const char *normative_source_id;       /**< NULL unless a rule positioned the field. */
	const char *normative_link_fingerprint;
	enum position_source position_source;
	const char *stated_range_text;         /**< NULL unless the label states a range. */
	const char *stated_range_syntax;
	bool geometry_conflict;
	sp_val *geometry_msb;                  /**< Int, or NULL when nothing was measured. */
	sp_val *geometry_lsb;
	enum coordinate_domain coordinate_domain;
	sp_val *declared_msb;                  /**< Int, or NULL. */
	sp_val *declared_lsb;
	const char *value_group_id;            /**< NULL outside a multi-word value. */
	sp_val *value_width;                   /**< Int, or NULL. */
	sp_val *segment_index;                 /**< Int, or NULL. */
	sp_val *segment_count;                 /**< Int, or NULL. */
	const char *projection_source;
	const char *packing_group_id;          /**< NULL outside a packed word. */
	const char *packing_slot;
	const char *projection_reference;
	Strv *warnings;

	/**
	 * @brief Creates an empty field definition.
	 *
	 * @return A zeroed field with empty lists, a word association from the
	 *         geometric row, a position from the geometric ruler and word-local
	 *         coordinates.
	 */

	static StandardFieldDefinition *create();

	/**
	 * @brief Tells whether the field's own label states bits in value coordinates.
	 *
	 * @return true when the coordinate domain is value-local.
	 */

	bool value_local() const;

	/**
	 * @brief Serializes a field definition.
	 *
	 * @return A dict with one key per field, in declaration order, enums by name.
	 */

	sp_val *to_val() const;
};

/** @brief One named label the diagram never positions, and why it could not be. */

class StandardUnresolvedLabel {
public:
	const char *label;
	const char *cell_id;
	enum unresolved_cause cause;
	sp_val *declared_msb;   /**< Int, or NULL when the label states no range. */
	sp_val *declared_lsb;

	/**
	 * @brief Creates an empty unresolved label.
	 *
	 * @return A zeroed label with no declared range.
	 */

	static StandardUnresolvedLabel *create();

	/**
	 * @brief Serializes an unresolved label.
	 *
	 * @return A dict with one key per field, the cause by name.
	 */

	sp_val *to_val() const;
};

/**
 * @brief A word of the diagram a definition does not describe, and why.
 *
 * It carries no bits and never becomes a field. Its job is to stop a word
 * disappearing: without it a definition could omit a word and still call
 * itself whole.
 */

class StandardUnresolvedWord {
public:
	sp_val *word_index;                      /**< Int, or NULL when the word has no number. */
	const char *word_label;                  /**< NULL when the word has no label. */
	Strv *unpositioned_labels;
	Strv *supporting_source_ids;
	int64_t field_count;

	/**
	 * The same labels as `unpositioned_labels`, with the reason each one
	 * is here: StandardUnresolvedLabel *.
	 */

	Vec *unresolved_labels;

	/**
	 * @brief Creates an empty unresolved word.
	 *
	 * @return A zeroed word with empty lists.
	 */

	static StandardUnresolvedWord *create();

	/**
	 * @brief Gives the distinct causes of a word's unresolved labels.
	 *
	 * @return The cause names, sorted.
	 */

	Strv *causes() const;

	/**
	 * @brief Serializes an unresolved word.
	 *
	 * @return A dict with one key per field, then "causes".
	 */

	sp_val *to_val() const;
};

/** @brief One approved bitfield: its fields, and what it rests on. */

class StandardBitfieldDefinition {
public:
	int64_t schema_version;
	const char *definition_id;
	const char *standard_id;
	const char *revision;
	const char *corpus_fingerprint;
	const char *layout_fingerprint;
	const char *structure_fingerprint;
	const char *semantic_model_version;
	const char *source_bitfield_candidate_id;
	const char *source_table_id;
	sp_val *pages;                           /**< List of int. */
	enum bit_order bit_order;
	sp_val *visible_bit_labels;              /**< List of int. */
	Vec *fields;                   /**< StandardFieldDefinition *. */
	Strv *supporting_source_ids;
	const char *approved_by;
	const char *approved_at;
	const char *approval_verdict;
	const char *provenance_status;
	enum definition_completeness completeness;
	enum structural_completeness structural_completeness;
	Vec *unresolved_words;         /**< StandardUnresolvedWord *. */
	int64_t unresolved_field_count;
	Strv *warnings;
	const char *semantic_fingerprint;

	/**
	 * @brief Creates an empty bitfield definition.
	 *
	 * @return A zeroed definition with empty lists, complete in both senses, and
	 *         an empty semantic fingerprint.
	 */

	static StandardBitfieldDefinition *create();

	/**
	 * @brief Serializes a bitfield definition.
	 *
	 * @return A dict with one key per field, in declaration order, enums by name
	 *         and nested definitions serialized.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Bitfields a reviewer said make one packet.
 *
 * Only built when a reviewer stated the packet identity explicitly.
 */

class StandardPacketDefinition {
public:
	int64_t schema_version;
	const char *packet_id;
	const char *standard_id;
	const char *revision;
	const char *identity;
	Strv *bitfield_definition_ids;
	Strv *supporting_source_ids;
	const char *approved_by;
	const char *approved_at;

	/**
	 * @brief Creates an empty packet definition.
	 *
	 * @return A zeroed packet with empty lists.
	 */

	static StandardPacketDefinition *create();

	/**
	 * @brief Serializes a packet definition.
	 *
	 * @return A dict with one key per field, in declaration order.
	 */

	sp_val *to_val() const;
};

/** @brief Everything promoted from one structure set, and everything refused. */

class StandardSemanticSet {
public:
	Vec *bitfields;   /**< StandardBitfieldDefinition *. */
	Vec *packets;     /**< StandardPacketDefinition *. */
	sp_val *blocked;            /**< List of {"candidate_id", "reason", "detail"} dicts. */

	/**
	 * @brief Creates an empty semantic set.
	 *
	 * @return A set with no bitfield, no packet and nothing blocked.
	 */

	static StandardSemanticSet *create();

	/**
	 * @brief Serializes a semantic set.
	 *
	 * @return A dict with "bitfields", "packets" and "blocked".
	 */

	sp_val *to_val() const;
};

/**
 * @brief Identifies a semantic set by its content.
 *
 * @param semantics  Semantic set.
 * @return SHA-256, in hex, of the canonical JSON of the schema version, the
 *         model version, the bitfields and the packets.
 */

char *standard_semantic_semantic_fingerprint(const StandardSemanticSet *semantics);

/**
 * @brief Reads the ordering off the ruler itself, never assuming left is the msb.
 *
 * @param labels  List of int: the visible ruler labels, left to right.
 * @return MSB_TO_LSB when every step is -1, LSB_TO_MSB when every step is +1,
 *         UNKNOWN otherwise or with fewer than two labels.
 */

enum bit_order standard_semantic_bit_order_of(const sp_val *labels);

/**
 * @brief Describes one unpositioned label, with the reason it has no position.
 *
 * A label whose range parses but names bits of a wider value is understood
 * and deferred. A label with no usable range at all is not understood.
 *
 * @param cell          Cell dict with "text" and "cell_id".
 * @param ruler_labels  List of int: the visible ruler labels.
 * @param word_width    Width of one word; STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH
 *                      by default.
 * @return The unresolved label; NULL with a pending error on failure.
 * @exception KeyError when the cell lacks "text" or "cell_id".
 */

StandardUnresolvedLabel *standard_semantic_unresolved_label_of(const sp_val *cell,
									 const sp_val *ruler_labels,
									 int64_t word_width);

/** @brief One field's resolved position, and the authority that resolved it. */

class StandardSemanticPosition {
public:
	int64_t msb;
	int64_t lsb;
	sp_val *covered;                           /**< List of int: the bits, ascending. */
	enum position_source source;
	StandardStatedBitRange *stated;  /**< The label's own range, or NULL. */
	sp_val *geometry_msb;                      /**< Int, or NULL when nothing was measured. */
	sp_val *geometry_lsb;
	Strv *warnings;

	/**
	 * What the label declares: the same as `msb` and `lsb` everywhere
	 * except a projected half of a wider value. Int, or NULL.
	 */

	sp_val *declared_msb;
	sp_val *declared_lsb;

	/**
	 * @brief Gives the number of bits of a position.
	 *
	 * @return msb - lsb + 1.
	 */

	int64_t width() const;

	/**
	 * @brief Gives the bits the label declares.
	 *
	 * @param msb   Receives the declared msb, or the physical one when none is declared.
	 * @param lsb   Receives the declared lsb, or the physical one when none is declared.
	 */

	void declared(int64_t *msb, int64_t *lsb) const;
};

/** @brief Options of standard_semantic_resolve_position(). A zeroed struct holds the defaults. */

struct standard_semantic_resolve_position_opts {
	int64_t word_width;   /**< 0: STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH. */

	/** The accepted rule that positions this field from outside the diagram, or NULL. */

	const StandardNormativeRangeLink *prose;

	/** The proven half of a wider value this cell states, or NULL. */

	const StandardValueSegment *segment;

	/** The half of a packed word a rule gives this cell, or NULL. */

	const StandardPackedSlot *packed;
};

/**
 * @brief Finds where one span's bits are, preferring what the document says outright.
 *
 * A stated range and a measurement are never combined: if the label states a
 * range, that range is the answer and the measurement becomes an audit note.
 *
 * @param text            Cell text, the normative label.
 * @param cell_id         Identifier of the cell.
 * @param source_ids      Canonical sources the cell cites.
 * @param provenance      Provenance grade of the cell.
 * @param covered_labels  List of int: ruler labels the span covers.
 * @param ruler_labels    List of int: the visible ruler labels.
 * @param opts            Options; NULL for the defaults.
 * @param why             Receives the reason the position could not be
 *                        resolved, "" when it was.
 * @param blocking        Receives whether that reason should block the whole
 *                        candidate instead of leaving one field out.
 * @return The position; NULL when it could not be resolved. NULL is also the
 *         error sentinel: test sp_err().
 */

StandardSemanticPosition *
standard_semantic_resolve_position(const char *text, const char *cell_id,
				   const Strv *source_ids, const char *provenance,
				   const sp_val *covered_labels, const sp_val *ruler_labels,
				   const struct standard_semantic_resolve_position_opts *opts,
				   const char **why, bool *blocking);

/** @brief Options of standard_semantic_promote_bitfield(). A zeroed struct holds the defaults. */

struct standard_semantic_promote_bitfield_opts {
	int64_t word_width;                  /**< 0: STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH. */
	const sp_val *words;                 /**< List of the page's word-box dicts; NULL: none. */

	/** Cell id to StandardNormativeRangeLink *; NULL: none. */

	const Map *prose_links;
	const Map *packed_slots;   /**< Cell id to StandardPackedSlot *. */
};

/**
 * @brief Turns one reviewed candidate into a definition, or says why it cannot be.
 *
 * Refused without a human approval that approves, was recorded against this
 * geometry, classifies every diagram field candidate, reviews every normative
 * link on offer and still matches the evidence the reviewer was shown.
 * Refused too when provenance is unresolved, the bit order is ambiguous, a
 * field belongs to no resolvable word, or fields overlap within a word.
 *
 * @param candidate              Bitfield candidate to promote.
 * @param table                  Table the candidate was read from.
 * @param approval               The reviewer's decision; NULL when none is recorded.
 * @param standard_id            Identifier of the standard.
 * @param revision               Revision of the standard.
 * @param corpus_fingerprint     Fingerprint of the current corpus.
 * @param layout_fingerprint     Fingerprint of the current layout.
 * @param structure_fingerprint  Fingerprint of the current structures.
 * @param opts                   Options; NULL for the defaults.
 * @param blocked                Receives {"candidate_id", "reason", "detail"}
 *                               when the candidate is refused, NULL otherwise.
 * @return The definition; NULL when the candidate is refused, and then
 *         @p blocked says why. NULL with @p blocked left NULL is the error
 *         sentinel: test sp_err().
 */

StandardBitfieldDefinition *
standard_semantic_promote_bitfield(const StandardBitfieldCandidate *candidate,
				   const StandardTableCandidate *table,
				   const StandardBitfieldApproval *approval,
				   const char *standard_id, const char *revision,
				   const char *corpus_fingerprint, const char *layout_fingerprint,
				   const char *structure_fingerprint,
				   const struct standard_semantic_promote_bitfield_opts *opts,
				   sp_val **blocked);

/**
 * @brief Gives exactly what a reviewer decided, in one canonical form.
 *
 * It binds the candidate and the geometry it was read from, the field
 * candidates in the order they were shown, the canonical text of the cell
 * each one is, the role given to each, the word each was assigned, and for
 * every normative link the decision plus the facts it rested on.
 *
 * The text is the cell's canonical text from the geometry store, never a
 * label derived from it: a derived label is presentation, and binding it
 * would expire every approval the moment the derivation improved. Provenance
 * grades, warnings, recommendations and rendering are outside it for the same
 * reason.
 *
 * A candidate whose bits were projected from value coordinates, or placed in
 * a packed word by a rule, also binds that projection; the key is written
 * only where such a projection exists.
 *
 * @param candidate_id           Identifier of the bitfield candidate.
 * @param structure_fingerprint  Fingerprint of the structures it was read from.
 * @param table                  Table payload (dict) with its "rows" and their "cells".
 * @param originals              Vector of FieldCandidate *, in the
 *                               order they were shown.
 * @param roles                  Role given to each of @p originals.
 * @param associations           Cell id to StandardWordAssociation *.
 * @param reviewed_links         Vector of StandardReviewedLink *.
 * @param value_segments         Cell id to StandardValueSegment *;
 *                               NULL reads as empty.
 * @param packed_slots           Cell id to StandardPackedSlot *; NULL
 *                               reads as empty.
 * @return A dict with "model", "approval_schema", "candidate", "structure",
 *         "candidates" and "links"; NULL with a pending error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

sp_val *standard_semantic_review_evidence(const char *candidate_id,
					  const char *structure_fingerprint, const sp_val *table,
					  const Vec *originals,
					  const Strv *roles,
					  const Map *associations,
					  const Vec *reviewed_links,
					  const Map *value_segments,
					  const Map *packed_slots);

/**
 * @brief Gives the hash of the one canonical evidence payload.
 *
 * Takes the arguments of standard_semantic_review_evidence().
 *
 * @param candidate_id           Identifier of the bitfield candidate.
 * @param structure_fingerprint  Fingerprint of the structures it was read from.
 * @param table                  Table payload (dict).
 * @param originals              Vector of FieldCandidate *.
 * @param roles                  Role given to each of @p originals.
 * @param associations           Cell id to StandardWordAssociation *.
 * @param reviewed_links         Vector of StandardReviewedLink *.
 * @param value_segments         Cell id to StandardValueSegment *, or NULL.
 * @param packed_slots           Cell id to StandardPackedSlot *, or NULL.
 * @return SHA-256, in hex, of the canonical JSON of the evidence; NULL with a
 *         pending error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

char *standard_semantic_review_evidence_fingerprint(const char *candidate_id,
						    const char *structure_fingerprint,
						    const sp_val *table,
						    const Vec *originals,
						    const Strv *roles,
						    const Map *associations,
						    const Vec *reviewed_links,
						    const Map *value_segments,
						    const Map *packed_slots);

/**
 * @brief Finds where a word's two packed 16-bit quantities sit, when a rule says so.
 *
 * The sections consulted are the ones the diagram's own cells cite, and only
 * those. Where more than one applies they must agree: a disagreement is the
 * document contradicting itself and yields nothing.
 *
 * Promotion, approval counting and serving all ask here, in the serialized
 * form: a caller holding the structure objects passes what they serialize to.
 *
 * @param candidate   Bitfield candidate payload (dict).
 * @param table       Table payload (dict) with its "rows" and their "cells".
 * @param units       Vector of StandardDocumentUnit *; NULL or empty
 *                    yields nothing.
 * @param word_width  Width of one word; STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH
 *                    by default.
 * @return Map of cell id to StandardPackedSlot *, possibly empty;
 *         NULL with a pending error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

Map *standard_semantic_packed_slots_for(const sp_val *candidate, const sp_val *table,
						  const Vec *units,
						  int64_t word_width);

/**
 * @brief Finds the rules that position a field this diagram names but never places.
 *
 * A label a proven word pair already positions is not offered as a target,
 * and only the sections the diagram itself cites are consulted.
 *
 * @param candidate   Bitfield candidate.
 * @param table       Table the candidate was read from.
 * @param units       Vector of StandardDocumentUnit *; NULL or empty
 *                    yields nothing.
 * @param layout      Layout artifact (dict) the page's words are read from;
 *                    NULL when there is none.
 * @param word_width  Width of one word; STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH
 *                    by default.
 * @return Map of target cell id to StandardNormativeRangeLink *,
 *         possibly empty; NULL with a pending error on failure.
 */

Map *
standard_semantic_normative_links_for(const StandardBitfieldCandidate *candidate,
				      const StandardTableCandidate *table,
				      const Vec *units, const sp_val *layout,
				      int64_t word_width);

/**
 * @brief Promotes every candidate a person approved, and records why the rest were not.
 *
 * Definitions whose approval states a packet identity are then grouped into
 * packets, by identity.
 *
 * @param structures             Structure set holding the tables and the candidates.
 * @param approvals              Candidate id to StandardBitfieldApproval *.
 * @param standard_id            Identifier of the standard.
 * @param revision               Revision of the standard.
 * @param corpus_fingerprint     Fingerprint of the current corpus.
 * @param layout_fingerprint     Fingerprint of the current layout.
 * @param structure_fingerprint  Fingerprint of the current structures.
 * @param layout                 Layout artifact (dict); NULL when there is none.
 * @param units                  Vector of StandardDocumentUnit *;
 *                               NULL reads as empty.
 * @return The semantic set; NULL with a pending error on failure.
 */

StandardSemanticSet *
standard_semantic_build_semantics(const StandardStructureSet *structures,
				  const Map *approvals, const char *standard_id,
				  const char *revision, const char *corpus_fingerprint,
				  const char *layout_fingerprint, const char *structure_fingerprint,
				  const sp_val *layout, const Vec *units);

/**
 * @brief Checks the structural integrity of the definitions.
 *
 * Not implementation compliance: only that every definition pins the current
 * fingerprints, names a known candidate, has a bit order and a human
 * approver, and that its fields are consistent, sourced, on the ruler when
 * measured, in a resolvable word and free of overlap within a word.
 *
 * @param semantics              Semantic set to check.
 * @param structures             Structure set the definitions came from.
 * @param source_ids             Every canonical source id of the corpus.
 * @param corpus_fingerprint     Fingerprint of the current corpus.
 * @param layout_fingerprint     Fingerprint of the current layout.
 * @param structure_fingerprint  Fingerprint of the current structures.
 * @return 0 when the set is sound; -1 with a pending error otherwise.
 * @exception StandardSemanticError naming the first inconsistency found.
 */

int standard_semantic_validate_semantics(const StandardSemanticSet *semantics,
					 const StandardStructureSet *structures,
					 const Set *source_ids,
					 const char *corpus_fingerprint,
					 const char *layout_fingerprint,
					 const char *structure_fingerprint);

#endif
