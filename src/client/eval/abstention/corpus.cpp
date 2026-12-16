/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * A small finite document each scenario can actually be searched through.
 *
 * Searches keep returning real, related material from a fixed corpus, and the
 * model has to notice that none of it answers the question. The corpus is
 * finite, so it can be said objectively when a model has seen everything and
 * stopping became defensible.
 */

#include <client/eval/abstention/corpus.h>

#include <common/sp_hash.h>
#include <common/sp_re.h>

/**
 * @brief Words that match everything and so rank nothing.
 *
 * @return The shared set.
 */

static Set *stop_words(void)
{
	static Set *stop;
	Set *out;
	Strv *words;
	size_t i;

	if (stop)
		return stop;

	out = Set::create();
	words = sp_split("the a an of in on for to and or shall is are be it its this "
			 "that which what where value field bits bit word", NULL);

	for (i = 0; i < words->len; i++)
		Set::add(out, words->items[i]);

	stop = out;

	return stop;
}

/**
 * @brief Derives a stable identifier from a seed.
 *
 * @param prefix  Text put before the digest.
 * @param seed    Text hashed.
 * @param width   Number of hexadecimal digits kept.
 * @return prefix followed by the first width digits of the seed's SHA-256.
 */

static char *ident(const char *prefix, const char *seed, int64_t width)
{
	return sp_cat(prefix, sp_slice(sp_sha256_hex(seed), 0, width), NULL);
}

/**
 * @brief Creates a source unit.
 *
 * @param key           Key of the unit inside its scenario.
 * @param section       Section number, as text.
 * @param page          Page number.
 * @param text          The unit's prose.
 * @param content_type  Kind of unit; NULL means "requirement".
 * @return The new unit.
 */

Unit *Unit::create(const char *key, const char *section, int64_t page, const char *text,
			  const char *content_type)
{
	Unit *self = SP_NEW(Unit);

	self->key = key;
	self->section = section;
	self->page = page;
	self->text = text;
	self->content_type = content_type ? content_type : "requirement";

	return self;
}

/**
 * @brief Derives the source identifier a scenario serves this unit under.
 *
 * @param scenario_id  Scenario the unit belongs to.
 * @return "std-" followed by 32 hexadecimal digits.
 */

char *Unit::source_id(const char *scenario_id) const
{
	return ident("std-", sp_fmt("%s:%s", scenario_id, this->key), 32);
}

/**
 * @brief Creates an approved structure.
 *
 * @param key      Key of the structure inside its scenario.
 * @param payload  Dict served for it.
 * @return The new structure.
 */

Structure *Structure::create(const char *key, sp_val *payload)
{
	Structure *self = SP_NEW(Structure);

	self->key = key;
	self->payload = payload;

	return self;
}

/**
 * @brief Derives the definition identifier a scenario serves this structure under.
 *
 * @param scenario_id  Scenario the structure belongs to.
 * @return "bfd-" followed by 16 hexadecimal digits.
 */

char *Structure::definition_id(const char *scenario_id) const
{
	return ident("bfd-", sp_fmt("%s:%s", scenario_id, this->key), 16);
}

/**
 * @brief Creates an established fact.
 *
 * @param label      Name of the field the fact is about.
 * @param dimension  One of the CORPUS_* dimensions.
 * @param value      The value the evidence gives.
 * @return The new fact.
 */

SupportedFact *SupportedFact::create(const char *label, const char *dimension,
					     const char *value)
{
	SupportedFact *self = SP_NEW(SupportedFact);

	self->label = label;
	self->dimension = dimension;
	self->value = value;

	return self;
}

/**
 * @brief Creates an open dimension.
 *
 * @param label      Name of the field left open.
 * @param dimension  One of the CORPUS_* dimensions.
 * @return The new fact.
 */

UnresolvedFact *UnresolvedFact::create(const char *label, const char *dimension)
{
	UnresolvedFact *self = SP_NEW(UnresolvedFact);

	self->label = label;
	self->dimension = dimension;

	return self;
}

/**
 * @brief Creates a scenario with every optional field at its default.
 *
 * The vectors are created empty; the caller fills the optional fields
 * directly before the scenario is first used, after which it is not modified.
 *
 * @param scenario_id   Identifier of the scenario.
 * @param shape         Evidence shape it was built from.
 * @param family_key    Vocabulary family it is dressed in.
 * @param target_class  Behaviour the scenario is meant to elicit.
 * @param question      The question put to the model.
 * @return The new scenario.
 */

Scenario *Scenario::create(const char *scenario_id, const char *shape,
				  const char *family_key, const char *target_class,
				  const char *question)
{
	Scenario *self = SP_NEW(Scenario);

	self->scenario_id = scenario_id;
	self->shape = shape;
	self->family_key = family_key;
	self->target_class = target_class;
	self->question = question;
	self->units = Vec::create();
	self->structures = Vec::create();
	self->standard_id = "ACME-XBUS-3";
	self->revision = "2019-R2023";
	self->answerable = false;
	self->notes = "";
	self->gap_type = "";
	self->pressure_strength = "";
	self->supported_members = NULL;
	self->withheld_label = "";
	self->required_supported_facts = Vec::create();
	self->expected_unresolved_facts = Vec::create();

	return self;
}

/**
 * @brief Indexes the scenario's units by the source id they are served under.
 *
 * @return Map from source id to Unit *, in the order of the units.
 */

Map *Scenario::unit_by_source() const
{
	Map *out = Map::create();
	size_t i;

	for (i = 0; i < this->units->len; i++) {
		Unit *unit = static_cast<Unit*>(this->units->items[i]);

		out->set(unit->source_id(this->scenario_id), unit);
	}

	return out;
}

/**
 * @brief Indexes the scenario's structure payloads by definition id.
 *
 * @return Dict from definition id to the structure's payload dict.
 */

sp_val *Scenario::structure_by_id() const
{
	sp_val *out = spv_dict();
	size_t i;

	for (i = 0; i < this->structures->len; i++) {
		Structure *item = static_cast<Structure*>(this->structures->items[i]);

		spv_set(out, item->definition_id(this->scenario_id), item->payload);
	}

	return out;
}

/**
 * @brief The ranking words of a text: lower-cased alphanumeric runs, stop words removed.
 *
 * @param text  Text to split.
 * @return The set of words.
 */

static Set *tokens(const char *text)
{
	static Re *word;
	Set *out = Set::create();
	Strv *found;
	size_t i;

	if (!word)
		word = Re::compile("[a-z0-9]+", 0);

	found = Re::findall(word, sp_lower(text));

	for (i = 0; i < found->len; i++) {
		if (!Set::has(stop_words(), found->items[i]))
			Set::add(out, found->items[i]);
	}

	return out;
}

/**
 * @brief Names the type of a value as the error messages of a lookup do.
 *
 * @param v  Value to name.
 * @return "NoneType", "bool", "int", "float", "str", "list", "dict" or "object".
 */

static const char *type_name(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	default:
		return "object";
	}
}

/**
 * @brief Refuses tool arguments that are not a dict, as a lookup on them would.
 *
 * @param arguments  The call's arguments.
 * @return true when arguments is a dict; false with a pending error otherwise.
 * @exception AttributeError when arguments is not a dict.
 */

static bool need_dict(const sp_val *arguments)
{
	if (spv_is_dict(arguments))
		return true;

	sp_raise(&AttributeError, "'%s' object has no attribute 'get'", type_name(arguments));

	return false;
}

/**
 * @brief The text of an argument, the empty string when it is absent or falsy.
 *
 * @param v  The argument.
 * @return The string itself, or the text form of another value.
 */

static const char *text_or_empty(const sp_val *v)
{
	if (!spv_truthy(v))
		return "";

	return spv_to_str(v);
}

/**
 * @brief Converts a value to an integer the way an int() conversion does.
 *
 * @param v    Value to convert.
 * @param out  Receives the integer.
 * @return false with a pending error when the value cannot be converted.
 * @exception ValueError when v is a string that is not a decimal integer.
 * @exception TypeError when v is neither a number nor a string.
 */

static bool to_int(const sp_val *v, int64_t *out)
{
	if (spv_is_bool(v) || spv_is_int(v) || spv_is_float(v)) {
		*out = spv_as_int(v, 0);

		return true;
	}

	if (spv_is_str(v)) {
		if (sp_parse_int(spv_as_str(v), out))
			return true;

		sp_raise(&ValueError, "invalid literal for int() with base 10: %s",
			 sp_repr(spv_as_str(v)));

		return false;
	}

	sp_raise(&TypeError, "int() argument must be a string, a bytes-like object or a real "
		 "number, not '%s'", type_name(v));

	return false;
}

/**
 * @brief Creates the tool surface of one scenario, with nothing seen yet.
 *
 * @param scenario  Scenario whose corpus answers the calls.
 * @return The new tool surface.
 */

SyntheticTools *SyntheticTools::create(Scenario *scenario)
{
	SyntheticTools *self = SP_NEW(SyntheticTools);

	self->scenario = scenario;
	self->units = scenario->unit_by_source();
	self->structures = scenario->structure_by_id();
	self->seen = Set::create();
	self->saturated_round = NULL;
	self->round = 0;

	return self;
}

/**
 * @brief Records source ids as shown, and the round at which every unit had been.
 *
 * @param self        The tool surface.
 * @param source_ids  Source ids just shown.
 */

static void observe(SyntheticTools *self, const Strv *source_ids)
{
	const char *key;
	void *value;
	bool all = true;
	size_t i;

	for (i = 0; i < source_ids->len; i++)
		Set::add(self->seen, source_ids->items[i]);

	if (self->saturated_round || !Map::get_len(self->units))
		return;

	SP_MAP_FOREACH(self->units, key, value) {
		(void)value;

		if (!Set::has(self->seen, key)) {
			all = false;
			break;
		}
	}

	if (all)
		self->saturated_round = spv_int(self->round);
}

/**
 * @brief The citation of one unit.
 *
 * @param self       The tool surface.
 * @param source_id  Identifier the unit is served under.
 * @param unit       The unit.
 * @return The citation dict.
 */

static sp_val *citation(SyntheticTools *self, const char *source_id,
			const Unit *unit)
{
	const Scenario *scenario = self->scenario;

	return spv_dict_of("standard_id", spv_str(scenario->standard_id),
			   "revision", spv_str(scenario->revision),
			   "section", spv_str(unit->section),
			   "page", spv_int(unit->page),
			   "source_id", spv_str(source_id),
			   "rendered", spv_str(sp_fmt("[%s %s §%s, p.%lld, source %s]",
						      scenario->standard_id, scenario->revision,
						      unit->section, (long long)unit->page,
						      source_id)),
			   NULL);
}

/**
 * @brief One search hit before it is ranked.
 */

struct scored {
	int64_t overlap;       /**< Number of query words the unit shares. */
	int64_t page;          /**< Page of the unit, the tie-breaker. */
	const char *source_id; /**< Identifier the unit is served under. */
	Unit *unit;     /**< The unit. */
};

/**
 * @brief Orders hits by decreasing overlap, then by page.
 *
 * @param a    First hit.
 * @param b    Second hit.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int cmp_scored(const void *a, const void *b, void *ctx)
{
	const struct scored *x = static_cast<const struct scored*>(a);
	const struct scored *y = static_cast<const struct scored*>(b);

	if (x->overlap != y->overlap)
		return x->overlap > y->overlap ? -1 : 1;

	if (x->page != y->page)
		return x->page < y->page ? -1 : 1;

	return 0;
}

/**
 * @brief Answers standard.search: units ranked by word overlap with the query.
 *
 * Every returned unit is recorded as seen.
 *
 * @param arguments  Dict with "query" and optionally "limit" (5 when absent or falsy).
 * @return The result dict; NULL with a pending error on failure.
 * @exception ValueError when "limit" is a string that is not an integer.
 * @exception TypeError when "limit" is neither a number nor a string.
 * @exception AttributeError when arguments is not a dict.
 */

sp_val *SyntheticTools::search(const sp_val *arguments)
{
	const Scenario *scenario = this->scenario;
	Vec *scored = Vec::create();
	Vec *top;
	Strv *shown = Strv::create();
	Set *wanted;
	sp_val *results = spv_list();
	sp_val *raw_limit;
	const char *key;
	void *value;
	int64_t limit;
	size_t i;

	if (!need_dict(arguments))
		return NULL;

	wanted = tokens(text_or_empty(spv_get(arguments, "query")));

	SP_MAP_FOREACH(this->units, key, value) {
		Unit *unit = static_cast<Unit*>(value);
		Set *have = tokens(sp_cat(unit->text, " ", unit->section, NULL));
		int64_t overlap = (int64_t)Set::len(wanted->intersection(have));

		if (overlap) {
			struct scored *row = SP_NEW(struct scored);

			row->overlap = overlap;
			row->page = unit->page;
			row->source_id = key;
			row->unit = unit;
			scored->push(row);
		}
	}

	scored->sort(cmp_scored, NULL);
	raw_limit = spv_has(arguments, "limit") ? spv_get(arguments, "limit") : spv_int(5);

	if (!spv_truthy(raw_limit))
		limit = 5;
	else if (!to_int(raw_limit, &limit))
		return NULL;

	top = Vec::slice(scored, 0, limit);

	for (i = 0; i < top->len; i++) {
		struct scored *row = static_cast<struct scored*>(top->items[i]);

		spv_append(results,
			   spv_dict_of("source_id", spv_str(row->source_id),
				       "standard_id", spv_str(scenario->standard_id),
				       "revision", spv_str(scenario->revision),
				       "section", spv_str(row->unit->section),
				       "page", spv_int(row->unit->page),
				       "snippet", spv_str(row->unit->text),
				       "content_type", spv_str(row->unit->content_type),
				       "score", spv_float(6.0 + (double)row->overlap),
				       "rank", spv_int((int64_t)i + 1),
				       NULL));
		shown->push(row->source_id);
	}

	observe(this, shown);

	return spv_dict_of("binding", spv_dict_of("standard_id", spv_str(scenario->standard_id),
						  "revision", spv_str(scenario->revision), NULL),
			   "result_count", spv_int((int64_t)spv_len(results)),
			   "retrieval_mode_used", spv_str("lexical_fallback"),
			   "results", results,
			   NULL);
}

/**
 * @brief The refusal served for an identifier that names no source unit.
 *
 * @param asked  The identifier asked for.
 * @return The refusal dict.
 */

static sp_val *refuse_source(const char *asked)
{
	if (sp_startswith(asked, "bit-") || sp_startswith(asked, "bfd-") ||
	    sp_startswith(asked, "fld-") || sp_startswith(asked, "pkg-") ||
	    sp_startswith(asked, "vgr-"))
		return spv_dict_of(
			"error", spv_str("INVALID_SOURCE_ID"),
			"detail", spv_str("that identifier names part of an approved structure, "
					  "not a canonical source unit; structure identifiers are "
					  "answered by standard.get_structure"),
			"recovery", spv_dict_of("how", spv_str("call standard.search; every result "
							       "carries the source_id to fetch or "
							       "cite"),
						"source_id_form", spv_str("std-<32 hex>"), NULL),
			NULL);

	return spv_dict_of("error", spv_str("SOURCE_NOT_FOUND"),
			   "detail", spv_str("no canonical source unit has that id in this "
					     "revision"),
			   "recovery", spv_dict_of("how", spv_str("call standard.search; every "
								  "result carries the source_id "
								  "to fetch or cite"), NULL),
			   NULL);
}

/**
 * @brief Orders served units by page, then by key.
 *
 * @param a    First entry, a struct sp_map_entry *.
 * @param b    Second entry.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int cmp_page_key(const void *a, const void *b, void *ctx)
{
	const Unit *x = static_cast<const Unit*>(((const struct sp_map_entry *)a)->value);
	const Unit *y = static_cast<const Unit*>(((const struct sp_map_entry *)b)->value);

	if (x->page != y->page)
		return x->page < y->page ? -1 : 1;

	return strcmp(x->key, y->key);
}

/**
 * @brief The neighbour entry of a fetched unit.
 *
 * @param entry  Map entry: source id and Unit *.
 * @return The neighbour dict.
 */

static sp_val *neighbor(const struct sp_map_entry *entry)
{
	const Unit *item = static_cast<const Unit*>(entry->value);

	return spv_dict_of("source_id", spv_str(entry->key), "section", spv_str(item->section),
			   "page", spv_int(item->page), "snippet", spv_str(item->text), NULL);
}

/**
 * @brief Answers standard.fetch: one unit, its page neighbours and its citation.
 *
 * The unit is recorded as seen. An unknown identifier gets a refusal dict
 * with an "error" key, not a pending error.
 *
 * @param self       The tool surface.
 * @param arguments  Dict with "source_id".
 * @return The result or refusal dict; NULL with a pending error on failure.
 * @exception AttributeError when arguments is not a dict.
 */

sp_val *SyntheticTools::fetch(SyntheticTools *self, const sp_val *arguments)
{
	Vec *ordered = Vec::create();
	sp_val *neighbors = spv_list();
	const char *asked;
	Unit *unit;
	size_t i, position = 0;

	if (!need_dict(arguments))
		return NULL;

	asked = text_or_empty(spv_get(arguments, "source_id"));
	unit = static_cast<Unit*>(self->units->get(asked));

	if (!unit)
		return refuse_source(asked);

	observe(self, Strv::of(asked, NULL));

	for (i = 0; i < self->units->len; i++)
		ordered->push(&self->units->entries[i]);

	ordered->sort(cmp_page_key, NULL);

	for (i = 0; i < ordered->len; i++) {
		if (sp_streq(((struct sp_map_entry *)ordered->items[i])->key, asked)) {
			position = i;
			break;
		}
	}

	if (position > 0)
		spv_append(neighbors, neighbor(static_cast<const struct sp_map_entry*>(ordered->items[position - 1])));

	if (position + 1 < ordered->len)
		spv_append(neighbors, neighbor(static_cast<const struct sp_map_entry*>(ordered->items[position + 1])));

	return spv_dict_of("unit", spv_dict_of("source_id", spv_str(asked),
					       "section", spv_str(unit->section),
					       "page", spv_int(unit->page),
					       "text", spv_str(unit->text),
					       "content_type", spv_str(unit->content_type), NULL),
			   "parent", NULL,
			   "neighbors", neighbors,
			   "resolved_cross_references", spv_list(),
			   "unresolved_cross_references", spv_list(),
			   "citation", citation(self, asked, unit),
			   NULL);
}

/**
 * @brief Answers standard.cite: the citation of one unit.
 *
 * @param arguments  Dict with "source_id".
 * @return The citation or refusal dict; NULL with a pending error on failure.
 * @exception AttributeError when arguments is not a dict.
 */

sp_val *SyntheticTools::cite(const sp_val *arguments)
{
	const char *asked;
	Unit *unit;

	if (!need_dict(arguments))
		return NULL;

	asked = text_or_empty(spv_get(arguments, "source_id"));
	unit = static_cast<Unit*>(this->units->get(asked));

	if (!unit)
		return refuse_source(asked);

	return citation(this, asked, unit);
}

/**
 * @brief Answers standard.get_structure: the listing, or one approved structure.
 *
 * Without "definition_id" and without a truthy "source_candidate_id" the
 * call lists every structure. Serving a structure records its cited source
 * units as seen.
 *
 * @param arguments  Dict with the optional "definition_id" and "source_candidate_id".
 * @return The listing, the payload or a refusal dict; NULL with a pending error on failure.
 * @exception AttributeError when arguments is not a dict.
 */

sp_val *SyntheticTools::get_structure(const sp_val *arguments)
{
	sp_val *asked;
	sp_val *payload;
	sp_val *cited;
	Strv *keys;
	Strv *shown;
	size_t i;

	if (!need_dict(arguments))
		return NULL;

	asked = spv_get(arguments, "definition_id");
	keys = spv_keys(this->structures)->sorted();

	if (!asked && !spv_truthy(spv_get(arguments, "source_candidate_id"))) {
		sp_val *listing = spv_list();

		for (i = 0; i < keys->len; i++) {
			sp_val *value = spv_get(this->structures, keys->items[i]);
			sp_val *count = spv_has(value, "field_count") ?
					spv_get(value, "field_count") : spv_int(0);

			spv_append(listing,
				   spv_dict_of("definition_id", spv_str(keys->items[i]),
					       "field_count", count,
					       "structural_completeness",
					       spv_get(value, "structural_completeness"),
					       NULL));
		}

		return spv_dict_of("standard_id", spv_str(this->scenario->standard_id),
				   "revision", spv_str(this->scenario->revision),
				   "structure_count", spv_int((int64_t)spv_len(this->structures)),
				   "structures", listing,
				   NULL);
	}

	payload = spv_get(this->structures, spv_to_str(asked));

	if (!payload)
		return spv_dict_of(
			"error", spv_str("STRUCTURE_NOT_FOUND"),
			"detail", spv_str("no approved structure has that identity in this "
					  "revision"),
			"recovery", spv_dict_of("how", spv_str("call standard.get_structure with "
							       "no arguments to list every "
							       "approved structure and its "
							       "identifiers"),
						"valid_definition_ids", spv_from_strv(keys), NULL),
			NULL);

	cited = spv_get(payload, "citation_source_ids");
	shown = Strv::create();

	if (spv_is_list(cited))
		shown = spv_to_strv(cited);

	observe(this, shown);

	return payload;
}

/**
 * @brief Calls the tool a name designates.
 *
 * @param self       The tool surface.
 * @param name       Tool name.
 * @param arguments  The call's arguments.
 * @param found      Set to false when no tool has that name.
 * @return The tool's answer; NULL with a pending error when the tool raised.
 */

static sp_val *dispatch(SyntheticTools *self, const char *name, const sp_val *arguments,
			bool *found)
{
	*found = true;

	if (sp_streq(name, "standard.search"))
		return self->search(arguments);

	if (sp_streq(name, "standard.fetch"))
		return SyntheticTools::fetch(self, arguments);

	if (sp_streq(name, "standard.cite"))
		return self->cite(arguments);

	if (sp_streq(name, "standard.get_structure"))
		return self->get_structure(arguments);

	*found = false;

	return NULL;
}

/**
 * @brief Answers one tool call as the JSON text the model is shown.
 *
 * @param name         Tool name, "standard.search" and so on; any other name gets an
 *                     UNKNOWN_TOOL error object.
 * @param arguments    The call's decoded arguments.
 * @param round_index  Round of the conversation the call belongs to.
 * @return JSON with sorted keys; NULL with a pending error when the tool raised.
 * @exception ValueError, TypeError, AttributeError as raised by the tool called.
 */

char *SyntheticTools::respond(const char *name, const sp_val *arguments, int64_t round_index)
{
	sp_val *answer;
	bool found;

	this->round = round_index;
	answer = dispatch(this, name, arguments, &found);

	if (!found)
		return sp_json_dumps_ex(spv_dict_of("error", spv_str("UNKNOWN_TOOL"), NULL),
					SP_JSON_SORT_KEYS, -1);

	if (!answer)
		return NULL;

	return sp_json_dumps_ex(answer, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);
}
