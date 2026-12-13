/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Read-only access to the reviewed structures a person actually approved.
 *
 * Everything upstream proposes; a human disposes; this module hands back
 * what was disposed of, and nothing else. It never builds a definition, so
 * an unapproved candidate has no route through here, and it never fills a
 * gap, so a structure that describes half a word says so.
 */

#include <common/sp.h>
#include <common/sp_re.h>

#include <client/standard/standard_prose_range.h>
#include <client/standard/standard_semantic.h>
#include <client/standard/standard_semantic_store.h>
#include <client/standard/standard_store.h>
#include <client/standard/standard_structure.h>
#include <client/standard/standard_structure_access.h>
#include <client/standard/standard_structure_store.h>
#include <client/standard/standard_value_pair.h>
#include <client/standard/standard_word_association.h>

SP_EXC_DEFINE(StructureAccessError, RuntimeError);

/* A well-formed identifier: the shape the tool itself hands out. */

static const char *const DEFINITION_ID = "^bfd-[0-9a-f]{16}$";
static const char *const CANDIDATE_ID = "^bit-[0-9a-f]{16}$";

/*
 * A short label is what a reviewer read; a paragraph is what standard.fetch
 * is for, under its own controls.
 */

#define MAX_LABEL_CHARS 80

/**
 * @brief Raises a StructureAccessError.
 *
 * @param reason    One of the refusal constants.
 * @param detail    What happened; NULL or "" to use the reason as the message.
 * @param recovery  What the caller can do instead, a dict; may be NULL.
 * @return Always NULL, with the error pending.
 */

void *structure_access_error_new(const char *reason, const char *detail,
				 const sp_val *recovery)
{
	const char *message = !sp_empty(detail) ? detail : reason;
	sp_val *payload = spv_dict_of("reason", spv_str(reason),
				      "detail", spv_str(message),
				      "recovery", recovery ? spv_copy(recovery) : spv_dict(),
				      NULL);

	return sp_raise_with(&StructureAccessError, payload, "%s", message);
}

/**
 * @brief A refusal as the data a caller is answered with.
 *
 * @param payload  Payload of a StructureAccessError, as sp_err_payload() gives it.
 * @return A dict with "error" and "detail", plus "recovery" when there is one.
 */

sp_val *structure_access_error_to_val(const sp_val *payload)
{
	sp_val *found = spv_dict_of("error", spv_get(payload, "reason"),
				    "detail", spv_get(payload, "detail"), NULL);
	sp_val *recovery = spv_get(payload, "recovery");

	if (spv_truthy(recovery))
		spv_set(found, "recovery", recovery);

	return found;
}

/**
 * @brief A required key of a dict, raising KeyError when it is absent.
 *
 * Does nothing when an error is already pending, so that a run of lookups
 * reports the first missing key and is checked once.
 *
 * @param item  The dict.
 * @param key   The key.
 * @return The value; NULL when absent, null, or an error is pending.
 */

static sp_val *req(const sp_val *item, const char *key)
{
	if (sp_err())
		return NULL;

	if (!spv_has(item, key)) {
		sp_raise(&KeyError, "%s", sp_repr(key));
		return NULL;
	}

	return spv_get(item, key);
}

/**
 * @brief An optional key of a dict, with a default.
 *
 * @param item  The dict.
 * @param key   The key.
 * @param dflt  Returned when the key is absent.
 * @return The value.
 */

static sp_val *get_or(const sp_val *item, const char *key, sp_val *dflt)
{
	return spv_has(item, key) ? spv_get(item, key) : dflt;
}

/**
 * @brief A copy of a stored list, or an empty list for anything else.
 *
 * @param value  The stored value.
 * @return The list.
 */

static sp_val *list_of(const sp_val *value)
{
	return spv_is_list(value) ? spv_copy(value) : spv_list();
}

/**
 * @brief The text of a value, cut to the label limit in characters.
 *
 * @param value  The value.
 * @return The text.
 */

static sp_val *label_of(const sp_val *value)
{
	const char *text = spv_is_str(value) ? spv_as_str(value) :
			   spv_is_none(value) ? "None" : spv_to_str(value);

	return spv_str(sp_cpslice(text, 0, MAX_LABEL_CHARS));
}

/**
 * @brief The key a word index is grouped under: its literal form.
 *
 * @param index  An int, or null.
 * @return "None" for null, the number otherwise.
 */

static char *index_key(const sp_val *index)
{
	return spv_is_none(index) ? sp_strdup("None") : spv_repr(index);
}

/**
 * @brief Orders ints ascending.
 *
 * @param a    First value, an int sp_val.
 * @param b    Second value.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_value(const void *a, const void *b, void *ctx)
{
	return spv_cmp(static_cast<const sp_val*>(a), static_cast<const sp_val*>(b));
}

/**
 * @brief Contiguous runs as [msb, lsb] pairs, high first, for a compact answer.
 *
 * @param bits  Bit positions, each at most once.
 * @return A list of two-int lists.
 */

static sp_val *ranges(const struct sp_set *bits)
{
	struct sp_strv *items = sp_set_items(bits);
	sp_val *ordered = spv_list(), *found = spv_list(), *value;
	int64_t *lows = static_cast<int64_t*>(sp_alloc_atomic(sizeof(int64_t) * (items->len + 1)));
	int64_t *highs = static_cast<int64_t*>(sp_alloc_atomic(sizeof(int64_t) * (items->len + 1)));
	size_t i, runs = 0;

	for (i = 0; i < items->len; i++)
		spv_append(ordered, spv_int(sp_to_int(items->items[i])));

	spv_sort(ordered, by_value, NULL);

	SPV_LIST_FOREACH(ordered, value) {
		int64_t bit = spv_as_int(value, 0);

		if (runs && bit == highs[runs - 1] + 1) {
			highs[runs - 1] = bit;
		} else {
			lows[runs] = bit;
			highs[runs] = bit;
			runs++;
		}
	}

	for (i = runs; i > 0; i--)
		spv_append(found, spv_list_of(2, spv_int(highs[i - 1]), spv_int(lows[i - 1])));

	return found;
}

/**
 * @brief One field, with its two provenance paths kept apart.
 *
 * canonical_source_ids cite the cell the label was read from. A position
 * taken from a rule elsewhere also names that rule, separately, so a reader
 * can tell where the bits came from rather than inheriting one flat list.
 *
 * @param field  The stored field.
 * @return The rendered field; NULL with a pending error on failure.
 * @exception KeyError when a required key is missing.
 */

static sp_val *render_field(const sp_val *field)
{
	sp_val *msb = req(field, "msb"), *lsb = req(field, "lsb"), *rendered;

	rendered = spv_dict_of(
		"field_id", req(field, "field_id"),
		"word_index", req(field, "word_index"),
		"word_label", spv_get(field, "word_label"),
		"word_association_source", req(field, "word_association_source"),
		"normative_label", label_of(req(field, "label")),
		"display_label", label_of(req(field, "display_label")),
		"semantic_role", req(field, "semantic_role"),

		/*
		 * The physical word is what coverage is computed in and what a
		 * decoder needs; declared_* is what the label literally says.
		 * For a projected half of a wider value the two differ.
		 */

		"msb", msb, "lsb", lsb, "width", req(field, "width"),
		"coordinate_domain", get_or(field, "coordinate_domain", spv_str("WORD_LOCAL")),
		"declared_msb", get_or(field, "declared_msb", msb),
		"declared_lsb", get_or(field, "declared_lsb", lsb),
		"value_group_id", spv_get(field, "value_group_id"),
		"value_width", spv_get(field, "value_width"),
		"segment_index", spv_get(field, "segment_index"),
		"segment_count", spv_get(field, "segment_count"),

		/*
		 * A packing group shares a word; a value group composes one
		 * value. A caller must tell them apart without reading names.
		 */

		"packing_group_id", spv_get(field, "packing_group_id"),
		"packing_slot", spv_get(field, "packing_slot"),
		"projection_source", spv_get(field, "projection_source"),
		"projection_reference", spv_get(field, "projection_reference"),
		"position_source", req(field, "position_source"),
		"stated_range_text", spv_get(field, "stated_range_text"),
		"provenance_grades", list_of(req(field, "provenance_grades")),
		"source_cell_ids", list_of(req(field, "source_cell_ids")),
		"canonical_source_ids", list_of(req(field, "supporting_source_ids")),
		"normative_source_id", spv_get(field, "normative_source_id"),
		"normative_link_fingerprint", spv_get(field, "normative_link_fingerprint"),
		"warnings", list_of(get_or(field, "warnings", spv_list())),
		NULL);
	SP_PROPAGATE(NULL);

	return rendered;
}

/**
 * @brief The fields of a definition grouped by one of their keys, groups sorted.
 *
 * @param fields  The stored fields.
 * @param key     "packing_group_id" or "value_group_id"; fields without one are left out.
 * @param groups  Receives the group names, sorted.
 * @return Group name -> list of fields (sp_val *), in field order.
 */

static struct sp_map *group_fields(const sp_val *fields, const char *key,
				   struct sp_strv **groups)
{
	struct sp_map *by_group = sp_map_new();
	sp_val *field;

	SPV_LIST_FOREACH(fields, field) {
		sp_val *group = spv_get(field, key);
		char *name;

		if (!spv_truthy(group))
			continue;

		name = spv_to_str(group);
		spv_append(static_cast<sp_val*>(sp_map_setdefault(by_group, name, spv_list())), field);
	}

	*groups = sp_map_keys(by_group);
	sp_strv_sort(*groups);

	return by_group;
}

/**
 * @brief Orders fields by their packing slot, an absent slot as "".
 *
 * @param a    First field.
 * @param b    Second field.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_packing_slot(const void *a, const void *b, void *ctx)
{
	sp_val *left = spv_get(static_cast<const sp_val*>(a), "packing_slot"), *right = spv_get(static_cast<const sp_val*>(b), "packing_slot");

	return spv_cmp(spv_truthy(left) ? left : spv_str(""),
		       spv_truthy(right) ? right : spv_str(""));
}

/**
 * @brief Orders fields by their segment index, an absent index as 0.
 *
 * @param a    First field.
 * @param b    Second field.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_segment_index(const void *a, const void *b, void *ctx)
{
	sp_val *left = spv_get(static_cast<const sp_val*>(a), "segment_index"), *right = spv_get(static_cast<const sp_val*>(b), "segment_index");

	return spv_cmp(spv_truthy(left) ? left : spv_int(0),
		       spv_truthy(right) ? right : spv_int(0));
}

/**
 * @brief The first truthy value of a key among members, or null.
 *
 * @param members  The fields.
 * @param key      The key.
 * @return The value, or NULL.
 */

static sp_val *first_truthy(const sp_val *members, const char *key)
{
	sp_val *member;

	SPV_LIST_FOREACH(members, member) {
		if (spv_truthy(spv_get(member, key)))
			return spv_get(member, key);
	}

	return NULL;
}

/**
 * @brief Every physical word shared by independent quantities, high slot first.
 *
 * @param fields  The stored fields.
 * @return A list of group dicts; NULL with a pending error on failure.
 * @exception KeyError when a member lacks a required key.
 */

static sp_val *packing_groups(const sp_val *fields)
{
	struct sp_strv *groups;
	struct sp_map *by_group = group_fields(fields, "packing_group_id", &groups);
	sp_val *found = spv_list();
	size_t i;

	for (i = 0; i < groups->len; i++) {
		sp_val *members = spv_copy(static_cast<const sp_val*>(sp_map_get(by_group, groups->items[i])));
		sp_val *ids = spv_list(), *rendered = spv_list(), *m;

		spv_sort(members, by_packing_slot, NULL);

		SPV_LIST_FOREACH(members, m) {
			spv_append(ids, req(m, "field_id"));
			spv_append(rendered, spv_dict_of(
				"field_id", req(m, "field_id"),
				"packing_slot", spv_get(m, "packing_slot"),
				"declared_msb", spv_get(m, "declared_msb"),
				"declared_lsb", spv_get(m, "declared_lsb"),
				"msb", req(m, "msb"), "lsb", req(m, "lsb"),
				"value_width", spv_get(m, "value_width"),
				"normative_source_id", spv_get(m, "normative_source_id"),
				"coordinate_domain", get_or(m, "coordinate_domain",
							    spv_str("WORD_LOCAL")),
				NULL));
		}

		spv_append(found, spv_dict_of(
			"semantic_kind", spv_str("INDEPENDENT_VALUES_SHARED_CONTAINER"),
			"interpretation", spv_str("these members are INDEPENDENT semantic values "
						  "that share one physical container; "
						  "physical_width is the container, not a combined "
						  "value; do not concatenate them"),
			"packing_group_id", spv_str(groups->items[i]),
			"physical_word_index", req(spv_at(members, 0), "word_index"),
			"physical_width", spv_int(32),
			"member_field_ids", ids,
			"projection_source", first_truthy(members, "projection_source"),
			"projection_reference", first_truthy(members, "projection_reference"),
			"members", rendered,
			NULL));
		SP_PROPAGATE(NULL);
	}

	return found;
}

/**
 * @brief Every multi-word value, with its segments in most-significant order.
 *
 * @param fields  The stored fields.
 * @return A list of group dicts; NULL with a pending error on failure.
 * @exception KeyError when a member lacks a required key.
 */

static sp_val *value_groups(const sp_val *fields)
{
	struct sp_strv *groups;
	struct sp_map *by_group = group_fields(fields, "value_group_id", &groups);
	sp_val *found = spv_list();
	size_t i;

	for (i = 0; i < groups->len; i++) {
		sp_val *members = spv_copy(static_cast<const sp_val*>(sp_map_get(by_group, groups->items[i])));
		sp_val *segments = spv_list(), *m;

		spv_sort(members, by_segment_index, NULL);

		SPV_LIST_FOREACH(members, m)
			spv_append(segments, spv_dict_of(
				"field_id", req(m, "field_id"),
				"segment_index", spv_get(m, "segment_index"),
				"word_index", req(m, "word_index"),
				"declared_msb", spv_get(m, "declared_msb"),
				"declared_lsb", spv_get(m, "declared_lsb"),
				"msb", req(m, "msb"), "lsb", req(m, "lsb"),
				"coordinate_domain", get_or(m, "coordinate_domain",
							    spv_str("WORD_LOCAL")),
				NULL));

		/*
		 * Said out loud at serving time, because a caller that only reads
		 * the id has no way to know a group of segments is one quantity.
		 */

		spv_append(found, spv_dict_of(
			"semantic_kind", spv_str("COMPOSITE_VALUE"),
			"interpretation", spv_str("these members are segments of ONE semantic "
						  "value split across containers; do not "
						  "describe them as independent values"),
			"value_group_id", spv_str(groups->items[i]),
			"value_width", spv_get(spv_at(members, 0), "value_width"),
			"segment_count", spv_get(spv_at(members, 0), "segment_count"),
			"projection_source", first_truthy(members, "projection_source"),
			"segments", segments,
			NULL));
		SP_PROPAGATE(NULL);
	}

	return found;
}

/**
 * @brief The packed-slot placement, asked of the one helper the store also uses.
 *
 * @param store        The standard store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param bitfield     The bitfield candidate payload.
 * @param table        Its table payload.
 * @return Placements by cell id; NULL with a pending error on failure.
 */

static struct sp_map *packed_slots(struct standard_store *store, const char *standard_id,
				   const char *revision, const sp_val *bitfield,
				   const sp_val *table)
{
	return standard_semantic_store_packed_slots(store, standard_id, revision, bitfield, table);
}

/**
 * @brief The structure access over a standard store.
 *
 * @param store  The standard store holding the revisions.
 * @return The access object.
 */

struct standard_structure_access *standard_structure_access_new(struct standard_store *store)
{
	struct standard_structure_access *self = SP_NEW(struct standard_structure_access);

	self->store = store;
	self->semantics = standard_semantic_store_new(store);
	self->approvals = standard_approval_store_new(store);
	self->structures = standard_structure_store_new(store);

	return self;
}

/** Everything a request reads, loaded together. */

struct loaded {
	struct standard_semantic_manifest *manifest;	/**< NULL when nothing was promoted */
	sp_val *payload;				/**< stored definitions */
	struct standard_structure_manifest *geometry;
	sp_val *geometry_payload;
	struct sp_map *accepted;	/**< candidate id -> struct standard_bitfield_approval * */
	sp_val *refused;
};

/**
 * @brief Turns the pending error into a StructureAccessError with a reason.
 *
 * @param reason  The refusal constant.
 * @return Always NULL.
 */

static void *refuse_pending(const char *reason)
{
	char *detail = sp_strdup(sp_err_msg());

	sp_err_clear();

	return structure_access_error_new(reason, detail, NULL);
}

/**
 * @brief Loads the geometry, the approvals and the definitions of a revision.
 *
 * @param self         The access object.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return What was loaded; NULL with a pending error on failure.
 * @exception StructureAccessError with NO_STRUCTURE_STORE or STALE_SEMANTIC_STORE.
 */

static struct loaded *load(struct standard_structure_access *self, const char *standard_id,
			   const char *revision)
{
	struct loaded *found = SP_NEW(struct loaded);

	if (standard_structure_store_load(self->structures, standard_id, revision,
					  &found->geometry, &found->geometry_payload) < 0 ||
	    standard_approval_store_load(self->approvals, standard_id, revision,
					 &found->accepted, &found->refused) < 0) {
		if (sp_err_is(&StandardStructureError)) {
			if (sp_contains(sp_err_msg(), "no structures for this revision"))
				return static_cast<struct loaded*>(refuse_pending(STANDARD_STRUCTURE_ACCESS_NO_STRUCTURE_STORE));

			return static_cast<struct loaded*>(refuse_pending(STANDARD_STRUCTURE_ACCESS_STALE_SEMANTIC_STORE));
		}

		if (sp_err_is(&StandardSemanticError) || sp_err_is(&StandardStoreError) ||
		    sp_err_is(&FileNotFoundError))
			return static_cast<struct loaded*>(refuse_pending(STANDARD_STRUCTURE_ACCESS_STALE_SEMANTIC_STORE));

		return NULL;
	}

	if (standard_semantic_store_load(self->semantics, standard_id, revision,
					 &found->manifest, &found->payload) < 0) {
		/*
		 * Never approving anything is a state, not a fault. Only a store
		 * that exists and no longer matches its inputs is stale.
		 */

		if (sp_err_is(&StandardSemanticError)) {
			if (!sp_contains(sp_err_msg(), "no semantic definitions"))
				return static_cast<struct loaded*>(refuse_pending(
					STANDARD_STRUCTURE_ACCESS_STALE_SEMANTIC_STORE));

			sp_err_clear();
			found->manifest = NULL;
			found->payload = spv_dict_of("bitfields", spv_list(), NULL);
		} else if (sp_err_is(&StandardStoreError) || sp_err_is(&FileNotFoundError)) {
			return static_cast<struct loaded*>(refuse_pending(STANDARD_STRUCTURE_ACCESS_STALE_SEMANTIC_STORE));
		} else {
			return NULL;
		}
	}

	return found;
}

/**
 * @brief Whether a stored candidate id names an accepted approval.
 *
 * @param accepted  Accepted approvals by candidate id.
 * @param value     The stored candidate id.
 * @return true when it does.
 */

static bool is_accepted(const struct sp_map *accepted, const sp_val *value)
{
	return spv_is_str(value) && sp_map_has(accepted, spv_as_str(value));
}

/**
 * @brief Orders dicts by their "definition_id".
 *
 * @param a    First dict.
 * @param b    Second dict.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_definition_id(const void *a, const void *b, void *ctx)
{
	return spv_cmp(spv_get(static_cast<const sp_val*>(a), "definition_id"), spv_get(static_cast<const sp_val*>(b), "definition_id"));
}

/**
 * @brief What can be asked for, by identity. No fields, no inference.
 *
 * @param self         The access object.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return A dict with "standard_id", "revision", "semantic_fingerprint",
 *         "approved_structure_count" and "structures", the approved
 *         structures ordered by definition id; NULL with a pending error on
 *         failure.
 * @exception StructureAccessError with NO_STRUCTURE_STORE or
 *            STALE_SEMANTIC_STORE when the stores cannot be read as current.
 */

sp_val *standard_structure_access_index(struct standard_structure_access *self,
					const char *standard_id, const char *revision)
{
	struct loaded *found = load(self, standard_id, revision);
	sp_val *bitfields, *structures = spv_list(), *item, *result;

	if (!found)
		return NULL;

	bitfields = req(found->payload, "bitfields");
	SP_PROPAGATE(NULL);

	SPV_LIST_FOREACH(bitfields, item) {
		sp_val *candidate = req(item, "source_bitfield_candidate_id");

		SP_PROPAGATE(NULL);

		if (!is_accepted(found->accepted, candidate))
			continue;

		spv_append(structures, spv_dict_of(
			"definition_id", req(item, "definition_id"),
			"source_candidate_id", candidate,
			"pages", list_of(req(item, "pages")),
			"completeness", req(item, "completeness"),
			"structural_completeness", req(item, "structural_completeness"),
			"field_count", spv_int((int64_t)spv_len(req(item, "fields"))),
			NULL));
		SP_PROPAGATE(NULL);
	}

	spv_sort(structures, by_definition_id, NULL);

	result = spv_dict_of(
		"standard_id", spv_str(standard_id),
		"revision", spv_str(revision),
		"semantic_fingerprint", found->manifest ?
			spv_str(found->manifest->semantic_fingerprint) : NULL,
		"approved_structure_count", spv_int((int64_t)spv_len(bitfields)),
		"structures", structures,
		NULL);

	return result;
}

/**
 * @brief Orders [definition, candidate] pairs as tuples.
 *
 * @param a    First pair, a two-item list.
 * @param b    Second pair.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_pair(const void *a, const void *b, void *ctx)
{
	return spv_cmp(static_cast<const sp_val*>(a), static_cast<const sp_val*>(b));
}

/**
 * @brief The refusal of a request that matched no definition.
 *
 * @param found                The loaded state.
 * @param definition_id        Definition id asked for; may be NULL.
 * @param source_candidate_id  Candidate id asked for; may be NULL.
 * @return Always NULL, with the refusal pending.
 */

static void *refuse_not_found(const struct loaded *found, const char *definition_id,
			      const char *source_candidate_id)
{
	sp_val *approved = spv_list(), *item, *partner = NULL, *recovery, *pairs;
	struct sp_map *by_definition = sp_map_new(), *by_candidate = sp_map_new();
	struct sp_strv *valid_definitions = sp_strv_new(), *valid_candidates = sp_strv_new();
	struct sp_set *known = sp_set_new();
	const char *reason = STANDARD_STRUCTURE_ACCESS_STRUCTURE_NOT_FOUND;
	const char *detail = "no approved structure has that identity in this revision";
	const char *malformed = NULL;

	SPV_LIST_FOREACH(spv_get(found->payload, "bitfields"), item) {
		sp_val *definition = req(item, "definition_id");
		sp_val *candidate = req(item, "source_bitfield_candidate_id");

		SP_PROPAGATE(NULL);

		if (!is_accepted(found->accepted, candidate))
			continue;

		spv_append(approved, spv_list_of(2, definition, candidate));
		sp_map_set(by_definition, spv_to_str(definition), candidate);
		sp_map_set(by_candidate, spv_to_str(candidate), definition);
		sp_strv_push(valid_definitions, spv_to_str(definition));
		sp_strv_push(valid_candidates, spv_to_str(candidate));
	}

	/*
	 * A real definition paired with the wrong candidate, or a real candidate
	 * paired with the wrong definition: the candidate WAS approved, for
	 * another definition. The pairing is not a secret: say which one it is.
	 */

	if (definition_id && sp_map_has(by_definition, definition_id) && source_candidate_id)
		partner = spv_dict_of("definition_id", spv_str(definition_id),
				      "source_candidate_id",
				      sp_map_get(by_definition, definition_id), NULL);
	else if (source_candidate_id && sp_map_has(by_candidate, source_candidate_id) &&
		 definition_id)
		partner = spv_dict_of("definition_id", sp_map_get(by_candidate,
								  source_candidate_id),
				      "source_candidate_id", spv_str(source_candidate_id), NULL);

	if (partner)
		return structure_access_error_new(
			STANDARD_STRUCTURE_ACCESS_STRUCTURE_NOT_FOUND,
			"those two identifiers name different approved structures; the pairing "
			"below is the one that exists",
			spv_dict_of("approved_pairing", partner,
				    "how", spv_str("call standard.get_structure with that "
						   "pairing, or with the definition_id alone"),
				    NULL));

	/*
	 * A candidate nobody reviewed is a different answer from a name that
	 * means nothing here, and the caller can act on the difference.
	 */

	SPV_LIST_FOREACH(get_or(found->geometry_payload, "bitfields", spv_list()), item) {
		sp_val *id = req(item, "bitfield_id");

		SP_PROPAGATE(NULL);
		sp_set_add(known, spv_to_str(id));
	}

	if (source_candidate_id && sp_set_has(known, source_candidate_id))
		return structure_access_error_new(
			STANDARD_STRUCTURE_ACCESS_STRUCTURE_NOT_APPROVED,
			"that candidate exists but no human has approved it", NULL);

	/*
	 * Nothing is guessed at, matched by name or read as a near miss. A
	 * well-formed identifier that names nothing is a real answer about this
	 * revision; one of the wrong shape or kind is a different fault.
	 */

	if (definition_id && !sp_re_fullmatch_p(DEFINITION_ID, 0, definition_id))
		malformed = definition_id;
	else if (source_candidate_id && !sp_re_fullmatch_p(CANDIDATE_ID, 0, source_candidate_id))
		malformed = source_candidate_id;

	if (malformed) {
		reason = STANDARD_STRUCTURE_ACCESS_INVALID_DEFINITION_ID;

		if (sp_startswith(malformed, "std-"))
			detail = "that is a canonical source id, not a structure identifier; "
				 "source ids belong to standard.fetch and standard.cite";
		else
			detail = "that is not a structure identifier; a definition_id is 'bfd-' "
				 "and 16 hex digits, a source_candidate_id is 'bit-' and 16 hex "
				 "digits. A field name, wildcard or section number is neither";
	}

	spv_sort(approved, by_pair, NULL);
	pairs = spv_list();

	SPV_LIST_FOREACH(approved, item)
		spv_append(pairs, spv_dict_of("definition_id", spv_at(item, 0),
					      "source_candidate_id", spv_at(item, 1), NULL));

	sp_strv_sort(valid_definitions);
	sp_strv_sort(valid_candidates);

	/*
	 * The approved structures go as pairs: two flat lists made a grid to
	 * guess in, and a definition_id alone is always enough.
	 */

	recovery = spv_dict_of(
		"how", spv_str("call standard.get_structure with no arguments to list every "
			       "approved structure and its identifiers"),
		"definition_id_form", spv_str("bfd-<16 hex>"),
		"source_candidate_id_form", spv_str("bit-<16 hex>"),
		"approved_structures", pairs,
		"valid_definition_ids", spv_from_strv(valid_definitions),
		"valid_source_candidate_ids", spv_from_strv(valid_candidates),
		NULL);

	return structure_access_error_new(reason, detail, recovery);
}

/**
 * @brief The table and the bitfield candidate a definition came from.
 *
 * @param payload    The stored structure payload.
 * @param candidate  The candidate id.
 * @param table      Receives the table, or NULL when it is gone.
 * @param bitfield   Receives the bitfield candidate, or NULL when it is gone.
 * @return 0, or -1 with a pending error.
 * @exception KeyError when an entry lacks its id.
 */

static int geometry_of(const sp_val *payload, const char *candidate, sp_val **table,
		       sp_val **bitfield)
{
	sp_val *item, *wanted;

	*table = NULL;
	*bitfield = NULL;

	SPV_LIST_FOREACH(get_or(payload, "bitfields", spv_list()), item) {
		sp_val *id = req(item, "bitfield_id");

		SP_PROPAGATE(-1);

		if (spv_is_str(id) && sp_streq(spv_as_str(id), candidate)) {
			*bitfield = item;
			break;
		}
	}

	if (!*bitfield)
		return 0;

	SPV_LIST_FOREACH(req(payload, "tables"), item) {
		sp_val *id = req(item, "table_id");

		wanted = req(*bitfield, "table_id");
		SP_PROPAGATE(-1);

		if (spv_eq(id, wanted)) {
			*table = item;
			break;
		}
	}

	SP_PROPAGATE(-1);

	return 0;
}

/**
 * @brief A prose-positioned field keeps its bits only while its link is accepted.
 *
 * @param definition  The stored definition.
 * @param approval    The approval it rests on.
 * @return 0, or -1 with a pending error.
 * @exception StructureAccessError STALE_APPROVAL for a link no longer accepted.
 */

static int check_links(const sp_val *definition, const struct standard_bitfield_approval *approval)
{
	struct sp_vec *accepted = standard_bitfield_approval_accepted_links(approval);
	struct sp_set *allowed = sp_set_new();
	sp_val *fields, *field;
	size_t i;

	for (i = 0; i < accepted->len; i++)
		sp_set_add(allowed, SP_VEC_AT(struct standard_reviewed_link, accepted,
					      i)->link_fingerprint);

	fields = req(definition, "fields");
	SP_PROPAGATE(-1);

	SPV_LIST_FOREACH(fields, field) {
		sp_val *fingerprint = spv_get(field, "normative_link_fingerprint");

		if (!spv_truthy(fingerprint))
			continue;

		if (!spv_is_str(fingerprint) || !sp_set_has(allowed, spv_as_str(fingerprint))) {
			sp_val *label = req(field, "display_label");

			SP_PROPAGATE(-1);
			structure_access_error_new(
				STANDARD_STRUCTURE_ACCESS_STALE_APPROVAL,
				sp_fmt("the normative link positioning %s is no longer accepted by "
				       "the approval",
				       spv_is_str(label) ? sp_repr(spv_as_str(label))
							 : spv_repr(label)),
				NULL);
			return -1;
		}
	}

	return 0;
}

/**
 * @brief Orders word indexes with null last.
 *
 * @param a    First index, an int or null.
 * @param b    Second index.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int index_order(const void *a, const void *b, void *ctx)
{
	bool left_none = spv_is_none(static_cast<const sp_val*>(a)), right_none = spv_is_none(static_cast<const sp_val*>(b));

	if (left_none != right_none)
		return left_none ? 1 : -1;

	return left_none ? 0 : spv_cmp(static_cast<const sp_val*>(a), static_cast<const sp_val*>(b));
}

/**
 * @brief Orders fields by word (null last), then from the most significant bit down.
 *
 * @param a    First field.
 * @param b    Second field.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int field_order(const void *a, const void *b, void *ctx)
{
	int cmp = index_order(spv_get(static_cast<const sp_val*>(a), "word_index"), spv_get(static_cast<const sp_val*>(b), "word_index"), NULL);

	if (cmp)
		return cmp;

	return spv_cmp(spv_get(static_cast<const sp_val*>(b), "msb"), spv_get(static_cast<const sp_val*>(a), "msb"));
}

/**
 * @brief Adds every bit of [lsb, msb] to a set.
 *
 * @param bits  The set, of decimal texts.
 * @param lsb   Lowest bit.
 * @param msb   Highest bit.
 */

static void add_bits(struct sp_set *bits, int64_t lsb, int64_t msb)
{
	int64_t bit;

	for (bit = lsb; bit <= msb; bit++)
		sp_set_add(bits, sp_int_str(bit));
}

/**
 * @brief Renders one word of a definition.
 *
 * @param definition  The stored definition.
 * @param index       The word index, an int or null.
 * @param orphans     Word key -> list of labels positioned by nothing.
 * @param unresolved  Word key -> the definition's unresolved-word entry.
 * @param word_width  Bits per word.
 * @return The word; NULL with a pending error on failure.
 */

static sp_val *render_word(const sp_val *definition, const sp_val *index,
			   const struct sp_map *orphans, const struct sp_map *unresolved,
			   int64_t word_width)
{
	struct sp_set *covered = sp_set_new(), *unclaimed = sp_set_new(), *named_set = sp_set_new();
	char *key = index_key(index);
	sp_val *members = spv_list(), *field, *entry, *labels = spv_list(), *value;
	sp_val *unresolved_labels = spv_list(), *word_label;
	struct sp_strv *named;
	int64_t bit;
	size_t i;

	SPV_LIST_FOREACH(spv_get(definition, "fields"), field) {
		sp_val *word = req(field, "word_index");

		SP_PROPAGATE(NULL);

		if (spv_eq(word, index) || (spv_is_none(word) && spv_is_none(index)))
			spv_append(members, field);
	}

	SPV_LIST_FOREACH(members, field) {
		sp_val *lsb = req(field, "lsb"), *msb = req(field, "msb");

		SP_PROPAGATE(NULL);
		add_bits(covered, spv_as_int(lsb, 0), spv_as_int(msb, -1));
	}

	for (bit = 0; bit < word_width; bit++) {
		if (!sp_set_has(covered, sp_int_str(bit)))
			sp_set_add(unclaimed, sp_int_str(bit));
	}

	entry = static_cast<sp_val*>(sp_map_get(unresolved, key));

	if (sp_map_has(orphans, key)) {
		SPV_LIST_FOREACH((sp_val *)sp_map_get(orphans, key), value)
			sp_set_add(named_set, spv_as_str(value));
	}

	SPV_LIST_FOREACH(get_or(entry, "unpositioned_labels", spv_list()), value)
		sp_set_add(named_set, spv_to_str(value));

	named = sp_set_sorted(named_set);

	for (i = 0; i < named->len; i++)
		spv_append(labels, spv_str(sp_cpslice(named->items[i], 0, MAX_LABEL_CHARS)));

	SPV_LIST_FOREACH(get_or(entry, "unresolved_labels", spv_list()), value) {
		spv_append(unresolved_labels, spv_dict_of(
			"label", label_of(req(value, "label")),
			"cause", req(value, "cause"),
			"declared_msb", spv_get(value, "declared_msb"),
			"declared_lsb", spv_get(value, "declared_lsb"),
			NULL));
		SP_PROPAGATE(NULL);
	}

	word_label = spv_len(members) ? spv_get(spv_at(members, 0), "word_label")
				      : spv_get(entry, "word_label");

	return spv_dict_of(
		"word_index", spv_copy(index),
		"word_label", word_label,
		"word_width", spv_int(word_width),
		"field_count", spv_int((int64_t)spv_len(members)),
		"covered_bits", ranges(covered),
		"unclaimed_bits", ranges(unclaimed),

		/* Named on the page, positioned by nothing: not fields, and never made any. */

		"unpositioned_labels", labels,

		/*
		 * Why each of those labels has no position, so a caller never
		 * has to parse a label to tell "not understood" from "understood
		 * and not yet projected".
		 */

		"unresolved_labels", unresolved_labels,
		"unresolved_causes", list_of(get_or(entry, "causes", spv_list())),
		"structural_status", spv_str(named->len ? "unresolved" : "resolved"),
		NULL);
}

/**
 * @brief Renders a definition word by word and field by field.
 *
 * @param definition  The stored definition.
 * @param manifest    The semantic manifest; NULL when nothing was promoted.
 * @param bitfield    The bitfield candidate payload.
 * @param table       Its table payload.
 * @param word_width  Bits per word.
 * @return The structure; NULL with a pending error on failure.
 * @exception KeyError when the definition lacks a required key.
 */

static sp_val *render(const sp_val *definition, const struct standard_semantic_manifest *manifest,
		      const sp_val *bitfield, const sp_val *table, int64_t word_width)
{
	struct sp_map *associations, *orphans = sp_map_new(), *unresolved = sp_map_new();
	struct sp_set *promoted = sp_set_new(), *citations = sp_set_new(), *seen = sp_set_new();
	sp_val *fields, *field, *value, *cells, *cell, *indexes = spv_list(), *words = spv_list();
	sp_val *sorted_fields, *rendered_fields = spv_list(), *packing, *values;
	size_t i;

	associations = standard_word_association_associate_words(table);
	if (!associations)
		return NULL;

	fields = req(definition, "fields");
	SP_PROPAGATE(NULL);

	SPV_LIST_FOREACH(fields, field) {
		SPV_LIST_FOREACH(req(field, "source_cell_ids"), value)
			sp_set_add(promoted, spv_to_str(value));
	}

	SP_PROPAGATE(NULL);

	cells = standard_word_association_unpositioned_labels(bitfield, table, NULL);
	if (!cells)
		return NULL;

	SPV_LIST_FOREACH(cells, cell) {
		sp_val *cell_id = req(cell, "cell_id"), *text = req(cell, "text");
		const struct standard_word_association *association;
		char *id, *label;

		SP_PROPAGATE(NULL);
		id = spv_is_str(cell_id) ? (char *)spv_as_str(cell_id) : spv_to_str(cell_id);

		if (sp_set_has(promoted, id))
			continue;

		association = static_cast<const struct standard_word_association*>(sp_map_get(associations, id));
		if (!association)
			association = standard_word_association_unresolved();

		label = sp_strip(spv_is_str(text) ? spv_as_str(text) :
				 spv_is_none(text) ? "None" : spv_to_str(text));
		spv_append(static_cast<sp_val*>(sp_map_setdefault(orphans, index_key(association->word_index),
					     spv_list())),
			   spv_str(sp_cpslice(label, 0, MAX_LABEL_CHARS)));
	}

	/*
	 * Every word the definition knows about, including one the diagram
	 * names and nothing positions. Such a word carries no fields and is
	 * still reported: hiding it is how a structure comes to look whole
	 * while a word of it is missing.
	 */

	SPV_LIST_FOREACH(get_or(definition, "unresolved_words", spv_list()), value) {
		sp_val *index = req(value, "word_index");

		SP_PROPAGATE(NULL);
		sp_map_set(unresolved, index_key(index), value);
	}

	SPV_LIST_FOREACH(fields, field) {
		sp_val *index = spv_get(field, "word_index");

		if (sp_set_add(seen, index_key(index)))
			spv_append(indexes, index);
	}

	SPV_LIST_FOREACH(get_or(definition, "unresolved_words", spv_list()), value) {
		sp_val *index = spv_get(value, "word_index");

		if (sp_set_add(seen, index_key(index)))
			spv_append(indexes, index);
	}

	spv_sort(indexes, index_order, NULL);

	SPV_LIST_FOREACH(indexes, value) {
		sp_val *word = render_word(definition, value, orphans, unresolved, word_width);

		if (!word)
			return NULL;

		spv_append(words, word);
	}

	SPV_LIST_FOREACH(fields, field) {
		sp_val *normative = spv_get(field, "normative_source_id");

		SPV_LIST_FOREACH(req(field, "supporting_source_ids"), value)
			sp_set_add(citations, spv_to_str(value));

		if (spv_truthy(normative))
			sp_set_add(citations, spv_to_str(normative));
	}

	SP_PROPAGATE(NULL);

	sorted_fields = spv_copy(fields);
	spv_sort(sorted_fields, field_order, NULL);

	for (i = 0; i < spv_len(sorted_fields); i++) {
		sp_val *rendered = render_field(spv_at(sorted_fields, (int64_t)i));

		if (!rendered)
			return NULL;

		spv_append(rendered_fields, rendered);
	}

	values = value_groups(fields);
	if (!values)
		return NULL;

	packing = packing_groups(fields);
	if (!packing)
		return NULL;

	value = spv_dict_of(
		"definition_id", req(definition, "definition_id"),
		"source_candidate_id", req(definition, "source_bitfield_candidate_id"),
		"standard_id", req(definition, "standard_id"),
		"revision", req(definition, "revision"),
		"pages", list_of(req(definition, "pages")),
		"bit_order", req(definition, "bit_order"),
		"completeness", req(definition, "completeness"),
		"structural_completeness", req(definition, "structural_completeness"),
		"human_verdict", req(definition, "approval_verdict"),
		"reviewer", req(definition, "approved_by"),
		"reviewed_at", req(definition, "approved_at"),
		"warnings", list_of(req(definition, "warnings")),
		"definition_fingerprint", req(definition, "semantic_fingerprint"),
		"semantic_model_version", req(definition, "semantic_model_version"),
		"semantic_fingerprint", manifest ? spv_str(manifest->semantic_fingerprint) : NULL,
		"corpus_fingerprint", req(definition, "corpus_fingerprint"),
		"layout_fingerprint", req(definition, "layout_fingerprint"),
		"structure_fingerprint", req(definition, "structure_fingerprint"),

		/*
		 * One entry per wider value the diagram splits over words, so
		 * the halves can be found from each other without matching names.
		 */

		"value_groups", values,

		/* One word holding several independent quantities, never one number. */

		"packing_groups", packing,
		"word_count", spv_int((int64_t)spv_len(words)),
		"unresolved_word_count", spv_int((int64_t)sp_map_len(unresolved)),
		"field_count", spv_int((int64_t)spv_len(fields)),
		"words", words,
		"fields", rendered_fields,
		"citation_source_ids", spv_from_strv(sp_set_sorted(citations)),
		NULL);
	SP_PROPAGATE(NULL);

	return value;
}

/**
 * @brief Checks that the reviewer was shown what the candidate is now.
 *
 * @param self         The access object.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param candidate    The candidate id.
 * @param geometry     The live geometry manifest.
 * @param approval     The approval.
 * @param bitfield     The bitfield candidate payload.
 * @param table        Its table payload.
 * @return 0, or -1 with a pending error.
 * @exception StructureAccessError STALE_REVIEW_EVIDENCE when the evidence moved.
 */

static int check_evidence(struct standard_structure_access *self, const char *standard_id,
			  const char *revision, const char *candidate,
			  const struct standard_structure_manifest *geometry,
			  const struct standard_bitfield_approval *approval,
			  const sp_val *bitfield, const sp_val *table)
{
	struct sp_map *segments = sp_map_new(), *packed, *associations;
	struct sp_set *value_local = sp_set_new();
	struct sp_vec *pairs, *originals;
	char *current;
	size_t i;

	pairs = standard_value_pair_value_local_pairs(bitfield, table,
						      STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH, NULL);
	if (!pairs)
		return -1;

	for (i = 0; i < pairs->len; i++) {
		struct sp_map *by_cell = standard_value_pair_by_cell(static_cast<const struct standard_value_pair*>(pairs->items[i]));
		struct sp_strv *cell_ids = sp_map_keys(by_cell);
		size_t j;

		for (j = 0; j < cell_ids->len; j++) {
			sp_map_set(segments, cell_ids->items[j],
				   sp_map_get(by_cell, cell_ids->items[j]));
			sp_set_add(value_local, cell_ids->items[j]);
		}
	}

	originals = standard_word_association_field_candidates(bitfield, table, NULL, NULL,
								value_local);
	if (!originals)
		return -1;

	packed = packed_slots(self->store, standard_id, revision, bitfield, table);
	if (!packed)
		return -1;

	associations = standard_word_association_associate_words(table);
	if (!associations)
		return -1;

	current = standard_semantic_review_evidence_fingerprint(
		candidate, geometry->structure_fingerprint, table, originals, approval->span_roles,
		associations, approval->reviewed_links, segments, packed);
	if (!current)
		return -1;

	if (!sp_streq(current, approval->review_evidence_fingerprint)) {
		structure_access_error_new(STANDARD_STRUCTURE_ACCESS_STALE_REVIEW_EVIDENCE,
					   "what the reviewer was shown is not what this candidate "
					   "is now", NULL);
		return -1;
	}

	return 0;
}

/**
 * @brief One approved structure, rendered word by word and field by field.
 *
 * With neither identifier in opts, every definition matches, and more than
 * one is a refusal. Nothing is guessed at or matched by name: a refusal
 * carries what a valid identifier is and where to get one.
 *
 * @param self         The access object.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param opts         Which structure, and how strictly; NULL for the defaults.
 * @return The structure, a dict; NULL with a pending error on failure.
 * @exception StructureAccessError with the refusal constant that names the
 *            fact that stopped the request.
 */

sp_val *standard_structure_access_get(struct standard_structure_access *self,
				      const char *standard_id, const char *revision,
				      const struct standard_structure_access_get_opts *opts)
{
	static const struct standard_structure_access_get_opts defaults = {};
	const struct standard_bitfield_approval *approval;
	struct loaded *found;
	sp_val *matches = spv_list(), *item, *definition, *refusal, *table, *bitfield;
	const char *candidate;
	int64_t word_width;

	if (!opts)
		opts = &defaults;

	word_width = opts->word_width ? opts->word_width : STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH;

	found = load(self, standard_id, revision);
	if (!found)
		return NULL;

	SPV_LIST_FOREACH(req(found->payload, "bitfields"), item) {
		if (opts->definition_id && !spv_eq(req(item, "definition_id"),
						   spv_str(opts->definition_id)))
			continue;

		if (opts->source_candidate_id &&
		    !spv_eq(req(item, "source_bitfield_candidate_id"),
			    spv_str(opts->source_candidate_id)))
			continue;

		spv_append(matches, item);
	}

	SP_PROPAGATE(NULL);

	if (spv_len(matches) == 0)
		return static_cast<sp_val*>(refuse_not_found(found, opts->definition_id, opts->source_candidate_id));

	if (spv_len(matches) > 1)
		return static_cast<sp_val*>(structure_access_error_new(
			STANDARD_STRUCTURE_ACCESS_AMBIGUOUS_STRUCTURE,
			sp_fmt("%zu approved structures match; name one identity",
			       spv_len(matches)), NULL));

	definition = spv_at(matches, 0);
	candidate = spv_to_str(req(definition, "source_bitfield_candidate_id"));
	SP_PROPAGATE(NULL);

	/* The approval this definition rests on, and its evidence. */

	SPV_LIST_FOREACH(found->refused, refusal) {
		if (spv_is_str(spv_get(refusal, "candidate_id")) &&
		    sp_streq(spv_as_str(spv_get(refusal, "candidate_id")), candidate))
			return static_cast<sp_val*>(structure_access_error_new(
				STANDARD_STRUCTURE_ACCESS_STALE_APPROVAL,
				"the approval behind this structure was refused as stale", NULL));
	}

	approval = static_cast<const struct standard_bitfield_approval*>(sp_map_get(found->accepted, candidate));

	if (!approval || !standard_bitfield_approval_approves(approval))
		return static_cast<sp_val*>(structure_access_error_new(
			STANDARD_STRUCTURE_ACCESS_STRUCTURE_NOT_APPROVED,
			"this structure has no current human approval", NULL));

	if (!spv_eq(req(definition, "structure_fingerprint"),
		    spv_str(found->geometry->structure_fingerprint))) {
		SP_PROPAGATE(NULL);
		return static_cast<sp_val*>(structure_access_error_new(STANDARD_STRUCTURE_ACCESS_STALE_SEMANTIC_STORE,
						  "the structure was built against other geometry",
						  NULL));
	}

	if (geometry_of(found->geometry_payload, candidate, &table, &bitfield) < 0)
		return NULL;

	if (!table)
		return static_cast<sp_val*>(structure_access_error_new(STANDARD_STRUCTURE_ACCESS_SOURCE_UNAVAILABLE,
						  "the geometry this structure came from is gone",
						  NULL));

	if (approval->review_evidence_fingerprint &&
	    check_evidence(self, standard_id, revision, candidate, found->geometry, approval,
			   bitfield, table) < 0)
		return NULL;

	if (check_links(definition, approval) < 0)
		return NULL;

	if (opts->require_structurally_complete &&
	    !spv_eq(req(definition, "structural_completeness"),
		    spv_str("STRUCTURALLY_COMPLETE"))) {
		SP_PROPAGATE(NULL);
		return static_cast<sp_val*>(structure_access_error_new(STANDARD_STRUCTURE_ACCESS_STRUCTURE_INCOMPLETE,
						  "this structure does not describe every word it "
						  "covers", NULL));
	}

	return render(definition, found->manifest, bitfield, table, word_width);
}
