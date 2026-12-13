/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Which provisions a bound change answers to: the cited provisions, closed
 * over the structure the store represents, each scoped by a deterministic
 * applicability decision.
 */

#include <client/normative/normative_coverage.h>
#include <client/normative/provision_identity.h>
#include <common/sp_re.h>

#define SECTION_CITATION "§\\s*([A-Z]?\\d+(?:\\.\\d+)*)"
#define QUOTE "[\"“]([^\"“”]{30,})[\"”]"

/**
 * @brief Creates an entry with the defaults.
 *
 * @return An entry whose texts are ""; record and origin are left to the caller.
 */

struct coverage_entry *coverage_entry_new(void)
{
	struct coverage_entry *self = SP_NEW(struct coverage_entry);

	self->coverage_reason = "";
	self->source_relation = "";
	self->originating = "";
	self->parent = "";

	return self;
}

/**
 * @brief Gives the identity of the entry's provision.
 *
 * @param self  Entry.
 * @return normative_coverage_instance_of() of its record.
 */

const char *coverage_entry_instance(const struct coverage_entry *self)
{
	return normative_coverage_instance_of(self->record);
}

/**
 * @brief Creates an empty coverage set.
 *
 * @return A set without entries, not complete, with "" as its reason.
 */

struct coverage *coverage_new(void)
{
	struct coverage *self = SP_NEW(struct coverage);

	self->retrieved = sp_strv_new();
	self->entries = sp_vec_new();
	self->incomplete_reason = "";
	self->ungrouped = sp_strv_new();

	return self;
}

/**
 * @brief Selects the entries of a coverage set that have one origin.
 *
 * @param self    Coverage set.
 * @param origin  NORMATIVE_COVERAGE_CITED or NORMATIVE_COVERAGE_CLOSURE.
 * @return Vector of struct coverage_entry *.
 */

static struct sp_vec *entries_of(const struct coverage *self, const char *origin)
{
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; i < self->entries->len; i++) {
		const struct coverage_entry *item = static_cast<const struct coverage_entry*>(self->entries->items[i]);

		if (sp_streq(item->origin, origin))
			sp_vec_push(found, (void *)item);
	}

	return found;
}

/**
 * @brief Selects the entries the normative pass cited.
 *
 * @param self  Coverage set.
 * @return Vector of struct coverage_entry * whose origin is NORMATIVE_COVERAGE_CITED.
 */

struct sp_vec *coverage_cited(const struct coverage *self)
{
	return entries_of(self, NORMATIVE_COVERAGE_CITED);
}

/**
 * @brief Selects the entries structural closure added.
 *
 * @param self  Coverage set.
 * @return Vector of struct coverage_entry * whose origin is NORMATIVE_COVERAGE_CLOSURE.
 */

struct sp_vec *coverage_added(const struct coverage *self)
{
	return entries_of(self, NORMATIVE_COVERAGE_CLOSURE);
}

/**
 * @brief Gives the identity of a provision record.
 *
 * @param record  Provision record.
 * @return Its instance identity as text; its printed key when it has no
 *         instance identity.
 */

const char *normative_coverage_instance_of(const struct provision_record *record)
{
	struct provision_instance_id *identity = provision_record_instance_id(record);

	if (!identity) {
		sp_err_clear();

		return provision_identity_key_str(record->key);
	}

	return provision_instance_id_str(identity);
}

/**
 * @brief Tells whether a record is normative.
 *
 * @param record  Provision record.
 * @return True when its effective force is a permission, a recommendation or
 *         a requirement.
 */

bool normative_coverage_normative(const struct provision_record *record)
{
	int64_t force = provision_record_effective_force(record);

	if (sp_err()) {
		sp_err_clear();

		return false;
	}

	return force >= 1 && force <= 3;
}

/**
 * @brief Appends a record to the vector a map holds under a key, creating it.
 *
 * @param map     Map of struct sp_vec *.
 * @param key     Key.
 * @param record  Record to append.
 */

static void file_under(struct sp_map *map, const char *key, const struct provision_record *record)
{
	struct sp_vec *items = static_cast<struct sp_vec*>(sp_map_get(map, key));

	if (!items) {
		items = sp_vec_new();
		sp_map_set(map, key, items);
	}

	sp_vec_push(items, (void *)record);
}

/**
 * @brief Gives the heading path of the unit a record comes from.
 *
 * @param self    Universe.
 * @param record  Provision record.
 * @return List of the headings, empty when the unit has none.
 */

static sp_val *heading_of(const struct universe *self, const struct provision_record *record)
{
	const sp_val *unit = static_cast<const sp_val*>(sp_map_get(self->units, record->source_id));
	sp_val *heading = spv_get(unit, "heading_path");

	if (!spv_truthy(heading))
		return spv_list();

	if (!spv_is_list(heading))
		return spv_list_of(1, heading);

	return heading;
}

/**
 * @brief Gives the key of the numbered list a record belongs to.
 *
 * @param self    Universe.
 * @param record  Record with a numbered provision key.
 * @return Its section, kind and heading path, written as one text.
 */

static char *list_of(const struct universe *self, const struct provision_record *record)
{
	return spv_repr(spv_list_of(3, spv_str(record->key->section), spv_str(record->key->kind),
				    heading_of(self, record)));
}

/**
 * @brief Gives the key of the table a row belongs to.
 *
 * @param key  Table row key.
 * @return Its section and table, written as one text.
 */

static char *table_of(const struct table_row_key *key)
{
	return spv_repr(spv_list_of(2, spv_str(key->base.section), spv_str(key->table)));
}

/**
 * @brief Tells whether a key is a provision key with an ordinal.
 *
 * @param key  Any key.
 * @return The provision key, NULL when it is not one or has no ordinal.
 */

static const struct provision_key *numbered(const struct provision_identity_key *key)
{
	const struct provision_key *provision = provision_key_of(key);

	return provision && provision->ordinal ? provision : NULL;
}

/**
 * @brief Indexes the records of a revision.
 *
 * Only declarations enter the lists, the tables and the sections; every
 * record is filed under its printed key.
 *
 * @param records  Vector of struct provision_record *.
 * @param units    List of the units the records come from (dicts with
 *                 "source_id", "heading_path" and "unit_position"); may be
 *                 empty or NULL.
 * @return The universe.
 */

struct universe *universe_new(const struct sp_vec *records, const sp_val *units)
{
	struct universe *self = SP_NEW(struct universe);
	size_t i;

	self->units = sp_map_new();
	self->lists = sp_map_new();
	self->tables = sp_map_new();
	self->by_key = sp_map_new();
	self->sections = sp_map_new();

	for (i = 0; i < spv_len(units); i++) {
		sp_val *unit = spv_at(units, (int64_t)i);

		sp_map_set(self->units, spv_to_str(spv_get(unit, "source_id")), unit);
	}

	for (i = 0; records && i < records->len; i++) {
		const struct provision_record *record = static_cast<const struct provision_record*>(records->items[i]);
		const struct provision_identity_key *key = record->key;
		const struct table_row_key *row = table_row_key_of(key);

		file_under(self->by_key, provision_identity_key_str(key), record);

		if (normative_coverage_normative(record) &&
		    sp_streq(record->declaration_status, PROVISION_IDENTITY_DECLARATION))
			file_under(self->sections, sp_or(key->section, ""), record);

		if (!sp_streq(record->declaration_status, PROVISION_IDENTITY_DECLARATION))
			continue;

		if (numbered(key))
			file_under(self->lists, list_of(self, record), record);
		else if (row)
			file_under(self->tables, table_of(row), record);
	}

	return self;
}

/**
 * @brief Finds the structural group a record is in.
 *
 * A numbered provision belongs to the list of its section, kind and immediate
 * heading; a table row to its table.
 *
 * @param self     Universe.
 * @param record   Provision record.
 * @param parent   Receives a description of the group, "" when there is none.
 * @param members  Receives the vector of struct provision_record * of the group,
 *                 empty when there is none.
 * @return NORMATIVE_COVERAGE_SAME_NORMATIVE_LIST or NORMATIVE_COVERAGE_SAME_TABLE;
 *         NULL when the record is in no group.
 */

const char *universe_group(const struct universe *self, const struct provision_record *record,
			   const char **parent, struct sp_vec **members)
{
	const struct provision_identity_key *key = record->key;
	const struct table_row_key *row = table_row_key_of(key);
	struct sp_vec *found;

	if (numbered(key)) {
		sp_val *heading = heading_of(self, record);

		*parent = sp_fmt("%s list of §%s", key->kind, key->section);

		if (spv_len(heading))
			*parent = sp_fmt("%s (%s)", *parent, spv_to_str(spv_at(heading, -1)));

		found = static_cast<struct sp_vec*>(sp_map_get(self->lists, list_of(self, record)));
		*members = found ? found : sp_vec_new();

		return NORMATIVE_COVERAGE_SAME_NORMATIVE_LIST;
	}

	if (row) {
		*parent = sp_fmt("Table %s of §%s", row->table, key->section);
		found = static_cast<struct sp_vec*>(sp_map_get(self->tables, table_of(row)));
		*members = found ? found : sp_vec_new();

		return NORMATIVE_COVERAGE_SAME_TABLE;
	}

	*parent = "";
	*members = sp_vec_new();

	return NULL;
}

/**
 * @brief Gives the normative declarations the store files under one section.
 *
 * @param self     Universe.
 * @param section  Section number.
 * @return Vector of struct provision_record *, empty when there is none.
 */

struct sp_vec *universe_in_section(const struct universe *self, const char *section)
{
	struct sp_vec *found = static_cast<struct sp_vec*>(sp_map_get(self->sections, section));

	return found ? found : sp_vec_new();
}

/**
 * @brief Finds the records a stated identity names.
 *
 * An instance identity ("key@digest") matches exactly; a printed key matches
 * only when it names exactly one instance. Anything else names none.
 *
 * @param self      Universe.
 * @param identity  Instance identity or printed key.
 * @return Vector of struct provision_record *, possibly empty.
 */

struct sp_vec *universe_resolve(const struct universe *self, const char *identity)
{
	struct sp_vec *found, *named = sp_vec_new();
	char *key;
	size_t i;

	identity = sp_strip(identity);

	if (sp_contains(identity, "@")) {
		sp_rpartition(identity, "@", &key, NULL);
		found = static_cast<struct sp_vec*>(sp_map_get(self->by_key, key));

		for (i = 0; found && i < found->len; i++) {
			if (sp_streq(normative_coverage_instance_of(static_cast<const struct provision_record*>(found->items[i])), identity))
				sp_vec_push(named, found->items[i]);
		}

		return named;
	}

	found = static_cast<struct sp_vec*>(sp_map_get(self->by_key, identity));

	return found && found->len == 1 ? found : named;
}

/**
 * @brief Gives the sort key of a record in document order.
 *
 * @param self    Universe.
 * @param record  Provision record.
 * @return List of the ordinal the document prints (0 when none), the position
 *         of the record's unit and its source id, to compare with spv_cmp().
 */

sp_val *universe_order(const struct universe *self, const struct provision_record *record)
{
	const sp_val *unit = static_cast<const sp_val*>(sp_map_get(self->units, record->source_id));
	const struct provision_key *provision = provision_key_of(record->key);
	sp_val *ordinal = provision ? provision->ordinal : NULL;
	sp_val *position = spv_has(unit, "unit_position") ? spv_get(unit, "unit_position") :
							    spv_int(0);

	if (!spv_truthy(ordinal))
		ordinal = spv_int(0);

	return spv_list_of(3, ordinal, position, spv_str(record->source_id));
}

/**
 * @brief Orders two records of a universe in document order.
 *
 * @param a    First record.
 * @param b    Second record.
 * @param ctx  The universe.
 * @return Negative, zero or positive.
 */

static int order_cmp(const void *a, const void *b, void *ctx)
{
	const struct universe *universe = static_cast<const struct universe*>(ctx);

	return spv_cmp(universe_order(universe, static_cast<const struct provision_record*>(a)), universe_order(universe, static_cast<const struct provision_record*>(b)));
}

/**
 * @brief Collapses the whitespace runs of a text into single blanks.
 *
 * @param text  Text; NULL reads as empty.
 * @return The words joined by one blank.
 */

static char *collapse(const char *text)
{
	return sp_join(" ", sp_split(sp_or(text, ""), NULL));
}

/**
 * @brief Finds the provisions an answer cites by section and verbatim quotation.
 *
 * A provision without a printed label can only be cited as a section sign
 * followed by a quotation. The quote settles which body is meant when its
 * words, in order, are that body's own; each fragment of a quote shortened
 * with an ellipsis counts on its own, and short fragments identify nothing.
 *
 * @param answer    Answer of the normative pass.
 * @param universe  Records of the bound revision.
 * @return Vector of struct provision_record *, each once, in order of discovery.
 */

struct sp_vec *normative_coverage_quoted(const char *answer, const struct universe *universe)
{
	struct sp_map *found = sp_map_new();
	struct sp_vec *citations, *result = sp_vec_new();
	size_t index, i, q, f, r;

	answer = sp_or(answer, "");
	citations = sp_re_finditer_p(SECTION_CITATION, 0, answer);

	for (index = 0; citations && index < citations->len; index++) {
		const struct sp_match *match = static_cast<const struct sp_match*>(citations->items[index]);
		ssize_t end = index + 1 < citations->len ?
				      sp_match_start(static_cast<const struct sp_match*>(citations->items[index + 1]), 0) :
				      (ssize_t)strlen(answer);
		char *span = sp_slice(answer, sp_match_end(match, 0), end);
		struct sp_vec *records = universe_in_section(universe, sp_match_group(match, 1));
		struct sp_strv *bodies = sp_strv_new();
		struct sp_vec *quotes = sp_re_finditer_p(QUOTE, 0, span);

		for (r = 0; r < records->len; r++)
			sp_strv_push(bodies,
				     collapse(((const struct provision_record *)records->items[r])
						      ->text));

		for (q = 0; quotes && q < quotes->len; q++) {
			struct sp_strv *fragments =
				sp_re_split_p("\\.\\.\\.|…", 0,
					      sp_match_group(static_cast<const struct sp_match*>(quotes->items[q]), 1), 0);

			for (f = 0; f < fragments->len; f++) {
				char *fragment = sp_strip_chars(collapse(fragments->items[f]), " .");

				if (sp_cplen(fragment) < 30)
					continue;

				for (i = 0; i < records->len; i++) {
					const char *text = bodies->items[i];

					if (sp_contains(text, fragment) ||
					    (sp_cplen(text) >= 40 &&
					     sp_contains(fragment, sp_rstrip_chars(text, ".")))) {
						const char *instance =
							normative_coverage_instance_of(
								static_cast<const struct provision_record*>(records->items[i]));

						if (!sp_map_has(found, instance))
							sp_map_set(found, instance, records->items[i]);
					}
				}
			}
		}
	}

	for (i = 0; i < found->len; i++)
		sp_vec_push(result, found->entries[i].value);

	return result;
}

/**
 * @brief Adds an entry to the coverage set unless its instance is already there.
 *
 * @param chosen  Map from an instance to its struct coverage_entry *.
 * @param entry   Entry to add.
 */

static void choose(struct sp_map *chosen, struct coverage_entry *entry)
{
	const char *instance = coverage_entry_instance(entry);

	if (!sp_map_has(chosen, instance))
		sp_map_set(chosen, instance, entry);
}

/**
 * @brief Creates an entry of the coverage set.
 *
 * @param record           Provision record.
 * @param origin           How it entered the set.
 * @param reason           Why.
 * @param relation         Relation followed, "" for a cited provision.
 * @param originating      Instance it was reached from.
 * @param parent           What the relation runs through.
 * @return The entry.
 */

static struct coverage_entry *entry_of(const struct provision_record *record,
				       const char *origin, const char *reason,
				       const char *relation, const char *originating,
				       const char *parent)
{
	struct coverage_entry *entry = coverage_entry_new();

	entry->record = record;
	entry->origin = origin;
	entry->coverage_reason = reason;
	entry->source_relation = relation;
	entry->originating = originating;
	entry->parent = parent;

	return entry;
}

/**
 * @brief Builds the coverage set: the cited provisions and their structural groups.
 *
 * Each cited provision brings the normative members of its list or table and,
 * one step and never onward, the declarations its text names outright. A
 * group or a closure over its limit is not absorbed and leaves the coverage
 * incomplete, as does an empty citation.
 *
 * @param cited      Vector of struct provision_record * the answer cites.
 * @param universe   Records of the bound revision.
 * @param retrieved  Instance ids the normative pass looked at; may be NULL.
 * @return The coverage set; NULL with a pending error on failure.
 */

struct coverage *normative_coverage_close(const struct sp_vec *cited,
					  const struct universe *universe,
					  const struct sp_strv *retrieved)
{
	struct sp_map *chosen = sp_map_new();
	struct sp_strv *reasons = sp_strv_new();
	struct coverage *coverage = coverage_new();
	struct sp_vec *snapshot, *added = sp_vec_new();
	bool complete = true;
	size_t i, j, m;

	for (i = 0; cited && i < cited->len; i++)
		choose(chosen, entry_of(static_cast<const struct provision_record*>(cited->items[i]), NORMATIVE_COVERAGE_CITED,
					"cited by the normative pass", "", "", ""));

	if (!chosen->len) {
		complete = false;
		sp_strv_push(reasons, "the normative pass cited no provision");
	}

	snapshot = sp_map_values(chosen);

	for (i = 0; i < snapshot->len; i++) {
		const struct coverage_entry *entry = static_cast<const struct coverage_entry*>(snapshot->items[i]);
		const struct provision_record *record = entry->record;
		const char *instance = coverage_entry_instance(entry);
		struct sp_vec *group, *members = sp_vec_new(), *labels;
		const char *relation, *parent;

		relation = universe_group(universe, record, &parent, &group);

		for (j = 0; j < group->len; j++) {
			if (normative_coverage_normative(static_cast<const struct provision_record*>(group->items[j])))
				sp_vec_push(members, group->items[j]);
		}

		if (!relation) {
			sp_strv_push(coverage->ungrouped, instance);
		} else if (members->len > NORMATIVE_COVERAGE_GROUP_LIMIT) {
			complete = false;
			sp_strv_push(reasons, sp_fmt("%s has %zu normative members, over the "
						     "limit of %d",
						     parent, members->len,
						     NORMATIVE_COVERAGE_GROUP_LIMIT));
		} else {
			sp_vec_sort(members, order_cmp, (void *)universe);

			for (j = 0; j < members->len; j++) {
				const struct provision_record *member = static_cast<const struct provision_record*>(members->items[j]);

				choose(chosen,
				       entry_of(member, NORMATIVE_COVERAGE_CLOSURE,
						sp_fmt("%s is in the same %s as %s",
						       provision_identity_key_str(member->key),
						       parent,
						       provision_identity_key_str(record->key)),
						relation, instance, parent));
			}
		}

		/* A provision the cited one names outright: one step, never onward. */

		labels = sp_re_finditer_p(PROVISION_IDENTITY_LABEL_PATTERN, 0, sp_or(record->text, ""));

		for (j = 0; labels && j < labels->len; j++) {
			const struct sp_match *match = static_cast<const struct sp_match*>(labels->items[j]);
			char *label = sp_fmt("%s %s-%s", sp_match_named(match, "kind"),
					     sp_match_named(match, "section"),
					     sp_match_named(match, "ordinal"));
			struct sp_vec *targets = static_cast<struct sp_vec*>(sp_map_get(universe->by_key, label));

			for (m = 0; targets && m < targets->len; m++) {
				const struct provision_record *target = static_cast<const struct provision_record*>(targets->items[m]);

				if (normative_coverage_normative(target) &&
				    sp_streq(target->declaration_status,
					     PROVISION_IDENTITY_DECLARATION))
					choose(chosen,
					       entry_of(target, NORMATIVE_COVERAGE_CLOSURE,
							sp_fmt("%s names %s",
							       provision_identity_key_str(record->key),
							       provision_identity_key_str(target->key)),
							NORMATIVE_COVERAGE_EXPLICIT_REFERENCE, instance,
							provision_identity_key_str(record->key)));
			}
		}
	}

	for (i = 0; i < chosen->len; i++) {
		struct coverage_entry *item = static_cast<struct coverage_entry*>(chosen->entries[i].value);

		if (sp_streq(item->origin, NORMATIVE_COVERAGE_CLOSURE))
			sp_vec_push(added, item);
	}

	if (added->len > NORMATIVE_COVERAGE_CLOSURE_LIMIT) {
		struct sp_set *keep = sp_set_new();
		struct sp_map *kept = sp_map_new();

		complete = false;
		sp_strv_push(reasons, sp_fmt("structural closure would add %zu provisions, over "
					     "the limit of %d",
					     added->len, NORMATIVE_COVERAGE_CLOSURE_LIMIT));

		for (i = 0; i < NORMATIVE_COVERAGE_CLOSURE_LIMIT; i++)
			sp_set_add(keep, coverage_entry_instance(static_cast<const struct coverage_entry*>(added->items[i])));

		for (i = 0; i < chosen->len; i++) {
			struct coverage_entry *item = static_cast<struct coverage_entry*>(chosen->entries[i].value);

			if (sp_streq(item->origin, NORMATIVE_COVERAGE_CITED) ||
			    sp_set_has(keep, chosen->entries[i].key))
				sp_map_set(kept, chosen->entries[i].key, item);
		}

		chosen = kept;
	}

	if (retrieved)
		coverage->retrieved = sp_strv_copy(retrieved);

	coverage->entries = sp_map_values(chosen);
	coverage->complete = complete;
	coverage->incomplete_reason = sp_join("; ", reasons);

	return coverage;
}

/**
 * @brief Creates an applicability with the defaults.
 *
 * @return An applicability whose advisory is ""; status and basis are left to
 *         the caller.
 */

struct applicability *applicability_new(void)
{
	struct applicability *self = SP_NEW(struct applicability);

	self->advisory = "";

	return self;
}

/**
 * @brief Creates an applicability from its fields.
 *
 * @param status    Applicability status.
 * @param basis     What settles it.
 * @param advisory  The model's view, for the record.
 * @return The applicability.
 */

static struct applicability *applicability_of(const char *status, const char *basis,
					      const char *advisory)
{
	struct applicability *self = applicability_new();

	self->status = status;
	self->basis = basis;
	self->advisory = advisory;

	return self;
}

/**
 * @brief Tells how the user's request names a provision, if it does.
 *
 * @param objective  The request; NULL reads as empty.
 * @param record     Provision record.
 * @return "the request names ..." with the printed label or the section; ""
 *         when the request names neither.
 */

const char *normative_coverage_named_by(const char *objective,
					const struct provision_record *record)
{
	const struct provision_identity_key *key = record->key;
	const char *section = key->section;
	char *label;

	objective = sp_or(objective, "");

	if (numbered(key)) {
		label = provision_identity_key_str(key);

		if (sp_re_search_p(sp_fmt("\\b%s(?![\\d\\-]|\\.\\d)", sp_re_escape(label)), SP_RE_I,
				   objective))
			return sp_fmt("the request names %s", label);
	}

	if (!sp_empty(section) &&
	    sp_re_search_p(sp_fmt("(?:\\b(?:rule|rules|permission|permissions|recommendation|"
				  "recommendations|requirement|requirements|section|clause)\\s+|"
				  "§\\s*)%s(?![\\d\\-]|\\.\\d)",
				  sp_re_escape(section)),
			   SP_RE_I, objective))
		return sp_fmt("the request names §%s", section);

	return "";
}

/**
 * @brief Decides an entry's applicability, from deterministic facts only.
 *
 * In order: what the project declares (contradictory declarations resolve
 * nothing), a conformance check the project binds to the provision, then the
 * wording of the request. A citation by the normative pass is recorded as
 * advice and decides nothing.
 *
 * @param entry      Coverage entry.
 * @param objective  The user's request.
 * @param declared   Map from an instance id to the project's statements about
 *                   it (struct sp_vec * of struct normative_coverage_statement *).
 * @param bound      Map from an instance id to the ids of the project checks
 *                   bound to it (struct sp_set *).
 * @return The applicability.
 */

struct applicability *normative_coverage_decide(const struct coverage_entry *entry,
						const char *objective,
						const struct sp_map *declared,
						const struct sp_map *bound)
{
	const char *instance = coverage_entry_instance(entry);
	const char *advisory = sp_streq(entry->origin, NORMATIVE_COVERAGE_CITED) ?
				       "POSSIBLY_APPLICABLE: cited by the normative pass" : "";
	const struct sp_vec *statements = static_cast<const struct sp_vec*>(declared ? sp_map_get(declared, instance) : NULL);
	const struct sp_set *checks = static_cast<const struct sp_set*>(bound ? sp_map_get(bound, instance) : NULL);
	struct sp_set *said = sp_set_new();
	const char *named;
	size_t i;

	for (i = 0; statements && i < statements->len; i++)
		sp_set_add(said,
			   ((const struct normative_coverage_statement *)statements->items[i])
				   ->status);

	if (sp_set_len(said) > 1)
		return applicability_of(NORMATIVE_COVERAGE_UNRESOLVED,
					"the project declares it both applicable and not "
					"applicable",
					advisory);

	if (sp_set_len(said) == 1 && (sp_set_has(said, NORMATIVE_COVERAGE_NOT_APPLICABLE) ||
				      sp_set_has(said, NORMATIVE_COVERAGE_APPLICABLE))) {
		const struct normative_coverage_statement *first = static_cast<const struct normative_coverage_statement*>(statements->items[0]);

		return applicability_of(first->status,
					sp_fmt("%s: %s", first->authority, first->reason),
					advisory);
	}

	if (sp_set_len(checks))
		return applicability_of(NORMATIVE_COVERAGE_APPLICABLE,
					sp_fmt("the project binds a conformance check to it (%s)",
					       sp_join(", ", sp_set_sorted(checks))),
					advisory);

	named = normative_coverage_named_by(objective, entry->record);

	if (*named)
		return applicability_of(NORMATIVE_COVERAGE_APPLICABLE, named, advisory);

	return applicability_of(NORMATIVE_COVERAGE_UNRESOLVED,
				"nothing deterministic establishes that it applies to this change",
				advisory);
}
