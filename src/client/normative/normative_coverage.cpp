/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

CoverageEntry *CoverageEntry::create()
{
	CoverageEntry *self = SP_NEW(CoverageEntry);

	self->coverage_reason = "";
	self->source_relation = "";
	self->originating = "";
	self->parent = "";

	return self;
}

/**
 * @brief Gives the identity of the entry's provision.
 *
 * @return normative_coverage_instance_of() of its record.
 */

const char *CoverageEntry::instance() const
{
	return normative_coverage_instance_of(this->record);
}

/**
 * @brief Creates an empty coverage set.
 *
 * @return A set without entries, not complete, with "" as its reason.
 */

Coverage *Coverage::create()
{
	Coverage *self = SP_NEW(Coverage);

	self->retrieved = Strv::create();
	self->entries = Vec::create();
	self->incomplete_reason = "";
	self->ungrouped = Strv::create();

	return self;
}

/**
 * @brief Selects the entries of a coverage set that have one origin.
 *
 * @param self    Coverage set.
 * @param origin  NORMATIVE_COVERAGE_CITED or NORMATIVE_COVERAGE_CLOSURE.
 * @return Vector of CoverageEntry *.
 */

static Vec *entries_of(const Coverage *self, const char *origin)
{
	Vec *found = Vec::create();
	size_t i;

	for (i = 0; i < self->entries->len; i++) {
		const CoverageEntry *item = static_cast<const CoverageEntry*>(self->entries->items[i]);

		if (sp_streq(item->origin, origin))
			found->push((void *)item);
	}

	return found;
}

/**
 * @brief Selects the entries the normative pass cited.
 *
 * @return Vector of CoverageEntry * whose origin is NORMATIVE_COVERAGE_CITED.
 */

Vec *Coverage::cited() const
{
	return entries_of(this, NORMATIVE_COVERAGE_CITED);
}

/**
 * @brief Selects the entries structural closure added.
 *
 * @return Vector of CoverageEntry * whose origin is NORMATIVE_COVERAGE_CLOSURE.
 */

Vec *Coverage::added() const
{
	return entries_of(this, NORMATIVE_COVERAGE_CLOSURE);
}

/**
 * @brief Gives the identity of a provision record.
 *
 * @param record  Provision record.
 * @return Its instance identity as text; its printed key when it has no
 *         instance identity.
 */

const char *normative_coverage_instance_of(const ProvisionRecord *record)
{
	ProvisionInstanceId *identity = record->instance_id();

	if (!identity) {
		sp_err_clear();

		return ProvisionIdentityKey::str(record->key);
	}

	return identity->str();
}

/**
 * @brief Tells whether a record is normative.
 *
 * @param record  Provision record.
 * @return True when its effective force is a permission, a recommendation or
 *         a requirement.
 */

bool normative_coverage_normative(const ProvisionRecord *record)
{
	int64_t force = record->effective_force();

	if (sp_err()) {
		sp_err_clear();

		return false;
	}

	return force >= 1 && force <= 3;
}

/**
 * @brief Appends a record to the vector a map holds under a key, creating it.
 *
 * @param map     Map of Vec *.
 * @param key     Key.
 * @param record  Record to append.
 */

static void file_under(Map *map, const char *key, const ProvisionRecord *record)
{
	Vec *items = static_cast<Vec*>(map->get(key));

	if (!items) {
		items = Vec::create();
		map->set(key, items);
	}

	items->push((void *)record);
}

/**
 * @brief Gives the heading path of the unit a record comes from.
 *
 * @param self    Universe.
 * @param record  Provision record.
 * @return List of the headings, empty when the unit has none.
 */

static sp_val *heading_of(const Universe *self, const ProvisionRecord *record)
{
	const sp_val *unit = static_cast<const sp_val*>(self->units->get(record->source_id));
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

static char *list_of(const Universe *self, const ProvisionRecord *record)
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

static char *table_of(const TableRowKey *key)
{
	return spv_repr(spv_list_of(2, spv_str(key->section), spv_str(key->table)));
}

/**
 * @brief Tells whether a key is a provision key with an ordinal.
 *
 * @param key  Any key.
 * @return The provision key, NULL when it is not one or has no ordinal.
 */

static const ProvisionKey *numbered(const ProvisionIdentityKey *key)
{
	const ProvisionKey *provision = ProvisionKey::of(key);

	return provision && provision->ordinal ? provision : NULL;
}

/**
 * @brief Indexes the records of a revision.
 *
 * Only declarations enter the lists, the tables and the sections; every
 * record is filed under its printed key.
 *
 * @param records  Vector of ProvisionRecord *.
 * @param units    List of the units the records come from (dicts with
 *                 "source_id", "heading_path" and "unit_position"); may be
 *                 empty or NULL.
 * @return The universe.
 */

Universe *Universe::create(const Vec *records, const sp_val *units)
{
	Universe *self = SP_NEW(Universe);
	size_t i;

	self->units = Map::create();
	self->lists = Map::create();
	self->tables = Map::create();
	self->by_key = Map::create();
	self->sections = Map::create();

	for (i = 0; i < spv_len(units); i++) {
		sp_val *unit = spv_at(units, (int64_t)i);

		self->units->set(spv_to_str(spv_get(unit, "source_id")), unit);
	}

	for (i = 0; records && i < records->len; i++) {
		const ProvisionRecord *record = static_cast<const ProvisionRecord*>(records->items[i]);
		const ProvisionIdentityKey *key = record->key;
		const TableRowKey *row = TableRowKey::of(key);

		file_under(self->by_key, ProvisionIdentityKey::str(key), record);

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
 * @param record   Provision record.
 * @param parent   Receives a description of the group, "" when there is none.
 * @param members  Receives the vector of ProvisionRecord * of the group,
 *                 empty when there is none.
 * @return NORMATIVE_COVERAGE_SAME_NORMATIVE_LIST or NORMATIVE_COVERAGE_SAME_TABLE;
 *         NULL when the record is in no group.
 */

const char *Universe::group(const ProvisionRecord *record, const char **parent,
			    Vec **members) const
{
	const ProvisionIdentityKey *key = record->key;
	const TableRowKey *row = TableRowKey::of(key);
	Vec *found;

	if (numbered(key)) {
		sp_val *heading = heading_of(this, record);

		*parent = sp_fmt("%s list of §%s", key->kind, key->section);

		if (spv_len(heading))
			*parent = sp_fmt("%s (%s)", *parent, spv_to_str(spv_at(heading, -1)));

		found = static_cast<Vec*>(this->lists->get(list_of(this, record)));
		*members = found ? found : Vec::create();

		return NORMATIVE_COVERAGE_SAME_NORMATIVE_LIST;
	}

	if (row) {
		*parent = sp_fmt("Table %s of §%s", row->table, key->section);
		found = static_cast<Vec*>(this->tables->get(table_of(row)));
		*members = found ? found : Vec::create();

		return NORMATIVE_COVERAGE_SAME_TABLE;
	}

	*parent = "";
	*members = Vec::create();

	return NULL;
}

/**
 * @brief Gives the normative declarations the store files under one section.
 *
 * @param section  Section number.
 * @return Vector of ProvisionRecord *, empty when there is none.
 */

Vec *Universe::in_section(const char *section) const
{
	Vec *found = static_cast<Vec*>(this->sections->get(section));

	return found ? found : Vec::create();
}

/**
 * @brief Finds the records a stated identity names.
 *
 * An instance identity ("key@digest") matches exactly; a printed key matches
 * only when it names exactly one instance. Anything else names none.
 *
 * @param identity  Instance identity or printed key.
 * @return Vector of ProvisionRecord *, possibly empty.
 */

Vec *Universe::resolve(const char *identity) const
{
	Vec *found, *named = Vec::create();
	char *key;
	size_t i;

	identity = sp_strip(identity);

	if (sp_contains(identity, "@")) {
		sp_rpartition(identity, "@", &key, NULL);
		found = static_cast<Vec*>(this->by_key->get(key));

		for (i = 0; found && i < found->len; i++) {
			if (sp_streq(normative_coverage_instance_of(static_cast<const ProvisionRecord*>(found->items[i])), identity))
				named->push(found->items[i]);
		}

		return named;
	}

	found = static_cast<Vec*>(this->by_key->get(identity));

	return found && found->len == 1 ? found : named;
}

/**
 * @brief Gives the sort key of a record in document order.
 *
 * @param record  Provision record.
 * @return List of the ordinal the document prints (0 when none), the position
 *         of the record's unit and its source id, to compare with spv_cmp().
 */

sp_val *Universe::order(const ProvisionRecord *record) const
{
	const sp_val *unit = static_cast<const sp_val*>(this->units->get(record->source_id));
	const ProvisionKey *provision = ProvisionKey::of(record->key);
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
	const Universe *universe = static_cast<const Universe*>(ctx);

	return spv_cmp(universe->order(static_cast<const ProvisionRecord*>(a)), universe->order(static_cast<const ProvisionRecord*>(b)));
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
 * @return Vector of ProvisionRecord *, each once, in order of discovery.
 */

Vec *normative_coverage_quoted(const char *answer, const Universe *universe)
{
	Map *found = Map::create();
	Vec *citations, *result = Vec::create();
	size_t index, i, q, f, r;

	answer = sp_or(answer, "");
	citations = Re::finditer_p(SECTION_CITATION, 0, answer);

	for (index = 0; citations && index < citations->len; index++) {
		const Match *match = static_cast<const Match*>(citations->items[index]);
		ssize_t end = index + 1 < citations->len ?
				      Match::start(static_cast<const Match*>(citations->items[index + 1]), 0) :
				      (ssize_t)strlen(answer);
		char *span = sp_slice(answer, Match::end(match, 0), end);
		Vec *records = universe->in_section(Match::group(match, 1));
		Strv *bodies = Strv::create();
		Vec *quotes = Re::finditer_p(QUOTE, 0, span);

		for (r = 0; r < records->len; r++)
			bodies->push(
				     collapse(((const ProvisionRecord *)records->items[r])
						      ->text));

		for (q = 0; quotes && q < quotes->len; q++) {
			Strv *fragments =
				Re::split_p("\\.\\.\\.|…", 0,
					      Match::group(static_cast<const Match*>(quotes->items[q]), 1), 0);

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
								static_cast<const ProvisionRecord*>(records->items[i]));

						if (!found->has(instance))
							found->set(instance, records->items[i]);
					}
				}
			}
		}
	}

	for (i = 0; i < found->len; i++)
		result->push(found->entries[i].value);

	return result;
}

/**
 * @brief Adds an entry to the coverage set unless its instance is already there.
 *
 * @param chosen  Map from an instance to its CoverageEntry *.
 * @param entry   Entry to add.
 */

static void choose(Map *chosen, CoverageEntry *entry)
{
	const char *instance = entry->instance();

	if (!chosen->has(instance))
		chosen->set(instance, entry);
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

static CoverageEntry *entry_of(const ProvisionRecord *record,
				       const char *origin, const char *reason,
				       const char *relation, const char *originating,
				       const char *parent)
{
	CoverageEntry *entry = CoverageEntry::create();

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
 * @param cited      Vector of ProvisionRecord * the answer cites.
 * @param universe   Records of the bound revision.
 * @param retrieved  Instance ids the normative pass looked at; may be NULL.
 * @return The coverage set; NULL with a pending error on failure.
 */

Coverage *normative_coverage_close(const Vec *cited,
					  const Universe *universe,
					  const Strv *retrieved)
{
	Map *chosen = Map::create();
	Strv *reasons = Strv::create();
	Coverage *coverage = Coverage::create();
	Vec *snapshot, *added = Vec::create();
	bool complete = true;
	size_t i, j, m;

	for (i = 0; cited && i < cited->len; i++)
		choose(chosen, entry_of(static_cast<const ProvisionRecord*>(cited->items[i]), NORMATIVE_COVERAGE_CITED,
					"cited by the normative pass", "", "", ""));

	if (!chosen->len) {
		complete = false;
		reasons->push("the normative pass cited no provision");
	}

	snapshot = Map::values(chosen);

	for (i = 0; i < snapshot->len; i++) {
		const CoverageEntry *entry = static_cast<const CoverageEntry*>(snapshot->items[i]);
		const ProvisionRecord *record = entry->record;
		const char *instance = entry->instance();
		Vec *group, *members = Vec::create(), *labels;
		const char *relation, *parent;

		relation = universe->group(record, &parent, &group);

		for (j = 0; j < group->len; j++) {
			if (normative_coverage_normative(static_cast<const ProvisionRecord*>(group->items[j])))
				members->push(group->items[j]);
		}

		if (!relation) {
			coverage->ungrouped->push(instance);
		} else if (members->len > NORMATIVE_COVERAGE_GROUP_LIMIT) {
			complete = false;
			reasons->push(sp_fmt("%s has %zu normative members, over the "
						     "limit of %d",
						     parent, members->len,
						     NORMATIVE_COVERAGE_GROUP_LIMIT));
		} else {
			members->sort(order_cmp, (void *)universe);

			for (j = 0; j < members->len; j++) {
				const ProvisionRecord *member = static_cast<const ProvisionRecord*>(members->items[j]);

				choose(chosen,
				       entry_of(member, NORMATIVE_COVERAGE_CLOSURE,
						sp_fmt("%s is in the same %s as %s",
						       ProvisionIdentityKey::str(member->key),
						       parent,
						       ProvisionIdentityKey::str(record->key)),
						relation, instance, parent));
			}
		}

		/* A provision the cited one names outright: one step, never onward. */

		labels = Re::finditer_p(PROVISION_IDENTITY_LABEL_PATTERN, 0, sp_or(record->text, ""));

		for (j = 0; labels && j < labels->len; j++) {
			const Match *match = static_cast<const Match*>(labels->items[j]);
			char *label = sp_fmt("%s %s-%s", Match::named(match, "kind"),
					     Match::named(match, "section"),
					     Match::named(match, "ordinal"));
			Vec *targets = static_cast<Vec*>(universe->by_key->get(label));

			for (m = 0; targets && m < targets->len; m++) {
				const ProvisionRecord *target = static_cast<const ProvisionRecord*>(targets->items[m]);

				if (normative_coverage_normative(target) &&
				    sp_streq(target->declaration_status,
					     PROVISION_IDENTITY_DECLARATION))
					choose(chosen,
					       entry_of(target, NORMATIVE_COVERAGE_CLOSURE,
							sp_fmt("%s names %s",
							       ProvisionIdentityKey::str(record->key),
							       ProvisionIdentityKey::str(target->key)),
							NORMATIVE_COVERAGE_EXPLICIT_REFERENCE, instance,
							ProvisionIdentityKey::str(record->key)));
			}
		}
	}

	for (i = 0; i < chosen->len; i++) {
		CoverageEntry *item = static_cast<CoverageEntry*>(chosen->entries[i].value);

		if (sp_streq(item->origin, NORMATIVE_COVERAGE_CLOSURE))
			added->push(item);
	}

	if (added->len > NORMATIVE_COVERAGE_CLOSURE_LIMIT) {
		Set *keep = Set::create();
		Map *kept = Map::create();

		complete = false;
		reasons->push(sp_fmt("structural closure would add %zu provisions, over "
					     "the limit of %d",
					     added->len, NORMATIVE_COVERAGE_CLOSURE_LIMIT));

		for (i = 0; i < NORMATIVE_COVERAGE_CLOSURE_LIMIT; i++)
			Set::add(keep, (static_cast<const CoverageEntry*>(added->items[i]))->instance());

		for (i = 0; i < chosen->len; i++) {
			CoverageEntry *item = static_cast<CoverageEntry*>(chosen->entries[i].value);

			if (sp_streq(item->origin, NORMATIVE_COVERAGE_CITED) ||
			    Set::has(keep, chosen->entries[i].key))
				kept->set(chosen->entries[i].key, item);
		}

		chosen = kept;
	}

	if (retrieved)
		coverage->retrieved = retrieved->copy();

	coverage->entries = Map::values(chosen);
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

Applicability *Applicability::create()
{
	Applicability *self = SP_NEW(Applicability);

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

static Applicability *applicability_of(const char *status, const char *basis,
					      const char *advisory)
{
	Applicability *self = Applicability::create();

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
					const ProvisionRecord *record)
{
	const ProvisionIdentityKey *key = record->key;
	const char *section = key->section;
	char *label;

	objective = sp_or(objective, "");

	if (numbered(key)) {
		label = ProvisionIdentityKey::str(key);

		if (Re::search_p(sp_fmt("\\b%s(?![\\d\\-]|\\.\\d)", Re::escape(label)), SP_RE_I,
				   objective))
			return sp_fmt("the request names %s", label);
	}

	if (!sp_empty(section) &&
	    Re::search_p(sp_fmt("(?:\\b(?:rule|rules|permission|permissions|recommendation|"
				  "recommendations|requirement|requirements|section|clause)\\s+|"
				  "§\\s*)%s(?![\\d\\-]|\\.\\d)",
				  Re::escape(section)),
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
 *                   it (Vec * of struct normative_coverage_statement *).
 * @param bound      Map from an instance id to the ids of the project checks
 *                   bound to it (Set *).
 * @return The applicability.
 */

Applicability *normative_coverage_decide(const CoverageEntry *entry,
						const char *objective,
						const Map *declared,
						const Map *bound)
{
	const char *instance = entry->instance();
	const char *advisory = sp_streq(entry->origin, NORMATIVE_COVERAGE_CITED) ?
				       "POSSIBLY_APPLICABLE: cited by the normative pass" : "";
	const Vec *statements = static_cast<const Vec*>(declared ? declared->get(instance) : NULL);
	const Set *checks = static_cast<const Set*>(bound ? bound->get(instance) : NULL);
	Set *said = Set::create();
	const char *named;
	size_t i;

	for (i = 0; statements && i < statements->len; i++)
		Set::add(said,
			   ((const struct normative_coverage_statement *)statements->items[i])
				   ->status);

	if (Set::len(said) > 1)
		return applicability_of(NORMATIVE_COVERAGE_UNRESOLVED,
					"the project declares it both applicable and not "
					"applicable",
					advisory);

	if (Set::len(said) == 1 && (Set::has(said, NORMATIVE_COVERAGE_NOT_APPLICABLE) ||
				      Set::has(said, NORMATIVE_COVERAGE_APPLICABLE))) {
		const struct normative_coverage_statement *first = static_cast<const struct normative_coverage_statement*>(statements->items[0]);

		return applicability_of(first->status,
					sp_fmt("%s: %s", first->authority, first->reason),
					advisory);
	}

	if (Set::len(checks))
		return applicability_of(NORMATIVE_COVERAGE_APPLICABLE,
					sp_fmt("the project binds a conformance check to it (%s)",
					       sp_join(", ", checks->sorted())),
					advisory);

	named = normative_coverage_named_by(objective, entry->record);

	if (*named)
		return applicability_of(NORMATIVE_COVERAGE_APPLICABLE, named, advisory);

	return applicability_of(NORMATIVE_COVERAGE_UNRESOLVED,
				"nothing deterministic establishes that it applies to this change",
				advisory);
}
